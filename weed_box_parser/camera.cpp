#define NOMINMAX
#include <dshow.h>
#include "serial_port.h"
#include <wrl/client.h>
#include <cwctype>
#include "controller_config.h"
#include "sectors.h"
#include "spray_zone.h"
#include <opencv2/dnn.hpp>
#include <openvino/openvino.hpp>
#include <opencv2/highgui.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/videoio.hpp>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <stdexcept>

#include <future>
#include <chrono>
#include <vector>

struct Detection {
    cv::Rect box;
    bool weed;
    float confidence;
};
struct Result {
    cv::Size size;
    unsigned mask = 0;
    std::vector<Detection> detections;
};

static Result detect(const cv::Mat& frame, ov::InferRequest& net, const Config& cfg) {
    constexpr int size = 640;
    const double scale = double(size) / std::max(frame.cols, frame.rows);
    const int w = std::max(1, cvRound(frame.cols * scale));
    const int h = std::max(1, cvRound(frame.rows * scale));
    const int xpad = (size - w)/2, ypad = (size - h)/2;
    cv::Mat padded(size, size, CV_8UC3, cv::Scalar::all(114));
    cv::resize(frame, padded(cv::Rect(xpad, ypad, w, h)), {w, h});
    cv::Mat blob = cv::dnn::blobFromImage(padded, 1./255, {}, {}, true);
    auto input = net.get_input_tensor();
    std::copy_n(blob.ptr<float>(),blob.total(),input.data<float>());
    net.infer();
    auto output = net.get_output_tensor();
    const auto shape = output.get_shape();
    if (output.get_element_type() != ov::element::f32 || shape.size()!=3 || shape[0]!=1 || shape[1]!=6)
        throw std::runtime_error("Expected float32 YOLO output [1,6,N]");
    int dims[] = {1,6,static_cast<int>(shape[2])};
    cv::Mat out(3,dims,CV_32F,output.data<float>());
    if (out.type() != CV_32F || out.dims != 3 || out.size[0] != 1 || out.size[1] != 6)
        throw std::runtime_error("Expected YOLO output [1,6,N]");
    std::vector<cv::Rect2d> boxes;
    std::vector<float> scores;
    std::vector<int> classes;
    for (int i = 0; i < out.size[2]; ++i) {
        float crop = out.ptr<float>(0,4)[i], weed = out.ptr<float>(0,5)[i];
        float score = std::max(crop,weed);
        if (!(score >= 0.25f)) continue;
        float wBox = out.ptr<float>(0,2)[i], hBox = out.ptr<float>(0,3)[i];
        boxes.emplace_back(out.ptr<float>(0,0)[i]-wBox/2, out.ptr<float>(0,1)[i]-hBox/2, wBox,hBox);
        scores.push_back(score);
        classes.push_back(weed > crop);
    }
    std::vector<int> kept;
    cv::dnn::NMSBoxesBatched(boxes,scores,classes,0.f,0.45f,kept);
    Result result{frame.size()};
    for (int i : kept) {
        const auto& box = boxes[i];
        const float row[] = {float(box.x),float(box.y),float(box.x+box.width),float(box.y+box.height),scores[i]};
        const bool weed = classes[i] == 1;
        auto pixel = [](float value, int pad, int resized, int original) {
            return std::clamp(cvRound((value-pad)*original/resized), 0, original);
        };
        int x = pixel(row[0], xpad, w, frame.cols), y = pixel(row[1], ypad, h, frame.rows);
        int bw = pixel(row[2], xpad, w, frame.cols)-x, bh = pixel(row[3], ypad, h, frame.rows)-y;
        if (bw <= 0 || bh <= 0) continue;
        if (weed && isInSprayZone(frame.rows, y, bh, cfg.zoneTopPercent, cfg.zoneBottomPercent))
            result.mask |= getSectorMask(frame.cols,x,y,bw,bh,cfg.sectorOverlapPercent,cfg.sectorCount);
        result.detections.push_back({{x,y,bw,bh}, weed, row[4]});
    }
    return result;
}

