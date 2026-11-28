module;
#include <native/macros.h>

// =========================== //
//  KADABRA - PHYSICS MODULE   //
// =========================== //

export module Obsidian.Kadabra.Physics;

import std;
import Obsidian.Magma.Vector;
import Obsidian.Magma.Matrix;
import Obsidian.Magma.Rotation;
import Obsidian.Magma.Geometry;
import Obsidian.Magma.BVH;
import Obsidian.Scene.Object;
import Obsidian.Kadabra.Collision;
import Obsidian.Kadabra.Joints;
import Obsidian.Kadabra.Queries;

EXPORT(obsidian, kadabra)

struct PhysicsConfig
{
    double fixed_dt = 1.0 / 120.0;
    int max_substeps = 8;
    int velocity_iterations = 8;
    int position_iterations = 3;

    float penetration_slop = 0.002f;
    float baumgarte_percent = 0.35f;
    float restitution_velocity_threshold = 0.5f;

    float sleep_linear_threshold = 0.05f;
    float sleep_angular_threshold = 0.05f;
    float sleep_time_threshold = 0.5f;

    bool warm_starting = true;
};

class PhysicsWorld
{
public:
    Vector<float, 3> gravity{ 0.0f, -9.81f, 0.0f };
    PhysicsConfig config{};

    auto add_joint(const Joint& j) -> std::size_t
    {
        m_joints.push_back(j);
        return m_joints.size() - 1;
    }

    auto joints() -> std::vector<Joint>& { return m_joints; }
    auto joints() const -> const std::vector<Joint>& { return m_joints; }
    auto clear_joints() -> void { m_joints.clear(); }

    auto reset_accumulator() -> void { m_accumulator = 0.0; }
    auto tlas() const -> const DynamicAABBTree& { return m_tlas; }
    auto tlas() -> DynamicAABBTree& { return m_tlas; }
    auto interpolation_alpha() const -> float
    {
        return (config.fixed_dt > 0.0)
            ? static_cast<float>(std::clamp(m_accumulator / config.fixed_dt, 0.0, 1.0))
            : 1.0f;
    }

    // Zero-overhead incremental sync into the shared Scene TLAS using per-object proxy handles & dirty flags
    // (no per-step hash maps/sets; static & sleeping objects are skipped in O(1))
    auto sync_tlas(const std::vector<std::shared_ptr<SceneObject>>& objects) -> void
    {
        m_planes.clear();

        // Rebuild cleanly if scene switched or objects were removed
        if (m_last_scene_objects != &objects || objects.size() < m_tracked_count)
        {
            m_tlas.clear();
            m_last_scene_objects = &objects;
            for (const auto& obj : objects)
            {
                if (obj)
                {
                    obj->set_tlas_proxy(DynamicAABBTree::NULL_NODE);
                    obj->mark_bounds_dirty();
                }
            }
        }
        m_tracked_count = objects.size();

        for (const auto& obj : objects)
        {
            if (!obj) continue;

            if (obj->physics().collider == ColliderShape::Plane)
            {
                m_planes.push_back(obj.get());
                if (obj->tlas_proxy() != DynamicAABBTree::NULL_NODE)
                {
                    m_tlas.remove(obj->tlas_proxy());
                    obj->set_tlas_proxy(DynamicAABBTree::NULL_NODE);
                }
                continue;
            }

            const std::uint32_t mask = obj->compute_spatial_mask();
            const std::int32_t proxy = obj->tlas_proxy();
            if (proxy == DynamicAABBTree::NULL_NODE)
            {
                obj->set_tlas_proxy(m_tlas.insert(obj->world_bounds(), obj.get(), mask));
                obj->clear_bounds_dirty();
            }
            else
            {
                if (obj->bounds_dirty())
                {
                    const Vector<float, 3> disp = obj->transform().position - obj->physics().prev_position;
                    m_tlas.update(proxy, obj->world_bounds(), disp);
                    obj->clear_bounds_dirty();
                }
                if (m_tlas.mask(proxy) != mask)
                {
                    m_tlas.set_mask(proxy, mask);
                }
            }
        }
    }

