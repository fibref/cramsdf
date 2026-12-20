#include "atlas.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <vector>

#include <cramsdf.h>

using Microsoft::WRL::ComPtr;

namespace testbed {
namespace {

std::string hr_hex(HRESULT hr) {
    std::ostringstream oss;
    oss << "0x" << std::hex << std::uppercase << static_cast<unsigned long>(hr);
    return oss.str();
}

bool utf8_to_wide(const std::string& utf8, std::wstring& out) {
    if (utf8.empty()) {
        out.clear();
        return true;
    }
    int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        // Fallback for ANSI paths if not strict UTF-8.
        needed = MultiByteToWideChar(CP_ACP, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
        if (needed <= 0) return false;
        out.resize(static_cast<size_t>(needed));
        MultiByteToWideChar(CP_ACP, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
        return true;
    }
    out.resize(static_cast<size_t>(needed));
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return true;
}

class OutlineSink final : public IDWriteGeometrySink {
public:
    explicit OutlineSink(cramsdf::Shape* shape) : shape_(shape) {}

    // IUnknown
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) ||
            riid == __uuidof(ID2D1SimplifiedGeometrySink) ||
            riid == __uuidof(IDWriteGeometrySink)) {
            *ppv = static_cast<IDWriteGeometrySink*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return 1; }
    IFACEMETHODIMP_(ULONG) Release() override { return 1; }

    // ID2D1SimplifiedGeometrySink
    IFACEMETHODIMP_(void) SetFillMode(D2D1_FILL_MODE /*fillMode*/) override {}
    IFACEMETHODIMP_(void) SetSegmentFlags(D2D1_PATH_SEGMENT /*vertexFlags*/) override {}

    IFACEMETHODIMP_(void) BeginFigure(D2D1_POINT_2F startPoint, D2D1_FIGURE_BEGIN /*figureBegin*/) override {
        if (shape_->contours.empty() || shape_->contours.back() != index_) {
            shape_->contours.push_back(index_);
        }
        figure_start_ = to_vec2(startPoint);
        pen_ = figure_start_;
    }

    IFACEMETHODIMP_(void) AddLines(const D2D1_POINT_2F* points, UINT32 pointsCount) override {
        for (UINT32 i = 0; i < pointsCount; ++i) {
            cramsdf::Vec2 end = to_vec2(points[i]);
            if ((end - pen_).len2() > 1e-10f) {
                shape_->segments.emplace_back(pen_, end);
                shape_->types.push_back(cramsdf::Line);
                pen_ = end;
                ++index_;
            }
        }
    }

    IFACEMETHODIMP_(void) AddBeziers(const D2D1_BEZIER_SEGMENT* beziers, UINT32 beziersCount) override {
        for (UINT32 i = 0; i < beziersCount; ++i) {
            cramsdf::Vec2 c1 = to_vec2(beziers[i].point1);
            cramsdf::Vec2 c2 = to_vec2(beziers[i].point2);
            cramsdf::Vec2 end = to_vec2(beziers[i].point3);

            if ((end - pen_).len2() <= 1e-10f &&
                (c1 - pen_).len2() <= 1e-10f &&
                (c2 - pen_).len2() <= 1e-10f) {
                continue;
            }

            // Detect degree-elevated TrueType quadratic Bézier curves.
            cramsdf::Vec2 q1 = (c1 * 3.0f - pen_) * 0.5f;
            cramsdf::Vec2 q2 = (c2 * 3.0f - end) * 0.5f;
            float tol = 1e-3f * ((end - pen_).len() + 1.0f);
            if ((q1 - q2).len() < tol) {
                cramsdf::Vec2 q = (q1 + q2) * 0.5f;
                shape_->segments.emplace_back(pen_, q, end);
                shape_->types.push_back(cramsdf::Conic);
            } else {
                shape_->segments.emplace_back(pen_, c1, c2, end);
                shape_->types.push_back(cramsdf::Cubic);
            }
            pen_ = end;
            ++index_;
        }
    }

    IFACEMETHODIMP_(void) EndFigure(D2D1_FIGURE_END figureEnd) override {
        if (figureEnd == D2D1_FIGURE_END_CLOSED && (figure_start_ - pen_).len2() > 1e-10f) {
            shape_->segments.emplace_back(pen_, figure_start_);
            shape_->types.push_back(cramsdf::Line);
            pen_ = figure_start_;
            ++index_;
        }
    }

