module;
#include <GLFW/glfw3.h>
#include <vulkan/vulkan_raii.hpp>
#include <native/macros.h>

// =========================== //
//   ENGINE - OBSIDIAN MODULE  //
// =========================== //

export module Obsidian.Engine.Obsidian;

import std;
import Obsidian.Platform;
import Obsidian.Graphics;
import Obsidian.Engine.ResourceManager;
import Obsidian.Engine.Splash;
import Obsidian.Graphics.Mantle;
import Obsidian.Core;
import Obsidian.Magma;
import Obsidian.Scene;

EXPORT(obsidian)

struct Obsidian
{
    WindowManager window;
    InputManager input;
    FrameManager frames;
    ResourceManager resources;
    ShaderManager shaders;
    AssetManager assets;
    SceneManager scenes;

    explicit Obsidian(const Mantle& mantle) :
        window(*mantle.instance),
        input(),
        frames(*mantle.device, *mantle.command_pool),
        resources(
            *mantle.instance,
            *mantle.physical_device,
            *mantle.device,
            *mantle.graphics_queue,
            *mantle.command_pool,
            mantle.graphics_queue_family
        ),
        shaders(),
        assets(resources),
        scenes(resources, assets),
        m_mantle(&mantle)
    { }

    auto initialize() -> Result<void>
    {
        log::info("Initializing engine components...");

        window.initialize().expect("Successfully initialized window.");
        input.initialize().expect("Successfully initialized input manager.");
        input.bind(window.handle());
        frames.initialize().expect("Successfully initialized frame handler.");
        resources.initialize().expect("Successfully initialized Vulkan resources.");
        resources.create_swapchain(window.surface(), window.extent()).expect("Successfully initialized swapchain.");

        SplashScreen splash;
        splash.initialize(*m_mantle, window, resources);
        splash.present("1. Launching Obsidian Engine...", 0.05f);

        splash.present("2. Initializing shader compiler...", 0.12f);
        shaders.initialize().expect("Successfully initialized shader handle.");

        splash.present("3. Loading render strata...", 0.20f);
        m_strata = load_strata_from_config();
        log::info("Loaded {} render stratum/strata.", m_strata.size());

        // 4. Pre-compile active shards so startup progress is visible and first frame has zero stutter
        uint32_t total_shards = 0;
        for (const auto& stratum : m_strata)
        {
            if (!stratum.enabled) continue;
            for (const auto& entry : stratum.shards)
            {
                if (entry.enabled) ++total_shards;
            }
        }

        uint32_t compiled_shards = 0;
        for (const auto& stratum : m_strata)
        {
            if (!stratum.enabled) continue;
            for (const auto& entry : stratum.shards)
            {
                if (!entry.enabled) continue;
                ++compiled_shards;
                const float frac = (total_shards > 0) ? (static_cast<float>(compiled_shards) / static_cast<float>(total_shards)) : 1.0f;
                splash.present(
                    std::format("4. Compiling shaders... {} / {} ({})", compiled_shards, total_shards, entry.name),
                    0.20f + 0.35f * frac
                );
                if (!shaders.compute_shard(*m_mantle->device, entry.name))
                {
                    (void)shaders.shard(
                        *m_mantle->device,
                        entry.name,
                        stratum.color_attachments,
                        stratum.depth_attachment,
                        stratum.options
                    );
                }
            }
        }

        // 5. Load scenes with live per-asset progress updates
        scenes.initialize([&](uint32_t scene_idx, uint32_t total_scenes, std::string_view item) {
            const float base = (total_scenes > 0) ? (static_cast<float>(scene_idx - 1) / static_cast<float>(total_scenes)) : 0.0f;
            splash.present(
                std::format("5. Loading scene {} / {}: {}", scene_idx, total_scenes, item),
                0.55f + 0.40f * base
            );
        }).expect("Successfully initialized scene manager.");

        m_target_fps = Config::get<int>("fps").unwrap_or(0);

        std::array<vk::DescriptorPoolSize, 4> pool_sizes{ {
            { vk::DescriptorType::eUniformBuffer, 256 },
            { vk::DescriptorType::eStorageBuffer, 64 },
            { vk::DescriptorType::eStorageImage, 64 },
            { vk::DescriptorType::eCombinedImageSampler, 128 }
        } };
        vk::DescriptorPoolCreateInfo pool_info{};
        pool_info.setFlags(vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet);
        pool_info.setMaxSets(256);
        pool_info.setPoolSizes(pool_sizes);
        m_descriptor_pool = vk::raii::DescriptorPool(*m_mantle->device, pool_info);

        splash.present("6. Ready, preparing to flow!", 1.0f);
        splash.shutdown();

        return { };
    }

    auto set_stratum_enabled(std::string_view stratum_name, bool enabled) -> void
    {
        for (auto& stratum : m_strata)
        {
            if (stratum.name == stratum_name)
            {
                stratum.enabled = enabled;
                return;
            }
        }
    }

    auto set_shard_enabled(std::string_view stratum_name, std::string_view shard_name, bool enabled) -> void
    {
        for (auto& stratum : m_strata)
        {
            if (stratum.name == stratum_name)
            {
                stratum.set_shard_enabled(shard_name, enabled);
                return;
            }
        }
    }

    auto set_shader_enabled(std::string_view shard_name, vk::ShaderStageFlagBits stage, bool enabled) -> void
    {
        shaders.set_shader_enabled(shard_name, stage, enabled);
    }

    auto strata() const -> const std::vector<Stratum>& { return m_strata; }
    