static void draw(cv::Mat& frame, const Result& result, const Config& cfg) {
    for (const auto& d : result.detections) {
        cv::Scalar color = d.weed ? cv::Scalar(0,80,255) : cv::Scalar(0,210,100);
        cv::rectangle(frame, d.box, color, 2);
        std::ostringstream label;
        label << (d.weed ? "weed " : "crop ") << std::fixed << std::setprecision(2) << d.confidence;
        cv::putText(frame,label.str(),{d.box.x,std::max(18,d.box.y-4)},cv::FONT_HERSHEY_SIMPLEX,0.55,color,2);
    }
    int top = cvRound(frame.rows*cfg.zoneTopPercent/100);
    int bottom = cvRound(frame.rows*cfg.zoneBottomPercent/100);
    for (int y : {top,bottom})
        cv::line(frame,{0,y},{frame.cols-1,y},{0,180,255},2);
    for (int s = 0; s < cfg.sectorCount; ++s) {
        int x = frame.cols*s/cfg.sectorCount;
        if (s) cv::line(frame,{x,0},{x,frame.rows-1},{255,220,0},2);
        bool active = (result.mask & (1u<<s)) != 0;
        const cv::Point lamp(frame.cols - 18 - 30*(cfg.sectorCount-1-s), 48);
        cv::circle(frame,lamp,12,cv::Scalar::all(30),-1,cv::LINE_AA);
        cv::circle(frame,lamp,9,active ? cv::Scalar(35,230,35) : cv::Scalar(25,25,230),-1,cv::LINE_AA);
        std::string label = "S" + std::to_string(s+1) + (active ? " ACTIVE" : "");
        cv::putText(frame,label,{x+5,25},cv::FONT_HERSHEY_SIMPLEX,0.65,
                    active ? cv::Scalar(0,80,255) : cv::Scalar(255,220,0),2);
    }
}

struct Camera { int index; std::wstring name; int priority; bool realSense; };