    IFACEMETHODIMP Close() override { return S_OK; }

    unsigned index() const { return index_; }

private:
    static cramsdf::Vec2 to_vec2(const D2D1_POINT_2F& pt) {
        // DirectWrite outlines are Y-down; cramsdf uses Y-up.
        return cramsdf::Vec2{ pt.x, -pt.y };
    }

    cramsdf::Shape* shape_ = nullptr;
    cramsdf::Vec2 figure_start_{ 0.0f, 0.0f };
    cramsdf::Vec2 pen_{ 0.0f, 0.0f };
    unsigned index_ = 0;
};

cramsdf::WindingOrder compute_outer_winding(const cramsdf::Shape& shape) {
    if (shape.contours.size() < 2) return cramsdf::CW;

    double best_abs_area = -1.0;
    double best_area = 0.0;

    for (size_t c = 0; c + 1 < shape.contours.size(); ++c) {
        unsigned begin = shape.contours[c];
        unsigned end = shape.contours[c + 1];
        if (end <= begin) continue;

        double signed_area2 = 0.0;
        for (unsigned i = begin; i < end; ++i) {
            const cramsdf::Segment& seg = shape.segments[i];
            const cramsdf::SegmentType type = shape.types[i];
            const int steps = (type == cramsdf::Line) ? 1 : 8;
            cramsdf::Vec2 prev = seg.p0;
            for (int s = 1; s <= steps; ++s) {
                float t = static_cast<float>(s) / static_cast<float>(steps);
                cramsdf::Vec2 cur = (s == steps) ? seg.p3 : seg.at(t, type);
                signed_area2 += static_cast<double>(prev.x) * cur.y - static_cast<double>(cur.x) * prev.y;
                prev = cur;
            }
        }

        double abs_area = std::abs(signed_area2);
        if (abs_area > best_abs_area) {
            best_abs_area = abs_area;
            best_area = signed_area2;
        }
    }

    return (best_area > 0.0) ? cramsdf::CCW : cramsdf::CW;
}

struct ComInitGuard {
    bool initialized = false;
    HRESULT init() {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (hr == S_OK || hr == S_FALSE) {
            initialized = true;
            return S_OK;
        }
        if (hr == RPC_E_CHANGED_MODE) {
            return S_OK;
        }
        return hr;
    }
    ~ComInitGuard() {
        if (initialized) CoUninitialize();
    }
};

bool write_wic_png(IWICImagingFactory* wic,
                   const std::filesystem::path& path,
                   unsigned width,
                   unsigned height,
                   WICPixelFormatGUID pixel_format,
                   const std::vector<unsigned char>& pixels,
                   unsigned stride,
                   std::string& err) {
    ComPtr<IWICStream> stream;
    HRESULT hr = wic->CreateStream(&stream);
    if (FAILED(hr)) {
        err = "IWICImagingFactory::CreateStream failed (" + hr_hex(hr) + ")";
        return false;
    }

    hr = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (FAILED(hr)) {
        err = "Failed to open PNG output '" + path.string() + "' (" + hr_hex(hr) + ")";
        return false;
    }

    ComPtr<IWICBitmapEncoder> encoder;
    hr = wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (FAILED(hr)) {
        err = "IWICImagingFactory::CreateEncoder failed (" + hr_hex(hr) + ")";
        return false;
    }

    hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (FAILED(hr)) {
        err = "IWICBitmapEncoder::Initialize failed (" + hr_hex(hr) + ")";
        return false;
    }

    ComPtr<IWICBitmapFrameEncode> frame;
    hr = encoder->CreateNewFrame(&frame, nullptr);
    if (FAILED(hr)) {
        err = "IWICBitmapEncoder::CreateNewFrame failed (" + hr_hex(hr) + ")";
        return false;
    }

    hr = frame->Initialize(nullptr);
    if (FAILED(hr)) {
        err = "IWICBitmapFrameEncode::Initialize failed (" + hr_hex(hr) + ")";
        return false;
    }

    hr = frame->SetSize(width, height);
    if (FAILED(hr)) {
        err = "IWICBitmapFrameEncode::SetSize failed (" + hr_hex(hr) + ")";
        return false;
    }

    WICPixelFormatGUID chosen_fmt = pixel_format;
    hr = frame->SetPixelFormat(&chosen_fmt);
    if (FAILED(hr) || chosen_fmt != pixel_format) {
        err = "IWICBitmapFrameEncode::SetPixelFormat failed (" + hr_hex(hr) + ")";
        return false;
    }

    hr = frame->WritePixels(height,
                            stride,
                            static_cast<UINT>(pixels.size()),
                            const_cast<BYTE*>(pixels.data()));
    if (FAILED(hr)) {
        err = "IWICBitmapFrameEncode::WritePixels failed (" + hr_hex(hr) + ")";
        return false;
    }

    hr = frame->Commit();
    if (FAILED(hr)) {
        err = "IWICBitmapFrameEncode::Commit failed (" + hr_hex(hr) + ")";
        return false;
    }

    hr = encoder->Commit();
    if (FAILED(hr)) {
        err = "IWICBitmapEncoder::Commit failed (" + hr_hex(hr) + ")";
        return false;
    }
    return true;
}

} // namespace

