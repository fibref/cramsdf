#include "renderer.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <sstream>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace testbed {
namespace {

Vec3 operator+(const Vec3& a, const Vec3& b) {
    return { a.x + b.x, a.y + b.y, a.z + b.z };
}

Vec3 operator-(const Vec3& a, const Vec3& b) {
    return { a.x - b.x, a.y - b.y, a.z - b.z };
}

Vec3 operator*(const Vec3& v, float s) {
    return { v.x * s, v.y * s, v.z * s };
}

float dot(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3 cross(const Vec3& a, const Vec3& b) {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x,
    };
}

Vec3 normalize(const Vec3& v) {
    float len = std::sqrt(dot(v, v));
    if (len <= 1e-6f) return { 0.0f, 0.0f, 0.0f };
    return v * (1.0f / len);
}

std::string hr_hex(HRESULT hr) {
    std::ostringstream oss;
    oss << "0x" << std::hex << std::uppercase << static_cast<unsigned long>(hr);
    return oss.str();
}

struct alignas(16) GridCB {
    float mvp[16];
};

struct alignas(16) GlyphCB {
    float mvp[16];
    float size[2];
    float spread;
    int mode;
};
static_assert(sizeof(GridCB) == 64);
static_assert(sizeof(GlyphCB) == 80);

const char* kGridHlsl = R"(
cbuffer GridCB : register(b0) {
    float4x4 u_mvp;
};

struct VsIn {
    float3 pos   : POSITION;
    float3 color : COLOR;
};

struct VsOut {
    float4 pos   : SV_POSITION;
    float3 color : COLOR;
};

VsOut vs_main(VsIn inp) {
    VsOut o;
    o.pos = mul(u_mvp, float4(inp.pos, 1.0));
    o.color = inp.color;
    return o;
}

float4 ps_main(VsOut inp) : SV_TARGET {
    return float4(inp.color, 1.0);
}
)";

// Ported from cmsdf.wgsl to HLSL 5.0, plus debug visualization modes.
const char* kGlyphHlsl = R"(
cbuffer GlyphCB : register(b0) {
    float4x4 u_mvp;
    float2   u_size;
    float    u_spread;
    int      u_mode;
};

Texture2D<float4> u_cmsdf_tex : register(t0);
Texture2D<float4> u_sdf_tex   : register(t1);
SamplerState      u_linear    : register(s0);

struct VsIn {
    float2 corner : POSITION;
    float2 uv     : TEXCOORD0;
};

struct VsOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VsOut vs_main(VsIn inp) {
    VsOut o;
    // Glyph quad lives on the XY plane at z = 0, facing +Z.
    float3 world = float3(inp.corner * u_size, 0.0);
    o.pos = mul(u_mvp, float4(world, 1.0));
    o.uv = inp.uv;
    return o;
}

float4 ps_main(VsOut inp) : SV_TARGET {
    float2 sampled = u_cmsdf_tex.Sample(u_linear, inp.uv).rg;
    float sd0 = sampled.r;
    float sd1 = sampled.g;

    uint tex_w = 1u;
    uint tex_h = 1u;
    u_cmsdf_tex.GetDimensions(tex_w, tex_h);
    int2 tex_size = int2(tex_w, tex_h);

    int2 pixel_coords = clamp(int2(inp.uv * float2(tex_size)), int2(0, 0), tex_size - int2(1, 1));
    float2 raw_texel = u_cmsdf_tex.Load(int3(pixel_coords, 0)).rg;
    uint raw_r_u8 = uint(round(raw_texel.r * 255.0));
    uint flag = raw_r_u8 & 1u;

    if (u_mode == 2) {
        return float4(sd0, sd0, sd0, 1.0);
    }
    if (u_mode == 3) {
        return float4(sd1, sd1, sd1, 1.0);
    }

    float sd = 0.0;
    if (u_mode == 1) {
        sd = u_sdf_tex.Sample(u_linear, inp.uv).r;
    } else {
        sd = (flag == 1u) ? min(sd0, sd1) : max(sd0, sd1);
    }

    float2 unit_range = float2(u_spread, u_spread) / float2(tex_size);
    float2 pixel_size = float2(1.0, 1.0) / max(fwidth(inp.uv), float2(1e-6, 1e-6));
    float screen_px_range = max(dot(unit_range, pixel_size), 1.0);
    float scr_sd = (sd - 0.5) * screen_px_range + 0.5;
    float alpha = 1.0 - smoothstep(0.0, 1.0, scr_sd);

    if (u_mode == 4) {
        float3 flag_color = (flag == 1u) ? float3(0.95, 0.32, 0.22) : float3(0.20, 0.78, 0.95);
        return float4(flag_color, 1.0);
    }

    return float4(1.0, 1.0, 1.0, alpha);
}
)";

