module;
#include <vulkan/vulkan_raii.hpp>
#include <native/macros.h>

// =========================== //
//     SCENE - SCENE MODULE    //
// =========================== //

export module Obsidian.Scene.Scene;

import std;
import Obsidian.Core.Result;
import Obsidian.Core.Logger;
import Obsidian.Core.Config;
import Obsidian.Utils.Yaml;
import Obsidian.Magma.Vector;
import Obsidian.Magma.Matrix;
import Obsidian.Platform.Input;
import Obsidian.Engine.ResourceManager;
import Obsidian.Scene.Assets;
import Obsidian.Scene.Camera;
import Obsidian.Scene.Light;
import Obsidian.Scene.Object;
import Obsidian.Kadabra;

EXPORT(obsidian)

struct alignas(16) GPUTriangle
{
    Vector<float, 4> v0;
    Vector<float, 4> v1;
    Vector<float, 4> v2;
};

struct alignas(16) GPUBVHNode
{
    Vector<float, 3> bbox_min{ 0.0f, 0.0f, 0.0f };
    uint32_t left_or_first = 0; // Internal: left child index in u_blasNodes; Leaf: local first tri offset
    Vector<float, 3> bbox_max{ 0.0f, 0.0f, 0.0f };
    uint32_t count = 0;         // 0 = internal (right = left + 1), >0 = leaf triangle count
};

struct alignas(16) GPUTLASNode
{
    Vector<float, 3> bbox_min{ 0.0f, 0.0f, 0.0f };
    uint32_t left_or_inst = 0;  // Internal: left child index; Leaf: GPUInstance index
    Vector<float, 3> bbox_max{ 0.0f, 0.0f, 0.0f };
    uint32_t right_or_flag = 0; // 0xFFFFFFFF = leaf, otherwise right child index
};

struct alignas(16) GPUInstance
{
    Matrix4x4 inv_model = Matrix4x4::identity();
    uint32_t blas_root = 0;
    uint32_t tri_offset = 0;
    uint32_t _pad0 = 0;
    uint32_t _pad1 = 0;
};

class Scene
{
public:
    explicit Scene(std::string name) : m_name(std::move(name)) {}

    auto name() const -> const std::string& { return m_name; }
    auto objects() const -> const std::vector<std::shared_ptr<SceneObject>>& { return m_objects; }
    auto objects_mut() -> std::vector<std::shared_ptr<SceneObject>>& { return m_objects; }
    auto envmap() const -> const std::shared_ptr<TextureAsset>& { return m_envmap; }
    auto light_block() const -> const GPULightBlock& { return m_light_block; }

    auto add_object(std::shared_ptr<SceneObject> obj) -> void { m_objects.push_back(std::move(obj)); }
    auto add_camera(std::shared_ptr<Camera> cam) -> void { m_cameras.push_back(std::move(cam)); }
    auto set_envmap(std::shared_ptr<TextureAsset> env) -> void { m_envmap = std::move(env); }

    auto set_ambient_light(const AmbientLight& light) -> void { m_light_block.ambient = light; }
    auto set_directional_light(const DirectionalLight& light) -> void { m_light_block.directional = light; }

    auto add_scene_light(const SceneLight& light) -> void
    {
        if (m_light_block.active_scene_lights >= MAX_SCENE_LIGHTS)
        {
            log::warn("Scene '{}' exceeded max {} scene lights; ignoring extra light.", m_name, MAX_SCENE_LIGHTS);
            return;
        }
        m_light_block.scene_lights[m_light_block.active_scene_lights++] = light;
    }

    auto active_camera() const -> Camera*
    {
        if (m_cameras.empty()) return nullptr;
        return m_cameras[m_curr_camera_index].get();
    }

    auto cycle_camera() -> void
    {
        if (m_cameras.empty()) return;
        m_curr_camera_index = (m_curr_camera_index + 1) % m_cameras.size();
        log::info("Scene '{}': switched to camera {}/{}.", m_name, m_curr_camera_index + 1, m_cameras.size());
    }