bool generate_glyph_atlas(const TestbedConfig& cfg, GlyphAtlas& out, std::string& err) {
    std::wstring font_wide;
    if (!utf8_to_wide(cfg.font, font_wide)) {
        err = "Failed to convert font path to UTF-16: " + cfg.font;
        return false;
    }

    ComPtr<IDWriteFactory> factory;
    HRESULT hr = DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(factory.GetAddressOf()));
    if (FAILED(hr)) {
        err = "DWriteCreateFactory failed (" + hr_hex(hr) + ")";
        return false;
    }

    ComPtr<IDWriteFontFile> font_file;
    hr = factory->CreateFontFileReference(font_wide.c_str(), nullptr, &font_file);
    if (FAILED(hr)) {
        err = "Failed to open font '" + cfg.font + "' (" + hr_hex(hr) + ")";
        return false;
    }

    BOOL is_supported = FALSE;
    DWRITE_FONT_FILE_TYPE file_type = DWRITE_FONT_FILE_TYPE_UNKNOWN;
    DWRITE_FONT_FACE_TYPE face_type = DWRITE_FONT_FACE_TYPE_UNKNOWN;
    UINT32 num_faces = 0;
    hr = font_file->Analyze(&is_supported, &file_type, &face_type, &num_faces);
    if (FAILED(hr) || !is_supported || num_faces == 0) {
        err = "Unsupported font file '" + cfg.font + "' (" + hr_hex(hr) + ")";
        return false;
    }

    ComPtr<IDWriteFontFace> font_face;
    IDWriteFontFile* file_ptr = font_file.Get();
    hr = factory->CreateFontFace(face_type, 1, &file_ptr, 0, DWRITE_FONT_SIMULATIONS_NONE, &font_face);
    if (FAILED(hr)) {
        err = "IDWriteFactory::CreateFontFace failed (" + hr_hex(hr) + ")";
        return false;
    }

    UINT32 cp = cfg.codepoint;
    UINT16 glyph_index = 0;
    hr = font_face->GetGlyphIndices(&cp, 1, &glyph_index);
    if (FAILED(hr)) {
        err = "IDWriteFontFace::GetGlyphIndices failed (" + hr_hex(hr) + ")";
        return false;
    }
    if (glyph_index == 0) {
        std::cerr << "[atlas] Warning: codepoint U+" << std::hex << cp << std::dec
                  << " has no glyph in font; using .notdef\n";
    }

    cramsdf::Shape shape;
    OutlineSink sink(&shape);
    const float em_size = cfg.size * (static_cast<float>(cfg.dpi) / 72.0f);
    hr = font_face->GetGlyphRunOutline(em_size, &glyph_index, nullptr, nullptr, 1, FALSE, FALSE, &sink);
    if (FAILED(hr)) {
        err = "IDWriteFontFace::GetGlyphRunOutline failed (" + hr_hex(hr) + ")";
        return false;
    }

    if (shape.segments.empty()) {
        err = "Glyph outline has no segments (for example, whitespace)";
        return false;
    }

    if (shape.contours.empty() || shape.contours.back() != sink.index()) {
        shape.contours.push_back(sink.index());
    }

    shape.winding_order = compute_outer_winding(shape);

    auto [width, height] = shape.buffer_info(cfg.spread);
    if (width <= 2 * cfg.spread || height <= 2 * cfg.spread) {
        err = "Invalid glyph bounds produced degenerate atlas dimensions";
        return false;
    }

    GlyphAtlas atlas;
    atlas.width = width;
    atlas.height = height;
    atlas.spread = cfg.spread;
    atlas.sdf.assign(static_cast<size_t>(width) * height, 0);
    atlas.cmsdf.assign(static_cast<size_t>(width) * height * 2, 0);

    shape.sdf(cfg.spread, atlas.sdf.data(), width, height);
    if (cfg.algorithm == Algorithm::CmsdfLegacy) {
        shape.cmsdf_legacy(cfg.spread, cfg.threshold, atlas.cmsdf.data(), width, height);
    } else {
        shape.cmsdf(cfg.spread, cfg.threshold, atlas.cmsdf.data(), width, height);
    }

    out = std::move(atlas);
    return true;
}

