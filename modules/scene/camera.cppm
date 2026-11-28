module;
#include <GLFW/glfw3.h>
#include <native/macros.h>

// =========================== //
//    SCENE - CAMERA MODULE    //
// =========================== //

export module Obsidian.Scene.Camera;

import std;
import Obsidian.Magma.Vector;
import Obsidian.Magma.Matrix;
import Obsidian.Platform.Input;

EXPORT(obsidian)

enum class CameraType
{
    Static,
    Arcball,
    User,
    Dynamic
};

struct CameraOptions
{
    float yaw = -90.0f;
    float pitch = 0.0f;
    float fov_degrees = 45.0f;
    float aspect_ratio = 16.0f / 9.0f;
    float near_plane = 0.1f;
};

struct CameraVectors
{
    Vector<float, 3> position{ 0.0f, 0.0f, 0.0f };
    Vector<float, 3> front{ 0.0f, 0.0f, -1.0f };
    Vector<float, 3> right{ 1.0f, 0.0f, 0.0f };
    Vector<float, 3> up{ 0.0f, 1.0f, 0.0f };
    Vector<float, 3> world_up{ 0.0f, 1.0f, 0.0f };
};

class Camera
{
public:
    virtual ~Camera() = default;

    auto view_matrix() const -> Matrix4x4
    {
        return Matrix4x4::look_at(m_vectors.position, m_vectors.position + m_vectors.front, m_vectors.up);
    }

    auto projection_matrix() const -> Matrix4x4
    {
        constexpr float deg_to_rad = 3.14159265358979323846f / 180.0f;
        return Matrix4x4::perspective(m_options.fov_degrees * deg_to_rad, m_options.aspect_ratio, m_options.near_plane);
    }

    auto view_projection() const -> Matrix4x4
    {
        return projection_matrix() * view_matrix();
    }

    virtual auto update(double dt, const InputManager& input) -> void = 0;

    auto set_position(const Vector<float, 3>& pos) -> void { m_vectors.position = pos; }

    auto look_at(const Vector<float, 3>& target) -> void
    {
        const Vector<float, 3> dir = (target - m_vectors.position).normalize();
        constexpr float rad_to_deg = 180.0f / 3.14159265358979323846f;
        m_options.pitch = std::asin(std::clamp(dir.y(), -1.0f, 1.0f)) * rad_to_deg;
        m_options.yaw = std::atan2(dir.z(), dir.x()) * rad_to_deg;
        update_vectors();
    }

    auto set_aspect_ratio(float width, float height) -> void
    {
        if (height > 0.0f) m_options.aspect_ratio = width / height;
    }

    auto set_fov(float fov_degrees) -> void
    {
        if (fov_degrees > 1.0f && fov_degrees < 179.0f) m_options.fov_degrees = fov_degrees;
    }

    auto position() const -> const Vector<float, 3>& { return m_vectors.position; }
    auto fov_degrees() const -> float { return m_options.fov_degrees; }
    auto near_plane() const -> float { return m_options.near_plane; }
    auto type() const -> CameraType { return m_type; }

protected:
    CameraType m_type;
    CameraVectors m_vectors;
    CameraOptions m_options;

    Camera(CameraType type, const Vector<float, 3>& position, float fov_degrees = 45.0f)
        : m_type(type)
    {
        m_vectors.position = position;
        m_options.fov_degrees = fov_degrees;
        update_vectors();
    }

    auto update_vectors() -> void
    {
        constexpr float deg_to_rad = 3.14159265358979323846f / 180.0f;
        const float yaw_rad = m_options.yaw * deg_to_rad;
        const float pitch_rad = m_options.pitch * deg_to_rad;

        Vector<float, 3> f(
            std::cos(yaw_rad) * std::cos(pitch_rad),
            std::sin(pitch_rad),
            std::sin(yaw_rad) * std::cos(pitch_rad)
        );
        m_vectors.front = f.normalize();
        m_vectors.right = m_vectors.front.cross(m_vectors.world_up).normalize();
        m_vectors.up = m_vectors.right.cross(m_vectors.front).normalize();
    }
};

class StaticCamera final : public Camera
{
public:
    StaticCamera(const Vector<float, 3>& position, const Vector<float, 3>& target)
        : Camera(CameraType::Static, position)
    {
        look_at(target);
    }

    auto update(double, const InputManager&) -> void override {}
};

class ArcballCamera final : public Camera
{
public:
    ArcballCamera(const Vector<float, 3>& position, const Vector<float, 3>& target)
        : Camera(CameraType::Arcball, position), m_target(target)
    {
        const Vector<float, 3> offset = position - target;
        m_radius = std::max(offset.length(), m_min_radius);
        const float theta = std::atan2(offset.x(), offset.z());
        const float phi = std::acos(std::clamp(offset.y() / m_radius, -1.0f, 1.0f));
        m_spherical = Vector<float, 2>(theta, phi);
        update_position_from_spherical();
    }

