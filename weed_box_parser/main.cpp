#include "controller_config.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdint>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "sectors.h"
#include "spray_zone.h"
#include "serial_port.h"

#pragma comment(lib, "Ws2_32.lib")

namespace {
constexpr unsigned short UDP_PORT = 5005;
constexpr int MAX_BOXES = 32;
constexpr const char* SERIAL_PORT = "COM16";
constexpr unsigned long HEARTBEAT_MS = 200;
constexpr unsigned long PYTHON_TIMEOUT_MS = 500;

struct Box { int x = 0, y = 0, width = 0, height = 0; };

bool parseFrame(const std::string& packet, int& width, int& height,
                std::vector<Box>& boxes) {
    std::istringstream in(packet);
    std::string tag;
    int count = 0;
    if (!(in >> tag >> width >> height >> count) || tag != "FRAME" ||
        width <= 0 || height <= 0 || width > 8192 || height > 8192 ||
        count < 0 || count > MAX_BOXES) return false;

    boxes.clear();
    for (int i = 0; i < count; ++i) {
        Box b;
        if (!(in >> b.x >> b.y >> b.width >> b.height) ||
            b.width <= 0 || b.height <= 0 || b.x < 0 || b.y < 0 ||
            static_cast<std::int64_t>(b.x) + b.width > width ||
            static_cast<std::int64_t>(b.y) + b.height > height) return false;
        boxes.push_back(b);
    }
    std::string extra;
    return !(in >> extra);
}

std::string binaryMask(std::uint32_t mask, int count) {
    std::string s;
    for (int i = count - 1; i >= 0; --i)
        s += (mask & (std::uint32_t{1} << i)) ? '1' : '0';
    return s;
}
}

int main() {
    Config cfg;
    if (!loadConfig("spray_config.txt", cfg)) return 1;

    // Тестовая прошивка ESP32 принимает одну цифру 0..7 (3 выхода).
    // Настраиваемое количество секторов в C++ остаётся 1..16,
    // но для данного аппаратного теста оно ограничено тремя.
    if (cfg.sectorCount > 3) {
        std::cerr << "ESP32 LED test supports at most 3 sectors. "
                     "Set sector_count <= 3 in spray_config.txt.\n";
        return 1;
    }
    SerialPort serial;
    if (!serial.open(SERIAL_PORT)) return 1;
    std::cout << "Serial connected: " << SERIAL_PORT << " @ 115200\n";

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::cerr << "WSAStartup failed\n";
        return 1;
    }
    SOCKET server = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (server == INVALID_SOCKET) {
        std::cerr << "socket failed: " << WSAGetLastError() << "\n";
        WSACleanup();
        return 1;
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(UDP_PORT);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(server, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR) {
        std::cerr << "UDP bind failed (port in use?): " << WSAGetLastError() << "\n";
        closesocket(server);
        WSACleanup();
        return 1;
    }

    DWORD timeoutMs = 50;
    setsockopt(server, SOL_SOCKET, SO_RCVTIMEO,
               reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));

    std::cout << "C++ UDP bridge on 127.0.0.1:" << UDP_PORT << "\n"
              << "Sectors: " << cfg.sectorCount << ", overlap: "
              << cfg.sectorOverlapPercent << "%\n"
              << "Spray zone: " << cfg.zoneTopPercent << "-"
              << cfg.zoneBottomPercent << "%\n"
              << "Waiting for Python... (Ctrl+C to stop)\n";

    std::uint32_t previousMask = 0;
    bool connectionActive = false;
    using Clock = std::chrono::steady_clock;
    auto lastValidFrame = Clock::now();
    auto lastSerialSend = Clock::now() - std::chrono::milliseconds(HEARTBEAT_MS);
    auto sendCurrentMask = [&](bool force) -> bool {
        const auto now = Clock::now();
        if (!force && now - lastSerialSend < std::chrono::milliseconds(HEARTBEAT_MS))
            return true;
        if (!serial.sendMask(static_cast<std::uint8_t>(previousMask))) return false;
        lastSerialSend = now;
        return true;
    };
    // Отправка 0 на старте; при открытии порта ESP32 может перезагрузиться.
    if (!sendCurrentMask(true)) {
        closesocket(server);
        WSACleanup();
        return 1;
    }
    while (true) {
        char buffer[4096];
        sockaddr_in sender{};
        int senderLen = sizeof(sender);
        const int size = recvfrom(server, buffer, sizeof(buffer), 0,
                                  reinterpret_cast<sockaddr*>(&sender), &senderLen);
        if (size == SOCKET_ERROR) {
            const int error = WSAGetLastError();
            if (error != WSAETIMEDOUT) {
                std::cerr << "recvfrom failed: " << error << "\n";
                break;
            }
        } else if (sender.sin_addr.s_addr == htonl(INADDR_LOOPBACK)) {
            int frameWidth = 0, frameHeight = 0;
            std::vector<Box> boxes;
            std::uint32_t mask = 0;
            if (parseFrame(std::string(buffer, buffer + size),
                           frameWidth, frameHeight, boxes)) {
                for (const Box& b : boxes) {
                    if (isInSprayZone(frameHeight, b.y, b.height,
                                      cfg.zoneTopPercent, cfg.zoneBottomPercent)) {
                        mask |= getSectorMask(frameWidth, b.x, b.y, b.width, b.height,
                                              cfg.sectorOverlapPercent, cfg.sectorCount);
                    }
                }
                if (!connectionActive || mask != previousMask) {
                    std::cout << "Objects: " << boxes.size() << " | mask: "
                              << binaryMask(mask, cfg.sectorCount) << " (" << mask << ")\n";
                }
                const bool changed = mask != previousMask;
                previousMask = mask;
                connectionActive = true;
                lastValidFrame = Clock::now();
                if (changed && !sendCurrentMask(true)) break;
            } else {
                if (previousMask != 0) std::cout << "Invalid frame: mask -> 0\n";
                const bool changed = previousMask != 0;
                previousMask = 0;
                connectionActive = false;
                if (changed && !sendCurrentMask(true)) break;
            }
            std::ostringstream out;
            out << std::setprecision(8) << "STATE " << cfg.sectorCount << ' '
                << cfg.zoneTopPercent << ' ' << cfg.zoneBottomPercent << ' '
                << cfg.sectorOverlapPercent << ' ' << previousMask;
            const std::string reply = out.str();
            sendto(server, reply.data(), static_cast<int>(reply.size()), 0,
                   reinterpret_cast<sockaddr*>(&sender), senderLen);
        }

        // Не оставляем старую маску после потери корректных кадров.
        if (connectionActive &&
            Clock::now() - lastValidFrame >= std::chrono::milliseconds(PYTHON_TIMEOUT_MS)) {
            std::cout << "Python timeout: mask -> 0 (safe state)\n";
            const bool changed = previousMask != 0;
            previousMask = 0;
            connectionActive = false;
            if (changed && !sendCurrentMask(true)) break;
        }
        // Даже при неизменной маске шлём подтверждение каждые 200 мс.
        // Иначе ESP32 сама отключит выходы через 1000 мс.
        if (!sendCurrentMask(false)) break;
    }
    // При штатном выходе пытаемся выключить выходы.
    previousMask = 0;
    serial.sendMask(0);

    closesocket(server);
    WSACleanup();
    return 0;
}

