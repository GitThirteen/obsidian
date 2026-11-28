module;
#include <native/macros.h>

// =========================== //
//    SCENE - OBJECT MODULE    //
// =========================== //

export module Obsidian.Scene.Object;

import std;
import Obsidian.Magma.Vector;
import Obsidian.Magma.Matrix;
import Obsidian.Magma.Rotation;
import Obsidian.Magma.Transform;
import Obsidian.Magma.Geometry;
import Obsidian.Magma.BVH;
import Obsidian.Scene.Assets;

EXPORT(obsidian)

enum class BodyType
{
    Static,
    Kinematic,
    Dynamic
};

enum class ColliderShape
{
    AABB,
    OBB,
    Sphere,
    Capsule,
    Plane,
    ConvexHull,
    TriangleMesh,
    SDF
};

struct Capsule
{
    Vector<float, 3> a;
    Vector<float, 3> b;
    float radius = 0.5f;
};

struct OBB
{
    Vector<float, 3> center{ 0.0f, 0.0f, 0.0f };
    Vector<float, 3> axes[3]{
        Vector<float, 3>(1.0f, 0.0f, 0.0f),
        Vector<float, 3>(0.0f, 1.0f, 0.0f),
        Vector<float, 3>(0.0f, 0.0f, 1.0f)
    };
    Vector<float, 3> half_extents{ 0.5f, 0.5f, 0.5f };
};

struct SDFCollider
{
    // Evaluates signed distance in the object's local space (< 0 inside, > 0 outside)
    std::function<float(const Vector<float, 3>&)> eval_local;
    float gradient_eps = 1e-3f;
};

struct PhysicsBody
{
    BodyType type = BodyType::Static;
    bool affected_by_gravity = false;
    bool affected_by_collisions = false;
    ColliderShape collider = ColliderShape::AABB;

    Vector<float, 3> velocity{ 0.0f, 0.0f, 0.0f };
    Vector<float, 3> angular_velocity{ 0.0f, 0.0f, 0.0f };
    Vector<float, 3> force_accum{ 0.0f, 0.0f, 0.0f };
    Vector<float, 3> torque_accum{ 0.0f, 0.0f, 0.0f };

    float mass = 1.0f;
    float restitution = 0.25f;
    float friction = 0.5f;
    float linear_damping = 0.02f;
    float angular_damping = 0.04f;

    bool enable_ccd = false;
    bool can_sleep = true;
    bool sleeping = false;
    float sleep_timer = 0.0f;

    Vector<float, 3> local_inv_inertia_diag{ 0.0f, 0.0f, 0.0f };
    bool inertia_dirty = true;

    // Previous substep transform for CCD and render interpolation
    Vector<float, 3> prev_position{ 0.0f, 0.0f, 0.0f };
    Quaternion prev_rotation{};
    bool prev_initialized = false;

    std::shared_ptr<SDFCollider> sdf;

    auto is_dynamic() const -> bool { return type == BodyType::Dynamic && mass > 0.0f; }
    auto is_kinematic() const -> bool { return type == BodyType::Kinematic; }
    auto is_static() const -> bool { return type == BodyType::Static; }

    auto inv_mass() const -> float
    {
        return is_dynamic() ? (1.0f / mass) : 0.0f;
    }

    auto wake() -> void
    {
        sleeping = false;
        sleep_timer = 0.0f;
    }

    auto apply_force(const Vector<float, 3>& force) -> void
    {
        if (!is_dynamic()) return;
        force_accum += force;
        wake();
    }

    auto apply_torque(const Vector<float, 3>& torque) -> void
    {
        if (!is_dynamic()) return;
        torque_accum += torque;
        wake();
    }

    auto apply_impulse(const Vector<float, 3>& impulse, const Vector<float, 3>& rel_pos, const Matrix3x3& inv_inertia_world) -> void
    {
        if (!is_dynamic()) return;
        velocity += impulse * inv_mass();
        angular_velocity += inv_inertia_world * rel_pos.cross(impulse);
        wake();
    }