static std::vector<Camera> listCameras() {
    std::vector<Camera> cameras;
    using Microsoft::WRL::ComPtr;
    ComPtr<ICreateDevEnum> devices;
    if (FAILED(CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(devices.GetAddressOf()))))
        throw std::runtime_error("Cannot enumerate DirectShow devices");
    ComPtr<IEnumMoniker> list;
    if (devices->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &list, 0) != S_OK)
        throw std::runtime_error("No DirectShow cameras found");
    ComPtr<IMoniker> device;
    for (int index = 0; list->Next(1, device.ReleaseAndGetAddressOf(), nullptr) == S_OK; ++index) {
        ComPtr<IPropertyBag> bag;
        if (FAILED(device->BindToStorage(nullptr, nullptr, IID_PPV_ARGS(bag.GetAddressOf()))))
            continue;
        VARIANT path;
        VariantInit(&path);
        bag->Read(L"DevicePath", &path, nullptr);
        std::wstring id = path.vt == VT_BSTR ? path.bstrVal : L"";
        VariantClear(&path);
        std::transform(id.begin(), id.end(), id.begin(), [](wchar_t c) { return std::towlower(c); });
        VARIANT value;
        VariantInit(&value);
        bag->Read(L"FriendlyName", &value, nullptr);
        std::wstring name = value.vt == VT_BSTR ? value.bstrVal : L"Camera";
        VariantClear(&value);
        std::wstring lower = name;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](wchar_t c){ return std::towlower(c); });
        bool rgb = id.find(L"vid_8086&pid_0b5c&mi_03") != std::wstring::npos;
        bool internal = id.find(L"vid_3196&pid_0244") != std::wstring::npos ||
            lower.find(L"integrated") != lower.npos || lower.find(L"built-in") != lower.npos;
        bool auxiliary = lower.find(L"depth") != lower.npos || lower.find(L"infrared") != lower.npos ||
            lower.find(L"virtual") != lower.npos || lower.find(L"ir camera") != lower.npos;
        cameras.push_back({index,name,rgb ? 0 : auxiliary ? 3 : internal ? 2 : 1,rgb});
    }
    std::stable_sort(cameras.begin(), cameras.end(), [](const Camera& a, const Camera& b){
        return a.priority < b.priority;
    });
    return cameras;
}
int main(int argc, char** argv) try {
    Config cfg;
    if (!loadConfig("spray_config.txt",cfg)) return 1;
    cv::setNumThreads(std::max(1, cv::getNumberOfCPUs()-1));
    ov::Core core;
    auto model = core.compile_model("models/weed_crop_v2.2_quality_int8.onnx","CPU");
    if (model.input().get_shape() != ov::Shape{1,3,640,640} || model.input().get_element_type()!=ov::element::f32)
        throw std::runtime_error("Expected float32 input [1,3,640,640]");
    auto net = model.create_infer_request();
    if (argc == 3 && std::string(argv[1]) == "--check") {
        auto frame = cv::imread(argv[2]);
        if (frame.empty()) throw std::runtime_error("Cannot read test image");
        draw(frame,detect(frame,net,cfg),cfg);
        std::cout << "Inference and overlay OK\n";
        return 0;
    }
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE) throw std::runtime_error("COM initialization failed");
    struct ComScope {
        bool initialized;
        ~ComScope() { if (initialized) CoUninitialize(); }
    } com{SUCCEEDED(init)};
    int selected = -1;
    bool listing = false, check = false, all = false;
    std::string port;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--camera" && i+1 < argc) {
            std::string number = argv[++i];
            if (number.empty() || number.find_first_not_of("0123456789") != number.npos)
                throw std::runtime_error("--camera requires a device number");
            selected = std::stoi(number);
        } else if (arg == "--port" && i+1 < argc) port = argv[++i];
        else if (arg == "--all-cameras") all = true;
        else if (arg == "--list-cameras") listing = true;
        else if (arg == "--check-camera") check = true;
        else throw std::runtime_error("Unknown or incomplete option: " + arg);
    }
    auto cameras = listCameras();
    using namespace std::chrono;
    struct Stream {
        cv::VideoCapture cap;
        cv::Mat raw, frame;
        std::string title, rates;
        Result latest;
        steady_clock::time_point sampled{}, resultTime{};
        int frames = 0, detections = 0;
    };
    if (all && selected >= 0) throw std::runtime_error("Choose --all-cameras or --camera");
    if (all) std::sort(cameras.begin(),cameras.end(),[](const Camera& a,const Camera& b){return a.index < b.index;});
    std::vector<Stream> streams;
    for (const auto& camera : cameras) {
        if (listing) {
            std::wcout << camera.index << L"  " << camera.name << std::endl;
            continue;
        }
        if (selected >= 0 ? selected != camera.index : camera.priority == 3) continue;
        Stream stream;
        auto& cap = stream.cap;
        auto& raw = stream.raw;
        try {
            if (!cap.open(camera.index,cv::CAP_DSHOW)) continue;
            if (camera.realSense) {
                cap.set(cv::CAP_PROP_FOURCC,cv::VideoWriter::fourcc('Y','U','Y','2'));
                cap.set(cv::CAP_PROP_FRAME_WIDTH,640);
                cap.set(cv::CAP_PROP_FRAME_HEIGHT,480);
                cap.set(cv::CAP_PROP_FPS,60);
            }
            cv::Mat prior;
            for (int i = 0; i < 12; ++i) {
                if (!cap.read(raw) || raw.empty() || raw.type() != CV_8UC3) break;
                if (!camera.realSense || (!prior.empty() && cv::norm(raw,prior,cv::NORM_INF)>0)) {
                    std::wcout << L"Camera " << camera.index << L": " << camera.name << std::endl;
                    break;
                }
                raw.copyTo(prior);
                raw.release();
            }
            if (!raw.empty() && raw.type() == CV_8UC3) {
                stream.title = "YOLO26 | Camera " + std::to_string(camera.index);
                streams.push_back(std::move(stream));
                if (!all) break;
                continue;
            }
        } catch (const cv::Exception& e) { std::cerr << e.what() << std::endl; }
        cap.release();
        raw.release();
    }
    if (listing) return 0;
    if (streams.empty()) throw std::runtime_error("No usable camera. See --list-cameras.");
    if (check) {
        for (auto& s : streams) {
            auto start = steady_clock::now();
            for (int i = 0; i < 120; ++i)
                if (!s.cap.read(s.raw) || s.raw.empty()) throw std::runtime_error("Missing camera frame");
            double seconds = duration<double>(steady_clock::now()-start).count();
            cv::flip(s.raw,s.frame,1);
            draw(s.frame,detect(s.frame,net,cfg),cfg);
            std::cout << s.title << ": " << 120/seconds << " fps, inference OK\n";
        }
        return 0;
    }
    std::string zeros(streams.size()*cfg.sectorCount,'0'), lastBits = zeros;
    SerialPort serial;
    if (!port.empty()) {
        if (zeros.size() != 6) {
            std::cerr << "Valve control requires 6 sectors; available: " << zeros.size() << "\n";
            port.clear();
        } else if (!serial.open(port) || !serial.sendBits(zeros)) {
            serial.close();
            port.clear();
        }
    }
    if (port.empty()) std::cout << "Preview only - valve control disabled" << std::endl;
    else std::cout << port << ": " << zeros.size() << " output bits" << std::endl;
    for (size_t i = 0; i < streams.size(); ++i) {
        auto& s = streams[i];
        cv::namedWindow(s.title,cv::WINDOW_NORMAL);
        if (streams.size()>1) {
            cv::resizeWindow(s.title,480,360);
            cv::moveWindow(s.title,int(i%2)*500,int(i/2)*410);
        }
        std::cout << s.title << " -> positions " << i*cfg.sectorCount+1 << ".." << (i+1)*cfg.sectorCount << std::endl;
    }
    std::future<Result> pending;
    std::string incoming, lastAck;
    size_t next = 0, running = 0;
    steady_clock::time_point lastSend{}, since = steady_clock::now();
    for (;;) {
        for (auto& s : streams) {
            if (!s.cap.read(s.raw) || s.raw.empty() || s.raw.type()!=CV_8UC3) {
                if (!port.empty()) serial.sendBits(zeros);
                throw std::runtime_error(s.title + " lost video");
            }
            s.sampled = steady_clock::now();
            cv::flip(s.raw,s.frame,1);
            ++s.frames;
        }
        if (pending.valid() && pending.wait_for(milliseconds(0)) == std::future_status::ready) {
            auto& s = streams[running];
            s.latest = pending.get();
            s.resultTime = steady_clock::now();
            ++s.detections;
        }
        if (!pending.valid()) {
            running = next;
            next = (next+1)%streams.size();

            pending = std::async(std::launch::async,[snapshot=streams[running].frame.clone(),&net,&cfg] {
                return detect(snapshot,net,cfg);
            });
        }
        auto now = steady_clock::now();
        double elapsed = duration<double>(now-since).count();
        std::string bits = zeros;
        for (size_t i = 0; i < streams.size(); ++i) {
            auto& s = streams[i];
            if (s.latest.size != s.frame.size() || now-s.resultTime >= milliseconds(750)) s.latest = {};
            for (int j = 0; j < cfg.sectorCount; ++j)
                if (s.latest.mask & (1u<<j)) bits[i*cfg.sectorCount+j] = '1';
            draw(s.frame,s.latest,cfg);
            if (elapsed >= 1) {
                std::ostringstream text;
                text << std::fixed << std::setprecision(1) << "Video " << s.frames/elapsed
                     << " fps | YOLO " << s.detections/elapsed << " fps";
                s.rates = text.str();
                s.frames = s.detections = 0;
            }
            cv::putText(s.frame,s.rates,{8,s.frame.rows-12},cv::FONT_HERSHEY_SIMPLEX,0.6,cv::Scalar::all(255),1);
            cv::imshow(s.title,s.frame);
        }
        if (elapsed >= 1) since = now;
        if (!port.empty() && (bits!=lastBits || now-lastSend>=milliseconds(200))) {
            if (!serial.sendBits(bits)) throw std::runtime_error("Valve serial write failed");
            if (bits != lastBits) std::cout << port << " TX " << bits << std::endl;
            lastBits = bits;
            lastSend = now;
        }
        if (!port.empty()) {
            incoming += serial.readAvailable();
            size_t end;
            while ((end = incoming.find('\n')) != std::string::npos) {
                auto reply = incoming.substr(0,end);
                incoming.erase(0,end+1);
                if (!reply.empty() && reply.back() == '\r') reply.pop_back();
                if (reply.rfind("ACK ",0)==0 && reply!=lastAck) {
                    std::cout << port << " RX " << reply << std::endl;
                    lastAck = reply;
                }
            }
            if (incoming.size()>1024) incoming.clear();
        }
        int key = cv::waitKey(1);
        bool closed = std::any_of(streams.begin(),streams.end(),[](const Stream& s){
            return cv::getWindowProperty(s.title,cv::WND_PROP_VISIBLE)<1;
        });
        if (closed || key==27 || key=='q' || key=='Q') break;
    }
    if (!port.empty()) serial.sendBits(zeros);
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}










