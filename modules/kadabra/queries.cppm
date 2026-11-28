module;
#include <native/macros.h>

// =============================== //
//     KADABRA - QUERIES MODULE    //
// =============================== //

export module Obsidian.Kadabra.Queries;

import std;
import Obsidian.Magma.Vector;
import Obsidian.Magma.Matrix;
import Obsidian.Magma.Rotation;
import Obsidian.Magma.Geometry;
import Obsidian.Magma.BVH;
import Obsidian.Scene.Assets;
import Obsidian.Scene.Object;
import Obsidian.Kadabra.Collision;

EXPORT(obsidian, kadabra)

struct RaycastHit
{
    bool hit = false;
    std::shared_ptr<SceneObject> object;
    Vector<float, 3> point{ 0.0f, 0.0f, 0.0f };
    Vector<float, 3> normal{ 0.0f, 1.0f, 0.0f };
    float distance = std::numeric_limits<float>::infinity();
};

struct SweepHit
{
    bool hit = false;
    std::shared_ptr<SceneObject> object;
    Vector<float, 3> point{ 0.0f, 0.0f, 0.0f };
    Vector<float, 3> normal{ 0.0f, 1.0f, 0.0f };
    float fraction = 1.0f;
};

namespace detail
{
    auto ray_sphere(const Ray& ray, const Sphere& s, float max_dist, float& out_t, Vector<float, 3>& out_n) -> bool
    {
        const Vector<float, 3> oc = ray.origin - s.center;
        const float b = oc.dot(ray.direction);
        const float c = oc.dot(oc) - s.radius * s.radius;
        const float disc = b * b - c;
        if (disc < 0.0f) return false;
        const float sq = std::sqrt(disc);
        float t = -b - sq;
        if (t < ray.t_min) t = -b + sq;
        if (t < ray.t_min || t > max_dist) return false;
        out_t = t;
        out_n = ((ray.origin + ray.direction * t) - s.center).normalize();
        return true;
    }

    auto ray_obb(const Ray& ray, const OBB& obb, float max_dist, float& out_t, Vector<float, 3>& out_n) -> bool
    {
        const Vector<float, 3> delta = obb.center - ray.origin;
        const float he[3] = { obb.half_extents.x(), obb.half_extents.y(), obb.half_extents.z() };

        float tmin = ray.t_min;
        float tmax = max_dist;
        int hit_axis = -1;
        float hit_sign = 1.0f;

        for (int i = 0; i < 3; ++i)
        {
            const float e = obb.axes[i].dot(delta);
            const float f = obb.axes[i].dot(ray.direction);
            if (std::abs(f) > 1e-8f)
            {
                float t1 = (e - he[i]) / f;
                float t2 = (e + he[i]) / f;
                float s = -1.0f;
                if (t1 > t2) { std::swap(t1, t2); s = 1.0f; }
                if (t1 > tmin)
                {
                    tmin = t1;
                    hit_axis = i;
                    hit_sign = s;
                }
                tmax = std::min(tmax, t2);
                if (tmin > tmax) return false;
            }
            else if (-e - he[i] > 0.0f || -e + he[i] < 0.0f)
            {
                return false;
            }
        }

        if (tmin < ray.t_min || tmin > max_dist) return false;
        out_t = tmin;
        out_n = (hit_axis >= 0) ? (obb.axes[hit_axis] * hit_sign) : -ray.direction;
        return true;
    }

    auto ray_plane(const Ray& ray, const Vector<float, 3>& origin, const Vector<float, 3>& normal, float max_dist, float& out_t, Vector<float, 3>& out_n) -> bool
    {
        const float denom = ray.direction.dot(normal);
        if (std::abs(denom) < 1e-7f) return false;
        const float t = (origin - ray.origin).dot(normal) / denom;
        if (t < ray.t_min || t > max_dist) return false;
        out_t = t;
        out_n = (denom < 0.0f) ? normal : -normal;
        return true;
    }