    auto update(double dt, const InputManager& input, float aspect_width, float aspect_height) -> void
    {
        if (auto* cam = active_camera())
        {
            cam->set_aspect_ratio(aspect_width, aspect_height);
            cam->update(dt, input);
        }
    }

private:
    std::string m_name;
    std::vector<std::shared_ptr<SceneObject>> m_objects;
    std::vector<std::shared_ptr<Camera>> m_cameras;
    std::size_t m_curr_camera_index = 0;
    GPULightBlock m_light_block{};
    std::shared_ptr<TextureAsset> m_envmap;
};

namespace detail
{
    auto read_vec3(const yaml::Node& node, Vector<float, 3> fallback = {}) -> Vector<float, 3>
    {
        if (node.type != yaml::NodeType::Array || node.array_val.size() < 3) return fallback;
        return Vector<float, 3>(node[0].as_float(), node[1].as_float(), node[2].as_float());
    }

    auto read_vec4(const yaml::Node& node, Vector<float, 4> fallback = { 1.0f, 1.0f, 1.0f, 1.0f }) -> Vector<float, 4>
    {
        if (node.type != yaml::NodeType::Array || node.array_val.size() < 4) return fallback;
        return Vector<float, 4>(node[0].as_float(), node[1].as_float(), node[2].as_float(), node[3].as_float());
    }

    auto read_string_array(const yaml::Node& node) -> std::vector<std::string>
    {
        std::vector<std::string> out;
        if (node.type == yaml::NodeType::Array)
        {
            for (const auto& item : node.array_val) out.push_back(item.as_string());
        }
        return out;
    }
}

class SceneManager
{
public:
    SceneManager(ResourceManager& resources, AssetManager& assets)
        : m_resources(&resources), m_assets(&assets)
    { }

    using ProgressCallback = std::function<void(uint32_t, uint32_t, std::string_view)>;

    auto initialize(ProgressCallback on_progress = {}) -> Result<void>
    {
        try
        {
            const uint32_t count = m_resources->frames_in_flight();
            m_camera_ubos.reserve(count);
            m_light_ubos.reserve(count);

            for (uint32_t i = 0; i < count; ++i)
            {
                auto cam_buf = m_resources->create_host_buffer(sizeof(CameraData), vk::BufferUsageFlagBits::eUniformBuffer);
                if (!cam_buf) return std::unexpected(cam_buf.error());
                m_camera_ubos.push_back(std::move(cam_buf.inner.value()));

                auto light_buf = m_resources->create_host_buffer(sizeof(GPULightBlock), vk::BufferUsageFlagBits::eUniformBuffer);
                if (!light_buf) return std::unexpected(light_buf.error());
                m_light_ubos.push_back(std::move(light_buf.inner.value()));
            }
        }
        catch (const std::exception& e)
        {
            return std::unexpected(std::format("Failed to create scene UBOs: {}", e.what()));
        }

        const auto scene_names = Config::get<std::vector<std::string>>("scenes").unwrap_or({});
        const uint32_t total_scenes = static_cast<uint32_t>(scene_names.size());
        for (uint32_t i = 0; i < total_scenes; ++i)
        {
            const auto& scene_name = scene_names[i];
            if (on_progress) on_progress(i + 1, total_scenes, scene_name);

            auto load_res = load_scene_yaml(scene_name, [&](std::string_view item) {
                if (on_progress) on_progress(i + 1, total_scenes, item);
            });
            if (!load_res)
            {
                log::warn("Failed to load scene '{}': {}", scene_name, load_res.error());
            }
        }

        if (m_scenes.empty())
        {
            log::warn("No scenes loaded from config; creating empty fallback scene.");
            auto fallback = std::make_shared<Scene>("default");
            fallback->add_camera(std::make_shared<UserCamera>(Vector<float, 3>(0.0f, 1.0f, 5.0f)));
            m_scene_order.push_back("default");
            m_scenes["default"] = fallback;
        }

        m_active_index = 0;
        log::info("Loaded {} scene(s); active scene: '{}'.", m_scenes.size(), active_scene()->name());
        return {};
    }

