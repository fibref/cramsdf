#pragma once

#include "atlas.h"
#include "config.h"

#include <filesystem>
#include <memory>
#include <string>

namespace testbed {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct Mat4 {
    float m[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1,
    };

    static Mat4 perspective(float fovy_rad, float aspect, float z_near, float z_far);
    static Mat4 look_at(const Vec3& eye, const Vec3& target, const Vec3& up);
    Mat4 operator*(const Mat4& rhs) const;
};

struct OrbitCamera {
    Vec3 target{ 0.0f, 0.0f, 0.0f };
    float distance = 2.0f;
    float yaw = 0.25f;
    float pitch = 0.15f;

    void reset();
    void orbit(float dx, float dy);
    void pan(float dx, float dy);
    void zoom(float scroll);
    void move(float forward, float right, float up, float dt);
    Vec3 eye_position() const;
    Mat4 view_proj(float aspect) const;
};

class SceneRenderer {
public:
    SceneRenderer();
    ~SceneRenderer();

    SceneRenderer(const SceneRenderer&) = delete;
    SceneRenderer& operator=(const SceneRenderer&) = delete;

    bool init(void* hwnd, int width, int height, std::string& err);
    void destroy();
    void resize(int width, int height);

    void upload_atlas(const GlyphAtlas& atlas);
    void render(const OrbitCamera& camera, RenderMode mode);
    bool capture_frame(const OrbitCamera& camera,
                       RenderMode mode,
                       const std::filesystem::path& output_path,
                       std::string& err);

private:
    void render_scene(const OrbitCamera& camera, RenderMode mode);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace testbed
