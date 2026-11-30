#include <onnxruntime_cxx_api.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <vector>

int main(int argc, char** argv) try {
    if (argc < 2 || argc > 4) {
        std::cerr << "Usage: weed_infer image OR weed_infer model.onnx image [confidence]\n";
        return 2;
    }
    const float threshold = argc == 4 ? std::stof(argv[3]) : 0.25f;
    if (!(threshold >= 0 && threshold <= 1))
        throw std::runtime_error("Confidence must be in [0,1]");

    const std::filesystem::path model = argc == 2 ? "models/weed_crop_v2.2.onnx" : argv[1];
    const char* image = argc == 2 ? argv[1] : argv[2];
    Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "weed");
    Ort::SessionOptions options;
    Ort::Session session(env, model.c_str(), options);
    if (session.GetInputCount() != 1 || session.GetOutputCount() != 1)
        throw std::runtime_error("Expected a single-input single-output detection model");
    auto input_type = session.GetInputTypeInfo(0);
    auto input_info = input_type.GetTensorTypeAndShapeInfo();
    const auto shape = input_info.GetShape();
    if (input_info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
        shape.size() != 4 || shape[0] != 1 || shape[1] != 3 || shape[2] <= 0 || shape[3] <= 0)
        throw std::runtime_error("Export a static float32 [1,3,H,W] model");
    const int h = static_cast<int>(shape[2]), w = static_cast<int>(shape[3]);
    cv::Mat frame = cv::imread(image, cv::IMREAD_COLOR);
    if (frame.empty()) throw std::runtime_error("Cannot read image");
    const double scale = std::min(double(w)/frame.cols, double(h)/frame.rows);
    const int rw = std::max(1, int(std::round(frame.cols * scale)));
    const int rh = std::max(1, int(std::round(frame.rows * scale)));
    const int left = (w-rw)/2, top = (h-rh)/2;
    cv::Mat padded(h, w, CV_8UC3, cv::Scalar::all(114));
    cv::resize(frame, padded(cv::Rect(left, top, rw, rh)), cv::Size(rw,rh));
    const size_t plane = size_t(w)*h;
    std::vector<float> pixels(3*plane);
    for (int y = 0; y < h; ++y) {
        const auto* row = padded.ptr<cv::Vec3b>(y);
        for (int x = 0; x < w; ++x)
            for (int c = 0; c < 3; ++c)
                pixels[c*plane + size_t(y)*w + x] = row[x][2-c]/255.f;
    }
    auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    auto tensor = Ort::Value::CreateTensor<float>(memory, pixels.data(), pixels.size(), shape.data(), shape.size());
    Ort::AllocatorWithDefaultOptions allocator;
    auto input = session.GetInputNameAllocated(0, allocator);
    auto output = session.GetOutputNameAllocated(0, allocator);
    const char* inputs[] = {input.get()};
    const char* outputs[] = {output.get()};
    auto result = session.Run(Ort::RunOptions{nullptr}, inputs, &tensor, 1, outputs, 1);
    auto info = result.front().GetTensorTypeAndShapeInfo();
    auto dims = info.GetShape();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
        dims.size() != 3 || dims[0] != 1 || dims[2] != 6)
        throw std::runtime_error("Expected end-to-end YOLO26 output [1,N,6]");
    const float* box = result.front().GetTensorData<float>();
    auto coord = [](float v, int pad, int resized, int original) {
        return std::clamp((v-pad)*original/resized, 0.f, float(original));
    };
    std::cout << "class_id,confidence,x1,y1,x2,y2\n";
    for (int64_t i = 0; i < dims[1]; ++i, box += 6) {
        if (box[4] <= 0 || box[4] < threshold) continue;
        std::cout << int(box[5]) << ',' << box[4] << ','
                  << coord(box[0],left,rw,frame.cols) << ',' << coord(box[1],top,rh,frame.rows) << ','
                  << coord(box[2],left,rw,frame.cols) << ',' << coord(box[3],top,rh,frame.rows) << '\n';
    }
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}

