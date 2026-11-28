module;
#include <native/macros.h>

// =============================== //
//   GRAPHICS - PARTICLES MODULE   //
// =============================== //

export module Obsidian.Graphics.Particles;

import std;
import Obsidian.Magma.Vector;

EXPORT(obsidian)

// TODO: Implement GPU-driven particle system:
// - Device-local SSBO holding active Particle structs + atomic counter / free-list
// - Compute shard (e.g. `particles_sim.slang`) for spawning, gravity, drag, curl-noise wind,
//   and optional screen-space depth collisions via the bindless depth prepass texture
// - Graphics shard (e.g. `particles_render.slang`) drawing instanced/indirect camera-facing
//   billboards (additive or alpha-blended stratum) with bindless sprite textures
// - Scene YAML emitter config (position, rate, cone/sphere volume, velocity, color over life)

struct alignas(16) GPUParticle
{
    Vector<float, 4> position_life{ 0.0f, 0.0f, 0.0f, 0.0f }; // xyz = world pos, w = remaining life
    Vector<float, 4> velocity_size{ 0.0f, 0.0f, 0.0f, 1.0f }; // xyz = velocity,  w = billboard size
    Vector<float, 4> color{ 1.0f, 1.0f, 1.0f, 1.0f };
};

class ParticleSystem
{
public:
    auto update(double /*dt*/) -> void
    {
        // TODO: Update emitter spawn budgets and push compute simulation parameters.
    }
};

EXPORT_END
