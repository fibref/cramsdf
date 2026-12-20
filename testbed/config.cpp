#include "config.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <iostream>
#include <string_view>

namespace testbed {
namespace {

std::string trim(std::string_view sv) {
    size_t start = 0;
    while (start < sv.size() && std::isspace(static_cast<unsigned char>(sv[start]))) {
        ++start;
    }
    size_t end = sv.size();
    while (end > start && std::isspace(static_cast<unsigned char>(sv[end - 1]))) {
        --end;
    }
    return std::string(sv.substr(start, end - start));
}

std::string to_lower(std::string_view sv) {
    std::string res;
    res.reserve(sv.size());
    for (unsigned char ch : sv) {
        res.push_back(static_cast<char>(std::tolower(ch)));
    }
    return res;
}

bool parse_bool(const std::string& value, bool& out) {
    std::string low = to_lower(value);
    if (low == "1" || low == "true" || low == "yes" || low == "on") {
        out = true;
        return true;
    }
    if (low == "0" || low == "false" || low == "no" || low == "off") {
        out = false;
        return true;
    }
    return false;
}

bool parse_uint(const std::string& value, unsigned& out) {
    if (value.empty()) return false;
    unsigned long v = 0;
    auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), v);
    if (ec != std::errc{} || ptr != value.data() + value.size()) return false;
    out = static_cast<unsigned>(v);
    return true;
}

bool parse_int(const std::string& value, int& out) {
    if (value.empty()) return false;
    int v = 0;
    auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), v);
    if (ec != std::errc{} || ptr != value.data() + value.size()) return false;
    out = v;
    return true;
}

bool parse_float(const std::string& value, float& out) {
    if (value.empty()) return false;
    try {
        size_t idx = 0;
        float v = std::stof(value, &idx);
        if (idx != value.size()) return false;
        out = v;
        return true;
    } catch (...) {
        return false;
    }
}

bool decode_first_utf8(std::string_view s, std::uint32_t& cp) {
    if (s.empty()) return false;
    unsigned char c0 = static_cast<unsigned char>(s[0]);
    if (c0 < 0x80) {
        cp = c0;
        return true;
    }
    if ((c0 & 0xE0) == 0xC0 && s.size() >= 2) {
        cp = ((c0 & 0x1F) << 6) | (static_cast<unsigned char>(s[1]) & 0x3F);
        return true;
    }
    if ((c0 & 0xF0) == 0xE0 && s.size() >= 3) {
        cp = ((c0 & 0x0F) << 12) |
             ((static_cast<unsigned char>(s[1]) & 0x3F) << 6) |
             (static_cast<unsigned char>(s[2]) & 0x3F);
        return true;
    }
    if ((c0 & 0xF8) == 0xF0 && s.size() >= 4) {
        cp = ((c0 & 0x07) << 18) |
             ((static_cast<unsigned char>(s[1]) & 0x3F) << 12) |
             ((static_cast<unsigned char>(s[2]) & 0x3F) << 6) |
             (static_cast<unsigned char>(s[3]) & 0x3F);
        return true;
    }
    return false;
}

bool parse_letter(const std::string& value, std::string& out_letter, std::uint32_t& out_cp) {
    if (value.empty()) return false;

    std::string hex_part;
    if (value.size() > 2 && (value[0] == 'U' || value[0] == 'u') && value[1] == '+') {
        hex_part = value.substr(2);
    } else if (value.size() > 2 && value[0] == '0' && (value[1] == 'x' || value[1] == 'X')) {
        hex_part = value.substr(2);
    }

    if (!hex_part.empty()) {
        std::uint32_t cp = 0;
        auto [ptr, ec] = std::from_chars(hex_part.data(), hex_part.data() + hex_part.size(), cp, 16);
        if (ec != std::errc{} || ptr != hex_part.data() + hex_part.size()) return false;
        out_cp = cp;
        out_letter = value;
        return true;
    }

    std::uint32_t cp = 0;
    if (!decode_first_utf8(value, cp)) return false;
    out_cp = cp;
    out_letter = value;
    return true;
}

} // namespace

