module;
#include <native/macros.h>

// =============================== //
//   KADABRA - COLLISION MODULE    //
// =============================== //

export module Obsidian.Kadabra.Collision;

import std;
import Obsidian.Magma.Vector;
import Obsidian.Magma.Matrix;
import Obsidian.Magma.Rotation;
import Obsidian.Magma.Geometry;
import Obsidian.Magma.BVH;
import Obsidian.Scene.Assets;
import Obsidian.Scene.Object;

EXPORT(obsidian, kadabra)

struct ContactPoint
{
    Vector<float, 3> point{ 0.0f, 0.0f, 0.0f };
    Vector<float, 3> normal{ 0.0f, 1.0f, 0.0f }; // Points from A to B
    float penetration = 0.0f;

    // Cached accumulated impulses for warm-starting
    float normal_impulse = 0.0f;
    float tangent_impulse_1 = 0.0f;
    float tangent_impulse_2 = 0.0f;
};

struct ContactManifold
{
    static constexpr std::size_t MAX_POINTS = 4;

    std::array<ContactPoint, MAX_POINTS> points{};
    std::size_t count = 0;

    auto empty() const -> bool { return count == 0; }

    auto clear() -> void { count = 0; }

    auto flip() -> void
    {
        for (std::size_t i = 0; i < count; ++i)
        {
            points[i].normal = -points[i].normal;
        }
    }

    auto add_point(const ContactPoint& cp) -> void
    {
        if (cp.penetration <= 0.0f) return;

        // Merge with existing nearby contact point
        constexpr float merge_dist_sq = 1e-4f;
        for (std::size_t i = 0; i < count; ++i)
        {
            const Vector<float, 3> d = points[i].point - cp.point;
            if (d.dot(d) < merge_dist_sq)
            {
                if (cp.penetration > points[i].penetration)
                {
                    points[i].point = cp.point;
                    points[i].normal = cp.normal;
                    points[i].penetration = cp.penetration;
                }
                return;
            }
        }

        if (count < MAX_POINTS)
        {
            points[count++] = cp;
            return;
        }

        // Replace the shallowest contact if the new point is deeper
        std::size_t shallowest = 0;
        for (std::size_t i = 1; i < MAX_POINTS; ++i)
        {
            if (points[i].penetration < points[shallowest].penetration)
            {
                shallowest = i;
            }
        }
        if (cp.penetration > points[shallowest].penetration)
        {
            points[shallowest] = cp;
        }
    }
};

auto aabb_overlap(const AABB& a, const AABB& b) -> bool
{
    return (a.min.x() <= b.max.x() && a.max.x() >= b.min.x()) &&
           (a.min.y() <= b.max.y() && a.max.y() >= b.min.y()) &&
           (a.min.z() <= b.max.z() && a.max.z() >= b.min.z());
}

auto aabb_to_obb(const AABB& box) -> OBB
{
    OBB obb;
    obb.center = box.center();
    obb.half_extents = box.size() * 0.5f;
    obb.axes[0] = Vector<float, 3>(1.0f, 0.0f, 0.0f);
    obb.axes[1] = Vector<float, 3>(0.0f, 1.0f, 0.0f);
    obb.axes[2] = Vector<float, 3>(0.0f, 0.0f, 1.0f);
    return obb;
}

namespace detail
{
    auto safe_normalize(const Vector<float, 3>& v, const Vector<float, 3>& fallback = Vector<float, 3>(0.0f, 1.0f, 0.0f)) -> Vector<float, 3>
    {
        const float len_sq = v.dot(v);
        if (len_sq <= 1e-10f) return fallback;
        return v / std::sqrt(len_sq);
    }

    auto closest_point_on_segment(const Vector<float, 3>& p, const Vector<float, 3>& a, const Vector<float, 3>& b) -> Vector<float, 3>
    {
        const Vector<float, 3> ab = b - a;
        const float len_sq = ab.dot(ab);
        if (len_sq <= 1e-8f) return a;
        const float t = std::clamp((p - a).dot(ab) / len_sq, 0.0f, 1.0f);
        return a + ab * t;
    }

    auto closest_points_segments(
        const Vector<float, 3>& p1, const Vector<float, 3>& q1,
        const Vector<float, 3>& p2, const Vector<float, 3>& q2
    ) -> std::pair<Vector<float, 3>, Vector<float, 3>>
    {
        const Vector<float, 3> d1 = q1 - p1;
        const Vector<float, 3> d2 = q2 - p2;
        const Vector<float, 3> r = p1 - p2;
        const float a = d1.dot(d1);
        const float e = d2.dot(d2);
        const float f = d2.dot(r);

        float s = 0.0f, t = 0.0f;
        if (a <= 1e-8f && e <= 1e-8f) return { p1, p2 };
        if (a <= 1e-8f)
        {
            t = std::clamp(f / e, 0.0f, 1.0f);
        }
        else
        {
            const float c = d1.dot(r);
            if (e <= 1e-8f)
            {
                s = std::clamp(-c / a, 0.0f, 1.0f);
            }
            else
            {
                const float b = d1.dot(d2);
                const float denom = a * e - b * b;
                s = (denom != 0.0f) ? std::clamp((b * f - c * e) / denom, 0.0f, 1.0f) : 0.0f;
                t = (b * s + f) / e;
                if (t < 0.0f)
                {
                    t = 0.0f;
                    s = std::clamp(-c / a, 0.0f, 1.0f);
                }
                else if (t > 1.0f)
                {
                    t = 1.0f;
                    s = std::clamp((b - c) / a, 0.0f, 1.0f);
                }
            }
        }
        return { p1 + d1 * s, p2 + d2 * t };
    }

    auto closest_point_on_aabb(const Vector<float, 3>& p, const AABB& b) -> Vector<float, 3>
    {
        return Vector<float, 3>::min(Vector<float, 3>::max(p, b.min), b.max);
    }

    auto closest_point_on_obb(const Vector<float, 3>& p, const OBB& obb) -> Vector<float, 3>
    {
        const Vector<float, 3> d = p - obb.center;
        Vector<float, 3> q = obb.center;
        const float he[3] = { obb.half_extents.x(), obb.half_extents.y(), obb.half_extents.z() };
        for (int i = 0; i < 3; ++i)
        {
            const float dist = std::clamp(d.dot(obb.axes[i]), -he[i], he[i]);
            q += obb.axes[i] * dist;
        }
        return q;
    }