    auto active_scene() const -> Scene*
    {
        if (m_scene_order.empty()) return nullptr;
        return m_scenes.at(m_scene_order[m_active_index]).get();
    }

    auto next_scene() -> void
    {
        if (m_scene_order.size() <= 1) return;
        m_active_index = (m_active_index + 1) % m_scene_order.size();
        log::info("Rotated to scene '{}'.", active_scene()->name());
    }

    auto switch_to(std::string_view name) -> bool
    {
        for (std::size_t i = 0; i < m_scene_order.size(); ++i)
        {
            if (m_scene_order[i] == name)
            {
                m_active_index = i;
                log::info("Switched to scene '{}'.", name);
                return true;
            }
        }
        return false;
    }

    auto update(uint32_t frame_index, double dt, const InputManager& input, float width, float height) -> void
    {
        auto* scene = active_scene();
        if (!scene) return;

        m_physics.step(dt, scene->objects_mut());
        scene->update(dt, input, width, height);

        CameraData cam_data{};
        if (const auto* cam = scene->active_camera())
        {
            cam_data.view_proj = cam->view_projection();
            const auto& p = cam->position();
            cam_data.global_camera_pos = Vector<float, 4>(p.x(), p.y(), p.z(), 1.0f);
        }
        (void)m_camera_ubos[frame_index].write(&cam_data, sizeof(CameraData));

        const auto& lights = scene->light_block();
        (void)m_light_ubos[frame_index].write(&lights, sizeof(GPULightBlock));
    }

    auto camera_ubo(uint32_t frame_index) const -> vk::Buffer { return m_camera_ubos[frame_index].buffer; }
    auto light_ubo(uint32_t frame_index) const -> vk::Buffer { return m_light_ubos[frame_index].buffer; }
    auto physics() -> kadabra::PhysicsWorld& { return m_physics; }
    auto physics() const -> const kadabra::PhysicsWorld& { return m_physics; }