    // Queries (TLAS-accelerated with hierarchical category bitmask pruning)
    auto raycast(
        const Ray& raw_ray, const std::vector<std::shared_ptr<SceneObject>>& objects,
        float max_dist = 1000.0f, std::uint32_t query_mask = SpatialMask::PhysicsAny
    ) const -> RaycastHit
    {
        if (m_tlas.leaf_count() == 0 && m_planes.empty())
        {
            return kadabra::raycast(raw_ray, objects, max_dist);
        }

        RaycastHit best;
        const Ray ray(raw_ray.origin, raw_ray.direction.normalize(), raw_ray.t_min, max_dist);
        best.distance = max_dist;

        auto find_shared = [&](const SceneObject* ptr) -> std::shared_ptr<SceneObject> {
            for (const auto& o : objects) { if (o.get() == ptr) return o; }
            return nullptr;
        };

        m_tlas.query_ray(ray, best.distance, [&](std::int32_t, void* user_data, float cur_max) -> float {
            const auto* obj = static_cast<const SceneObject*>(user_data);
            if (!obj || !obj->physics().affected_by_collisions) return cur_max;
            float t = 0.0f;
            Vector<float, 3> n;
            if (raycast_object(ray, *obj, cur_max, t, n))
            {
                best.hit = true;
                best.object = find_shared(obj);
                best.distance = t;
                best.point = ray.origin + ray.direction * t;
                best.normal = n;
                return t;
            }
            return cur_max;
        }, query_mask);

        if ((query_mask & SpatialMask::PhysicsStatic) != 0u)
        {
            for (const SceneObject* plane : m_planes)
            {
                if (!plane || !plane->physics().affected_by_collisions) continue;
                float t = 0.0f;
                Vector<float, 3> n;
                if (raycast_object(ray, *plane, best.distance, t, n))
                {
                    best.hit = true;
                    best.object = find_shared(plane);
                    best.distance = t;
                    best.point = ray.origin + ray.direction * t;
                    best.normal = n;
                }
            }
        }
        return best;
    }

    auto sphere_cast(
        const Vector<float, 3>& origin, float radius, const Vector<float, 3>& direction, float max_dist,
        const std::vector<std::shared_ptr<SceneObject>>& objects, const SceneObject* ignore = nullptr
    ) const -> SweepHit
    {
        return kadabra::sphere_cast(origin, radius, direction, max_dist, objects, ignore);
    }

    auto capsule_cast(
        const Capsule& cap, const Vector<float, 3>& direction, float max_dist,
        const std::vector<std::shared_ptr<SceneObject>>& objects, const SceneObject* ignore = nullptr
    ) const -> SweepHit
    {
        return kadabra::capsule_cast(cap, direction, max_dist, objects, ignore);
    }

    auto overlap_sphere(const Vector<float, 3>& center, float radius, const std::vector<std::shared_ptr<SceneObject>>& objects) const
        -> std::vector<std::shared_ptr<SceneObject>>
    {
        return kadabra::overlap_sphere(center, radius, objects);
    }

    auto overlap_aabb(const AABB& box, const std::vector<std::shared_ptr<SceneObject>>& objects) const
        -> std::vector<std::shared_ptr<SceneObject>>
    {
        return kadabra::overlap_aabb(box, objects);
    }

    auto step(double dt, std::vector<std::shared_ptr<SceneObject>>& objects) -> void
    {
        const double clamped_dt = std::clamp(dt, 0.0, 0.1);
        if (clamped_dt <= 0.0) return;

        m_accumulator += clamped_dt;
        int steps = 0;
        while (m_accumulator >= config.fixed_dt && steps < config.max_substeps)
        {
            step_fixed(static_cast<float>(config.fixed_dt), objects);
            m_accumulator -= config.fixed_dt;
            ++steps;
        }
        if (steps == config.max_substeps && m_accumulator > config.fixed_dt)
        {
            m_accumulator = 0.0;
        }
    }

private:
    struct PairKey
    {
        const SceneObject* a;
        const SceneObject* b;
        auto operator==(const PairKey& o) const -> bool = default;
    };