    auto ray_triangle(
        const Ray& ray,
        const Vector<float, 3>& v0, const Vector<float, 3>& v1, const Vector<float, 3>& v2,
        float max_dist, float& out_t, Vector<float, 3>& out_n
    ) -> bool
    {
        const Vector<float, 3> e1 = v1 - v0;
        const Vector<float, 3> e2 = v2 - v0;
        const Vector<float, 3> h = ray.direction.cross(e2);
        const float a = e1.dot(h);
        if (std::abs(a) < 1e-8f) return false;

        const float f = 1.0f / a;
        const Vector<float, 3> s = ray.origin - v0;
        const float u = f * s.dot(h);
        if (u < 0.0f || u > 1.0f) return false;

        const Vector<float, 3> q = s.cross(e1);
        const float v = f * ray.direction.dot(q);
        if (v < 0.0f || u + v > 1.0f) return false;

        const float t = f * e2.dot(q);
        if (t < ray.t_min || t > max_dist) return false;
        out_t = t;
        out_n = e1.cross(e2).normalize();
        if (out_n.dot(ray.direction) > 0.0f) out_n = -out_n;
        return true;
    }

    auto ray_capsule(const Ray& ray, const Capsule& cap, float max_dist, float& out_t, Vector<float, 3>& out_n) -> bool
    {
        const Vector<float, 3> ba = cap.b - cap.a;
        const float baba = ba.dot(ba);
        if (baba <= 1e-8f) return ray_sphere(ray, Sphere(cap.a, cap.radius), max_dist, out_t, out_n);

        const Vector<float, 3> oa = ray.origin - cap.a;
        const float bard = ba.dot(ray.direction);
        const float baoa = ba.dot(oa);
        const float rdoa = ray.direction.dot(oa);
        const float oaoa = oa.dot(oa);

        const float a = baba - bard * bard;
        const float b = baba * rdoa - baoa * bard;
        const float c = baba * oaoa - baoa * baoa - cap.radius * cap.radius * baba;
        const float h = b * b - a * c;
        if (h >= 0.0f && std::abs(a) > 1e-8f)
        {
            const float t = (-b - std::sqrt(h)) / a;
            const float y = baoa + t * bard;
            if (y > 0.0f && y < baba && t >= ray.t_min && t <= max_dist)
            {
                out_t = t;
                const Vector<float, 3> p = ray.origin + ray.direction * t;
                out_n = (p - (cap.a + ba * (y / baba))).normalize();
                return true;
            }
        }

        // Test hemisphere endcaps
        float ta = max_dist, tb = max_dist;
        Vector<float, 3> na, nb;
        const bool ha = ray_sphere(ray, Sphere(cap.a, cap.radius), max_dist, ta, na);
        const bool hb = ray_sphere(ray, Sphere(cap.b, cap.radius), max_dist, tb, nb);
        if (ha && (!hb || ta <= tb)) { out_t = ta; out_n = na; return true; }
        if (hb) { out_t = tb; out_n = nb; return true; }
        return false;
    }

    auto ray_sdf(const Ray& ray, const SceneObject& obj, float max_dist, float& out_t, Vector<float, 3>& out_n) -> bool
    {
        const auto& sdf = obj.physics().sdf;
        if (!sdf || !sdf->eval_local) return false;

        const Matrix4x4 inv_m = obj.model_matrix().inverse();
        const Quaternion rot = obj.transform().rotation;
        const float eps = sdf->gradient_eps;

        float t = ray.t_min;
        for (int step = 0; step < 64 && t <= max_dist; ++step)
        {
            const Vector<float, 3> wp = ray.origin + ray.direction * t;
            const Vector<float, 4> lp4 = inv_m * Vector<float, 4>(wp.x(), wp.y(), wp.z(), 1.0f);
            const Vector<float, 3> lp(lp4.x(), lp4.y(), lp4.z());
            const float d = sdf->eval_local(lp);
            if (d < 1e-3f)
            {
                out_t = t;
                const Vector<float, 3> grad_l(
                    sdf->eval_local(lp + Vector<float, 3>(eps, 0.0f, 0.0f)) - sdf->eval_local(lp - Vector<float, 3>(eps, 0.0f, 0.0f)),
                    sdf->eval_local(lp + Vector<float, 3>(0.0f, eps, 0.0f)) - sdf->eval_local(lp - Vector<float, 3>(0.0f, eps, 0.0f)),
                    sdf->eval_local(lp + Vector<float, 3>(0.0f, 0.0f, eps)) - sdf->eval_local(lp - Vector<float, 3>(0.0f, 0.0f, eps))
                );
                out_n = (rot * grad_l).normalize();
                return true;
            }
            t += std::max(d, 1e-3f);
        }
        return false;
    }
}