    auto update(double, const InputManager& input) -> void override
    {
        if (input.is_mouse_down(GLFW_MOUSE_BUTTON_LEFT))
        {
            const auto delta = input.mouse_delta();
            m_spherical.x() -= static_cast<float>(delta.x()) * m_rotate_speed * 0.01f;
            m_spherical.y() += static_cast<float>(delta.y()) * m_rotate_speed * 0.01f;
            m_spherical.y() = std::clamp(m_spherical.y(), 0.05f, 3.09f);
            update_position_from_spherical();
        }

        const auto scroll = input.scroll_delta();
        if (scroll.y() != 0.0)
        {
            m_radius = std::clamp(m_radius - static_cast<float>(scroll.y()) * m_zoom_speed, m_min_radius, m_max_radius);
            update_position_from_spherical();
        }
    }

private:
    Vector<float, 3> m_target;
    Vector<float, 2> m_spherical{ 0.0f, 1.0f };
    float m_radius = 5.0f;
    float m_rotate_speed = 0.8f;
    float m_zoom_speed = 0.5f;
    float m_min_radius = 0.5f;
    float m_max_radius = 100.0f;

    auto update_position_from_spherical() -> void
    {
        const float sin_phi = std::sin(m_spherical.y());
        m_vectors.position = Vector<float, 3>(
            m_target.x() + m_radius * sin_phi * std::sin(m_spherical.x()),
            m_target.y() + m_radius * std::cos(m_spherical.y()),
            m_target.z() + m_radius * sin_phi * std::cos(m_spherical.x())
        );
        look_at(m_target);
    }
};

class UserCamera final : public Camera
{
public:
    explicit UserCamera(const Vector<float, 3>& position)
        : Camera(CameraType::User, position) { }

    float speed = 5.0f;
    float sensitivity = 0.1f;

    auto update(double dt, const InputManager& input) -> void override
    {
        const float velocity = speed * static_cast<float>(dt);
        if (input.is_key_down(GLFW_KEY_W)) m_vectors.position += m_vectors.front * velocity;
        if (input.is_key_down(GLFW_KEY_S)) m_vectors.position -= m_vectors.front * velocity;
        if (input.is_key_down(GLFW_KEY_A)) m_vectors.position -= m_vectors.right * velocity;
        if (input.is_key_down(GLFW_KEY_D)) m_vectors.position += m_vectors.right * velocity;
        if (input.is_key_down(GLFW_KEY_SPACE)) m_vectors.position += m_vectors.world_up * velocity;
        if (input.is_key_down(GLFW_KEY_LEFT_SHIFT)) m_vectors.position -= m_vectors.world_up * velocity;

        if (input.is_mouse_down(GLFW_MOUSE_BUTTON_RIGHT))
        {
            const auto delta = input.mouse_delta();
            m_options.yaw += static_cast<float>(delta.x()) * sensitivity;
            m_options.pitch = std::clamp(m_options.pitch + static_cast<float>(delta.y()) * sensitivity, -89.0f, 89.0f);
            update_vectors();
        }
    }
};

enum class KeyframeTransition
{
    Linear,
    EaseInSine,
    EaseOutSine,
    EaseInOutSine
};

struct Keyframe
{
    Vector<float, 3> world_position;
    Vector<float, 3> target;
    float time = 0.0f;
    KeyframeTransition transition = KeyframeTransition::Linear;
};

class DynamicCamera final : public Camera
{
public:
    explicit DynamicCamera(const Vector<float, 3>& start_position)
        : Camera(CameraType::Dynamic, start_position) { }

    auto add_keyframe(const Keyframe& kf) -> void
    {
        m_path.push_back(kf);
        std::sort(m_path.begin(), m_path.end(), [](const Keyframe& a, const Keyframe& b) {
            return a.time < b.time;
        });
    }

    auto play() -> void { m_playing = true; }
    auto pause() -> void { m_playing = false; }
    auto reset() -> void { m_curr_time = 0.0f; }

    auto update(double dt, const InputManager&) -> void override
    {
        if (!m_playing || m_path.size() < 2) return;

        m_curr_time += static_cast<float>(dt);
        if (m_curr_time >= m_path.back().time)
        {
            m_curr_time = m_path.back().time;
            m_playing = false;
        }

        for (std::size_t i = 0; i + 1 < m_path.size(); ++i)
        {
            if (m_curr_time <= m_path[i + 1].time)
            {
                const float span = std::max(m_path[i + 1].time - m_path[i].time, 1e-5f);
                const float raw_t = std::clamp((m_curr_time - m_path[i].time) / span, 0.0f, 1.0f);
                const float t = ease(raw_t, m_path[i + 1].transition);

                m_vectors.position = m_path[i].world_position + (m_path[i + 1].world_position - m_path[i].world_position) * t;
                const auto target = m_path[i].target + (m_path[i + 1].target - m_path[i].target) * t;
                look_at(target);
                break;
            }
        }
    }

private:
    std::vector<Keyframe> m_path;
    bool m_playing = false;
    float m_curr_time = 0.0f;

    static auto ease(float t, KeyframeTransition type) -> float
    {
        constexpr float pi = 3.14159265358979323846f;
        switch (type)
        {
        case KeyframeTransition::EaseInSine:    return 1.0f - std::cos((t * pi) * 0.5f);
        case KeyframeTransition::EaseOutSine:   return std::sin((t * pi) * 0.5f);
        case KeyframeTransition::EaseInOutSine: return -(std::cos(pi * t) - 1.0f) * 0.5f;
        default:                                return t;
        }
    }
};

EXPORT_END