    struct PairKeyHash
    {
        auto operator()(const PairKey& k) const noexcept -> std::size_t
        {
            const std::size_t h1 = std::hash<const void*>{}(k.a);
            const std::size_t h2 = std::hash<const void*>{}(k.b);
            return h1 ^ (h2 * 0x9e3779b97f4a7c15ULL + 0x9e3779b9 + (h1 << 6) + (h1 >> 2));
        }
    };

    struct ActiveManifold
    {
        SceneObject* a = nullptr;
        SceneObject* b = nullptr;
        ContactManifold manifold;
    };

    double m_accumulator = 0.0;
    std::vector<Joint> m_joints;
    std::unordered_map<PairKey, ContactManifold, PairKeyHash> m_manifold_cache;
    DynamicAABBTree m_tlas;
    const void* m_last_scene_objects = nullptr;
    std::size_t m_tracked_count = 0;
    std::vector<SceneObject*> m_planes;

    static auto make_key(const SceneObject* a, const SceneObject* b) -> PairKey
    {
        return (a < b) ? PairKey{ a, b } : PairKey{ b, a };
    }

    static auto build_tangent_basis(const Vector<float, 3>& n, Vector<float, 3>& t1, Vector<float, 3>& t2) -> void
    {
        const Vector<float, 3> ref = (std::abs(n.x()) < 0.9f)
            ? Vector<float, 3>(1.0f, 0.0f, 0.0f)
            : Vector<float, 3>(0.0f, 1.0f, 0.0f);
        t1 = n.cross(ref).normalize();
        t2 = n.cross(t1).normalize();
    }

    // Broadphase candidate collection via shared Scene TLAS (DynamicAABBTree)
    auto collect_candidate_pairs(
        std::vector<std::shared_ptr<SceneObject>>& objects,
        std::vector<std::pair<SceneObject*, SceneObject*>>& out_pairs
    ) -> void
    {
        out_pairs.clear();
        sync_tlas(objects);

        auto should_skip_joint = [&](const SceneObject* a, const SceneObject* b) -> bool {
            for (const auto& joint : m_joints)
            {
                if (!joint.collide_connected &&
                    ((joint.body_a.get() == a && joint.body_b.get() == b) ||
                     (joint.body_a.get() == b && joint.body_b.get() == a)))
                {
                    return true;
                }
            }
            return false;
        };

        std::unordered_set<PairKey, PairKeyHash> emitted;
        emitted.reserve(objects.size() * 2);

        for (auto& obj_ptr : objects)
        {
            if (!obj_ptr) continue;
            SceneObject* a = obj_ptr.get();
            const auto& pa = a->physics();
            if (!pa.affected_by_collisions || !pa.is_dynamic() || pa.sleeping) continue;

            // 1. Test against infinite planes
            for (SceneObject* plane : m_planes)
            {
                if (!plane || plane == a || !plane->physics().affected_by_collisions) continue;
                if (should_skip_joint(a, plane)) continue;
                const PairKey k = make_key(a, plane);
                if (emitted.insert(k).second) out_pairs.emplace_back(a, plane);
            }

            // 2. Query Scene TLAS for overlapping physics objects (pruning non-physics subtrees via SpatialMask)
            const AABB query_box = a->world_bounds();
            m_tlas.query_aabb(query_box, [&](std::int32_t, void* user_data) -> bool {
                auto* b = static_cast<SceneObject*>(user_data);
                if (!b || b == a || !b->physics().affected_by_collisions) return true;
                if (should_skip_joint(a, b)) return true;
                if (!aabb_overlap(query_box, b->world_bounds())) return true;
                const PairKey k = make_key(a, b);
                if (emitted.insert(k).second) out_pairs.emplace_back(a, b);
                return true;
            }, SpatialMask::PhysicsAny);
        }
    }