    // Uploads static per-mesh BLAS buffers once per scene (with GPU instancing) and
    // rebuilds the compact per-frame GPU TLAS + Instance SSBOs for compute raytracing.
    auto sync_triangle_buffer(uint32_t frame_index) -> void
    {
        const uint32_t count = m_resources->frames_in_flight();
        if (m_tlas_ssbos.size() < count)
        {
            m_tlas_ssbos.resize(count);
            m_tlas_capacities.resize(count, 0);
            m_instance_ssbos.resize(count);
            m_instance_capacities.resize(count, 0);
        }

        const Scene* scene = active_scene();
        if (!scene) return;

        // 1. Upload deduplicated local-space BLAS triangles + BVH2 nodes once per scene
        if (m_rt_static_scene != scene)
        {
            m_rt_static_scene = scene;
            m_mesh_blas_offsets.clear();
            m_triangle_scratch.clear();
            m_blas_node_scratch.clear();

            for (const auto& obj : scene->objects())
            {
                if (!obj || !obj->casts_shadows()) continue;
                const auto& mesh = obj->mesh();
                if (!mesh || !mesh->blas || mesh->blas->empty() || mesh->data.indices.size() < 3) continue;
                if (m_mesh_blas_offsets.contains(mesh.get())) continue;

                const uint32_t tri_offset = static_cast<uint32_t>(m_triangle_scratch.size());
                const uint32_t blas_root = static_cast<uint32_t>(m_blas_node_scratch.size());
                m_mesh_blas_offsets[mesh.get()] = MeshBLASOffset{ blas_root, tri_offset };

                // Pack local-space triangles in BLAS leaf order
                const auto& verts = mesh->data.vertices;
                const auto& idx = mesh->data.indices;
                for (uint32_t tri_idx : mesh->blas->triangle_indices())
                {
                    const std::size_t base = static_cast<std::size_t>(tri_idx) * 3;
                    const auto& p0 = verts[idx[base + 0]].pos;
                    const auto& p1 = verts[idx[base + 1]].pos;
                    const auto& p2 = verts[idx[base + 2]].pos;
                    m_triangle_scratch.push_back(GPUTriangle{
                        .v0 = Vector<float, 4>(p0.x(), p0.y(), p0.z(), 1.0f),
                        .v1 = Vector<float, 4>(p1.x(), p1.y(), p1.z(), 1.0f),
                        .v2 = Vector<float, 4>(p2.x(), p2.y(), p2.z(), 1.0f)
                    });
                }

                // Pack flat BVH2 nodes with internal child indices offset by blas_root
                for (const auto& n : mesh->blas->bvh2_nodes())
                {
                    GPUBVHNode gn{};
                    gn.bbox_min = n.bbox.min;
                    gn.bbox_max = n.bbox.max;
                    gn.count = n.primitives;
                    gn.left_or_first = n.is_leaf() ? n.index : (blas_root + n.index);
                    m_blas_node_scratch.push_back(gn);
                }
            }

            m_triangle_count = static_cast<uint32_t>(m_triangle_scratch.size());
            const std::size_t tri_req = std::max<std::size_t>(m_triangle_scratch.size(), 1);
            if (auto buf = m_resources->create_host_buffer(tri_req * sizeof(GPUTriangle), vk::BufferUsageFlagBits::eStorageBuffer))
            {
                m_static_tri_ssbo = std::move(buf.inner.value());
                if (!m_triangle_scratch.empty())
                {
                    (void)m_static_tri_ssbo.write(m_triangle_scratch.data(), m_triangle_scratch.size() * sizeof(GPUTriangle));
                }
            }

            const std::size_t blas_req = std::max<std::size_t>(m_blas_node_scratch.size(), 1);
            if (auto buf = m_resources->create_host_buffer(blas_req * sizeof(GPUBVHNode), vk::BufferUsageFlagBits::eStorageBuffer))
            {
                m_static_blas_ssbo = std::move(buf.inner.value());
                if (!m_blas_node_scratch.empty())
                {
                    (void)m_static_blas_ssbo.write(m_blas_node_scratch.data(), m_blas_node_scratch.size() * sizeof(GPUBVHNode));
                }
            }
        }

        // 2. Build compact per-frame GPU instances + flat TLAS BVH2 (root at index 0)
        m_instance_scratch.clear();
        m_tlas_scratch.clear();

        struct InstPrim { AABB box; Vector<float, 3> centroid; uint32_t inst_idx; };
        std::vector<InstPrim> prims;
        prims.reserve(scene->objects().size());

        for (const auto& obj : scene->objects())
        {
            if (!obj || !obj->casts_shadows()) continue;
            const auto& mesh = obj->mesh();
            if (!mesh) continue;
            auto it = m_mesh_blas_offsets.find(mesh.get());
            if (it == m_mesh_blas_offsets.end()) continue;

            const uint32_t inst_idx = static_cast<uint32_t>(m_instance_scratch.size());
            m_instance_scratch.push_back(GPUInstance{
                .inv_model = obj->model_matrix().inverse(),
                .blas_root = it->second.blas_root,
                .tri_offset = it->second.tri_offset
            });
            const AABB wb = obj->world_bounds();
            prims.push_back(InstPrim{ wb, wb.center(), inst_idx });
        }

        if (!prims.empty())
        {
            m_tlas_scratch.reserve(prims.size() * 2);
            auto build_tlas = [&](auto&& self, std::size_t begin, std::size_t end) -> uint32_t {
                const uint32_t node_idx = static_cast<uint32_t>(m_tlas_scratch.size());
                m_tlas_scratch.push_back(GPUTLASNode{});

                AABB box = prims[begin].box;
                Vector<float, 3> cmin = prims[begin].centroid;
                Vector<float, 3> cmax = cmin;
                for (std::size_t i = begin + 1; i < end; ++i)
                {
                    box = box.merge(prims[i].box);
                    cmin = Vector<float, 3>::min(cmin, prims[i].centroid);
                    cmax = Vector<float, 3>::max(cmax, prims[i].centroid);
                }

                if (end - begin == 1)
                {
                    m_tlas_scratch[node_idx] = GPUTLASNode{
                        .bbox_min = box.min,
                        .left_or_inst = prims[begin].inst_idx,
                        .bbox_max = box.max,
                        .right_or_flag = 0xFFFFFFFFu
                    };
                    return node_idx;
                }

                const Vector<float, 3> ext = cmax - cmin;
                int axis = 0;
                if (ext.y() > ext.x()) axis = 1;
                if (ext.z() > ext[axis]) axis = 2;

                const std::size_t mid = begin + (end - begin) / 2;
                std::nth_element(prims.begin() + begin, prims.begin() + mid, prims.begin() + end,
                    [axis](const InstPrim& a, const InstPrim& b) {
                        return a.centroid[axis] < b.centroid[axis];
                    });

                const uint32_t left = self(self, begin, mid);
                const uint32_t right = self(self, mid, end);
                m_tlas_scratch[node_idx] = GPUTLASNode{
                    .bbox_min = box.min,
                    .left_or_inst = left,
                    .bbox_max = box.max,
                    .right_or_flag = right
                };
                return node_idx;
            };
            build_tlas(build_tlas, 0, prims.size());
        }

        m_tlas_node_count = static_cast<uint32_t>(m_tlas_scratch.size());
        m_instance_count = static_cast<uint32_t>(m_instance_scratch.size());

        auto upload_vec = [&]<typename T>(
            const std::vector<T>& data,
            std::vector<AllocatedBuffer>& bufs,
            std::vector<std::size_t>& caps
        ) {
            const std::size_t req = std::max<std::size_t>(data.size(), 1);
            if (caps[frame_index] < req || !bufs[frame_index].buffer)
            {
                const std::size_t new_cap = std::max<std::size_t>(req, caps[frame_index] * 2);
                if (auto res = m_resources->create_host_buffer(new_cap * sizeof(T), vk::BufferUsageFlagBits::eStorageBuffer))
                {
                    bufs[frame_index] = std::move(res.inner.value());
                    caps[frame_index] = new_cap;
                }
                else return;
            }
            if (!data.empty())
            {
                (void)bufs[frame_index].write(data.data(), data.size() * sizeof(T));
            }
        };

        upload_vec(m_tlas_scratch, m_tlas_ssbos, m_tlas_capacities);
        upload_vec(m_instance_scratch, m_instance_ssbos, m_instance_capacities);
    }