    auto flow() -> void
    {
        auto last_time = std::chrono::steady_clock::now();

        while (!window.should_close())
        {
            glfwPollEvents();

            const auto now = std::chrono::steady_clock::now();
            const double dt = std::chrono::duration<double>(now - last_time).count();
            last_time = now;

            if (input.was_key_pressed(GLFW_KEY_ESCAPE))
            {
                glfwSetWindowShouldClose(window.handle(), GLFW_TRUE);
                break;
            }
            if (input.was_key_pressed(GLFW_KEY_C))
            {
                if (auto* scene = scenes.active_scene()) scene->cycle_camera();
            }
            if (input.was_key_pressed(GLFW_KEY_N))
            {
                scenes.next_scene();
            }
            if (input.was_key_pressed(GLFW_KEY_F11))
            {
                window.toggle_fullscreen();
            }
            if (input.was_key_pressed(GLFW_KEY_L))
            {
                m_lod_debug = !m_lod_debug;
                log::info("LoD debug shader: {}", m_lod_debug ? "ON (Green=LOD0, Yellow=LOD1, Orange=LOD2, Red=LOD3, Magenta=LOD4+)" : "OFF");
            }

            const auto extent = window.extent();
            if (extent.width == 0 || extent.height == 0)
            {
                input.end_frame();
                glfwWaitEvents();
                continue;
            }

            if (window.consume_resized())
            {
                resources.recreate_swapchain(window.surface(), extent).expect();
            }

            const uint32_t frame_idx = frames.current_frame_index();
            const auto& fence = resources.in_flight_fence(frame_idx);
            (void)m_mantle->device->waitForFences(*fence, VK_TRUE, std::numeric_limits<uint64_t>::max());

            scenes.update(frame_idx, dt, input, static_cast<float>(extent.width), static_cast<float>(extent.height));

            const auto& image_available = resources.image_available_semaphore(frame_idx);
            uint32_t image_index = 0;

            try
            {
                auto [res, idx] = resources.swapchain().acquireNextImage(
                    std::numeric_limits<uint64_t>::max(),
                    *image_available,
                    nullptr
                );

                if (res == vk::Result::eErrorOutOfDateKHR)
                {
                    resources.recreate_swapchain(window.surface(), extent).expect();
                    continue;
                }

                image_index = idx;
            }
            catch (const vk::OutOfDateKHRError&)
            {
                resources.recreate_swapchain(window.surface(), extent).expect();
                continue;
            }

            frames.set_active_image(image_index);
            m_mantle->device->resetFences(*fence);

            const auto& cmd = frames.current_command_buffer();
            cmd.reset();
            cmd.begin(vk::CommandBufferBeginInfo{ vk::CommandBufferUsageFlagBits::eOneTimeSubmit });

            record_frame(cmd, image_index);

            cmd.end();

            const auto& render_finished = resources.render_finished_semaphore(image_index);
            const vk::PipelineStageFlags wait_stage = vk::PipelineStageFlagBits::eColorAttachmentOutput;

            vk::SubmitInfo submit_info{};
            submit_info.setWaitSemaphores(*image_available);
            submit_info.setWaitDstStageMask(wait_stage);
            submit_info.setCommandBuffers(*cmd);
            submit_info.setSignalSemaphores(*render_finished);

            m_mantle->graphics_queue->submit(submit_info, *fence);

            vk::PresentInfoKHR present_info{};
            present_info.setWaitSemaphores(*render_finished);
            present_info.setSwapchains(*resources.swapchain());
            present_info.setImageIndices(image_index);

            bool needs_recreate = false;
            try
            {
                const auto present_res = m_mantle->graphics_queue->presentKHR(present_info);
                if (present_res == vk::Result::eSuboptimalKHR || present_res == vk::Result::eErrorOutOfDateKHR)
                {
                    needs_recreate = true;
                }
            }
            catch (const vk::OutOfDateKHRError&)
            {
                needs_recreate = true;
            }

            if (needs_recreate)
            {
                resources.recreate_swapchain(window.surface(), window.extent()).expect();
            }

            input.end_frame();
            frames.advance_frame();

            if (m_target_fps > 0)
            {
                const auto target_duration = std::chrono::duration<double>(1.0 / static_cast<double>(m_target_fps));
                const auto frame_end = now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(target_duration);
                if (std::chrono::steady_clock::now() < frame_end)
                {
                    std::this_thread::sleep_until(frame_end);
                }
            }
        }

        m_mantle->device->waitIdle();
    }

private:
    struct alignas(16) ObjectPushConstants
    {
        Matrix4x4 model = Matrix4x4::identity();
        Vector<float, 4> local_camera_pos{ 0.0f, 0.0f, 0.0f, 1.0f };
        uint32_t envmap_tex = INVALID_TEXTURE_ID;
        uint32_t shadow_mask_tex = INVALID_TEXTURE_ID;
        uint32_t depth_tex = INVALID_TEXTURE_ID;
        float lod_fade = 0.0f; // 0 = opaque, >0 = outgoing LOD fade, <0 = incoming LOD fade (IGN dither)
    };

    // Perceptual LoD selection parameters:
    // Combines QEM screen-space error (Garland & Heckbert, SIGGRAPH 1997) with fixed-foveated 
    // eccentricity falloff (CSF / cortical magnification), retinal-slip
    // screen velocity masking, atmospheric fog contrast attenuation, DoF circle of confusion,
    // and a dithered cross-fade band (Interleaved Gradient Noise, Jimenez SIGGRAPH 2014).
    struct PerceptualLODConfig
    {
        float max_draw_distance = 500.0f;
        float pixel_error_threshold = 1.25f;  // Allowed effective geometric error in pixels
        float transition_band = 0.20f;        // Cross-fade width (fraction of threshold)
        float eccentricity_weight = 1.2f;     // Peripheral error relaxation toward screen corners
        float velocity_weight = 0.015f;       // Error relaxation per pixel/frame of screen motion
        float fog_weight = 1.5f;              // Error relaxation under heavy fog attenuation
        float dof_coc_pixels = 0.0f;          // Out-of-focus Circle of Confusion radius (px)
    };

