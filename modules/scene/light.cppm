module;
#include <native/macros.h>

// =========================== //
//    SCENE - LIGHT MODULE     //
// =========================== //

export module Obsidian.Scene.Light;

import std;
import Obsidian.Magma.Vector;

EXPORT(obsidian)

struct alignas(16) AmbientLight
{
    Vector<float, 3> color{ 1.0f, 1.0f, 1.0f };
    float intensity = 0.0f;
};

struct alignas(16) DirectionalLight
{
    Vector<float, 3> color{ 1.0f, 1.0f, 1.0f };
    float intensity = 0.0f;
    Vector<float, 3> direction{ 0.0f, -1.0f, 0.0f };
    float _pad = 0.0f;
};

enum class SceneLightType : std::uint32_t
{
    Point = 0,
    Spot = 1,
    AreaQuad = 2,
    AreaTriangle = 3
};

struct alignas(16) SceneLight
{
    Vector<float, 3> color{ 1.0f, 1.0f, 1.0f };
    float intensity = 0.0f;
    Vector<float, 3> position{ 0.0f, 0.0f, 0.0f };
    std::uint32_t light_type = 0; // SceneLightType
    Vector<float, 3> direction{ 0.0f, -1.0f, 0.0f };
    float radius = 10.0f;
    Vector<float, 3> edge1{ 1.0f, 0.0f, 0.0f };
    float _pad1 = 0.0f;
    Vector<float, 3> edge2{ 0.0f, 1.0f, 0.0f };
    float _pad2 = 0.0f;
    float inner_cutoff = 12.5f;
    float outer_cutoff = 17.5f;
    float falloff = 1.0f;
    float _pad = 0.0f;
};

constexpr std::size_t MAX_SCENE_LIGHTS = 16;

struct alignas(16) GPULightBlock
{
    AmbientLight ambient;
    DirectionalLight directional;
    std::array<SceneLight, MAX_SCENE_LIGHTS> scene_lights{};
    std::uint32_t active_scene_lights = 0;
    std::array<float, 3> _pad{};
};

EXPORT_END