    auto triangle_buffer(uint32_t) const -> vk::Buffer { return m_static_tri_ssbo.buffer; }
    auto blas_node_buffer() const -> vk::Buffer { return m_static_blas_ssbo.buffer; }
    auto tlas_node_buffer(uint32_t frame_index) const -> vk::Buffer
    {
        return (frame_index < m_tlas_ssbos.size()) ? m_tlas_ssbos[frame_index].buffer : nullptr;
    }
    auto instance_buffer(uint32_t frame_index) const -> vk::Buffer
    {
        return (frame_index < m_instance_ssbos.size()) ? m_instance_ssbos[frame_index].buffer : nullptr;
    }

    auto triangle_count() const -> uint32_t { return m_triangle_count; }
    auto tlas_node_count() const -> uint32_t { return m_tlas_node_count; }
    auto instance_count() const -> uint32_t { return m_instance_count; }

private:
    ResourceManager* m_resources = nullptr;
    AssetManager* m_assets = nullptr;

    std::unordered_map<std::string, std::shared_ptr<Scene>> m_scenes;
    std::vector<std::string> m_scene_order;
    std::size_t m_active_index = 0;

    std::vector<AllocatedBuffer> m_camera_ubos;
    std::vector<AllocatedBuffer> m_light_ubos;
    struct MeshBLASOffset
    {
        uint32_t blas_root = 0;
        uint32_t tri_offset = 0;
    };