bool compile_hlsl(const char* source,
                  const char* entry,
                  const char* target,
                  ComPtr<ID3DBlob>& blob,
                  std::string& err) {
    ComPtr<ID3DBlob> err_blob;
    HRESULT hr = D3DCompile(
        source,
        std::strlen(source),
        nullptr,
        nullptr,
        nullptr,
        entry,
        target,
        D3DCOMPILE_ENABLE_STRICTNESS,
        0,
        &blob,
        &err_blob);
    if (FAILED(hr)) {
        std::string msg;
        if (err_blob) {
            msg.assign(static_cast<const char*>(err_blob->GetBufferPointer()),
                       err_blob->GetBufferSize());
        }
        err = "D3DCompile(" + std::string(entry) + ", " + target + ") failed (" + hr_hex(hr) + "): " + msg;
        return false;
    }
    return true;
}

} // namespace

struct SceneRenderer::Impl {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> swap_chain;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11Texture2D> depth_tex;
    ComPtr<ID3D11DepthStencilView> dsv;

    ComPtr<ID3D11RasterizerState> rs_no_cull;
    ComPtr<ID3D11DepthStencilState> ds_write;
    ComPtr<ID3D11DepthStencilState> ds_read_only;
    ComPtr<ID3D11BlendState> bs_alpha;
    ComPtr<ID3D11SamplerState> linear_clamp;

    ComPtr<ID3D11VertexShader> grid_vs;
    ComPtr<ID3D11PixelShader> grid_ps;
    ComPtr<ID3D11InputLayout> grid_layout;
    ComPtr<ID3D11Buffer> grid_vb;
    ComPtr<ID3D11Buffer> grid_cb;
    int grid_vertex_count = 0;

    ComPtr<ID3D11VertexShader> glyph_vs;
    ComPtr<ID3D11PixelShader> glyph_ps;
    ComPtr<ID3D11InputLayout> glyph_layout;
    ComPtr<ID3D11Buffer> glyph_vb;
    ComPtr<ID3D11Buffer> glyph_cb;

    ComPtr<ID3D11Texture2D> cmsdf_tex;
    ComPtr<ID3D11ShaderResourceView> cmsdf_srv;
    ComPtr<ID3D11Texture2D> sdf_tex;
    ComPtr<ID3D11ShaderResourceView> sdf_srv;

    int width = 1;
    int height = 1;
    unsigned atlas_width = 1;
    unsigned atlas_height = 1;
    unsigned spread = 4;

    bool create_targets(int w, int h, std::string& err) {
        width = std::max(w, 1);
        height = std::max(h, 1);

        ComPtr<ID3D11Texture2D> back_buffer;
        HRESULT hr = swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer));
        if (FAILED(hr)) {
            err = "IDXGISwapChain::GetBuffer failed (" + hr_hex(hr) + ")";
            return false;
        }
        hr = device->CreateRenderTargetView(back_buffer.Get(), nullptr, &rtv);
        if (FAILED(hr)) {
            err = "CreateRenderTargetView failed (" + hr_hex(hr) + ")";
            return false;
        }

        D3D11_TEXTURE2D_DESC depth_desc{};
        depth_desc.Width = static_cast<UINT>(width);
        depth_desc.Height = static_cast<UINT>(height);
        depth_desc.MipLevels = 1;
        depth_desc.ArraySize = 1;
        depth_desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
        depth_desc.SampleDesc.Count = 1;
        depth_desc.Usage = D3D11_USAGE_DEFAULT;
        depth_desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;

        hr = device->CreateTexture2D(&depth_desc, nullptr, &depth_tex);
        if (FAILED(hr)) {
            err = "CreateTexture2D(depth) failed (" + hr_hex(hr) + ")";
            return false;
        }
        hr = device->CreateDepthStencilView(depth_tex.Get(), nullptr, &dsv);
        if (FAILED(hr)) {
            err = "CreateDepthStencilView failed (" + hr_hex(hr) + ")";
            return false;
        }
        return true;
    }
};