    // Exact closest points between a line segment [a, b] and an AABB
    // Evaluates segment endpoints, AABB slab intersections, and 12 AABB edges.
    auto closest_points_segment_aabb(
        const Vector<float, 3>& seg_a, const Vector<float, 3>& seg_b, const AABB& box
    ) -> std::pair<Vector<float, 3>, Vector<float, 3>>
    {
        // Fast check: if segment intersects AABB, return midpoint of intersection interval
        const Vector<float, 3> d = seg_b - seg_a;
        float tmin = 0.0f, tmax = 1.0f;
        bool intersects = true;
        for (int axis = 0; axis < 3; ++axis)
        {
            const float o = seg_a[axis];
            const float dir = d[axis];
            if (std::abs(dir) < 1e-8f)
            {
                if (o < box.min[axis] || o > box.max[axis]) { intersects = false; break; }
            }
            else
            {
                float t1 = (box.min[axis] - o) / dir;
                float t2 = (box.max[axis] - o) / dir;
                if (t1 > t2) std::swap(t1, t2);
                tmin = std::max(tmin, t1);
                tmax = std::min(tmax, t2);
                if (tmin > tmax) { intersects = false; break; }
            }
        }
        if (intersects)
        {
            const Vector<float, 3> p = seg_a + d * (0.5f * (tmin + tmax));
            return { p, p };
        }

        Vector<float, 3> best_s = seg_a;
        Vector<float, 3> best_b = closest_point_on_aabb(seg_a, box);
        float best_dist_sq = (best_s - best_b).dot(best_s - best_b);

        auto consider = [&](const Vector<float, 3>& ps, const Vector<float, 3>& pb) {
            const Vector<float, 3> diff = ps - pb;
            const float d2 = diff.dot(diff);
            if (d2 < best_dist_sq)
            {
                best_dist_sq = d2;
                best_s = ps;
                best_b = pb;
            }
        };

        // Test endpoint B against box
        consider(seg_b, closest_point_on_aabb(seg_b, box));

        // Test all 12 edges of the AABB against the segment
        const Vector<float, 3> corners[8] = {
            { box.min.x(), box.min.y(), box.min.z() },
            { box.max.x(), box.min.y(), box.min.z() },
            { box.min.x(), box.max.y(), box.min.z() },
            { box.max.x(), box.max.y(), box.min.z() },
            { box.min.x(), box.min.y(), box.max.z() },
            { box.max.x(), box.min.y(), box.max.z() },
            { box.min.x(), box.max.y(), box.max.z() },
            { box.max.x(), box.max.y(), box.max.z() }
        };
        constexpr int edges[12][2] = {
            {0,1},{2,3},{4,5},{6,7},
            {0,2},{1,3},{4,6},{5,7},
            {0,4},{1,5},{2,6},{3,7}
        };
        for (const auto& e : edges)
        {
            const auto [ps, pb] = closest_points_segments(seg_a, seg_b, corners[e[0]], corners[e[1]]);
            consider(ps, pb);
        }

        // Also refine by projecting box center onto segment and clamping to box
        const Vector<float, 3> mid_s = closest_point_on_segment(box.center(), seg_a, seg_b);
        consider(mid_s, closest_point_on_aabb(mid_s, box));

        return { best_s, best_b };
    }

    auto closest_point_on_triangle(
        const Vector<float, 3>& p,
        const Vector<float, 3>& a, const Vector<float, 3>& b, const Vector<float, 3>& c
    ) -> Vector<float, 3>
    {
        const Vector<float, 3> ab = b - a;
        const Vector<float, 3> ac = c - a;
        const Vector<float, 3> ap = p - a;
        const float d1 = ab.dot(ap);
        const float d2 = ac.dot(ap);
        if (d1 <= 0.0f && d2 <= 0.0f) return a;

        const Vector<float, 3> bp = p - b;
        const float d3 = ab.dot(bp);
        const float d4 = ac.dot(bp);
        if (d3 >= 0.0f && d4 <= d3) return b;

        const float vc = d1 * d4 - d3 * d2;
        if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f)
        {
            const float v = d1 / (d1 - d3);
            return a + ab * v;
        }

        const Vector<float, 3> cp = p - c;
        const float d5 = ab.dot(cp);
        const float d6 = ac.dot(cp);
        if (d6 >= 0.0f && d5 <= d6) return c;