auto raycast_object(const Ray& ray, const SceneObject& obj, float max_dist, float& out_t, Vector<float, 3>& out_n) -> bool
{
    const ColliderShape shape = obj.physics().collider;
    switch (shape)
    {
    case ColliderShape::Sphere:
        return detail::ray_sphere(ray, obj.world_sphere(), max_dist, out_t, out_n);
    case ColliderShape::Capsule:
        return detail::ray_capsule(ray, obj.world_capsule(), max_dist, out_t, out_n);
    case ColliderShape::Plane:
        return detail::ray_plane(ray, obj.transform().position, obj.transform().up().normalize(), max_dist, out_t, out_n);
    case ColliderShape::OBB:
        return detail::ray_obb(ray, obj.world_obb(), max_dist, out_t, out_n);
    case ColliderShape::AABB:
        return detail::ray_obb(ray, aabb_to_obb(obj.world_bounds()), max_dist, out_t, out_n);
    case ColliderShape::SDF:
        return detail::ray_sdf(ray, obj, max_dist, out_t, out_n);
    case ColliderShape::TriangleMesh:
    case ColliderShape::ConvexHull:
    {
        float box_t = 0.0f;
        Vector<float, 3> box_n;
        if (!detail::ray_obb(ray, aabb_to_obb(obj.world_bounds()), max_dist, box_t, box_n)) return false;

        const auto& mesh = obj.mesh();
        if (!mesh || mesh->data.indices.size() < 3) return false;

        if (mesh->blas && !mesh->blas->empty())
        {
            // Transform ray into mesh-local space and traverse the AVX2 BVH8 BLAS
            const Matrix4x4 inv_m = obj.model_matrix().inverse();
            const Vector<float, 4> lo4 = inv_m * Vector<float, 4>(ray.origin.x(), ray.origin.y(), ray.origin.z(), 1.0f);
            const Vector<float, 4> ld4 = inv_m * Vector<float, 4>(ray.direction.x(), ray.direction.y(), ray.direction.z(), 0.0f);
            const Vector<float, 3> local_origin(lo4.x(), lo4.y(), lo4.z());
            const Vector<float, 3> local_dir_raw(ld4.x(), ld4.y(), ld4.z());
            const float dir_scale = local_dir_raw.length();
            if (dir_scale <= 1e-8f) return false;

            const Ray local_ray(local_origin, local_dir_raw / dir_scale, ray.t_min * dir_scale, max_dist * dir_scale);
            const MeshRayHit mhit = mesh->blas->ray_intersect(local_ray, max_dist * dir_scale, false);
            if (!mhit.hit) return false;

            out_t = mhit.t / dir_scale;
            const Matrix3x3 rot = obj.transform().rotation.to_matrix3x3();
            out_n = (rot * mhit.normal).normalize();
            if (out_n.dot(ray.direction) > 0.0f) out_n = -out_n;
            return out_t >= ray.t_min && out_t <= max_dist;
        }

        const Matrix4x4 m = obj.model_matrix();
        const auto& verts = mesh->data.vertices;
        const auto& idx = mesh->data.indices;

        bool hit = false;
        float best_t = max_dist;
        Vector<float, 3> best_n(0.0f, 1.0f, 0.0f);
        for (std::size_t i = 0; i + 2 < idx.size(); i += 3)
        {
            const auto tp = [&](const Vector<float, 3>& p) -> Vector<float, 3> {
                const Vector<float, 4> r = m * Vector<float, 4>(p.x(), p.y(), p.z(), 1.0f);
                return Vector<float, 3>(r.x(), r.y(), r.z());
            };
            float t = 0.0f;
            Vector<float, 3> n;
            if (detail::ray_triangle(ray, tp(verts[idx[i]].pos), tp(verts[idx[i + 1]].pos), tp(verts[idx[i + 2]].pos), best_t, t, n))
            {
                hit = true;
                best_t = t;
                best_n = n;
            }
        }
        if (hit) { out_t = best_t; out_n = best_n; }
        return hit;
    }
    }
    return false;
}