Mat4 Mat4::perspective(float fovy_rad, float aspect, float z_near, float z_far) {
    Mat4 r{};
    std::fill(std::begin(r.m), std::end(r.m), 0.0f);
    float f = 1.0f / std::tan(fovy_rad * 0.5f);
    r.m[0] = f / std::max(aspect, 1e-4f);
    r.m[5] = f;
    r.m[10] = z_far / (z_near - z_far);
    r.m[11] = -1.0f;
    r.m[14] = (z_far * z_near) / (z_near - z_far);
    return r;
}

Mat4 Mat4::look_at(const Vec3& eye, const Vec3& target, const Vec3& up) {
    Vec3 f = normalize(target - eye);
    Vec3 s = normalize(cross(f, up));
    Vec3 u = cross(s, f);

    Mat4 r{};
    r.m[0] = s.x;  r.m[4] = s.y;  r.m[8] = s.z;   r.m[12] = -dot(s, eye);
    r.m[1] = u.x;  r.m[5] = u.y;  r.m[9] = u.z;   r.m[13] = -dot(u, eye);
    r.m[2] = -f.x; r.m[6] = -f.y; r.m[10] = -f.z; r.m[14] = dot(f, eye);
    r.m[3] = 0.0f; r.m[7] = 0.0f; r.m[11] = 0.0f; r.m[15] = 1.0f;
    return r;
}

Mat4 Mat4::operator*(const Mat4& rhs) const {
    Mat4 r{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += m[k * 4 + row] * rhs.m[col * 4 + k];
            }
            r.m[col * 4 + row] = sum;
        }
    }
    return r;
}

void OrbitCamera::reset() {
    target = { 0.0f, 0.0f, 0.0f };
    distance = 2.0f;
    yaw = 0.25f;
    pitch = 0.15f;
}

void OrbitCamera::orbit(float dx, float dy) {
    yaw -= dx * 0.008f;
    pitch += dy * 0.008f;
    constexpr float kMaxPitch = 1.48f;
    pitch = std::clamp(pitch, -kMaxPitch, kMaxPitch);
}

void OrbitCamera::pan(float dx, float dy) {
    Vec3 eye = eye_position();
    Vec3 forward = normalize(target - eye);
    Vec3 right = normalize(cross(forward, { 0.0f, 1.0f, 0.0f }));
    Vec3 up = cross(right, forward);
    float scale = distance * 0.0018f;
    target = target - right * (dx * scale) + up * (dy * scale);
}

void OrbitCamera::zoom(float scroll) {
    distance *= std::pow(0.88f, scroll);
    distance = std::clamp(distance, 0.2f, 25.0f);
}

void OrbitCamera::move(float forward, float right, float up, float dt) {
    if (forward == 0.0f && right == 0.0f && up == 0.0f) return;
    Vec3 eye = eye_position();
    Vec3 fwd = normalize(target - eye);
    Vec3 rgt = normalize(cross(fwd, { 0.0f, 1.0f, 0.0f }));
    Vec3 up_vec{ 0.0f, 1.0f, 0.0f };
    float speed = std::max(distance * 0.9f, 0.5f) * dt;
    target = target + fwd * (forward * speed) + rgt * (right * speed) + up_vec * (up * speed);
}

Vec3 OrbitCamera::eye_position() const {
    float cp = std::cos(pitch);
    Vec3 offset{
        distance * cp * std::sin(yaw),
        distance * std::sin(pitch),
        distance * cp * std::cos(yaw),
    };
    return target + offset;
}

Mat4 OrbitCamera::view_proj(float aspect) const {
    Vec3 eye = eye_position();
    Mat4 proj = Mat4::perspective(0.78539816f, aspect, 0.05f, 100.0f);
    Mat4 view = Mat4::look_at(eye, target, { 0.0f, 1.0f, 0.0f });
    return proj * view;
}