        const float vb = d5 * d2 - d1 * d6;
        if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f)
        {
            const float w = d2 / (d2 - d6);
            return a + ac * w;
        }

        const float va = d3 * d6 - d5 * d4;
        if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f)
        {
            const float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
            return b + (c - b) * w;
        }

        const float denom = 1.0f / (va + vb + vc);
        const float v = vb * denom;
        const float w = vc * denom;
        return a + ab * v + ac * w;
    }

    // Sutherland-Hodgman polygon clipping against a plane (keep dot(p - plane_pt, plane_n) >= 0)
    auto clip_polygon_against_plane(
        const std::vector<Vector<float, 3>>& poly,
        const Vector<float, 3>& plane_pt,
        const Vector<float, 3>& plane_n
    ) -> std::vector<Vector<float, 3>>
    {
        std::vector<Vector<float, 3>> out;
        if (poly.empty()) return out;

        for (std::size_t i = 0; i < poly.size(); ++i)
        {
            const Vector<float, 3>& a = poly[i];
            const Vector<float, 3>& b = poly[(i + 1) % poly.size()];
            const float da = (a - plane_pt).dot(plane_n);
            const float db = (b - plane_pt).dot(plane_n);

            if (da >= 0.0f) out.push_back(a);
            if ((da >= 0.0f) != (db >= 0.0f))
            {
                const float t = da / (da - db);
                out.push_back(a + (b - a) * t);
            }
        }
        return out;
    }

    auto transform_point(const Matrix4x4& m, const Vector<float, 3>& p) -> Vector<float, 3>
    {
        const Vector<float, 4> r = m * Vector<float, 4>(p.x(), p.y(), p.z(), 1.0f);
        return Vector<float, 3>(r.x(), r.y(), r.z());
    }

    // Support function in world space for GJK/EPA
    auto support_world(const SceneObject& obj, const Vector<float, 3>& dir) -> Vector<float, 3>
    {
        const Vector<float, 3> n = safe_normalize(dir);
        switch (obj.physics().collider)
        {
        case ColliderShape::Sphere:
        {
            const Sphere s = obj.world_sphere();
            return s.center + n * s.radius;
        }
        case ColliderShape::Capsule:
        {
            const Capsule cap = obj.world_capsule();
            const Vector<float, 3> base = (cap.a.dot(n) >= cap.b.dot(n)) ? cap.a : cap.b;
            return base + n * cap.radius;
        }
        case ColliderShape::OBB:
        case ColliderShape::AABB:
        {
            const OBB obb = (obj.physics().collider == ColliderShape::OBB) ? obj.world_obb() : aabb_to_obb(obj.world_bounds());
            Vector<float, 3> p = obb.center;
            const float he[3] = { obb.half_extents.x(), obb.half_extents.y(), obb.half_extents.z() };
            for (int i = 0; i < 3; ++i)
            {
                p += obb.axes[i] * ((n.dot(obb.axes[i]) >= 0.0f) ? he[i] : -he[i]);
            }
            return p;
        }
        case ColliderShape::ConvexHull:
        case ColliderShape::TriangleMesh:
        default:
        {
            const auto& mesh = obj.mesh();
            if (!mesh || mesh->data.vertices.empty()) return obj.transform().position;
            const Matrix4x4 m = obj.model_matrix();
            Vector<float, 3> best = transform_point(m, mesh->data.vertices[0].pos);
            float best_dot = best.dot(n);
            for (std::size_t i = 1; i < mesh->data.vertices.size(); ++i)
            {
                const Vector<float, 3> w = transform_point(m, mesh->data.vertices[i].pos);
                const float d = w.dot(n);
                if (d > best_dot)
                {
                    best_dot = d;
                    best = w;
                }
            }
            return best;
        }
        }
    }

    struct SupportPoint
    {
        Vector<float, 3> p; // a - b (Minkowski difference)
        Vector<float, 3> a;
        Vector<float, 3> b;
    };

    auto minkowski_support(const SceneObject& a, const SceneObject& b, const Vector<float, 3>& dir) -> SupportPoint
    {
        const Vector<float, 3> sa = support_world(a, dir);
        const Vector<float, 3> sb = support_world(b, -dir);
        return SupportPoint{ sa - sb, sa, sb };
    }
}

// =========================================================================
// Primitive Narrowphase Functions (Returning ContactManifold)
// =========================================================================

auto collide_sphere_sphere(const Sphere& a, const Sphere& b) -> ContactManifold
{
    ContactManifold m;
    const Vector<float, 3> delta = b.center - a.center;
    const float dist_sq = delta.dot(delta);
    const float r_sum = a.radius + b.radius;
    if (dist_sq >= r_sum * r_sum) return m;

    const float dist = std::sqrt(dist_sq);
    const Vector<float, 3> normal = (dist > 1e-6f) ? (delta / dist) : Vector<float, 3>(0.0f, 1.0f, 0.0f);
    m.add_point(ContactPoint{ a.center + normal * a.radius, normal, r_sum - dist });
    return m;
}

auto collide_sphere_obb(const Sphere& s, const OBB& obb) -> ContactManifold
{
    ContactManifold m;
    const Vector<float, 3> closest = detail::closest_point_on_obb(s.center, obb);
    const Vector<float, 3> delta = closest - s.center;
    const float dist_sq = delta.dot(delta);
    if (dist_sq >= s.radius * s.radius) return m;

    const float dist = std::sqrt(dist_sq);
    if (dist > 1e-6f)
    {
        m.add_point(ContactPoint{ closest, delta / dist, s.radius - dist });
    }
    else
    {
        // Sphere center inside OBB: push out along shallowest OBB face
        const Vector<float, 3> rel = s.center - obb.center;
        const float he[3] = { obb.half_extents.x(), obb.half_extents.y(), obb.half_extents.z() };
        float min_pen = std::numeric_limits<float>::max();
        Vector<float, 3> best_n(0.0f, 1.0f, 0.0f);
        for (int i = 0; i < 3; ++i)
        {
            const float proj = rel.dot(obb.axes[i]);
            const float pen = he[i] - std::abs(proj);
            if (pen < min_pen)
            {
                min_pen = pen;
                // Normal points from sphere (A) to OBB (B)
                best_n = (proj >= 0.0f) ? -obb.axes[i] : obb.axes[i];
            }
        }
        m.add_point(ContactPoint{ s.center, best_n, min_pen + s.radius });
    }
    return m;
}

auto collide_sphere_aabb(const Sphere& s, const AABB& b) -> ContactManifold
{
    return collide_sphere_obb(s, aabb_to_obb(b));
}

auto collide_sphere_plane(const Sphere& s, const Vector<float, 3>& plane_origin, const Vector<float, 3>& plane_normal) -> ContactManifold
{
    ContactManifold m;
    const float signed_dist = (s.center - plane_origin).dot(plane_normal);
    if (signed_dist >= s.radius || signed_dist < -2.0f) return m;
    m.add_point(ContactPoint{ s.center - plane_normal * signed_dist, -plane_normal, s.radius - signed_dist });
    return m;
}

auto collide_capsule_sphere(const Capsule& cap, const Sphere& s) -> ContactManifold
{
    const Vector<float, 3> p = detail::closest_point_on_segment(s.center, cap.a, cap.b);
    return collide_sphere_sphere(Sphere(p, cap.radius), s);
}

auto collide_capsule_capsule(const Capsule& a, const Capsule& b) -> ContactManifold
{
    const auto [pa, pb] = detail::closest_points_segments(a.a, a.b, b.a, b.b);
    return collide_sphere_sphere(Sphere(pa, a.radius), Sphere(pb, b.radius));
}

