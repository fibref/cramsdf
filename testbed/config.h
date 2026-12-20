#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace testbed {

enum class Algorithm {
    Cmsdf,
    CmsdfLegacy,
};

enum class RenderMode {
    Cmsdf = 0,
    Sdf = 1,
    Channel0 = 2,
    Channel1 = 3,
    Flag = 4,
};

struct TestbedConfig {
    std::string font = "C:\\Windows\\Fonts\\arial.ttf";
    std::string letter = "A";
    std::uint32_t codepoint = 'A';
    float size = 32.0f;
    unsigned dpi = 96;
    unsigned spread = 4;
    float threshold = 3.0f;
    Algorithm algorithm = Algorithm::Cmsdf;
    RenderMode mode = RenderMode::Cmsdf;
    int width = 1280;
    int height = 720;
    bool save_png = false;
};

bool load_config(const std::filesystem::path& path, TestbedConfig& out, std::string& err);
bool parse_render_mode(const std::string& value, RenderMode& out);
const char* algorithm_name(Algorithm alg);
const char* render_mode_name(RenderMode mode);
const char* render_mode_slug(RenderMode mode);

} // namespace testbed