    auto compute_local_inv_inertia(const Vector<float, 3>& extents) -> void
    {
        if (!is_dynamic())
        {
            local_inv_inertia_diag = Vector<float, 3>(0.0f, 0.0f, 0.0f);
            inertia_dirty = false;
            return;
        }

        const float sx = std::max(extents.x(), 1e-3f);
        const float sy = std::max(extents.y(), 1e-3f);
        const float sz = std::max(extents.z(), 1e-3f);

        float ix = 1.0f, iy = 1.0f, iz = 1.0f;
        switch (collider)
        {
        case ColliderShape::Sphere:
        {
            const float r = 0.5f * std::max({ sx, sy, sz });
            const float i_sphere = 0.4f * mass * r * r;
            ix = iy = iz = i_sphere;
            break;
        }
        case ColliderShape::Capsule:
        {
            const float r = 0.5f * std::min(sx, sz);
            const float h = std::max(0.0f, sy - 2.0f * r);
            // Solid cylinder + two hemisphere caps along local Y
            const float vol_cyl = 3.14159265f * r * r * h;
            const float vol_sph = (4.0f / 3.0f) * 3.14159265f * r * r * r;
            const float total_vol = std::max(vol_cyl + vol_sph, 1e-6f);
            const float m_cyl = mass * (vol_cyl / total_vol);
            const float m_sph = mass * (vol_sph / total_vol);
            iy = 0.5f * m_cyl * r * r + 0.4f * m_sph * r * r;
            const float i_lat = m_cyl * (h * h / 12.0f + r * r / 4.0f)
                              + m_sph * (0.4f * r * r + 0.5f * h * h + 0.375f * h * r);
            ix = iz = i_lat;
            break;
        }
        default:
        {
            // Solid box inertia tensor (AABB, OBB, ConvexHull, Mesh, SDF approximation)
            ix = (1.0f / 12.0f) * mass * (sy * sy + sz * sz);
            iy = (1.0f / 12.0f) * mass * (sx * sx + sz * sz);
            iz = (1.0f / 12.0f) * mass * (sx * sx + sy * sy);
            break;
        }
        }

        local_inv_inertia_diag = Vector<float, 3>(
            (ix > 1e-6f) ? (1.0f / ix) : 0.0f,
            (iy > 1e-6f) ? (1.0f / iy) : 0.0f,
            (iz > 1e-6f) ? (1.0f / iz) : 0.0f
        );
        inertia_dirty = false;
    }

    auto world_inv_inertia(const Quaternion& q) const -> Matrix3x3
    {
        if (!is_dynamic()) return Matrix3x3::zero();
        const Matrix3x3 r = q.to_matrix3x3();
        const Matrix3x3 d = Matrix3x3::diagonal(
            local_inv_inertia_diag.x(),
            local_inv_inertia_diag.y(),
            local_inv_inertia_diag.z()
        );
        return r * d * r.transpose();
    }
};

struct SceneObject
{
    SceneObject(
        std::string name,
        std::shared_ptr<MeshAsset> mesh,
        std::shared_ptr<MaterialAsset> material,
        std::vector<std::string> shards,
        std::vector<std::string> layers = {},
        bool casts_shadows = true
    ) :
        m_name(std::move(name)),
        m_mesh(std::move(mesh)),
        m_material(std::move(material)),
        m_shards(std::move(shards)),
        m_layers(std::move(layers)),
        m_casts_shadows(casts_shadows)
    { }

    auto set_position(const Vector<float, 3>& pos) -> void { m_transform.position = pos; m_bounds_dirty = true; }
    auto translate(const Vector<float, 3>& offset) -> void { m_transform.position += offset; m_bounds_dirty = true; }

    auto set_rotation(const Quaternion& q) -> void { m_transform.rotation = q.normalize(); m_bounds_dirty = true; }

    auto set_rotation_degrees(const Vector<float, 3>& euler_deg) -> void
    {
        m_transform.rotation = Quaternion::from_euler(EulerAngles::from_degrees(euler_deg.x(), euler_deg.y(), euler_deg.z()));
        m_bounds_dirty = true;
    }

    auto rotate_by_angular_velocity(const Vector<float, 3>& omega, float dt) -> void
    {
        const float speed = omega.length();
        if (speed <= 1e-6f) return;
        const Quaternion dq = Quaternion::from_axis_angle(omega / speed, speed * dt);
        m_transform.rotation = (dq * m_transform.rotation).normalize();
        m_bounds_dirty = true;
    }

    auto set_scale(const Vector<float, 3>& scale) -> void
    {
        m_transform.scale = scale;
        m_physics.inertia_dirty = true;
        m_bounds_dirty = true;
    }

    auto model_matrix() const -> Matrix4x4 { return m_transform.to_matrix(); }
    auto transform() const -> const magma::Transform& { return m_transform; }
    auto physics() -> PhysicsBody& { return m_physics; }
    auto physics() const -> const PhysicsBody& { return m_physics; }

    auto local_scaled_size() const -> Vector<float, 3>
    {
        if (!m_mesh) return Vector<float, 3>(std::abs(m_transform.scale.x()), std::abs(m_transform.scale.y()), std::abs(m_transform.scale.z()));
        const Vector<float, 3> s = m_mesh->local_bounds.size();
        return Vector<float, 3>(
            std::abs(s.x() * m_transform.scale.x()),
            std::abs(s.y() * m_transform.scale.y()),
            std::abs(s.z() * m_transform.scale.z())
        );
    }

    auto world_bounds() const -> AABB
    {
        if (!m_mesh) return AABB(m_transform.position, m_transform.position);
        return m_mesh->local_bounds.transform(model_matrix());
    }

    auto world_obb() const -> OBB
    {
        OBB obb;
        const Matrix3x3 rot = m_transform.rotation.to_matrix3x3();
        obb.axes[0] = rot[0];
        obb.axes[1] = rot[1];
        obb.axes[2] = rot[2];
        if (m_mesh)
        {
            const Vector<float, 3> lc = m_mesh->local_bounds.center();
            const Vector<float, 3> sc(lc.x() * m_transform.scale.x(), lc.y() * m_transform.scale.y(), lc.z() * m_transform.scale.z());
            obb.center = m_transform.position + m_transform.rotation * sc;
            obb.half_extents = local_scaled_size() * 0.5f;
        }
        else
        {
            obb.center = m_transform.position;
            obb.half_extents = Vector<float, 3>(0.5f, 0.5f, 0.5f);
        }
        return obb;
    }