auto raycast(
    const Ray& raw_ray,
    const std::vector<std::shared_ptr<SceneObject>>& objects,
    float max_dist = 1000.0f
) -> RaycastHit
{
    RaycastHit best;
    const Ray ray(raw_ray.origin, raw_ray.direction.normalize(), raw_ray.t_min, max_dist);
    best.distance = max_dist;

    for (const auto& obj : objects)
    {
        if (!obj || !obj->physics().affected_by_collisions) continue;
        float t = 0.0f;
        Vector<float, 3> n;
        if (raycast_object(ray, *obj, best.distance, t, n))
        {
            best.hit = true;
            best.object = obj;
            best.distance = t;
            best.point = ray.origin + ray.direction * t;
            best.normal = n;
        }
    }
    return best;
}

auto sphere_cast(
    const Vector<float, 3>& origin,
    float radius,
    const Vector<float, 3>& direction,
    float max_dist,
    const std::vector<std::shared_ptr<SceneObject>>& objects,
    const SceneObject* ignore = nullptr
) -> SweepHit
{
    SweepHit best;
    const Vector<float, 3> dir = direction.normalize();
    const int steps = std::clamp(static_cast<int>(std::ceil(max_dist / std::max(radius * 0.5f, 0.05f))), 8, 64);

    for (const auto& obj : objects)
    {
        if (!obj || obj.get() == ignore || !obj->physics().affected_by_collisions) continue;

        // Sweep AABB broadphase
        const Vector<float, 3> end_p = origin + dir * (max_dist * best.fraction);
        const Vector<float, 3> rvec(radius, radius, radius);
        const AABB sweep_box(
            Vector<float, 3>::min(origin, end_p) - rvec,
            Vector<float, 3>::max(origin, end_p) + rvec
        );
        if (obj->physics().collider != ColliderShape::Plane && !aabb_overlap(sweep_box, obj->world_bounds()))
            continue;

        auto test_at = [&](float frac, ContactManifold& out_m) -> bool {
            const Sphere s(origin + dir * (max_dist * frac), radius);
            const ColliderShape shape = obj->physics().collider;
            if (shape == ColliderShape::Sphere)       out_m = collide_sphere_sphere(s, obj->world_sphere());
            else if (shape == ColliderShape::Capsule) { out_m = collide_capsule_sphere(obj->world_capsule(), s); out_m.flip(); }
            else if (shape == ColliderShape::Plane)   out_m = collide_sphere_plane(s, obj->transform().position, obj->transform().up().normalize());
            else if (shape == ColliderShape::OBB)     out_m = collide_sphere_obb(s, obj->world_obb());
            else                                      out_m = collide_sphere_aabb(s, obj->world_bounds());
            return !out_m.empty();
        };

        float prev_f = 0.0f;
        ContactManifold m;
        for (int i = 0; i <= steps; ++i)
        {
            const float f = (static_cast<float>(i) / static_cast<float>(steps)) * best.fraction;
            if (test_at(f, m))
            {
                // Bisect [prev_f, f] for accurate TOI
                float lo = prev_f, hi = f;
                ContactManifold best_m = m;
                for (int b = 0; b < 8 && hi > lo; ++b)
                {
                    const float mid = 0.5f * (lo + hi);
                    ContactManifold mid_m;
                    if (test_at(mid, mid_m)) { hi = mid; best_m = mid_m; }
                    else { lo = mid; }
                }
                if (hi < best.fraction && !best_m.empty())
                {
                    best.hit = true;
                    best.object = obj;
                    best.fraction = hi;
                    best.point = best_m.points[0].point;
                    best.normal = -best_m.points[0].normal;
                }
                break;
            }
            prev_f = f;
        }
    }
    return best;
}