    struct VisibleDrawItem
    {
        SceneObject* obj = nullptr;
        std::size_t lod = 0;
        float lod_fade = 0.0f;
    };

    PerceptualLODConfig m_lod_config{};
    bool m_lod_debug = false;

    auto collect_visible_draws(
        const Scene* active_scene,
        const Camera* cam,
        float viewport_w,
        float viewport_h,
        std::vector<VisibleDrawItem>& out_draws
    ) -> void
    {
        out_draws.clear();
        if (!active_scene || !cam) return;

        // Ensure shared Scene TLAS is synchronized before culling
        scenes.physics().sync_tlas(active_scene->objects());

        const Matrix4x4 vp = cam->view_projection();
        const Frustum frustum = Frustum::from_view_projection(vp);
        const Vector<float, 3> cam_pos = cam->position();
        constexpr float deg_to_rad = 3.14159265358979323846f / 180.0f;
        const float tan_half_fov = std::max(std::tan(cam->fov_degrees() * 0.5f * deg_to_rad), 1e-4f);
        const float proj_scale = viewport_h / (2.0f * tan_half_fov);
        const float eff_threshold = std::max(m_lod_config.pixel_error_threshold, 0.5f * m_lod_config.dof_coc_pixels);

        auto evaluate_object = [&](SceneObject* obj) {
            if (!obj) return;
            const auto& mesh = obj->mesh();
            if (!mesh || mesh->index_count == 0) return;

            const std::size_t lod_count = mesh->lod_count();
            if (lod_count <= 1 || obj->lock_lod0())
            {
                out_draws.push_back(VisibleDrawItem{ obj, 0, 0.0f });
                return;
            }

            const Sphere bounds_s = obj->world_sphere();
            const float dist = std::max((bounds_s.center - cam_pos).length() - bounds_s.radius, cam->near_plane());
            const auto& sc = obj->transform().scale;
            const float max_scale = std::max({ std::abs(sc.x()), std::abs(sc.y()), std::abs(sc.z()), 1e-4f });

            // Project bounding center to NDC for screen-eccentricity & retinal-slip velocity
            const Vector<float, 4> clip = vp * Vector<float, 4>(bounds_s.center.x(), bounds_s.center.y(), bounds_s.center.z(), 1.0f);
            float ndc_r2 = 0.0f;
            float screen_vel_px = 0.0f;
            if (std::abs(clip.w()) > 1e-5f)
            {
                const Vector<float, 2> ndc(clip.x() / clip.w(), clip.y() / clip.w());
                ndc_r2 = std::min(ndc.x() * ndc.x() + ndc.y() * ndc.y(), 2.0f);
                screen_vel_px = obj->update_screen_velocity(ndc, viewport_w, viewport_h);
            }

            // Perceptual attenuation: eccentricity (fixed foveation) + motion masking + distance fog
            const float fog_frac = std::clamp(dist / std::max(m_lod_config.max_draw_distance, 1.0f), 0.0f, 1.0f);
            const float perceptual_divisor =
                (1.0f + m_lod_config.eccentricity_weight * ndc_r2) *
                (1.0f + m_lod_config.velocity_weight * std::min(screen_vel_px, 120.0f)) *
                (1.0f + m_lod_config.fog_weight * fog_frac * fog_frac);
            const float perceptual_mult = obj->lod_importance() / perceptual_divisor;

            // Choose coarsest LoD whose perceptual screen-space error stays below eff_threshold
            std::size_t chosen_lod = 0;
            float next_lod_err_px = 0.0f;
            for (std::size_t k = 1; k < lod_count; ++k)
            {
                const float world_err = mesh->lod_error(k) * max_scale;
                const float err_px = (world_err * proj_scale / dist) * perceptual_mult;
                if (err_px <= eff_threshold)
                {
                    chosen_lod = k;
                }
                else
                {
                    next_lod_err_px = err_px;
                    break;
                }
            }

            // Dithered cross-fade when near the transition into chosen_lod + 1
            if (chosen_lod + 1 < lod_count && next_lod_err_px > 0.0f)
            {
                const float band_hi = eff_threshold * (1.0f + m_lod_config.transition_band);
                if (next_lod_err_px < band_hi)
                {
                    const float alpha = std::clamp(
                        (band_hi - next_lod_err_px) / std::max(band_hi - eff_threshold, 1e-4f),
                        0.02f, 0.98f
                    );
                    out_draws.push_back(VisibleDrawItem{ obj, chosen_lod,      alpha });
                    out_draws.push_back(VisibleDrawItem{ obj, chosen_lod + 1, -alpha });
                    return;
                }
            }

            out_draws.push_back(VisibleDrawItem{ obj, chosen_lod, 0.0f });
        };

        // 1. 3-state Frustum + distance + SpatialMask culling on the shared Scene TLAS
        scenes.physics().tlas().query_frustum(
            frustum, cam_pos, m_lod_config.max_draw_distance,
            [&](std::int32_t, void* user_data, const AABB&) {
                evaluate_object(static_cast<SceneObject*>(user_data));
            },
            SpatialMask::Renderable
        );

        // 2. Infinite plane meshes (unbounded in TLAS, always evaluated directly)
        for (const auto& obj : active_scene->objects())
        {
            if (obj && obj->physics().collider == ColliderShape::Plane)
            {
                evaluate_object(obj.get());
            }
        }
    }