    auto world_sphere() const -> Sphere
    {
        const OBB obb = world_obb();
        const float r = std::max({ obb.half_extents.x(), obb.half_extents.y(), obb.half_extents.z() });
        return Sphere(obb.center, r);
    }

    auto world_capsule() const -> Capsule
    {
        const OBB obb = world_obb();
        const float radius = std::min(obb.half_extents.x(), obb.half_extents.z());
        const float half_seg = std::max(0.0f, obb.half_extents.y() - radius);
        const Vector<float, 3> up = obb.axes[1].normalize();
        return Capsule{ obb.center - up * half_seg, obb.center + up * half_seg, radius };
    }

    auto name() const -> const std::string& { return m_name; }
    auto mesh() const -> const std::shared_ptr<MeshAsset>& { return m_mesh; }
    auto material() const -> const std::shared_ptr<MaterialAsset>& { return m_material; }
    auto shards() const -> const std::vector<std::string>& { return m_shards; }
    auto layers() const -> const std::vector<std::string>& { return m_layers; }
    auto casts_shadows() const -> bool { return m_casts_shadows; }
    auto set_casts_shadows(bool casts) -> void { m_casts_shadows = casts; }

    // Scene TLAS handle & dirty tracking (zero-overhead broadphase/culling sync)
    auto tlas_proxy() const -> std::int32_t { return m_tlas_proxy; }
    auto set_tlas_proxy(std::int32_t proxy) -> void { m_tlas_proxy = proxy; }
    auto bounds_dirty() const -> bool { return m_bounds_dirty; }
    auto mark_bounds_dirty() -> void { m_bounds_dirty = true; }
    auto clear_bounds_dirty() -> void { m_bounds_dirty = false; }

    auto extra_spatial_mask() const -> std::uint32_t { return m_extra_spatial_mask; }
    auto set_extra_spatial_mask(std::uint32_t mask) -> void { m_extra_spatial_mask = mask; }

    // Perceptual LoD controls (hero anime characters can boost importance or lock LOD0)
    auto lod_importance() const -> float { return m_lod_importance; }
    auto set_lod_importance(float importance) -> void { m_lod_importance = std::max(importance, 0.05f); }
    auto lock_lod0() const -> bool { return m_lock_lod0; }
    auto set_lock_lod0(bool locked) -> void { m_lock_lod0 = locked; }

    // Screen-space velocity tracking for perceptual motion-masking LoD
    auto update_screen_velocity(const Vector<float, 2>& ndc_pos, float viewport_w, float viewport_h) -> float
    {
        if (!m_has_prev_ndc)
        {
            m_prev_ndc = ndc_pos;
            m_has_prev_ndc = true;
            return 0.0f;
        }
        const float dx = (ndc_pos.x() - m_prev_ndc.x()) * 0.5f * viewport_w;
        const float dy = (ndc_pos.y() - m_prev_ndc.y()) * 0.5f * viewport_h;
        m_prev_ndc = ndc_pos;
        return std::sqrt(dx * dx + dy * dy);
    }

    auto compute_spatial_mask() const -> std::uint32_t
    {
        std::uint32_t mask = m_extra_spatial_mask;
        if (m_mesh) mask |= SpatialMask::Renderable;
        if (m_casts_shadows) mask |= SpatialMask::CastsShadows;
        if (m_physics.affected_by_collisions)
        {
            if (m_physics.is_dynamic())        mask |= SpatialMask::PhysicsDynamic;
            else if (m_physics.is_kinematic()) mask |= SpatialMask::PhysicsKinematic;
            else                               mask |= SpatialMask::PhysicsStatic;
        }
        return mask;
    }

    auto uses_shard(std::string_view shard_name) const -> bool
    {
        for (const auto& s : m_shards)
        {
            if (s == shard_name) return true;
        }
        return false;
    }

    auto in_any_layer(const std::vector<std::string>& stratum_layers) const -> bool
    {
        if (stratum_layers.empty()) return true;
        for (const auto& sl : stratum_layers)
        {
            for (const auto& ol : m_layers)
            {
                if (sl == ol) return true;
            }
        }
        return false;
    }

private:
    std::string m_name;
    std::shared_ptr<MeshAsset> m_mesh;
    std::shared_ptr<MaterialAsset> m_material;
    std::vector<std::string> m_shards;
    std::vector<std::string> m_layers;
    bool m_casts_shadows = true;
    std::int32_t m_tlas_proxy = DynamicAABBTree::NULL_NODE;
    bool m_bounds_dirty = true;
    std::uint32_t m_extra_spatial_mask = SpatialMask::None;
    float m_lod_importance = 1.0f;
    bool m_lock_lod0 = false;
    Vector<float, 2> m_prev_ndc{ 0.0f, 0.0f };
    bool m_has_prev_ndc = false;
    magma::Transform m_transform;
    PhysicsBody m_physics;
};

EXPORT_END