auto capsule_cast(
    const Capsule& cap,
    const Vector<float, 3>& direction,
    float max_dist,
    const std::vector<std::shared_ptr<SceneObject>>& objects,
    const SceneObject* ignore = nullptr
) -> SweepHit
{
    SweepHit best;
    const Vector<float, 3> dir = direction.normalize();
    const int steps = std::clamp(static_cast<int>(std::ceil(max_dist / std::max(cap.radius * 0.5f, 0.05f))), 8, 64);

    for (const auto& obj : objects)
    {
        if (!obj || obj.get() == ignore || !obj->physics().affected_by_collisions) continue;

        auto test_at = [&](float frac, ContactManifold& out_m) -> bool {
            const Vector<float, 3> offset = dir * (max_dist * frac);
            const Capsule c{ cap.a + offset, cap.b + offset, cap.radius };
            const ColliderShape shape = obj->physics().collider;
            if (shape == ColliderShape::Sphere)       out_m = collide_capsule_sphere(c, obj->world_sphere());
            else if (shape == ColliderShape::Capsule) out_m = collide_capsule_capsule(c, obj->world_capsule());
            else if (shape == ColliderShape::Plane)   out_m = collide_capsule_plane(c, obj->transform().position, obj->transform().up().normalize());
            else if (shape == ColliderShape::OBB)     out_m = collide_capsule_obb(c, obj->world_obb());
            else                                      out_m = collide_capsule_aabb(c, obj->world_bounds());
            return !out_m.empty();
        };

        float prev_f = 0.0f;
        ContactManifold m;
        for (int i = 0; i <= steps; ++i)
        {
            const float f = (static_cast<float>(i) / static_cast<float>(steps)) * best.fraction;
            if (test_at(f, m))
            {
                float lo = prev_f, hi = f;
                ContactManifold best_m = m;
                for (int b = 0; b < 8 && hi > lo; ++b)
                {
                    const float mid = 0.5f * (lo + hi);
                    ContactManifold mid_m;
                    if (test_at(mid, mid_m)) { hi = mid; best_m = mid_m; }
                    else { lo = mid; }
                }
                if (hi < best.fraction && !best_m.empty())
                {
                    best.hit = true;
                    best.object = obj;
                    best.fraction = hi;
                    best.point = best_m.points[0].point;
                    best.normal = -best_m.points[0].normal;
                }
                break;
            }
            prev_f = f;
        }
    }
    return best;
}

auto overlap_sphere(
    const Vector<float, 3>& center,
    float radius,
    const std::vector<std::shared_ptr<SceneObject>>& objects
) -> std::vector<std::shared_ptr<SceneObject>>
{
    std::vector<std::shared_ptr<SceneObject>> hits;
    const Sphere s(center, radius);
    for (const auto& obj : objects)
    {
        if (!obj || !obj->physics().affected_by_collisions) continue;
        ContactManifold m;
        const ColliderShape shape = obj->physics().collider;
        if (shape == ColliderShape::Sphere)       m = collide_sphere_sphere(s, obj->world_sphere());
        else if (shape == ColliderShape::Capsule) m = collide_capsule_sphere(obj->world_capsule(), s);
        else if (shape == ColliderShape::Plane)   m = collide_sphere_plane(s, obj->transform().position, obj->transform().up().normalize());
        else if (shape == ColliderShape::OBB)     m = collide_sphere_obb(s, obj->world_obb());
        else                                      m = collide_sphere_aabb(s, obj->world_bounds());
        if (!m.empty()) hits.push_back(obj);
    }
    return hits;
}

auto overlap_aabb(
    const AABB& box,
    const std::vector<std::shared_ptr<SceneObject>>& objects
) -> std::vector<std::shared_ptr<SceneObject>>
{
    std::vector<std::shared_ptr<SceneObject>> hits;
    for (const auto& obj : objects)
    {
        if (!obj || !obj->physics().affected_by_collisions) continue;
        if (obj->physics().collider == ColliderShape::Plane)
        {
            if (!collide_aabb_plane(box, obj->transform().position, obj->transform().up().normalize()).empty())
                hits.push_back(obj);
        }
        else if (aabb_overlap(box, obj->world_bounds()))
        {
            hits.push_back(obj);
        }
    }
    return hits;
}

EXPORT_END