    auto step_fixed(float dt, std::vector<std::shared_ptr<SceneObject>>& objects) -> void
    {
        // 1. Update inertia tensors & integrate external forces + gravity + damping
        for (auto& obj : objects)
        {
            if (!obj) continue;
            auto& body = obj->physics();
            if (body.inertia_dirty)
            {
                body.compute_local_inv_inertia(obj->local_scaled_size());
            }

            if (!body.prev_initialized)
            {
                body.prev_position = obj->transform().position;
                body.prev_rotation = obj->transform().rotation;
                body.prev_initialized = true;
            }
            else
            {
                body.prev_position = obj->transform().position;
                body.prev_rotation = obj->transform().rotation;
            }

            if (!body.is_dynamic() || body.sleeping) continue;

            const float inv_m = body.inv_mass();
            if (body.affected_by_gravity)
            {
                body.velocity += gravity * dt;
            }
            body.velocity += body.force_accum * (inv_m * dt);

            const Matrix3x3 inv_i = body.world_inv_inertia(obj->transform().rotation);
            body.angular_velocity += (inv_i * body.torque_accum) * dt;

            // Exponential-approximated linear & angular damping
            body.velocity *= std::max(0.0f, 1.0f - body.linear_damping * dt);
            body.angular_velocity *= std::max(0.0f, 1.0f - body.angular_damping * dt);

            body.force_accum = Vector<float, 3>(0.0f, 0.0f, 0.0f);
            body.torque_accum = Vector<float, 3>(0.0f, 0.0f, 0.0f);
        }

        // 2. Broadphase candidate collection
        std::vector<std::pair<SceneObject*, SceneObject*>> pairs;
        collect_candidate_pairs(objects, pairs);

        // 3. Narrowphase manifold generation + warm-start matching
        std::vector<ActiveManifold> active;
        active.reserve(pairs.size());
        std::unordered_map<PairKey, ContactManifold, PairKeyHash> next_cache;

        for (auto [a, b] : pairs)
        {
            ContactManifold m = detect_manifold(*a, *b);
            if (m.empty()) continue;

            // Wake sleeping dynamic bodies when hit by an awake moving body
            if (a->physics().sleeping && (!b->physics().sleeping)) a->physics().wake();
            if (b->physics().sleeping && (!a->physics().sleeping)) b->physics().wake();

            const PairKey key = make_key(a, b);
            if (config.warm_starting)
            {
                if (auto it = m_manifold_cache.find(key); it != m_manifold_cache.end())
                {
                    const ContactManifold& old_m = it->second;
                    for (std::size_t i = 0; i < m.count; ++i)
                    {
                        for (std::size_t j = 0; j < old_m.count; ++j)
                        {
                            const Vector<float, 3> diff = m.points[i].point - old_m.points[j].point;
                            if (diff.dot(diff) < 1e-3f)
                            {
                                m.points[i].normal_impulse = old_m.points[j].normal_impulse * 0.85f;
                                m.points[i].tangent_impulse_1 = old_m.points[j].tangent_impulse_1 * 0.85f;
                                m.points[i].tangent_impulse_2 = old_m.points[j].tangent_impulse_2 * 0.85f;
                                break;
                            }
                        }
                    }
                }
            }

            active.push_back(ActiveManifold{ a, b, m });
        }

        // 4. Warm-start cached impulses
        if (config.warm_starting)
        {
            for (auto& am : active)
            {
                auto& pa = am.a->physics();
                auto& pb = am.b->physics();
                const float inv_ma = pa.inv_mass();
                const float inv_mb = pb.inv_mass();
                const Matrix3x3 inv_ia = pa.world_inv_inertia(am.a->transform().rotation);
                const Matrix3x3 inv_ib = pb.world_inv_inertia(am.b->transform().rotation);

                for (std::size_t i = 0; i < am.manifold.count; ++i)
                {
                    auto& cp = am.manifold.points[i];
                    Vector<float, 3> t1, t2;
                    build_tangent_basis(cp.normal, t1, t2);
                    const Vector<float, 3> imp = cp.normal * cp.normal_impulse
                        + t1 * cp.tangent_impulse_1
                        + t2 * cp.tangent_impulse_2;

                    const Vector<float, 3> ra = cp.point - am.a->transform().position;
                    const Vector<float, 3> rb = cp.point - am.b->transform().position;

                    if (inv_ma > 0.0f)
                    {
                        pa.velocity -= imp * inv_ma;
                        pa.angular_velocity -= inv_ia * ra.cross(imp);
                    }
                    if (inv_mb > 0.0f)
                    {
                        pb.velocity += imp * inv_mb;
                        pb.angular_velocity += inv_ib * rb.cross(imp);
                    }
                }
            }
        }

        // 5. Iterative Sequential Impulse (PGS) velocity solver for contacts & joints
        for (int iter = 0; iter < config.velocity_iterations; ++iter)
        {
            for (const auto& joint : m_joints)
            {
                solve_joint_velocity(joint, dt);
            }

            for (auto& am : active)
            {
                auto& pa = am.a->physics();
                auto& pb = am.b->physics();
                const float inv_ma = pa.inv_mass();
                const float inv_mb = pb.inv_mass();
                const float total_inv_m = inv_ma + inv_mb;
                if (total_inv_m <= 0.0f) continue;

                const Matrix3x3 inv_ia = pa.world_inv_inertia(am.a->transform().rotation);
                const Matrix3x3 inv_ib = pb.world_inv_inertia(am.b->transform().rotation);
                const float e_pair = std::min(pa.restitution, pb.restitution);
                const float mu = std::sqrt(std::max(0.0f, pa.friction * pb.friction));

                for (std::size_t i = 0; i < am.manifold.count; ++i)
                {
                    auto& cp = am.manifold.points[i];
                    const Vector<float, 3> ra = cp.point - am.a->transform().position;
                    const Vector<float, 3> rb = cp.point - am.b->transform().position;

                    // Normal impulse
                    {
                        const Vector<float, 3> va = pa.velocity + pa.angular_velocity.cross(ra);
                        const Vector<float, 3> vb = pb.velocity + pb.angular_velocity.cross(rb);
                        const float vn = (vb - va).dot(cp.normal);

                        const Vector<float, 3> ra_x_n = ra.cross(cp.normal);
                        const Vector<float, 3> rb_x_n = rb.cross(cp.normal);
                        const float k_n = total_inv_m
                            + ra_x_n.dot(inv_ia * ra_x_n)
                            + rb_x_n.dot(inv_ib * rb_x_n);

                        const float e = (vn < -config.restitution_velocity_threshold) ? e_pair : 0.0f;
                        const float djn = -(1.0f + e) * vn / std::max(k_n, 1e-6f);
                        const float old_jn = cp.normal_impulse;
                        cp.normal_impulse = std::max(old_jn + djn, 0.0f);
                        const float applied_jn = cp.normal_impulse - old_jn;

                        const Vector<float, 3> imp = cp.normal * applied_jn;
                        if (inv_ma > 0.0f)
                        {
                            pa.velocity -= imp * inv_ma;
                            pa.angular_velocity -= inv_ia * ra.cross(imp);
                        }
                        if (inv_mb > 0.0f)
                        {
                            pb.velocity += imp * inv_mb;
                            pb.angular_velocity += inv_ib * rb.cross(imp);
                        }
                    }

                    // Two-axis Coulomb tangential friction
                    Vector<float, 3> t1, t2;
                    build_tangent_basis(cp.normal, t1, t2);
                    const float max_f = cp.normal_impulse * mu;

                    auto solve_tangent = [&](const Vector<float, 3>& t_axis, float& accum_jt) {
                        const Vector<float, 3> va = pa.velocity + pa.angular_velocity.cross(ra);
                        const Vector<float, 3> vb = pb.velocity + pb.angular_velocity.cross(rb);
                        const float vt = (vb - va).dot(t_axis);

                        const Vector<float, 3> ra_x_t = ra.cross(t_axis);
                        const Vector<float, 3> rb_x_t = rb.cross(t_axis);
                        const float k_t = total_inv_m
                            + ra_x_t.dot(inv_ia * ra_x_t)
                            + rb_x_t.dot(inv_ib * rb_x_t);

                        const float djt = -vt / std::max(k_t, 1e-6f);
                        const float old_jt = accum_jt;
                        accum_jt = std::clamp(old_jt + djt, -max_f, max_f);
                        const float applied_jt = accum_jt - old_jt;

                        const Vector<float, 3> f_imp = t_axis * applied_jt;
                        if (inv_ma > 0.0f)
                        {
                            pa.velocity -= f_imp * inv_ma;
                            pa.angular_velocity -= inv_ia * ra.cross(f_imp);
                        }
                        if (inv_mb > 0.0f)
                        {
                            pb.velocity += f_imp * inv_mb;
                            pb.angular_velocity += inv_ib * rb.cross(f_imp);
                        }
                    };

                    solve_tangent(t1, cp.tangent_impulse_1);
                    solve_tangent(t2, cp.tangent_impulse_2);
                }
            }
        }

        // Save warm-start cache
        for (const auto& am : active)
        {
            next_cache[make_key(am.a, am.b)] = am.manifold;
        }
        m_manifold_cache = std::move(next_cache);

        // 6. Integrate positions & rotations with CCD / TOI clamping for fast bodies
        for (auto& obj : objects)
        {
            if (!obj) continue;
            auto& body = obj->physics();
            if (!body.is_dynamic() || body.sleeping) continue;

            const Vector<float, 3> disp = body.velocity * dt;
            const float dist = disp.length();
            const Vector<float, 3> sz = obj->local_scaled_size();
            const float min_extent = std::max(0.05f, std::min({ sz.x(), sz.y(), sz.z() }));

            if ((body.enable_ccd || dist > 0.5f * min_extent) && dist > 1e-5f && body.affected_by_collisions)
            {
                const float sweep_r = 0.5f * min_extent;
                const SweepHit hit = kadabra::sphere_cast(
                    obj->world_sphere().center, sweep_r, disp / dist, dist, objects, obj.get()
                );
                if (hit.hit && hit.fraction < 1.0f)
                {
                    // Advance to just before TOI and kill inward normal velocity
                    const float safe_frac = std::max(0.0f, hit.fraction - 0.01f);
                    obj->translate(disp * safe_frac);
                    const float vn = body.velocity.dot(hit.normal);
                    if (vn < 0.0f)
                    {
                        body.velocity -= hit.normal * ((1.0f + body.restitution) * vn);
                    }
                }
                else
                {
                    obj->translate(disp);
                }
            }
            else
            {
                obj->translate(disp);
            }

            obj->rotate_by_angular_velocity(body.angular_velocity, dt);
        }

        // 7. Iterative positional stabilization (slop-based projection, no velocity energy injection)
        for (int p_iter = 0; p_iter < config.position_iterations; ++p_iter)
        {
            for (const auto& joint : m_joints)
            {
                solve_joint_position(joint);
            }

            for (auto& am : active)
            {
                auto& pa = am.a->physics();
                auto& pb = am.b->physics();
                const float inv_ma = pa.inv_mass();
                const float inv_mb = pb.inv_mass();
                const float total_inv_m = inv_ma + inv_mb;
                if (total_inv_m <= 0.0f) continue;

                // Recompute penetration on subsequent position iterations
                const ContactManifold m = (p_iter == 0) ? am.manifold : detect_manifold(*am.a, *am.b);
                if (m.empty()) continue;

                // Resolve deepest point in manifold to keep projection clean
                std::size_t deepest = 0;
                for (std::size_t i = 1; i < m.count; ++i)
                {
                    if (m.points[i].penetration > m.points[deepest].penetration) deepest = i;
                }

                const float pen = std::max(0.0f, m.points[deepest].penetration - config.penetration_slop);
                if (pen <= 0.0f) continue;

                const Vector<float, 3> corr = m.points[deepest].normal * (config.baumgarte_percent * pen / total_inv_m);
                if (inv_ma > 0.0f) am.a->translate(-corr * inv_ma);
                if (inv_mb > 0.0f) am.b->translate(corr * inv_mb);
            }
        }

        // 8. Sleeping update
        for (auto& obj : objects)
        {
            if (!obj) continue;
            auto& body = obj->physics();
            if (!body.is_dynamic() || !body.can_sleep) continue;

            const float lin_speed = body.velocity.length();
            const float ang_speed = body.angular_velocity.length();
            if (lin_speed < config.sleep_linear_threshold && ang_speed < config.sleep_angular_threshold)
            {
                body.sleep_timer += dt;
                if (body.sleep_timer >= config.sleep_time_threshold)
                {
                    body.sleeping = true;
                    body.velocity = Vector<float, 3>(0.0f, 0.0f, 0.0f);
                    body.angular_velocity = Vector<float, 3>(0.0f, 0.0f, 0.0f);
                }
            }
            else
            {
                body.sleep_timer = 0.0f;
                body.sleeping = false;
            }
        }
    }
};

EXPORT_END