auto collide_capsule_obb(const Capsule& cap, const OBB& obb) -> ContactManifold
{
    // Transform capsule endpoints into OBB local space
    auto to_local = [&](const Vector<float, 3>& p) -> Vector<float, 3> {
        const Vector<float, 3> d = p - obb.center;
        return Vector<float, 3>(d.dot(obb.axes[0]), d.dot(obb.axes[1]), d.dot(obb.axes[2]));
    };
    auto to_world = [&](const Vector<float, 3>& lp) -> Vector<float, 3> {
        return obb.center + obb.axes[0] * lp.x() + obb.axes[1] * lp.y() + obb.axes[2] * lp.z();
    };

    const AABB local_box(-obb.half_extents, obb.half_extents);
    const auto [ls, lb] = detail::closest_points_segment_aabb(to_local(cap.a), to_local(cap.b), local_box);
    const Vector<float, 3> ws = to_world(ls);
    const Vector<float, 3> wb = to_world(lb);

    const Vector<float, 3> delta = wb - ws;
    const float dist_sq = delta.dot(delta);
    if (dist_sq >= cap.radius * cap.radius) return {};

    const float dist = std::sqrt(dist_sq);
    if (dist > 1e-6f)
    {
        ContactManifold m;
        m.add_point(ContactPoint{ wb, delta / dist, cap.radius - dist });
        return m;
    }

    // Segment penetrates OBB: fall back to sphere at ws against OBB
    return collide_sphere_obb(Sphere(ws, cap.radius), obb);
}

auto collide_capsule_aabb(const Capsule& cap, const AABB& box) -> ContactManifold
{
    return collide_capsule_obb(cap, aabb_to_obb(box));
}

auto collide_capsule_plane(const Capsule& cap, const Vector<float, 3>& plane_origin, const Vector<float, 3>& plane_normal) -> ContactManifold
{
    ContactManifold m;
    const Vector<float, 3> ends[2] = { cap.a, cap.b };
    for (const auto& e : ends)
    {
        const float sd = (e - plane_origin).dot(plane_normal);
        if (sd < cap.radius && sd > -2.0f)
        {
            m.add_point(ContactPoint{ e - plane_normal * sd, -plane_normal, cap.radius - sd });
        }
    }
    return m;
}

auto collide_obb_plane(const OBB& obb, const Vector<float, 3>& plane_origin, const Vector<float, 3>& plane_normal) -> ContactManifold
{
    ContactManifold m;
    const float he[3] = { obb.half_extents.x(), obb.half_extents.y(), obb.half_extents.z() };
    for (int sx = -1; sx <= 1; sx += 2)
    {
        for (int sy = -1; sy <= 1; sy += 2)
        {
            for (int sz = -1; sz <= 1; sz += 2)
            {
                const Vector<float, 3> corner = obb.center
                    + obb.axes[0] * (static_cast<float>(sx) * he[0])
                    + obb.axes[1] * (static_cast<float>(sy) * he[1])
                    + obb.axes[2] * (static_cast<float>(sz) * he[2]);
                const float sd = (corner - plane_origin).dot(plane_normal);
                if (sd < 0.0f && sd > -2.0f)
                {
                    m.add_point(ContactPoint{ corner - plane_normal * sd, -plane_normal, -sd });
                }
            }
        }
    }
    return m;
}

auto collide_aabb_plane(const AABB& box, const Vector<float, 3>& plane_origin, const Vector<float, 3>& plane_normal) -> ContactManifold
{
    return collide_obb_plane(aabb_to_obb(box), plane_origin, plane_normal);
}