    struct alignas(16) ComputePushConstants
    {
        Matrix4x4 inv_view_proj = Matrix4x4::identity();
        Vector<float, 4> params{ 0.01f, 10000.0f, 0.0f, 0.0f };
        uint32_t depth_tex = INVALID_TEXTURE_ID;
        uint32_t triangle_count = 0;
        uint32_t tlas_node_count = 0;
        uint32_t instance_count = 0;
    };

    struct ComputeSetCache
    {
        vk::raii::DescriptorSet set = nullptr;
        vk::Buffer bound_tri_ssbo = nullptr;
        vk::ImageView bound_view = nullptr;
        vk::Buffer bound_blas_ssbo = nullptr;
        vk::Buffer bound_tlas_ssbo = nullptr;
        vk::Buffer bound_inst_ssbo = nullptr;
    };

    const Mantle* m_mantle = nullptr;
    std::vector<Stratum> m_strata;
    int m_target_fps = 0;
    vk::raii::DescriptorPool m_descriptor_pool = nullptr;
    std::unordered_map<std::string, std::vector<vk::raii::DescriptorSet>> m_scene_sets;
    std::unordered_map<const MaterialAsset*, vk::raii::DescriptorSet> m_material_sets;
    std::unordered_map<std::string, std::vector<ComputeSetCache>> m_compute_sets;

    auto ensure_scene_set(const std::string& shard_name, const Shard& shard, uint32_t frame_idx) -> vk::DescriptorSet
    {
        if (shard.set0_binding_count() == 0) return nullptr;
        auto& sets = m_scene_sets[shard_name];
        const uint32_t count = resources.frames_in_flight();
        if (sets.size() < count)
        {
            sets.reserve(count);
            for (uint32_t i = static_cast<uint32_t>(sets.size()); i < count; ++i)
            {
                auto set_res = shard.make_descriptor_set(*m_mantle->device, m_descriptor_pool, 0);
                if (!set_res) return nullptr;

                auto set = std::move(set_res.inner.value());
                write_uniform_buffer(*m_mantle->device, *set, 0, scenes.camera_ubo(i));
                if (shard.set0_binding_count() > 1)
                {
                    write_uniform_buffer(*m_mantle->device, *set, 1, scenes.light_ubo(i));
                }
                sets.push_back(std::move(set));
            }
        }

        return *sets[frame_idx];
    }

    auto ensure_material_set(const MaterialAsset* mat, const Shard& shard) -> vk::DescriptorSet
    {
        if (!mat) return nullptr;
        if (auto it = m_material_sets.find(mat); it != m_material_sets.end())
        {
            return *it->second;
        }

        auto set_res = shard.make_descriptor_set(*m_mantle->device, m_descriptor_pool, 2);
        if (!set_res) return nullptr;

        auto set = std::move(set_res.inner.value());
        write_uniform_buffer(*m_mantle->device, *set, 0, mat->ubo.buffer);

        const vk::DescriptorSet handle = *set;
        m_material_sets.emplace(mat, std::move(set));
        return handle;
    }

    auto ensure_compute_set(
        const std::string& shard_name,
        const Shard& shard,
        uint32_t frame_idx,
        vk::Buffer tri_ssbo,
        vk::ImageView storage_view,
        vk::Buffer blas_ssbo,
        vk::Buffer tlas_ssbo,
        vk::Buffer inst_ssbo
    ) -> vk::DescriptorSet
    {
        if (shard.descriptor_layout_count() <= 2 || !tri_ssbo || !storage_view) return nullptr;

        auto& sets = m_compute_sets[shard_name];
        const uint32_t count = resources.frames_in_flight();
        if (sets.size() < count)
        {
            sets.resize(count);
        }

        auto& cache = sets[frame_idx];
        if (!*cache.set)
        {
            auto set_res = shard.make_descriptor_set(*m_mantle->device, m_descriptor_pool, 2);
            if (!set_res) return nullptr;
            cache.set = std::move(set_res.inner.value());
        }

        if (cache.bound_tri_ssbo != tri_ssbo)
        {
            write_storage_buffer(*m_mantle->device, *cache.set, 0, tri_ssbo);
            cache.bound_tri_ssbo = tri_ssbo;
        }
        if (cache.bound_view != storage_view)
        {
            write_storage_image(*m_mantle->device, *cache.set, 1, storage_view, vk::ImageLayout::eGeneral);
            cache.bound_view = storage_view;
        }
        if (blas_ssbo && cache.bound_blas_ssbo != blas_ssbo)
        {
            write_storage_buffer(*m_mantle->device, *cache.set, 2, blas_ssbo);
            cache.bound_blas_ssbo = blas_ssbo;
        }
        if (tlas_ssbo && cache.bound_tlas_ssbo != tlas_ssbo)
        {
            write_storage_buffer(*m_mantle->device, *cache.set, 3, tlas_ssbo);
            cache.bound_tlas_ssbo = tlas_ssbo;
        }
        if (inst_ssbo && cache.bound_inst_ssbo != inst_ssbo)
        {
            write_storage_buffer(*m_mantle->device, *cache.set, 4, inst_ssbo);
            cache.bound_inst_ssbo = inst_ssbo;
        }

        return *cache.set;
    }