    const Scene* m_rt_static_scene = nullptr;
    std::unordered_map<const MeshAsset*, MeshBLASOffset> m_mesh_blas_offsets;
    AllocatedBuffer m_static_tri_ssbo;
    AllocatedBuffer m_static_blas_ssbo;
    std::vector<AllocatedBuffer> m_tlas_ssbos;
    std::vector<std::size_t> m_tlas_capacities;
    std::vector<AllocatedBuffer> m_instance_ssbos;
    std::vector<std::size_t> m_instance_capacities;
    std::vector<GPUTriangle> m_triangle_scratch;
    std::vector<GPUBVHNode> m_blas_node_scratch;
    std::vector<GPUTLASNode> m_tlas_scratch;
    std::vector<GPUInstance> m_instance_scratch;
    uint32_t m_triangle_count = 0;
    uint32_t m_tlas_node_count = 0;
    uint32_t m_instance_count = 0;
    kadabra::PhysicsWorld m_physics;

    auto load_scene_yaml(std::string_view scene_name, const std::function<void(std::string_view)>& on_item = {}) -> Result<void>
    {
        const std::string path = std::format("./resources/scenes/{}.yaml", scene_name);
        auto parse_res = yaml::parse_file(path);
        if (!parse_res) return std::unexpected(parse_res.error());

        const auto& root = parse_res.inner.value();
        auto scene = std::make_shared<Scene>(std::string(scene_name));
        const std::string default_shard = root.has("default_shard") ? root["default_shard"].as_string() : "ggx";

        if (root.has("envmap"))
        {
            const auto env_path = root["envmap"].as_string();
            if (!env_path.empty())
            {
                if (on_item) on_item("envmap");
                auto tex_res = m_assets->add_texture(std::format("{}_envmap", scene_name), env_path);
                if (tex_res) scene->set_envmap(tex_res.inner.value());
                else log::warn("Scene '{}' envmap load failed: {}", scene_name, tex_res.error());
            }
        }

        if (root.has("cameras") && root["cameras"].type == yaml::NodeType::Array)
        {
            for (const auto& cam : root["cameras"].array_val)
            {
                const auto ctype = cam["type"].as_string();
                std::shared_ptr<Camera> created;
                if (ctype == "user")
                {
                    created = std::make_shared<UserCamera>(detail::read_vec3(cam["position"]));
                    if (cam.has("target")) created->look_at(detail::read_vec3(cam["target"]));
                }
                else if (ctype == "static")
                {
                    created = std::make_shared<StaticCamera>(
                        detail::read_vec3(cam["position"]),
                        detail::read_vec3(cam["target"])
                    );
                }
                else if (ctype == "arcball")
                {
                    created = std::make_shared<ArcballCamera>(
                        detail::read_vec3(cam["position"], { 5.0f, 0.0f, 0.0f }),
                        detail::read_vec3(cam["target"])
                    );
                }
                if (created)
                {
                    if (cam.has("fov")) created->set_fov(cam["fov"].as_float());
                    scene->add_camera(std::move(created));
                }
            }
        }

        if (root.has("materials") && root["materials"].type == yaml::NodeType::Array)
        {
            for (const auto& mat_node : root["materials"].array_val)
            {
                auto mat = std::make_shared<MaterialAsset>();
                mat->name = mat_node["name"].as_string();
                if (on_item && !mat->name.empty()) on_item(mat->name);
                mat->base_color = mat_node.has("color")
                    ? detail::read_vec4(mat_node["color"])
                    : detail::read_vec4(mat_node["base_color"]);
                mat->metallic = mat_node.has("metallic") ? mat_node["metallic"].as_float() : 0.0f;
                mat->roughness = mat_node.has("roughness") ? mat_node["roughness"].as_float() : 1.0f;

                if (mat_node.has("textures"))
                {
                    const auto& texs = mat_node["textures"];
                    auto load_map = [&](std::string_view slot) -> std::shared_ptr<TextureAsset> {
                        if (!texs.has(slot)) return nullptr;
                        const auto p = texs[slot].as_string();
                        auto res = m_assets->add_texture(p, p);
                        if (!res) { log::warn("Texture '{}' failed: {}", p, res.error()); return nullptr; }
                        return res.inner.value();
                    };
                    mat->albedo_map = load_map("albedo");
                    mat->normal_map = load_map("normal");
                    mat->roughness_map = load_map("roughness");
                    mat->ao_map = load_map("ao");
                    mat->height_map = load_map("height");
                }

                if (auto mat_res = m_assets->add_material(mat); !mat_res)
                {
                    log::warn("Failed to upload material '{}': {}", mat->name, mat_res.error());
                }
            }
        }

        if (root.has("objects") && root["objects"].type == yaml::NodeType::Array)
        {
            for (const auto& node : root["objects"].array_val)
            {
                const auto obj_name = node["name"].as_string();
                if (on_item && !obj_name.empty()) on_item(obj_name);
                const auto mesh_file = node["mesh"].as_string();
                const auto mat_name = node["material"].as_string();

                std::vector<std::string> shards;
                if (node.has("shards")) shards = detail::read_string_array(node["shards"]);
                else if (node.has("shard")) shards = { node["shard"].as_string() };
                else shards = { default_shard };

                const auto layers = detail::read_string_array(node["layers"]);
                const bool casts_shadows = node.has("casts_shadows") ? node["casts_shadows"].as_bool() : true;

                auto mesh_res = m_assets->add_mesh(mesh_file, mesh_file);
                if (!mesh_res)
                {
                    log::warn("Skipping object '{}': {}", obj_name, mesh_res.error());
                    continue;
                }

                auto mat = m_assets->material(mat_name);
                auto obj = std::make_shared<SceneObject>(obj_name, mesh_res.inner.value(), std::move(mat), std::move(shards), layers, casts_shadows);
                if (node.has("position")) obj->set_position(detail::read_vec3(node["position"]));
                if (node.has("rotate")) obj->set_rotation_degrees(detail::read_vec3(node["rotate"]));
                if (node.has("scale")) obj->set_scale(detail::read_vec3(node["scale"], { 1.0f, 1.0f, 1.0f }));

                if (node.has("physics"))
                {
                    const auto& phys = node["physics"];
                    auto& body = obj->physics();
                    body.affected_by_gravity = phys.has("gravity") ? phys["gravity"].as_bool() : false;
                    body.affected_by_collisions = phys.has("collisions") ? phys["collisions"].as_bool() : false;

                    if (phys.has("type"))
                    {
                        const auto t = phys["type"].as_string();
                        body.type = (t == "dynamic")   ? BodyType::Dynamic
                                  : (t == "kinematic") ? BodyType::Kinematic
                                  : BodyType::Static;
                    }
                    else
                    {
                        // Backwards-compatible default: gravity-enabled bodies are dynamic
                        body.type = body.affected_by_gravity ? BodyType::Dynamic : BodyType::Static;
                    }

                    if (phys.has("mass")) body.mass = phys["mass"].as_float();
                    if (phys.has("restitution")) body.restitution = phys["restitution"].as_float();
                    if (phys.has("friction")) body.friction = phys["friction"].as_float();
                    if (phys.has("linear_damping")) body.linear_damping = phys["linear_damping"].as_float();
                    if (phys.has("angular_damping")) body.angular_damping = phys["angular_damping"].as_float();
                    if (phys.has("ccd")) body.enable_ccd = phys["ccd"].as_bool();
                    if (phys.has("can_sleep")) body.can_sleep = phys["can_sleep"].as_bool();

                    if (phys.has("collider"))
                    {
                        const auto c = phys["collider"].as_string();
                        body.collider = (c == "sphere")                  ? ColliderShape::Sphere
                                      : (c == "capsule" || c == "pill")  ? ColliderShape::Capsule
                                      : (c == "plane")                   ? ColliderShape::Plane
                                      : (c == "obb")                     ? ColliderShape::OBB
                                      : (c == "convex" || c == "hull")   ? ColliderShape::ConvexHull
                                      : (c == "mesh" || c == "trimesh")  ? ColliderShape::TriangleMesh
                                      : (c == "sdf")                     ? ColliderShape::SDF
                                      : ColliderShape::AABB;
                    }
                    else
                    {
                        body.collider = (mesh_file == "OBSIDIAN_SPHERE") ? ColliderShape::Sphere
                                      : (mesh_file == "OBSIDIAN_PLANE")  ? ColliderShape::Plane
                                      : ColliderShape::AABB;
                    }
                    body.inertia_dirty = true;
                }

                scene->add_object(std::move(obj));
            }
        }

        if (root.has("lights") && root["lights"].type == yaml::NodeType::Array)
        {
            constexpr float deg_to_rad = 3.14159265358979323846f / 180.0f;

            for (const auto& lnode : root["lights"].array_val)
            {
                const auto ltype = lnode["type"].as_string();
                const auto color = detail::read_vec3(lnode["color"], { 1.0f, 1.0f, 1.0f });
                const float intensity = lnode.has("intensity") ? lnode["intensity"].as_float() : 1.0f;

                if (ltype == "ambient")
                {
                    scene->set_ambient_light(AmbientLight{ color, intensity });
                }
                else if (ltype == "directional")
                {
                    scene->set_directional_light(DirectionalLight{
                        color, intensity, detail::read_vec3(lnode["direction"], { 0.0f, -1.0f, 0.0f })
                    });
                }
                else if (ltype == "point" || ltype == "spot" || ltype == "cone" || ltype == "area")
                {
                    SceneLight sl{};
                    sl.color = color;
                    sl.intensity = intensity;
                    sl.position = detail::read_vec3(lnode["position"]);
                    sl.direction = detail::read_vec3(lnode["direction"], { 0.0f, -1.0f, 0.0f });
                    sl.radius = lnode.has("radius") ? lnode["radius"].as_float() : 10.0f;
                    sl.inner_cutoff = lnode.has("inner_angle")
                        ? std::cos(lnode["inner_angle"].as_float() * deg_to_rad)
                        : (lnode.has("inner_cutoff") ? lnode["inner_cutoff"].as_float() : 0.94f);
                    sl.outer_cutoff = lnode.has("outer_angle")
                        ? std::cos(lnode["outer_angle"].as_float() * deg_to_rad)
                        : (lnode.has("outer_cutoff") ? lnode["outer_cutoff"].as_float() : 0.82f);
                    sl.falloff = lnode.has("falloff") ? lnode["falloff"].as_float() : 1.0f;

                    if (ltype == "spot" || ltype == "cone")
                    {
                        sl.light_type = static_cast<std::uint32_t>(SceneLightType::Spot);
                    }
                    else if (ltype == "area")
                    {
                        const auto shape = lnode.has("shape") ? lnode["shape"].as_string() : "quad";
                        sl.light_type = static_cast<std::uint32_t>(
                            shape == "triangle" ? SceneLightType::AreaTriangle : SceneLightType::AreaQuad
                        );
                        if (lnode.has("v0")) sl.position = detail::read_vec3(lnode["v0"]);
                        if (lnode.has("v1") && lnode.has("v2"))
                        {
                            sl.edge1 = detail::read_vec3(lnode["v1"]) - sl.position;
                            sl.edge2 = detail::read_vec3(lnode["v2"]) - sl.position;
                        }
                        else
                        {
                            sl.edge1 = detail::read_vec3(lnode["edge1"], { 2.0f, 0.0f, 0.0f });
                            sl.edge2 = detail::read_vec3(lnode["edge2"], { 0.0f, 2.0f, 0.0f });
                        }
                    }
                    else
                    {
                        sl.light_type = static_cast<std::uint32_t>(SceneLightType::Point);
                    }

                    scene->add_scene_light(sl);
                }
            }
        }

        const std::string key(scene_name);
        m_scene_order.push_back(key);
        m_scenes[key] = std::move(scene);
        return {};
    }
};

EXPORT_END