// Full 15-axis SAT + Sutherland-Hodgman face clipping for OBB vs OBB (up to 4 contacts)
auto collide_obb_obb(const OBB& a, const OBB& b) -> ContactManifold
{
    ContactManifold m;
    const float hea[3] = { a.half_extents.x(), a.half_extents.y(), a.half_extents.z() };
    const float heb[3] = { b.half_extents.x(), b.half_extents.y(), b.half_extents.z() };
    const Vector<float, 3> t = b.center - a.center;

    auto project_obb = [](const OBB& obb, const float he[3], const Vector<float, 3>& axis) -> float {
        return he[0] * std::abs(axis.dot(obb.axes[0]))
             + he[1] * std::abs(axis.dot(obb.axes[1]))
             + he[2] * std::abs(axis.dot(obb.axes[2]));
    };

    float min_pen = std::numeric_limits<float>::max();
    Vector<float, 3> best_axis(0.0f, 1.0f, 0.0f);
    int best_code = -1; // 0..2 = A face, 3..5 = B face, 6..14 = edge-edge

    auto test_axis = [&](const Vector<float, 3>& raw_axis, int code, float bias) -> bool {
        const float len_sq = raw_axis.dot(raw_axis);
        if (len_sq < 1e-8f) return true;
        const Vector<float, 3> axis = raw_axis / std::sqrt(len_sq);
        const float ra = project_obb(a, hea, axis);
        const float rb = project_obb(b, heb, axis);
        const float dist = std::abs(t.dot(axis));
        const float pen = (ra + rb) - dist;
        if (pen <= 0.0f) return false;
        if (pen * bias < min_pen)
        {
            min_pen = pen;
            best_axis = (t.dot(axis) >= 0.0f) ? axis : -axis; // From A to B
            best_code = code;
        }
        return true;
    };

    for (int i = 0; i < 3; ++i) if (!test_axis(a.axes[i], i, 1.0f)) return m;
    for (int i = 0; i < 3; ++i) if (!test_axis(b.axes[i], 3 + i, 1.0f)) return m;
    for (int i = 0; i < 3; ++i)
    {
        for (int j = 0; j < 3; ++j)
        {
            if (!test_axis(a.axes[i].cross(b.axes[j]), 6 + i * 3 + j, 1.05f)) return m;
        }
    }

    if (best_code < 0) return m;

    // Edge-edge contact
    if (best_code >= 6)
    {
        const int ia = (best_code - 6) / 3;
        const int ib = (best_code - 6) % 3;

        Vector<float, 3> pa = a.center;
        for (int k = 0; k < 3; ++k)
        {
            if (k != ia) pa += a.axes[k] * ((best_axis.dot(a.axes[k]) >= 0.0f) ? hea[k] : -hea[k]);
        }
        Vector<float, 3> pb = b.center;
        for (int k = 0; k < 3; ++k)
        {
            if (k != ib) pb += b.axes[k] * ((best_axis.dot(b.axes[k]) <= 0.0f) ? heb[k] : -heb[k]);
        }

        const auto [ca, cb] = detail::closest_points_segments(
            pa - a.axes[ia] * hea[ia], pa + a.axes[ia] * hea[ia],
            pb - b.axes[ib] * heb[ib], pb + b.axes[ib] * heb[ib]
        );
        m.add_point(ContactPoint{ (ca + cb) * 0.5f, best_axis, min_pen });
        return m;
    }

    // Face-face contact: clip incident face against reference face's 4 side planes
    const bool ref_is_a = (best_code < 3);
    const OBB& ref = ref_is_a ? a : b;
    const OBB& inc = ref_is_a ? b : a;
    const float* ref_he = ref_is_a ? hea : heb;
    const float* inc_he = ref_is_a ? heb : hea;
    const int ref_idx = ref_is_a ? best_code : (best_code - 3);
    const Vector<float, 3> ref_n = ref_is_a ? best_axis : -best_axis; // Outward normal of reference face

    // Find most anti-parallel face on incident box
    int inc_idx = 0;
    float min_dot = std::numeric_limits<float>::max();
    float inc_sign = 1.0f;
    for (int i = 0; i < 3; ++i)
    {
        const float d = inc.axes[i].dot(ref_n);
        if (d < min_dot) { min_dot = d; inc_idx = i; inc_sign = 1.0f; }
        if (-d < min_dot) { min_dot = -d; inc_idx = i; inc_sign = -1.0f; }
    }

    const int u_inc = (inc_idx + 1) % 3;
    const int v_inc = (inc_idx + 2) % 3;
    const Vector<float, 3> inc_center = inc.center + inc.axes[inc_idx] * (inc_sign * inc_he[inc_idx]);
    const Vector<float, 3> eu = inc.axes[u_inc] * inc_he[u_inc];
    const Vector<float, 3> ev = inc.axes[v_inc] * inc_he[v_inc];

    std::vector<Vector<float, 3>> poly = {
        inc_center - eu - ev,
        inc_center + eu - ev,
        inc_center + eu + ev,
        inc_center - eu + ev
    };

    const int u_ref = (ref_idx + 1) % 3;
    const int v_ref = (ref_idx + 2) % 3;
    const Vector<float, 3> ref_face_center = ref.center + ref_n * ref_he[ref_idx];

    poly = detail::clip_polygon_against_plane(poly, ref_face_center + ref.axes[u_ref] * ref_he[u_ref], -ref.axes[u_ref]);
    poly = detail::clip_polygon_against_plane(poly, ref_face_center - ref.axes[u_ref] * ref_he[u_ref],  ref.axes[u_ref]);
    poly = detail::clip_polygon_against_plane(poly, ref_face_center + ref.axes[v_ref] * ref_he[v_ref], -ref.axes[v_ref]);
    poly = detail::clip_polygon_against_plane(poly, ref_face_center - ref.axes[v_ref] * ref_he[v_ref],  ref.axes[v_ref]);

    for (const auto& p : poly)
    {
        const float pen = (ref_face_center - p).dot(ref_n);
        if (pen > 0.0f)
        {
            m.add_point(ContactPoint{ p + ref_n * (pen * 0.5f), best_axis, pen });
        }
    }

    if (m.empty())
    {
        m.add_point(ContactPoint{ (a.center + b.center) * 0.5f, best_axis, min_pen });
    }
    return m;
}

// =========================================================================
// GJK + EPA for General Convex Shapes
// =========================================================================

