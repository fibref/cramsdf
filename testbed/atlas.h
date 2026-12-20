#pragma once

#include "config.h"

#include <filesystem>
#include <string>
#include <vector>

namespace testbed {

struct GlyphAtlas {
    unsigned width = 0;
    unsigned height = 0;
    unsigned spread = 4;
    std::vector<unsigned char> sdf;
    std::vector<unsigned char> cmsdf;
};

bool generate_glyph_atlas(const TestbedConfig& cfg, GlyphAtlas& out, std::string& err);
bool save_atlas_pngs(const GlyphAtlas& atlas, const std::filesystem::path& dir, std::string& err);
bool save_bgra_png(const std::filesystem::path& path,
                   unsigned width,
                   unsigned height,
                   const std::vector<unsigned char>& bgra,
                   std::string& err);

} // namespace testbed