bool load_config(const std::filesystem::path& path, TestbedConfig& out, std::string& err) {
    std::ifstream file(path);
    if (!file.is_open()) {
        err = "Failed to open config file: " + path.string();
        return false;
    }

    TestbedConfig cfg;
    std::string line;
    unsigned line_no = 0;

    while (std::getline(file, line)) {
        ++line_no;
        if (line_no == 1 && line.size() >= 3 &&
            static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF) {
            line.erase(0, 3);
        }

        std::string trimmed = trim(line);
        if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';') {
            continue;
        }

        std::string key;
        std::string value;
        size_t eq_pos = trimmed.find('=');
        if (eq_pos != std::string::npos) {
            key = to_lower(trim(std::string_view(trimmed).substr(0, eq_pos)));
            value = trim(std::string_view(trimmed).substr(eq_pos + 1));
        } else {
            size_t ws_pos = 0;
            while (ws_pos < trimmed.size() && !std::isspace(static_cast<unsigned char>(trimmed[ws_pos]))) {
                ++ws_pos;
            }
            key = to_lower(std::string_view(trimmed).substr(0, ws_pos));
            value = trim(std::string_view(trimmed).substr(ws_pos));
        }

        if (key.empty()) continue;

        if (key == "font") {
            if (value.size() >= 2 && ((value.front() == '"' && value.back() == '"') ||
                                      (value.front() == '\'' && value.back() == '\''))) {
                value = value.substr(1, value.size() - 2);
            }
            if (value.empty()) {
                err = "Line " + std::to_string(line_no) + ": font path cannot be empty";
                return false;
            }
            cfg.font = value;
        } else if (key == "letter") {
            if (!parse_letter(value, cfg.letter, cfg.codepoint)) {
                err = "Line " + std::to_string(line_no) + ": invalid letter '" + value + "'";
                return false;
            }
        } else if (key == "size") {
            if (!parse_float(value, cfg.size) || cfg.size <= 0.0f) {
                err = "Line " + std::to_string(line_no) + ": invalid size '" + value + "'";
                return false;
            }
        } else if (key == "dpi") {
            if (!parse_uint(value, cfg.dpi) || cfg.dpi == 0) {
                err = "Line " + std::to_string(line_no) + ": invalid dpi '" + value + "'";
                return false;
            }
        } else if (key == "spread") {
            if (!parse_uint(value, cfg.spread) || cfg.spread < 1) {
                err = "Line " + std::to_string(line_no) + ": invalid spread '" + value + "'";
                return false;
            }
        } else if (key == "threshold") {
            if (!parse_float(value, cfg.threshold)) {
                err = "Line " + std::to_string(line_no) + ": invalid threshold '" + value + "'";
                return false;
            }
        } else if (key == "algorithm") {
            std::string low = to_lower(value);
            if (low == "cmsdf") {
                cfg.algorithm = Algorithm::Cmsdf;
            } else if (low == "cmsdf_legacy" || low == "legacy") {
                cfg.algorithm = Algorithm::CmsdfLegacy;
            } else {
                err = "Line " + std::to_string(line_no) + ": unknown algorithm '" + value + "'";
                return false;
            }
        } else if (key == "mode") {
            if (!parse_render_mode(value, cfg.mode)) {
                err = "Line " + std::to_string(line_no) + ": unknown render mode '" + value + "'";
                return false;
            }
        } else if (key == "width") {
            if (!parse_int(value, cfg.width) || cfg.width <= 0) {
                err = "Line " + std::to_string(line_no) + ": invalid width '" + value + "'";
                return false;
            }
        } else if (key == "height") {
            if (!parse_int(value, cfg.height) || cfg.height <= 0) {
                err = "Line " + std::to_string(line_no) + ": invalid height '" + value + "'";
                return false;
            }
        } else if (key == "save_png") {
            if (!parse_bool(value, cfg.save_png)) {
                err = "Line " + std::to_string(line_no) + ": invalid boolean '" + value + "'";
                return false;
            }
        } else {
            std::cerr << "[config] Warning: ignoring unknown key '" << key
                      << "' on line " << line_no << "\n";
        }
    }

    out = std::move(cfg);
    return true;
}

bool parse_render_mode(const std::string& value, RenderMode& out) {
    std::string low = to_lower(trim(value));
    if (low == "cmsdf") {
        out = RenderMode::Cmsdf;
        return true;
    }
    if (low == "sdf") {
        out = RenderMode::Sdf;
        return true;
    }
    if (low == "ch0" || low == "channel0") {
        out = RenderMode::Channel0;
        return true;
    }
    if (low == "ch1" || low == "channel1") {
        out = RenderMode::Channel1;
        return true;
    }
    if (low == "flag") {
        out = RenderMode::Flag;
        return true;
    }
    return false;
}

const char* algorithm_name(Algorithm alg) {
    switch (alg) {
    case Algorithm::Cmsdf: return "cmsdf";
    case Algorithm::CmsdfLegacy: return "cmsdf_legacy";
    }
    return "unknown";
}

const char* render_mode_name(RenderMode mode) {
    switch (mode) {
    case RenderMode::Cmsdf: return "CMSDF";
    case RenderMode::Sdf: return "SDF";
    case RenderMode::Channel0: return "Ch0";
    case RenderMode::Channel1: return "Ch1";
    case RenderMode::Flag: return "Flag";
    }
    return "Unknown";
}

const char* render_mode_slug(RenderMode mode) {
    switch (mode) {
    case RenderMode::Cmsdf: return "cmsdf";
    case RenderMode::Sdf: return "sdf";
    case RenderMode::Channel0: return "ch0";
    case RenderMode::Channel1: return "ch1";
    case RenderMode::Flag: return "flag";
    }
    return "unknown";
}

} // namespace testbed