auto collide_convex_gjk_epa(const SceneObject& a, const SceneObject& b) -> ContactManifold
{
    ContactManifold m;
    using detail::SupportPoint;

    Vector<float, 3> dir = b.transform().position - a.transform().position;
    if (dir.dot(dir) < 1e-8f) dir = Vector<float, 3>(1.0f, 0.0f, 0.0f);

    std::vector<SupportPoint> simplex;
    simplex.reserve(4);
    simplex.push_back(detail::minkowski_support(a, b, dir));
    dir = -simplex[0].p;

    bool hit = false;
    for (int iter = 0; iter < 32; ++iter)
    {
        if (dir.dot(dir) < 1e-10f) { hit = true; break; }
        const SupportPoint s = detail::minkowski_support(a, b, dir);
        if (s.p.dot(dir) <= 0.0f) return m; // Separated

        simplex.push_back(s);

        if (simplex.size() == 2)
        {
            const Vector<float, 3> ab = simplex[0].p - simplex[1].p;
            const Vector<float, 3> ao = -simplex[1].p;
            if (ab.dot(ao) > 0.0f)
            {
                dir = ab.cross(ao).cross(ab);
            }
            else
            {
                simplex = { simplex[1] };
                dir = ao;
            }
        }
        else if (simplex.size() == 3)
        {
            const Vector<float, 3> a0 = simplex[2].p;
            const Vector<float, 3> b0 = simplex[1].p;
            const Vector<float, 3> c0 = simplex[0].p;
            const Vector<float, 3> ab = b0 - a0;
            const Vector<float, 3> ac = c0 - a0;
            const Vector<float, 3> ao = -a0;
            const Vector<float, 3> abc = ab.cross(ac);

            if (abc.cross(ac).dot(ao) > 0.0f)
            {
                if (ac.dot(ao) > 0.0f)
                {
                    simplex = { simplex[0], simplex[2] };
                    dir = ac.cross(ao).cross(ac);
                }
                else
                {
                    simplex = { simplex[2] };
                    dir = ao;
                }
            }
            else if (ab.cross(abc).dot(ao) > 0.0f)
            {
                if (ab.dot(ao) > 0.0f)
                {
                    simplex = { simplex[1], simplex[2] };
                    dir = ab.cross(ao).cross(ab);
                }
                else
                {
                    simplex = { simplex[2] };
                    dir = ao;
                }
            }
            else
            {
                if (abc.dot(ao) > 0.0f)
                {
                    dir = abc;
                }
                else
                {
                    std::swap(simplex[0], simplex[1]);
                    dir = -abc;
                }
            }
        }
        else if (simplex.size() == 4)
        {
            const Vector<float, 3> a0 = simplex[3].p;
            const Vector<float, 3> b0 = simplex[2].p;
            const Vector<float, 3> c0 = simplex[1].p;
            const Vector<float, 3> d0 = simplex[0].p;
            const Vector<float, 3> ab = b0 - a0;
            const Vector<float, 3> ac = c0 - a0;
            const Vector<float, 3> ad = d0 - a0;
            const Vector<float, 3> ao = -a0;

            const Vector<float, 3> abc = ab.cross(ac);
            const Vector<float, 3> acd = ac.cross(ad);
            const Vector<float, 3> adb = ad.cross(ab);

            if (abc.dot(ao) > 0.0f)
            {
                simplex = { simplex[1], simplex[2], simplex[3] };
                dir = abc;
            }
            else if (acd.dot(ao) > 0.0f)
            {
                simplex = { simplex[0], simplex[1], simplex[3] };
                dir = acd;
            }
            else if (adb.dot(ao) > 0.0f)
            {
                simplex = { simplex[2], simplex[0], simplex[3] };
                dir = adb;
            }
            else
            {
                hit = true;
                break;
            }
        }
    }

    if (!hit) return m;

    // Ensure 4-vertex tetrahedron for EPA
    const Vector<float, 3> seed_dirs[6] = {
        {1,0,0}, {-1,0,0}, {0,1,0}, {0,-1,0}, {0,0,1}, {0,0,-1}
    };
    for (const auto& sd : seed_dirs)
    {
        if (simplex.size() >= 4) break;
        const SupportPoint sp = detail::minkowski_support(a, b, sd);
        bool dup = false;
        for (const auto& ex : simplex)
        {
            if ((ex.p - sp.p).dot(ex.p - sp.p) < 1e-6f) { dup = true; break; }
        }
        if (!dup) simplex.push_back(sp);
    }
    if (simplex.size() < 4) return m;

    // EPA
    std::vector<SupportPoint> verts = simplex;
    struct Face { std::size_t i0, i1, i2; Vector<float, 3> n; float d; };

    auto make_face = [&](std::size_t i0, std::size_t i1, std::size_t i2) -> Face {
        Vector<float, 3> n = (verts[i1].p - verts[i0].p).cross(verts[i2].p - verts[i0].p);
        float len = n.length();
        if (len > 1e-8f) n = n / len;
        else n = Vector<float, 3>(0.0f, 1.0f, 0.0f);
        float d = n.dot(verts[i0].p);
        if (d < 0.0f)
        {
            std::swap(i1, i2);
            n = -n;
            d = -d;
        }
        return Face{ i0, i1, i2, n, d };
    };

    std::vector<Face> faces = {
        make_face(0, 1, 2),
        make_face(0, 3, 1),
        make_face(0, 2, 3),
        make_face(1, 3, 2)
    };

    std::size_t best_face = 0;
    for (int iter = 0; iter < 32; ++iter)
    {
        best_face = 0;
        for (std::size_t i = 1; i < faces.size(); ++i)
        {
            if (faces[i].d < faces[best_face].d) best_face = i;
        }

        const Face& bf = faces[best_face];
        const SupportPoint sp = detail::minkowski_support(a, b, bf.n);
        const float dist = sp.p.dot(bf.n);
        if (dist - bf.d < 1e-4f) break;

        const std::size_t new_idx = verts.size();
        verts.push_back(sp);

        std::vector<std::pair<std::size_t, std::size_t>> edges;
        auto add_edge = [&](std::size_t u, std::size_t v) {
            for (auto it = edges.begin(); it != edges.end(); ++it)
            {
                if (it->first == v && it->second == u)
                {
                    edges.erase(it);
                    return;
                }
            }
            edges.emplace_back(u, v);
        };

        std::vector<Face> remaining;
        remaining.reserve(faces.size());
        for (const auto& f : faces)
        {
            if (f.n.dot(sp.p - verts[f.i0].p) > 0.0f)
            {
                add_edge(f.i0, f.i1);
                add_edge(f.i1, f.i2);
                add_edge(f.i2, f.i0);
            }
            else
            {
                remaining.push_back(f);
            }
        }
        for (const auto& [u, v] : edges)
        {
            remaining.push_back(make_face(u, v, new_idx));
        }
        faces = std::move(remaining);
        if (faces.empty()) return m;
    }

    const Face& f = faces[best_face];
    const Vector<float, 3> p_proj = f.n * f.d;

    // Barycentric coordinates of p_proj on face (v0, v1, v2)
    const Vector<float, 3> v0 = verts[f.i1].p - verts[f.i0].p;
    const Vector<float, 3> v1 = verts[f.i2].p - verts[f.i0].p;
    const Vector<float, 3> v2 = p_proj - verts[f.i0].p;
    const float d00 = v0.dot(v0);
    const float d01 = v0.dot(v1);
    const float d11 = v1.dot(v1);
    const float d20 = v2.dot(v0);
    const float d21 = v2.dot(v1);
    const float denom = d00 * d11 - d01 * d01;
    float w1 = 0.333f, w2 = 0.333f;
    if (std::abs(denom) > 1e-8f)
    {
        w1 = std::clamp((d11 * d20 - d01 * d21) / denom, 0.0f, 1.0f);
        w2 = std::clamp((d00 * d21 - d01 * d20) / denom, 0.0f, 1.0f - w1);
    }
    const float w0 = 1.0f - w1 - w2;

    const Vector<float, 3> ca = verts[f.i0].a * w0 + verts[f.i1].a * w1 + verts[f.i2].a * w2;
    const Vector<float, 3> cb = verts[f.i0].b * w0 + verts[f.i1].b * w1 + verts[f.i2].b * w2;
    // EPA normal points from B to A in Minkowski (A - B); negate so normal points from A to B
    m.add_point(ContactPoint{ (ca + cb) * 0.5f, -f.n, f.d });
    return m;
}

// =========================================================================
// Triangle Mesh & SDF Narrowphase
// =========================================================================