    auto record_frame(const vk::raii::CommandBuffer& cmd, uint32_t image_index) -> void
    {
        const vk::Image swapchain_image = resources.swapchain_images()[image_index];
        const vk::ImageView swapchain_view = *resources.swapchain_image_views()[image_index];
        const vk::Extent2D extent = resources.swapchain_extent();

        // srcStage must match the acquire semaphore's wait stage (eColorAttachmentOutput) so the
        // layout transition is ordered after the presentation engine releases the image.
        image_barrier::transition(cmd, swapchain_image)
            .from(vk::ImageLayout::eUndefined)
            .as(vk::AccessFlagBits::eNone, vk::PipelineStageFlagBits::eColorAttachmentOutput)
            .to(vk::ImageLayout::eColorAttachmentOptimal)
            .as(vk::AccessFlagBits::eColorAttachmentWrite, vk::PipelineStageFlagBits::eColorAttachmentOutput)
            .commit();

        vk::ImageLayout depth_layout = vk::ImageLayout::eUndefined;
        bool depth_ready = false;
        uint32_t active_shadow_mask_id = INVALID_TEXTURE_ID;

        const vk::Viewport viewport{
            0.0f, 0.0f,
            static_cast<float>(extent.width), static_cast<float>(extent.height),
            0.0f, 1.0f
        };
        const vk::Rect2D scissor{ { 0, 0 }, extent };

        const uint32_t frame_idx = frames.current_frame_index();
        const Scene* active_scene = scenes.active_scene();

        Vector<float, 4> cam_pos{ 0.0f, 0.0f, 0.0f, 1.0f };
        Matrix4x4 inv_view_proj = Matrix4x4::identity();
        std::vector<VisibleDrawItem> visible_draws;
        if (active_scene)
        {
            if (const auto* cam = active_scene->active_camera())
            {
                const auto& p = cam->position();
                cam_pos = Vector<float, 4>(p.x(), p.y(), p.z(), 1.0f);
                inv_view_proj = cam->view_projection().inverse();
                collect_visible_draws(
                    active_scene,
                    cam,
                    static_cast<float>(extent.width),
                    static_cast<float>(extent.height),
                    visible_draws
                );
            }
        }

        for (const auto& stratum : m_strata)
        {
            if (!stratum.enabled) continue;

            // Dispatch any compute shards in this stratum before the render pass
            bool dispatched_compute = false;
            OffscreenTarget* compute_target = nullptr;
            bool synced_triangles = false;

            for (const auto& shard_entry : stratum.shards)
            {
                if (!shard_entry.enabled) continue;

                auto shard_res = shaders.compute_shard(*m_mantle->device, shard_entry.name);
                if (!shard_res) continue;

                Shard* shard = shard_res.inner.value();
                if (!shard || shard->type() != ShardType::Compute || !shard->is_renderable()) continue;

                if (!stratum.is_swapchain_target && !compute_target)
                {
                    const vk::Format col_fmt = stratum.color_attachments.empty() ? DEFAULT_COLOR_FORMAT : stratum.color_attachments[0].format;
                    auto off_res = resources.ensure_offscreen_target(stratum.target, col_fmt, stratum.depth_attachment.format);
                    if (!off_res) continue;
                    compute_target = off_res.inner.value();

                    const vk::AccessFlags src_access = (compute_target->current_layout == vk::ImageLayout::eUndefined)
                        ? vk::AccessFlagBits::eNone
                        : vk::AccessFlagBits::eShaderRead;
                    const vk::PipelineStageFlags src_stage = (compute_target->current_layout == vk::ImageLayout::eUndefined)
                        ? vk::PipelineStageFlagBits::eTopOfPipe
                        : vk::PipelineStageFlagBits::eFragmentShader;

                    image_barrier::transition(cmd, compute_target->color_image.image)
                        .from(compute_target->current_layout)
                        .as(src_access, src_stage)
                        .to(vk::ImageLayout::eGeneral)
                        .as(vk::AccessFlagBits::eShaderWrite, vk::PipelineStageFlagBits::eComputeShader)
                        .commit();
                    compute_target->current_layout = vk::ImageLayout::eGeneral;
                }

                if (!synced_triangles && shard->descriptor_layout_count() > 2)
                {
                    scenes.sync_triangle_buffer(frame_idx);
                    synced_triangles = true;
                }

                shard->bind_into(cmd);
                if (shard->descriptor_layout_count() > 0 && shard->set0_binding_count() > 0)
                {
                    if (const vk::DescriptorSet set0 = ensure_scene_set(shard_entry.name, *shard, frame_idx))
                    {
                        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, shard->layout_handle(), 0, set0, nullptr);
                    }
                }
                if (shard->uses_bindless() && shard->descriptor_layout_count() > 1)
                {
                    cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, shard->layout_handle(), 1, *resources.bindless_set(), nullptr);
                }
                if (shard->descriptor_layout_count() > 2 && compute_target)
                {
                    const vk::DescriptorSet set2 = ensure_compute_set(
                        shard_entry.name,
                        *shard,
                        frame_idx,
                        scenes.triangle_buffer(frame_idx),
                        *compute_target->color_view,
                        scenes.blas_node_buffer(),
                        scenes.tlas_node_buffer(frame_idx),
                        scenes.instance_buffer(frame_idx)
                    );
                    if (set2)
                    {
                        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, shard->layout_handle(), 2, set2, nullptr);
                    }
                }

                if (shard->push_constant_size() > 0)
                {
                    ComputePushConstants cpc{};
                    cpc.inv_view_proj = inv_view_proj;
                    cpc.params = Vector<float, 4>(0.01f, 10000.0f, 0.0f, 0.0f);
                    cpc.depth_tex = depth_ready ? resources.depth_bindless_id() : INVALID_TEXTURE_ID;
                    cpc.triangle_count = scenes.triangle_count();
                    cpc.tlas_node_count = scenes.tlas_node_count();
                    cpc.instance_count = scenes.instance_count();
                    const uint32_t pc_size = std::min<uint32_t>(shard->push_constant_size(), sizeof(ComputePushConstants));
                    cmd.pushConstants(
                        shard->layout_handle(),
                        shard->push_constant_stages(),
                        0,
                        vk::ArrayProxy<const std::byte>(pc_size, reinterpret_cast<const std::byte*>(&cpc))
                    );
                }