bool save_atlas_pngs(const GlyphAtlas& atlas, const std::filesystem::path& dir, std::string& err) {
    if (atlas.width == 0 || atlas.height == 0) {
        err = "Cannot save empty atlas";
        return false;
    }

    ComInitGuard com;
    HRESULT hr = com.init();
    if (FAILED(hr)) {
        err = "CoInitializeEx failed (" + hr_hex(hr) + ")";
        return false;
    }

    ComPtr<IWICImagingFactory> wic;
    hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    if (FAILED(hr)) {
        err = "Failed to create WIC imaging factory (" + hr_hex(hr) + ")";
        return false;
    }

    // Flip bottom-up cramsdf buffers to top-down for standard PNG viewers.
    std::vector<unsigned char> sdf_top_down(static_cast<size_t>(atlas.width) * atlas.height);
    for (unsigned y = 0; y < atlas.height; ++y) {
        const unsigned src_y = atlas.height - 1 - y;
        std::memcpy(sdf_top_down.data() + static_cast<size_t>(y) * atlas.width,
                    atlas.sdf.data() + static_cast<size_t>(src_y) * atlas.width,
                    atlas.width);
    }

    if (!write_wic_png(wic.Get(),
                       dir / "sdf.png",
                       atlas.width,
                       atlas.height,
                       GUID_WICPixelFormat8bppGray,
                       sdf_top_down,
                       atlas.width,
                       err)) {
        return false;
    }

    std::vector<unsigned char> cmsdf_bgra(static_cast<size_t>(atlas.width) * atlas.height * 4);
    for (unsigned y = 0; y < atlas.height; ++y) {
        const unsigned src_y = atlas.height - 1 - y;
        for (unsigned x = 0; x < atlas.width; ++x) {
            const size_t src_idx = (static_cast<size_t>(src_y) * atlas.width + x) * 2;
            const size_t dst_idx = (static_cast<size_t>(y) * atlas.width + x) * 4;
            const unsigned char v0 = atlas.cmsdf[src_idx + 0];
            const unsigned char v1 = atlas.cmsdf[src_idx + 1];
            cmsdf_bgra[dst_idx + 0] = v0;
            cmsdf_bgra[dst_idx + 1] = v0;
            cmsdf_bgra[dst_idx + 2] = v0;
            cmsdf_bgra[dst_idx + 3] = v1;
        }
    }

    return write_wic_png(wic.Get(),
                         dir / "cmsdf.png",
                         atlas.width,
                         atlas.height,
                         GUID_WICPixelFormat32bppBGRA,
                         cmsdf_bgra,
                         atlas.width * 4,
                         err);
}

bool save_bgra_png(const std::filesystem::path& path,
                   unsigned width,
                   unsigned height,
                   const std::vector<unsigned char>& bgra,
                   std::string& err) {
    if (width == 0 || height == 0 || bgra.size() < static_cast<size_t>(width) * height * 4) {
        err = "Invalid BGRA buffer size for PNG export";
        return false;
    }

    ComInitGuard com;
    HRESULT hr = com.init();
    if (FAILED(hr)) {
        err = "CoInitializeEx failed (" + hr_hex(hr) + ")";
        return false;
    }

    ComPtr<IWICImagingFactory> wic;
    hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    if (FAILED(hr)) {
        err = "Failed to create WIC imaging factory (" + hr_hex(hr) + ")";
        return false;
    }

    return write_wic_png(wic.Get(),
                         path,
                         width,
                         height,
                         GUID_WICPixelFormat32bppBGRA,
                         bgra,
                         width * 4,
                         err);
}

} // namespace testbed