auto collide_with_triangle_mesh(const SceneObject& other, const SceneObject& mesh_obj) -> ContactManifold
{
    ContactManifold m;
    const auto& mesh = mesh_obj.mesh();
    if (!mesh || mesh->data.indices.size() < 3) return m;

    const Matrix4x4 model = mesh_obj.model_matrix();
    const auto& verts = mesh->data.vertices;
    const auto& idx = mesh->data.indices;
    const ColliderShape shape = other.physics().collider;

    const Sphere s = other.world_sphere();
    const Capsule cap = (shape == ColliderShape::Capsule) ? other.world_capsule() : Capsule{};
    const OBB obb = (shape == ColliderShape::OBB || shape == ColliderShape::AABB)
        ? ((shape == ColliderShape::OBB) ? other.world_obb() : aabb_to_obb(other.world_bounds()))
        : OBB{};

    auto test_triangle_index = [&](std::size_t tri_idx) {
        const std::size_t base = tri_idx * 3;
        if (base + 2 >= idx.size()) return;
        const Vector<float, 3> v0 = detail::transform_point(model, verts[idx[base]].pos);
        const Vector<float, 3> v1 = detail::transform_point(model, verts[idx[base + 1]].pos);
        const Vector<float, 3> v2 = detail::transform_point(model, verts[idx[base + 2]].pos);

        // Quick triangle AABB cull against other's sphere
        const Vector<float, 3> tmin = Vector<float, 3>::min(v0, Vector<float, 3>::min(v1, v2));
        const Vector<float, 3> tmax = Vector<float, 3>::max(v0, Vector<float, 3>::max(v1, v2));
        const AABB tri_box(tmin, tmax);
        const Vector<float, 3> q_box = detail::closest_point_on_aabb(s.center, tri_box);
        if ((q_box - s.center).dot(q_box - s.center) > s.radius * s.radius) return;

        if (shape == ColliderShape::Capsule)
        {
            const Vector<float, 3> tri_c = (v0 + v1 + v2) * (1.0f / 3.0f);
            Vector<float, 3> seg_p = detail::closest_point_on_segment(tri_c, cap.a, cap.b);
            Vector<float, 3> tri_p = detail::closest_point_on_triangle(seg_p, v0, v1, v2);
            seg_p = detail::closest_point_on_segment(tri_p, cap.a, cap.b);
            tri_p = detail::closest_point_on_triangle(seg_p, v0, v1, v2);

            const Vector<float, 3> delta = tri_p - seg_p;
            const float d2 = delta.dot(delta);
            if (d2 < cap.radius * cap.radius)
            {
                const float d = std::sqrt(d2);
                const Vector<float, 3> tri_n = detail::safe_normalize((v1 - v0).cross(v2 - v0));
                const Vector<float, 3> n = (d > 1e-6f) ? (delta / d) : -tri_n;
                m.add_point(ContactPoint{ tri_p, n, cap.radius - d });
            }
        }
        else if (shape == ColliderShape::OBB || shape == ColliderShape::AABB)
        {
            const Vector<float, 3> tri_c = (v0 + v1 + v2) * (1.0f / 3.0f);
            const Vector<float, 3> tri_n = detail::safe_normalize((v1 - v0).cross(v2 - v0));
            const float he[3] = { obb.half_extents.x(), obb.half_extents.y(), obb.half_extents.z() };
            const float r_eff = he[0] * std::abs(tri_n.dot(obb.axes[0]))
                              + he[1] * std::abs(tri_n.dot(obb.axes[1]))
                              + he[2] * std::abs(tri_n.dot(obb.axes[2]));
            const float sd = (obb.center - tri_c).dot(tri_n);
            if (sd >= r_eff || sd < -r_eff) return;

            const Vector<float, 3> closest = detail::closest_point_on_triangle(obb.center, v0, v1, v2);
            const Vector<float, 3> obb_p = detail::closest_point_on_obb(closest, obb);
            const Vector<float, 3> delta = closest - obb_p;
            if (delta.dot(delta) <= 1e-6f)
            {
                const float pen = (sd >= 0.0f) ? (r_eff - sd) : (r_eff + sd);
                const Vector<float, 3> n = (sd >= 0.0f) ? -tri_n : tri_n;
                m.add_point(ContactPoint{ closest, n, pen });
            }
        }
        else
        {
            const Vector<float, 3> closest = detail::closest_point_on_triangle(s.center, v0, v1, v2);
            const Vector<float, 3> delta = closest - s.center;
            const float d2 = delta.dot(delta);
            if (d2 < s.radius * s.radius)
            {
                const float d = std::sqrt(d2);
                const Vector<float, 3> tri_n = detail::safe_normalize((v1 - v0).cross(v2 - v0));
                const Vector<float, 3> n = (d > 1e-6f) ? (delta / d) : -tri_n;
                m.add_point(ContactPoint{ closest, n, s.radius - d });
            }
        }
    };

    if (mesh->blas && !mesh->blas->empty())
    {
        // Transform other's world AABB into mesh-local space and query the static BLAS
        const AABB local_query = other.world_bounds().transform(model.inverse());
        mesh->blas->query_aabb(local_query, [&](uint32_t tri_idx) {
            test_triangle_index(tri_idx);
        });
    }
    else
    {
        const std::size_t tri_count = idx.size() / 3;
        for (std::size_t t = 0; t < tri_count; ++t)
        {
            test_triangle_index(t);
        }
    }
    return m;
}