                uint32_t gx = shard_entry.dispatch.x;
                uint32_t gy = shard_entry.dispatch.y;
                uint32_t gz = shard_entry.dispatch.z;
                if (gx == 1 && gy == 1 && gz == 1 && compute_target)
                {
                    gx = (extent.width + 15) / 16;
                    gy = (extent.height + 15) / 16;
                    gz = 1;
                }

                cmd.dispatch(gx, gy, gz);
                dispatched_compute = true;

                if (shard_entry.name == "rt_shadows" && compute_target)
                {
                    active_shadow_mask_id = compute_target->bindless_id;
                }
            }

            if (dispatched_compute)
            {
                if (compute_target && compute_target->current_layout == vk::ImageLayout::eGeneral)
                {
                    image_barrier::transition(cmd, compute_target->color_image.image)
                        .from(vk::ImageLayout::eGeneral)
                        .as(vk::AccessFlagBits::eShaderWrite, vk::PipelineStageFlagBits::eComputeShader)
                        .to(vk::ImageLayout::eShaderReadOnlyOptimal)
                        .as(vk::AccessFlagBits::eShaderRead, vk::PipelineStageFlagBits::eFragmentShader)
                        .commit();
                    compute_target->current_layout = vk::ImageLayout::eShaderReadOnlyOptimal;
                }
                else
                {
                    memory_barrier::sync(cmd)
                        .from(vk::AccessFlagBits::eShaderWrite, vk::PipelineStageFlagBits::eComputeShader)
                        .to(vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eVertexAttributeRead,
                            vk::PipelineStageFlagBits::eVertexInput | vk::PipelineStageFlagBits::eVertexShader | vk::PipelineStageFlagBits::eFragmentShader)
                        .commit();
                }
            }

            // Collect renderable graphics shards for this stratum
            std::vector<std::pair<const StratumShard*, Shard*>> graphics_shards;
            for (const auto& shard_entry : stratum.shards)
            {
                if (!shard_entry.enabled) continue;
                auto shard_res = shaders.shard(
                    *m_mantle->device,
                    shard_entry.name,
                    stratum.color_attachments,
                    stratum.depth_attachment,
                    stratum.options
                );
                if (!shard_res) continue;

                Shard* shard = shard_res.inner.value();
                if (!shard || shard->type() != ShardType::Graphics || !shard->is_renderable()) continue;
                graphics_shards.emplace_back(&shard_entry, shard);
            }

            // Skip starting an empty graphics pass for compute-only strata
            if (dispatched_compute && graphics_shards.empty()) continue;
            if (!stratum.is_swapchain_target && graphics_shards.empty()) continue;

            vk::ImageView target_color_view = swapchain_view;
            vk::ImageView target_depth_view = resources.depth_image_view();
            OffscreenTarget* offscreen = nullptr;

            const bool has_depth = (stratum.depth_attachment.format != vk::Format::eUndefined);
            const bool is_depth_only = stratum.color_attachments.empty() && has_depth;

            if (stratum.is_swapchain_target && !has_depth && resources.depth_image() &&
                depth_layout == vk::ImageLayout::eDepthStencilAttachmentOptimal)
            {
                image_barrier::transition(cmd, resources.depth_image())
                    .with({ .aspect = vk::ImageAspectFlagBits::eDepth })
                    .from(vk::ImageLayout::eDepthStencilAttachmentOptimal)
                    .as(vk::AccessFlagBits::eDepthStencilAttachmentWrite, vk::PipelineStageFlagBits::eLateFragmentTests)
                    .to(vk::ImageLayout::eDepthStencilReadOnlyOptimal)
                    .as(vk::AccessFlagBits::eShaderRead, vk::PipelineStageFlagBits::eFragmentShader)
                    .commit();
                depth_layout = vk::ImageLayout::eDepthStencilReadOnlyOptimal;
                depth_ready = true;
            }

            if (stratum.is_swapchain_target && has_depth && resources.depth_image() &&
                depth_layout != vk::ImageLayout::eDepthStencilAttachmentOptimal)
            {
                // The depth image is shared by all frames in flight. Its first transition this frame
                // (from eUndefined) must still wait for the previous frame's depth-test writes (WAW)
                // and its depth reads in compute/fragment shaders (WAR), which may still be in flight.
                const vk::AccessFlags src_access = (depth_layout == vk::ImageLayout::eDepthStencilReadOnlyOptimal)
                    ? vk::AccessFlagBits::eShaderRead
                    : vk::AccessFlagBits::eDepthStencilAttachmentWrite;
                const vk::PipelineStageFlags src_stage = (depth_layout == vk::ImageLayout::eDepthStencilReadOnlyOptimal)
                    ? vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eFragmentShader
                    : vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests |
                      vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eFragmentShader;

                image_barrier::transition(cmd, resources.depth_image())
                    .with({ .aspect = vk::ImageAspectFlagBits::eDepth })
                    .from(depth_layout)
                    .as(src_access, src_stage)
                    .to(vk::ImageLayout::eDepthStencilAttachmentOptimal)
                    .as(vk::AccessFlagBits::eDepthStencilAttachmentRead | vk::AccessFlagBits::eDepthStencilAttachmentWrite,
                        vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests)
                    .commit();
                
                depth_layout = vk::ImageLayout::eDepthStencilAttachmentOptimal;
            }

            if (!stratum.is_swapchain_target)
            {
                const vk::Format col_fmt = stratum.color_attachments.empty() ? DEFAULT_COLOR_FORMAT : stratum.color_attachments[0].format;
                auto off_res = resources.ensure_offscreen_target(stratum.target, col_fmt, stratum.depth_attachment.format);
                if (!off_res) continue;

                offscreen = off_res.inner.value();
                image_barrier::transition(cmd, offscreen->color_image.image)
                    .from(offscreen->current_layout)
                    .as(vk::AccessFlagBits::eShaderRead, vk::PipelineStageFlagBits::eFragmentShader)
                    .to(vk::ImageLayout::eColorAttachmentOptimal)
                    .as(vk::AccessFlagBits::eColorAttachmentWrite, vk::PipelineStageFlagBits::eColorAttachmentOutput)
                    .commit();
                
                offscreen->current_layout = vk::ImageLayout::eColorAttachmentOptimal;

                if (offscreen->depth_image.image)
                {
                    // Offscreen depth is shared across frames in flight: wait for the previous frame's
                    // depth-test writes before discarding (eUndefined) and re-clearing it.
                    image_barrier::transition(cmd, offscreen->depth_image.image)
                        .with({ .aspect = vk::ImageAspectFlagBits::eDepth })
                        .from(vk::ImageLayout::eUndefined)
                        .as(vk::AccessFlagBits::eDepthStencilAttachmentWrite,
                            vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests)
                        .to(vk::ImageLayout::eDepthStencilAttachmentOptimal)
                        .as(vk::AccessFlagBits::eDepthStencilAttachmentRead | vk::AccessFlagBits::eDepthStencilAttachmentWrite,
                            vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests)
                        .commit();
                }

                target_color_view = *offscreen->color_view;
                target_depth_view = *offscreen->depth_view;
            }

            std::vector<vk::RenderingAttachmentInfo> color_infos;
            color_infos.reserve(stratum.color_attachments.size());

            for (const auto& att : stratum.color_attachments)
            {
                vk::RenderingAttachmentInfo info{};
                info.setImageView(target_color_view);
                info.setImageLayout(att.layout);
                info.setLoadOp(att.load_op);
                info.setStoreOp(att.store_op);
                info.setClearValue(vk::ClearColorValue{ att.clear_color });
                color_infos.push_back(info);
            }

            vk::RenderingAttachmentInfo depth_info{};
            if (has_depth)
            {
                depth_info.setImageView(target_depth_view);
                depth_info.setImageLayout(stratum.depth_attachment.layout);
                depth_info.setLoadOp(stratum.depth_attachment.load_op);
                depth_info.setStoreOp(stratum.depth_attachment.store_op);
                depth_info.setClearValue(vk::ClearDepthStencilValue{ 0.0f, 0 }); // Reverse-Z clear
            }

            vk::RenderingInfo rendering_info{};
            rendering_info.setRenderArea(scissor);
            rendering_info.setLayerCount(1);
            rendering_info.setColorAttachments(color_infos);
            if (has_depth) rendering_info.setPDepthAttachment(&depth_info);

            cmd.beginRendering(rendering_info);
            cmd.setViewport(0, viewport);
            cmd.setScissor(0, scissor);

            const bool is_shadow_stratum = (stratum.name == "shadows");

            // Runtime LoD Debug View (toggle with 'L'): draws all visible geometry in 'main'
            // using lod_debug.slang colored by LoD level + IGN dither cross-fade.
            if (m_lod_debug && stratum.name == "main" && active_scene)
            {
                if (auto dbg_res = shaders.shard(
                        *m_mantle->device,
                        "lod_debug",
                        stratum.color_attachments,
                        stratum.depth_attachment,
                        stratum.options
                    ))
                {
                    Shard* dbg_shard = dbg_res.inner.value();
                    if (dbg_shard && dbg_shard->is_renderable())
                    {
                        dbg_shard->bind_into(cmd);
                        if (dbg_shard->descriptor_layout_count() > 0 && dbg_shard->set0_binding_count() > 0)
                        {
                            if (const vk::DescriptorSet set0 = ensure_scene_set("lod_debug", *dbg_shard, frame_idx))
                            {
                                cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, dbg_shard->layout_handle(), 0, set0, nullptr);
                            }
                        }
                        for (const auto& item : visible_draws)
                        {
                            if (!item.obj) continue;
                            const auto& mesh = item.obj->mesh();
                            if (!mesh || mesh->index_count == 0) continue;
                            const MeshDrawSlice slice = mesh->lod_draw_data(item.lod);
                            if (slice.index_count == 0) continue;

                            ObjectPushConstants pc{};
                            pc.model = item.obj->model_matrix();
                            pc.local_camera_pos = Vector<float, 4>(cam_pos.x(), cam_pos.y(), cam_pos.z(), static_cast<float>(item.lod));
                            pc.lod_fade = item.lod_fade;
                            const uint32_t pc_size = std::min<uint32_t>(dbg_shard->push_constant_size(), sizeof(ObjectPushConstants));
                            cmd.pushConstants(
                                dbg_shard->layout_handle(),
                                dbg_shard->push_constant_stages(),
                                0,
                                vk::ArrayProxy<const std::byte>(pc_size, reinterpret_cast<const std::byte*>(&pc))
                            );
                            const vk::DeviceSize offset = 0;
                            cmd.bindVertexBuffers(0, slice.vertex_buffer, offset);
                            cmd.bindIndexBuffer(slice.index_buffer, 0, vk::IndexType::eUint32);
                            cmd.drawIndexed(slice.index_count, 1, 0, 0, 0);
                        }
                        cmd.endRendering();
                        continue;
                    }
                }
            }

            for (const auto& [shard_entry_ptr, shard] : graphics_shards)
            {
                const auto& shard_entry = *shard_entry_ptr;
                shard->bind_into(cmd);

                if (!active_scene) continue;

                if (shard->descriptor_layout_count() > 0 && shard->set0_binding_count() > 0)
                {
                    if (const vk::DescriptorSet set0 = ensure_scene_set(shard_entry.name, *shard, frame_idx))
                    {
                        cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, shard->layout_handle(), 0, set0, nullptr);
                    }
                }
                if (shard->uses_bindless() && shard->descriptor_layout_count() > 1)
                {
                    cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, shard->layout_handle(), 1, *resources.bindless_set(), nullptr);
                }

                const uint32_t envmap_id = active_scene->envmap() ? active_scene->envmap()->bindless_id : INVALID_TEXTURE_ID;

                if (!shard->has_vertex_inputs())
                {
                    if (shard->uses_bindless() && shard->push_constant_size() > 0)
                    {
                        ObjectPushConstants pc{};
                        pc.model = inv_view_proj;
                        pc.local_camera_pos = cam_pos;
                        pc.envmap_tex = envmap_id;
                        pc.shadow_mask_tex = active_shadow_mask_id;
                        pc.depth_tex = depth_ready ? resources.depth_bindless_id() : INVALID_TEXTURE_ID;
                        const uint32_t pc_size = std::min<uint32_t>(shard->push_constant_size(), sizeof(ObjectPushConstants));
                        cmd.pushConstants(
                            shard->layout_handle(),
                            shard->push_constant_stages(),
                            0,
                            vk::ArrayProxy<const std::byte>(pc_size, reinterpret_cast<const std::byte*>(&pc))
                        );
                        cmd.draw(3, 1, 0, 0);
                    }
                    continue;
                }

                auto draw_item = [&](const SceneObject* obj, std::size_t lod_idx, float lod_fade) {
                    const bool matches = is_shadow_stratum ? obj->casts_shadows()
                                       : is_depth_only     ? true
                                                           : obj->uses_shard(shard_entry.name);
                    if (!matches || !obj->in_any_layer(stratum.layers)) return;
                    const auto& mesh = obj->mesh();
                    if (!mesh || mesh->index_count == 0) return;

                    const MeshDrawSlice slice = mesh->lod_draw_data(lod_idx);
                    if (slice.index_count == 0) return;

                    if (shard->descriptor_layout_count() > 2)
                    {
                        if (const vk::DescriptorSet set2 = ensure_material_set(obj->material().get(), *shard))
                        {
                            cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, shard->layout_handle(), 2, set2, nullptr);
                        }
                    }

                    if (shard->push_constant_size() > 0)
                    {
                        ObjectPushConstants pc{};
                        pc.model = obj->model_matrix();
                        pc.local_camera_pos = cam_pos;
                        pc.envmap_tex = envmap_id;
                        pc.shadow_mask_tex = active_shadow_mask_id;
                        pc.depth_tex = depth_ready ? resources.depth_bindless_id() : INVALID_TEXTURE_ID;
                        pc.lod_fade = lod_fade;
                        const uint32_t pc_size = std::min<uint32_t>(shard->push_constant_size(), sizeof(ObjectPushConstants));
                        cmd.pushConstants(
                            shard->layout_handle(),
                            shard->push_constant_stages(),
                            0,
                            vk::ArrayProxy<const std::byte>(pc_size, reinterpret_cast<const std::byte*>(&pc))
                        );
                    }

                    const vk::DeviceSize offset = 0;
                    cmd.bindVertexBuffers(0, slice.vertex_buffer, offset);
                    cmd.bindIndexBuffer(slice.index_buffer, 0, vk::IndexType::eUint32);
                    cmd.drawIndexed(slice.index_count, 1, 0, 0, 0);
                };

                if (is_shadow_stratum)
                {
                    for (const auto& obj : active_scene->objects())
                    {
                        if (obj) draw_item(obj.get(), 0, 0.0f);
                    }
                }
                else
                {
                    for (const auto& item : visible_draws)
                    {
                        draw_item(item.obj, item.lod, item.lod_fade);
                    }
                }
            }

            cmd.endRendering();

            if (stratum.is_swapchain_target && is_depth_only && resources.depth_image())
            {
                image_barrier::transition(cmd, resources.depth_image())
                    .with({ .aspect = vk::ImageAspectFlagBits::eDepth })
                    .from(vk::ImageLayout::eDepthStencilAttachmentOptimal)
                    .as(vk::AccessFlagBits::eDepthStencilAttachmentWrite, vk::PipelineStageFlagBits::eLateFragmentTests)
                    .to(vk::ImageLayout::eDepthStencilReadOnlyOptimal)
                    .as(vk::AccessFlagBits::eShaderRead, vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eFragmentShader)
                    .commit();
                
                depth_layout = vk::ImageLayout::eDepthStencilReadOnlyOptimal;
                depth_ready = true;
            }

            if (offscreen)
            {
                image_barrier::transition(cmd, offscreen->color_image.image)
                    .from(vk::ImageLayout::eColorAttachmentOptimal)
                    .as(vk::AccessFlagBits::eColorAttachmentWrite, vk::PipelineStageFlagBits::eColorAttachmentOutput)
                    .to(vk::ImageLayout::eShaderReadOnlyOptimal)
                    .as(vk::AccessFlagBits::eShaderRead, vk::PipelineStageFlagBits::eFragmentShader)
                    .commit();
                
                offscreen->current_layout = vk::ImageLayout::eShaderReadOnlyOptimal;
            }
        }

        image_barrier::transition(cmd, swapchain_image)
            .from(vk::ImageLayout::eColorAttachmentOptimal)
            .as(vk::AccessFlagBits::eColorAttachmentWrite, vk::PipelineStageFlagBits::eColorAttachmentOutput)
            .to(vk::ImageLayout::ePresentSrcKHR)
            .as(vk::AccessFlagBits::eNone, vk::PipelineStageFlagBits::eBottomOfPipe)
            .commit();
    }
};

EXPORT_END