SceneRenderer::SceneRenderer() : impl_(std::make_unique<Impl>()) {}
SceneRenderer::~SceneRenderer() {
    destroy();
}

bool SceneRenderer::init(void* hwnd, int width, int height, std::string& err) {
    destroy();
    impl_ = std::make_unique<Impl>();

    DXGI_SWAP_CHAIN_DESC sc_desc{};
    sc_desc.BufferCount = 2;
    sc_desc.BufferDesc.Width = static_cast<UINT>(std::max(width, 1));
    sc_desc.BufferDesc.Height = static_cast<UINT>(std::max(height, 1));
    sc_desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sc_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sc_desc.OutputWindow = static_cast<HWND>(hwnd);
    sc_desc.SampleDesc.Count = 1;
    sc_desc.Windowed = TRUE;
    sc_desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1 };
    D3D_FEATURE_LEVEL chosen_level = D3D_FEATURE_LEVEL_11_0;

    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        0,
        levels,
        static_cast<UINT>(std::size(levels)),
        D3D11_SDK_VERSION,
        &sc_desc,
        &impl_->swap_chain,
        &impl_->device,
        &chosen_level,
        &impl_->context);
    if (SUCCEEDED(hr)) {
        std::cout << "[d3d11] Initialized hardware device\n";
    } else {
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr,
            D3D_DRIVER_TYPE_WARP,
            nullptr,
            0,
            levels,
            static_cast<UINT>(std::size(levels)),
            D3D11_SDK_VERSION,
            &sc_desc,
            &impl_->swap_chain,
            &impl_->device,
            &chosen_level,
            &impl_->context);
        if (FAILED(hr)) {
            err = "D3D11CreateDeviceAndSwapChain failed for both HARDWARE and WARP (" + hr_hex(hr) + ")";
            return false;
        }
        std::cout << "[d3d11] Initialized WARP software device\n";
    }

    if (!impl_->create_targets(width, height, err)) {
        return false;
    }

    // Pipeline states
    D3D11_RASTERIZER_DESC rs_desc{};
    rs_desc.FillMode = D3D11_FILL_SOLID;
    rs_desc.CullMode = D3D11_CULL_NONE;
    rs_desc.DepthClipEnable = TRUE;
    hr = impl_->device->CreateRasterizerState(&rs_desc, &impl_->rs_no_cull);
    if (FAILED(hr)) {
        err = "CreateRasterizerState failed (" + hr_hex(hr) + ")";
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC ds_desc{};
    ds_desc.DepthEnable = TRUE;
    ds_desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    ds_desc.DepthFunc = D3D11_COMPARISON_LESS;
    hr = impl_->device->CreateDepthStencilState(&ds_desc, &impl_->ds_write);
    if (FAILED(hr)) {
        err = "CreateDepthStencilState(write) failed (" + hr_hex(hr) + ")";
        return false;
    }

    ds_desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    hr = impl_->device->CreateDepthStencilState(&ds_desc, &impl_->ds_read_only);
    if (FAILED(hr)) {
        err = "CreateDepthStencilState(read-only) failed (" + hr_hex(hr) + ")";
        return false;
    }

    D3D11_BLEND_DESC bs_desc{};
    bs_desc.RenderTarget[0].BlendEnable = TRUE;
    bs_desc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bs_desc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bs_desc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bs_desc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bs_desc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bs_desc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bs_desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    hr = impl_->device->CreateBlendState(&bs_desc, &impl_->bs_alpha);
    if (FAILED(hr)) {
        err = "CreateBlendState failed (" + hr_hex(hr) + ")";
        return false;
    }

    D3D11_SAMPLER_DESC smp_desc{};
    smp_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    smp_desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp_desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp_desc.MaxLOD = D3D11_FLOAT32_MAX;
    hr = impl_->device->CreateSamplerState(&smp_desc, &impl_->linear_clamp);
    if (FAILED(hr)) {
        err = "CreateSamplerState failed (" + hr_hex(hr) + ")";
        return false;
    }

    // Compile Grid shaders & input layout
    ComPtr<ID3DBlob> grid_vs_blob, grid_ps_blob;
    if (!compile_hlsl(kGridHlsl, "vs_main", "vs_5_0", grid_vs_blob, err)) return false;
    if (!compile_hlsl(kGridHlsl, "ps_main", "ps_5_0", grid_ps_blob, err)) return false;

    hr = impl_->device->CreateVertexShader(grid_vs_blob->GetBufferPointer(), grid_vs_blob->GetBufferSize(), nullptr, &impl_->grid_vs);
    if (FAILED(hr)) { err = "CreateVertexShader(grid) failed"; return false; }
    hr = impl_->device->CreatePixelShader(grid_ps_blob->GetBufferPointer(), grid_ps_blob->GetBufferSize(), nullptr, &impl_->grid_ps);
    if (FAILED(hr)) { err = "CreatePixelShader(grid) failed"; return false; }

    const D3D11_INPUT_ELEMENT_DESC grid_ied[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    hr = impl_->device->CreateInputLayout(grid_ied, 2, grid_vs_blob->GetBufferPointer(), grid_vs_blob->GetBufferSize(), &impl_->grid_layout);
    if (FAILED(hr)) { err = "CreateInputLayout(grid) failed"; return false; }

    // Build 3D reference grid on XZ plane at y = -0.6 spanning [-3, 3].
    struct GridVertex {
        float x, y, z;
        float r, g, b;
    };
    std::vector<GridVertex> grid_verts;
    constexpr float kY = -0.6f;
    constexpr int kHalfLines = 6;
    constexpr float kStep = 0.5f;
    constexpr float kExtent = kHalfLines * kStep;
    for (int i = -kHalfLines; i <= kHalfLines; ++i) {
        float p = i * kStep;
        if (i == 0) {
            grid_verts.push_back({ -kExtent, kY, 0.0f, 0.65f, 0.25f, 0.25f });
            grid_verts.push_back({  kExtent, kY, 0.0f, 0.65f, 0.25f, 0.25f });
            grid_verts.push_back({ 0.0f, kY, -kExtent, 0.25f, 0.42f, 0.72f });
            grid_verts.push_back({ 0.0f, kY,  kExtent, 0.25f, 0.42f, 0.72f });
        } else {
            grid_verts.push_back({ -kExtent, kY, p, 0.22f, 0.25f, 0.30f });
            grid_verts.push_back({  kExtent, kY, p, 0.22f, 0.25f, 0.30f });
            grid_verts.push_back({ p, kY, -kExtent, 0.22f, 0.25f, 0.30f });
            grid_verts.push_back({ p, kY,  kExtent, 0.22f, 0.25f, 0.30f });
        }
    }
    impl_->grid_vertex_count = static_cast<int>(grid_verts.size());

    D3D11_BUFFER_DESC vb_desc{};
    vb_desc.ByteWidth = static_cast<UINT>(grid_verts.size() * sizeof(GridVertex));
    vb_desc.Usage = D3D11_USAGE_IMMUTABLE;
    vb_desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vb_data{ grid_verts.data(), 0, 0 };
    hr = impl_->device->CreateBuffer(&vb_desc, &vb_data, &impl_->grid_vb);
    if (FAILED(hr)) { err = "CreateBuffer(grid vb) failed"; return false; }

    D3D11_BUFFER_DESC cb_desc{};
    cb_desc.ByteWidth = sizeof(GridCB);
    cb_desc.Usage = D3D11_USAGE_DYNAMIC;
    cb_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = impl_->device->CreateBuffer(&cb_desc, nullptr, &impl_->grid_cb);
    if (FAILED(hr)) { err = "CreateBuffer(grid cb) failed"; return false; }

    // Compile Glyph shaders & input layout
    ComPtr<ID3DBlob> glyph_vs_blob, glyph_ps_blob;
    if (!compile_hlsl(kGlyphHlsl, "vs_main", "vs_5_0", glyph_vs_blob, err)) return false;
    if (!compile_hlsl(kGlyphHlsl, "ps_main", "ps_5_0", glyph_ps_blob, err)) return false;

    hr = impl_->device->CreateVertexShader(glyph_vs_blob->GetBufferPointer(), glyph_vs_blob->GetBufferSize(), nullptr, &impl_->glyph_vs);
    if (FAILED(hr)) { err = "CreateVertexShader(glyph) failed"; return false; }
    hr = impl_->device->CreatePixelShader(glyph_ps_blob->GetBufferPointer(), glyph_ps_blob->GetBufferSize(), nullptr, &impl_->glyph_ps);
    if (FAILED(hr)) { err = "CreatePixelShader(glyph) failed"; return false; }

    const D3D11_INPUT_ELEMENT_DESC glyph_ied[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    hr = impl_->device->CreateInputLayout(glyph_ied, 2, glyph_vs_blob->GetBufferPointer(), glyph_vs_blob->GetBufferSize(), &impl_->glyph_layout);
    if (FAILED(hr)) { err = "CreateInputLayout(glyph) failed"; return false; }

    // Centered unit quad: bottom-left uv=(0,0), top-right uv=(1,1)
    const float quad_verts[] = {
        -0.5f, -0.5f,  0.0f, 0.0f,
         0.5f, -0.5f,  1.0f, 0.0f,
         0.5f,  0.5f,  1.0f, 1.0f,

        -0.5f, -0.5f,  0.0f, 0.0f,
         0.5f,  0.5f,  1.0f, 1.0f,
        -0.5f,  0.5f,  0.0f, 1.0f,
    };
    vb_desc.ByteWidth = sizeof(quad_verts);
    vb_data.pSysMem = quad_verts;
    hr = impl_->device->CreateBuffer(&vb_desc, &vb_data, &impl_->glyph_vb);
    if (FAILED(hr)) { err = "CreateBuffer(glyph vb) failed"; return false; }

    cb_desc.ByteWidth = sizeof(GlyphCB);
    hr = impl_->device->CreateBuffer(&cb_desc, nullptr, &impl_->glyph_cb);
    if (FAILED(hr)) { err = "CreateBuffer(glyph cb) failed"; return false; }

    return true;
}

void SceneRenderer::destroy() {
    if (impl_) {
        if (impl_->context) impl_->context->ClearState();
        impl_.reset();
    }
}

void SceneRenderer::resize(int width, int height) {
    if (!impl_ || !impl_->swap_chain || width <= 0 || height <= 0) return;
    if (width == impl_->width && height == impl_->height) return;

    impl_->context->OMSetRenderTargets(0, nullptr, nullptr);
    impl_->rtv.Reset();
    impl_->dsv.Reset();
    impl_->depth_tex.Reset();

    HRESULT hr = impl_->swap_chain->ResizeBuffers(
        0,
        static_cast<UINT>(width),
        static_cast<UINT>(height),
        DXGI_FORMAT_UNKNOWN,
        0);
    if (FAILED(hr)) {
        std::cerr << "[d3d11] ResizeBuffers failed (" << hr_hex(hr) << ")\n";
        return;
    }

    std::string err;
    if (!impl_->create_targets(width, height, err)) {
        std::cerr << "[d3d11] " << err << "\n";
    }
}

void SceneRenderer::upload_atlas(const GlyphAtlas& atlas) {
    if (!impl_ || !impl_->device || atlas.width == 0 || atlas.height == 0) return;

    impl_->atlas_width = std::max(atlas.width, 1u);
    impl_->atlas_height = std::max(atlas.height, 1u);
    impl_->spread = std::max(atlas.spread, 1u);

    D3D11_TEXTURE2D_DESC tex_desc{};
    tex_desc.Width = atlas.width;
    tex_desc.Height = atlas.height;
    tex_desc.MipLevels = 1;
    tex_desc.ArraySize = 1;
    tex_desc.SampleDesc.Count = 1;
    tex_desc.Usage = D3D11_USAGE_IMMUTABLE;
    tex_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    // 1. 2-channel CMSDF (R8G8_UNORM)
    tex_desc.Format = DXGI_FORMAT_R8G8_UNORM;
    D3D11_SUBRESOURCE_DATA init_data{};
    init_data.pSysMem = atlas.cmsdf.data();
    init_data.SysMemPitch = atlas.width * 2;

    ComPtr<ID3D11Texture2D> new_cmsdf;
    ComPtr<ID3D11ShaderResourceView> new_cmsdf_srv;
    if (SUCCEEDED(impl_->device->CreateTexture2D(&tex_desc, &init_data, &new_cmsdf)) &&
        SUCCEEDED(impl_->device->CreateShaderResourceView(new_cmsdf.Get(), nullptr, &new_cmsdf_srv))) {
        impl_->cmsdf_tex = std::move(new_cmsdf);
        impl_->cmsdf_srv = std::move(new_cmsdf_srv);
    }

    // 2. 1-channel SDF (R8_UNORM)
    tex_desc.Format = DXGI_FORMAT_R8_UNORM;
    init_data.pSysMem = atlas.sdf.data();
    init_data.SysMemPitch = atlas.width;

    ComPtr<ID3D11Texture2D> new_sdf;
    ComPtr<ID3D11ShaderResourceView> new_sdf_srv;
    if (SUCCEEDED(impl_->device->CreateTexture2D(&tex_desc, &init_data, &new_sdf)) &&
        SUCCEEDED(impl_->device->CreateShaderResourceView(new_sdf.Get(), nullptr, &new_sdf_srv))) {
        impl_->sdf_tex = std::move(new_sdf);
        impl_->sdf_srv = std::move(new_sdf_srv);
    }
}

void SceneRenderer::render_scene(const OrbitCamera& camera, RenderMode mode) {
    if (!impl_ || !impl_->rtv || !impl_->dsv) return;

    const float clear_color[4] = { 0.09f, 0.11f, 0.14f, 1.0f };
    impl_->context->ClearRenderTargetView(impl_->rtv.Get(), clear_color);
    impl_->context->ClearDepthStencilView(impl_->dsv.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);

    ID3D11RenderTargetView* rtvs[] = { impl_->rtv.Get() };
    impl_->context->OMSetRenderTargets(1, rtvs, impl_->dsv.Get());

    D3D11_VIEWPORT vp{};
    vp.Width = static_cast<float>(impl_->width);
    vp.Height = static_cast<float>(impl_->height);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    impl_->context->RSSetViewports(1, &vp);
    impl_->context->RSSetState(impl_->rs_no_cull.Get());

    const float aspect = static_cast<float>(impl_->width) / static_cast<float>(impl_->height);
    const Mat4 mvp = camera.view_proj(aspect);

    // 1. Opaque 3D reference grid
    {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(impl_->context->Map(impl_->grid_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            auto* cb = reinterpret_cast<GridCB*>(mapped.pData);
            std::memcpy(cb->mvp, mvp.m, sizeof(cb->mvp));
            impl_->context->Unmap(impl_->grid_cb.Get(), 0);
        }

        const float blend_factor[4] = { 0, 0, 0, 0 };
        impl_->context->OMSetBlendState(nullptr, blend_factor, 0xFFFFFFFFu);
        impl_->context->OMSetDepthStencilState(impl_->ds_write.Get(), 0);

        UINT stride = 6 * sizeof(float);
        UINT offset = 0;
        ID3D11Buffer* vb = impl_->grid_vb.Get();
        impl_->context->IASetInputLayout(impl_->grid_layout.Get());
        impl_->context->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
        impl_->context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST);

        ID3D11Buffer* cb = impl_->grid_cb.Get();
        impl_->context->VSSetShader(impl_->grid_vs.Get(), nullptr, 0);
        impl_->context->VSSetConstantBuffers(0, 1, &cb);
        impl_->context->PSSetShader(impl_->grid_ps.Get(), nullptr, 0);
        impl_->context->Draw(static_cast<UINT>(impl_->grid_vertex_count), 0);
    }

    // 2. Alpha-blended glyph quad
    if (impl_->cmsdf_srv && impl_->sdf_srv) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(impl_->context->Map(impl_->glyph_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            auto* cb = reinterpret_cast<GlyphCB*>(mapped.pData);
            std::memcpy(cb->mvp, mvp.m, sizeof(cb->mvp));
            cb->size[0] = static_cast<float>(impl_->atlas_width) / static_cast<float>(impl_->atlas_height);
            cb->size[1] = 1.0f;
            cb->spread = static_cast<float>(impl_->spread);
            cb->mode = static_cast<int>(mode);
            impl_->context->Unmap(impl_->glyph_cb.Get(), 0);
        }

        const float blend_factor[4] = { 0, 0, 0, 0 };
        impl_->context->OMSetBlendState(impl_->bs_alpha.Get(), blend_factor, 0xFFFFFFFFu);
        impl_->context->OMSetDepthStencilState(impl_->ds_read_only.Get(), 0);

        UINT stride = 4 * sizeof(float);
        UINT offset = 0;
        ID3D11Buffer* vb = impl_->glyph_vb.Get();
        impl_->context->IASetInputLayout(impl_->glyph_layout.Get());
        impl_->context->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
        impl_->context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

        ID3D11Buffer* cb = impl_->glyph_cb.Get();
        ID3D11ShaderResourceView* srvs[2] = { impl_->cmsdf_srv.Get(), impl_->sdf_srv.Get() };
        ID3D11SamplerState* smp = impl_->linear_clamp.Get();

        impl_->context->VSSetShader(impl_->glyph_vs.Get(), nullptr, 0);
        impl_->context->VSSetConstantBuffers(0, 1, &cb);
        impl_->context->PSSetShader(impl_->glyph_ps.Get(), nullptr, 0);
        impl_->context->PSSetConstantBuffers(0, 1, &cb);
        impl_->context->PSSetShaderResources(0, 2, srvs);
        impl_->context->PSSetSamplers(0, 1, &smp);
        impl_->context->Draw(6, 0);
    }
}

void SceneRenderer::render(const OrbitCamera& camera, RenderMode mode) {
    if (!impl_ || !impl_->swap_chain || !impl_->rtv || !impl_->dsv) return;
    render_scene(camera, mode);
    impl_->swap_chain->Present(1, 0);
}

bool SceneRenderer::capture_frame(const OrbitCamera& camera,
                                  RenderMode mode,
                                  const std::filesystem::path& output_path,
                                  std::string& err) {
    if (!impl_ || !impl_->swap_chain || !impl_->rtv || !impl_->dsv) {
        err = "Renderer is not initialized";
        return false;
    }

    render_scene(camera, mode);

    ComPtr<ID3D11Texture2D> back_buffer;
    HRESULT hr = impl_->swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer));
    if (FAILED(hr)) {
        err = "IDXGISwapChain::GetBuffer failed (" + hr_hex(hr) + ")";
        return false;
    }

    D3D11_TEXTURE2D_DESC staging_desc{};
    staging_desc.Width = static_cast<UINT>(impl_->width);
    staging_desc.Height = static_cast<UINT>(impl_->height);
    staging_desc.MipLevels = 1;
    staging_desc.ArraySize = 1;
    staging_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    staging_desc.SampleDesc.Count = 1;
    staging_desc.Usage = D3D11_USAGE_STAGING;
    staging_desc.BindFlags = 0;
    staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    ComPtr<ID3D11Texture2D> staging;
    hr = impl_->device->CreateTexture2D(&staging_desc, nullptr, &staging);
    if (FAILED(hr)) {
        err = "CreateTexture2D(staging) failed (" + hr_hex(hr) + ")";
        return false;
    }

    impl_->context->CopyResource(staging.Get(), back_buffer.Get());

    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = impl_->context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr)) {
        err = "ID3D11DeviceContext::Map(staging) failed (" + hr_hex(hr) + ")";
        return false;
    }

    const unsigned w = static_cast<unsigned>(impl_->width);
    const unsigned h = static_cast<unsigned>(impl_->height);
    std::vector<unsigned char> bgra(static_cast<size_t>(w) * h * 4);
    const auto* src_base = static_cast<const unsigned char*>(mapped.pData);

    for (unsigned y = 0; y < h; ++y) {
        const unsigned char* src_row = src_base + static_cast<size_t>(y) * mapped.RowPitch;
        unsigned char* dst_row = bgra.data() + static_cast<size_t>(y) * w * 4;
        for (unsigned x = 0; x < w; ++x) {
            dst_row[x * 4 + 0] = src_row[x * 4 + 2]; // B
            dst_row[x * 4 + 1] = src_row[x * 4 + 1]; // G
            dst_row[x * 4 + 2] = src_row[x * 4 + 0]; // R
            dst_row[x * 4 + 3] = 255;                // A
        }
    }

    impl_->context->Unmap(staging.Get(), 0);
    return save_bgra_png(output_path, w, h, bgra, err);
}

} // namespace testbed