auto collide_with_sdf(const SceneObject& other, const SceneObject& sdf_obj) -> ContactManifold
{
    ContactManifold m;
    const auto& sdf = sdf_obj.physics().sdf;
    if (!sdf || !sdf->eval_local) return m;

    const Matrix4x4 inv_m = sdf_obj.model_matrix().inverse();
    const Quaternion sdf_rot = sdf_obj.transform().rotation;
    const float eps = sdf->gradient_eps;

    auto eval_world = [&](const Vector<float, 3>& wp) -> std::pair<float, Vector<float, 3>> {
        const Vector<float, 3> lp = detail::transform_point(inv_m, wp);
        const float d = sdf->eval_local(lp);
        const Vector<float, 3> grad_l(
            sdf->eval_local(lp + Vector<float, 3>(eps, 0.0f, 0.0f)) - sdf->eval_local(lp - Vector<float, 3>(eps, 0.0f, 0.0f)),
            sdf->eval_local(lp + Vector<float, 3>(0.0f, eps, 0.0f)) - sdf->eval_local(lp - Vector<float, 3>(0.0f, eps, 0.0f)),
            sdf->eval_local(lp + Vector<float, 3>(0.0f, 0.0f, eps)) - sdf->eval_local(lp - Vector<float, 3>(0.0f, 0.0f, eps))
        );
        const Vector<float, 3> n_world = detail::safe_normalize(sdf_rot * grad_l);
        return { d, n_world };
    };

    const ColliderShape shape = other.physics().collider;
    if (shape == ColliderShape::Sphere)
    {
        const Sphere s = other.world_sphere();
        const auto [d, n] = eval_world(s.center);
        if (d < s.radius)
        {
            m.add_point(ContactPoint{ s.center - n * d, -n, s.radius - d });
        }
    }
    else if (shape == ColliderShape::Capsule)
    {
        const Capsule cap = other.world_capsule();
        const Vector<float, 3> pts[3] = { cap.a, (cap.a + cap.b) * 0.5f, cap.b };
        for (const auto& p : pts)
        {
            const auto [d, n] = eval_world(p);
            if (d < cap.radius)
            {
                m.add_point(ContactPoint{ p - n * d, -n, cap.radius - d });
            }
        }
    }
    else
    {
        const OBB obb = (shape == ColliderShape::OBB) ? other.world_obb() : aabb_to_obb(other.world_bounds());
        const float he[3] = { obb.half_extents.x(), obb.half_extents.y(), obb.half_extents.z() };
        for (int sx = -1; sx <= 1; sx += 2)
            for (int sy = -1; sy <= 1; sy += 2)
                for (int sz = -1; sz <= 1; sz += 2)
                {
                    const Vector<float, 3> c = obb.center
                        + obb.axes[0] * (static_cast<float>(sx) * he[0])
                        + obb.axes[1] * (static_cast<float>(sy) * he[1])
                        + obb.axes[2] * (static_cast<float>(sz) * he[2]);
                    const auto [d, n] = eval_world(c);
                    if (d < 0.0f)
                    {
                        m.add_point(ContactPoint{ c - n * d, -n, -d });
                    }
                }
    }
    return m;
}

// =========================================================================
// Unified Narrowphase Dispatcher
// =========================================================================

auto detect_manifold(const SceneObject& a, const SceneObject& b) -> ContactManifold
{
    const ColliderShape sa = a.physics().collider;
    const ColliderShape sb = b.physics().collider;

    // SDF
    if (sb == ColliderShape::SDF) return collide_with_sdf(a, b);
    if (sa == ColliderShape::SDF) { auto m = collide_with_sdf(b, a); m.flip(); return m; }

    // TriangleMesh
    if (sb == ColliderShape::TriangleMesh) return collide_with_triangle_mesh(a, b);
    if (sa == ColliderShape::TriangleMesh) { auto m = collide_with_triangle_mesh(b, a); m.flip(); return m; }

    // Plane
    if (sb == ColliderShape::Plane)
    {
        const Vector<float, 3> po = b.transform().position;
        const Vector<float, 3> pn = b.transform().up().normalize();
        if (sa == ColliderShape::Sphere)  return collide_sphere_plane(a.world_sphere(), po, pn);
        if (sa == ColliderShape::Capsule) return collide_capsule_plane(a.world_capsule(), po, pn);
        if (sa == ColliderShape::OBB)     return collide_obb_plane(a.world_obb(), po, pn);
        return collide_aabb_plane(a.world_bounds(), po, pn);
    }
    if (sa == ColliderShape::Plane)
    {
        auto m = detect_manifold(b, a);
        m.flip();
        return m;
    }

    // ConvexHull -> GJK + EPA
    if (sa == ColliderShape::ConvexHull || sb == ColliderShape::ConvexHull)
    {
        return collide_convex_gjk_epa(a, b);
    }

    // Sphere
    if (sa == ColliderShape::Sphere && sb == ColliderShape::Sphere)
        return collide_sphere_sphere(a.world_sphere(), b.world_sphere());
    if (sa == ColliderShape::Sphere && sb == ColliderShape::AABB)
        return collide_sphere_aabb(a.world_sphere(), b.world_bounds());
    if (sa == ColliderShape::AABB && sb == ColliderShape::Sphere)
    {
        auto m = collide_sphere_aabb(b.world_sphere(), a.world_bounds());
        m.flip();
        return m;
    }
    if (sa == ColliderShape::Sphere && sb == ColliderShape::OBB)
        return collide_sphere_obb(a.world_sphere(), b.world_obb());
    if (sa == ColliderShape::OBB && sb == ColliderShape::Sphere)
    {
        auto m = collide_sphere_obb(b.world_sphere(), a.world_obb());
        m.flip();
        return m;
    }

    // Capsule
    if (sa == ColliderShape::Capsule && sb == ColliderShape::Capsule)
        return collide_capsule_capsule(a.world_capsule(), b.world_capsule());
    if (sa == ColliderShape::Capsule && sb == ColliderShape::Sphere)
        return collide_capsule_sphere(a.world_capsule(), b.world_sphere());
    if (sa == ColliderShape::Sphere && sb == ColliderShape::Capsule)
    {
        auto m = collide_capsule_sphere(b.world_capsule(), a.world_sphere());
        m.flip();
        return m;
    }
    if (sa == ColliderShape::Capsule && sb == ColliderShape::AABB)
        return collide_capsule_aabb(a.world_capsule(), b.world_bounds());
    if (sa == ColliderShape::AABB && sb == ColliderShape::Capsule)
    {
        auto m = collide_capsule_aabb(b.world_capsule(), a.world_bounds());
        m.flip();
        return m;
    }
    if (sa == ColliderShape::Capsule && sb == ColliderShape::OBB)
        return collide_capsule_obb(a.world_capsule(), b.world_obb());
    if (sa == ColliderShape::OBB && sb == ColliderShape::Capsule)
    {
        auto m = collide_capsule_obb(b.world_capsule(), a.world_obb());
        m.flip();
        return m;
    }

    // OBB / AABB combinations (all handled with 4-point SAT + clipping)
    const OBB obb_a = (sa == ColliderShape::OBB) ? a.world_obb() : aabb_to_obb(a.world_bounds());
    const OBB obb_b = (sb == ColliderShape::OBB) ? b.world_obb() : aabb_to_obb(b.world_bounds());
    return collide_obb_obb(obb_a, obb_b);
}

EXPORT_END
