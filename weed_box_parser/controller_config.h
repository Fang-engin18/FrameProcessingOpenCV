#pragma once
#include <fstream>
#include <iostream>
#include <string>

struct Config {
    int sectorCount = 3;
    double sectorOverlapPercent = 5.0;
    double zoneTopPercent = 40.0;
    double zoneBottomPercent = 60.0;
};

inline bool loadConfig(const std::string& filename, Config& cfg) {
    std::ifstream file(filename);
    if (!file) {
        std::cerr << "Cannot open " << filename << "\n";
        return false;
    }
    std::string line;
    while (std::getline(file, line)) {
        const auto hash = line.find('#');
        if (hash != std::string::npos) line.erase(hash);
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        auto trim = [](std::string s) {
            const auto start = s.find_first_not_of(" \t\r\n");
            if (start == std::string::npos) return std::string{};
            const auto end = s.find_last_not_of(" \t\r\n");
            return s.substr(start, end - start + 1);
        };
        const std::string key = trim(line.substr(0, eq));
        const std::string value = trim(line.substr(eq + 1));
        try {
            std::size_t used = 0;
            if (key == "sector_count") {
                int n = std::stoi(value, &used);
                if (used != value.size()) return false;
                cfg.sectorCount = n;
            } else if (key == "sector_overlap_percent") {
                double v = std::stod(value, &used);
                if (used != value.size()) return false;
                cfg.sectorOverlapPercent = v;
            } else if (key == "spray_zone_top_percent") {
                double v = std::stod(value, &used);
                if (used != value.size()) return false;
                cfg.zoneTopPercent = v;
            } else if (key == "spray_zone_bottom_percent") {
                double v = std::stod(value, &used);
                if (used != value.size()) return false;
                cfg.zoneBottomPercent = v;
            }
        } catch (...) {
            std::cerr << "Invalid config value for " << key << "\n";
            return false;
        }
    }
    if (cfg.sectorCount < 1 || cfg.sectorCount > 16 ||
        !(cfg.sectorOverlapPercent >= 0 && cfg.sectorOverlapPercent <= 100) ||
        !(cfg.zoneTopPercent >= 0 && cfg.zoneTopPercent < cfg.zoneBottomPercent &&
          cfg.zoneBottomPercent <= 100)) {
        std::cerr << "Invalid settings: sectors=1..16, overlap=0..100, 0<=top<bottom<=100\n";
        return false;
    }
    return true;
}


