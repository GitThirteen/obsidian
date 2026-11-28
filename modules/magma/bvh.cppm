module;
#include <native/macros.h>
#if defined(__AVX2__)
#include <immintrin.h>
#endif
#if defined(_MSC_VER)
#include <intrin.h>
#endif

// =========================== //
//     MAGMA - BVH MODULE      //
// =========================== //

export module Obsidian.Magma.BVH;

import std;
import Obsidian.Magma.Vector;
import Obsidian.Magma.Matrix;
import Obsidian.Magma.Geometry;

EXPORT(obsidian)

namespace bvh_detail
{
    constexpr auto surface_area(const AABB& b) -> float
    {
        const Vector<float, 3> d = b.max - b.min;
        return 2.0f * (d.x() * d.y() + d.y() * d.z() + d.z() * d.x());
    }

    constexpr auto aabb_intersects(const AABB& a, const AABB& b) -> bool
    {
        return (a.min.x() <= b.max.x() && a.max.x() >= b.min.x()) &&
               (a.min.y() <= b.max.y() && a.max.y() >= b.min.y()) &&
               (a.min.z() <= b.max.z() && a.max.z() >= b.min.z());
    }

    constexpr auto aabb_contains(const AABB& outer, const AABB& inner) -> bool
    {
        return outer.min.x() <= inner.min.x() && outer.max.x() >= inner.max.x() &&
               outer.min.y() <= inner.min.y() && outer.max.y() >= inner.max.y() &&
               outer.min.z() <= inner.min.z() && outer.max.z() >= inner.max.z();
    }

    auto ray_aabb_slab(
        const Ray& ray, const Vector<float, 3>& inv_dir,
        const AABB& box, float max_t, float& out_tmin
    ) -> bool
    {
        const float tx1 = (box.min.x() - ray.origin.x()) * inv_dir.x();
        const float tx2 = (box.max.x() - ray.origin.x()) * inv_dir.x();
        float tmin = std::min(tx1, tx2);
        float tmax = std::max(tx1, tx2);

        const float ty1 = (box.min.y() - ray.origin.y()) * inv_dir.y();
        const float ty2 = (box.max.y() - ray.origin.y()) * inv_dir.y();
        tmin = std::max(tmin, std::min(ty1, ty2));
        tmax = std::min(tmax, std::max(ty1, ty2));

        const float tz1 = (box.min.z() - ray.origin.z()) * inv_dir.z();
        const float tz2 = (box.max.z() - ray.origin.z()) * inv_dir.z();
        tmin = std::max(tmin, std::min(tz1, tz2));
        tmax = std::min(tmax, std::max(tz1, tz2));

        tmin = std::max(tmin, ray.t_min);
        tmax = std::min(tmax, max_t);
        if (tmin > tmax) return false;
        out_tmin = tmin;
        return true;
    }

    auto safe_inv_dir(const Vector<float, 3>& d) -> Vector<float, 3>
    {
        auto inv = [](float v) {
            return (std::abs(v) < 1e-8f) ? (v >= 0.0f ? 1e15f : -1e15f) : (1.0f / v);
        };
        return Vector<float, 3>(inv(d.x()), inv(d.y()), inv(d.z()));
    }

    auto aabb_outside_plane(const AABB& b, const Plane& p) -> bool
    {
        const Vector<float, 3> pos_vertex(
            p.normal.x() >= 0.0f ? b.max.x() : b.min.x(),
            p.normal.y() >= 0.0f ? b.max.y() : b.min.y(),
            p.normal.z() >= 0.0f ? b.max.z() : b.min.z()
        );
        return (pos_vertex.dot(p.normal) + p.distance) < 0.0f;
    }

    auto aabb_intersects_frustum(const AABB& b, const Frustum& f) -> bool
    {
        if (aabb_outside_plane(b, f.left))   return false;
        if (aabb_outside_plane(b, f.right))  return false;
        if (aabb_outside_plane(b, f.top))    return false;
        if (aabb_outside_plane(b, f.bottom)) return false;
        if (aabb_outside_plane(b, f.near))   return false;
        if (aabb_outside_plane(b, f.far))    return false;
        return true;
    }

    auto aabb_min_dist_sq(const AABB& b, const Vector<float, 3>& p) -> float
    {
        const Vector<float, 3> q = Vector<float, 3>::min(Vector<float, 3>::max(p, b.min), b.max);
        const Vector<float, 3> d = q - p;
        return d.dot(d);
    }
}

// =========================================================================
// 1. Dynamic AABB Tree (Scene TLAS)
//    Shared acceleration structure for:
//      - Kadabra physics broadphase
//      - Coarse raycasts, sweeps, and overlap queries
//      - Frustum culling, distance culling, Hi-Z occlusion culling, and LoD
// =========================================================================

namespace SpatialMask
{
    inline constexpr std::uint32_t None             = 0u;
    inline constexpr std::uint32_t Renderable       = 1u << 0;
    inline constexpr std::uint32_t CastsShadows     = 1u << 1;
    inline constexpr std::uint32_t PhysicsStatic    = 1u << 2;
    inline constexpr std::uint32_t PhysicsDynamic   = 1u << 3;
    inline constexpr std::uint32_t PhysicsKinematic = 1u << 4;
    inline constexpr std::uint32_t Character        = 1u << 5;
    inline constexpr std::uint32_t Trigger          = 1u << 6;
    inline constexpr std::uint32_t Volumetric       = 1u << 7;
    inline constexpr std::uint32_t PhysicsAny       = PhysicsStatic | PhysicsDynamic | PhysicsKinematic;
    inline constexpr std::uint32_t All              = 0xFFFFFFFFu;
}

class DynamicAABBTree
{
public:
    static constexpr std::int32_t NULL_NODE = -1;

    struct Node
    {
        AABB box{};
        void* user_data = nullptr;
        std::uint32_t mask = SpatialMask::All; // Bitwise OR of subtree categories
        std::int32_t parent_or_next = NULL_NODE;
        std::int32_t left = NULL_NODE;
        std::int32_t right = NULL_NODE;
        std::int32_t height = -1; // -1 = free node, 0 = leaf

        auto is_leaf() const -> bool { return left == NULL_NODE; }
    };

    float fat_margin = 0.1f;
    float displacement_multiplier = 2.0f;

    auto clear() -> void
    {
        m_nodes.clear();
        m_root = NULL_NODE;
        m_free_list = NULL_NODE;
        m_leaf_count = 0;
    }

    auto leaf_count() const -> std::size_t { return m_leaf_count; }
    auto root_index() const -> std::int32_t { return m_root; }
    auto nodes() const -> const std::vector<Node>& { return m_nodes; }

    auto insert(const AABB& tight_box, void* user_data, std::uint32_t mask = SpatialMask::All) -> std::int32_t
    {
        const std::int32_t proxy = allocate_node();
        const Vector<float, 3> r(fat_margin, fat_margin, fat_margin);
        m_nodes[proxy].box = AABB(tight_box.min - r, tight_box.max + r);
        m_nodes[proxy].user_data = user_data;
        m_nodes[proxy].mask = mask;
        m_nodes[proxy].height = 0;
        insert_leaf(proxy);
        ++m_leaf_count;
        return proxy;
    }

    auto set_mask(std::int32_t proxy, std::uint32_t new_mask) -> void
    {
        if (proxy < 0 || static_cast<std::size_t>(proxy) >= m_nodes.size()) return;
        if (!m_nodes[proxy].is_leaf() || m_nodes[proxy].height < 0) return;
        if (m_nodes[proxy].mask == new_mask) return;

        m_nodes[proxy].mask = new_mask;
        std::int32_t cur = m_nodes[proxy].parent_or_next;
        while (cur != NULL_NODE)
        {
            const std::uint32_t merged = m_nodes[m_nodes[cur].left].mask | m_nodes[m_nodes[cur].right].mask;
            if (m_nodes[cur].mask == merged) break;
            m_nodes[cur].mask = merged;
            cur = m_nodes[cur].parent_or_next;
        }
    }

    auto remove(std::int32_t proxy) -> void
    {
        if (proxy < 0 || static_cast<std::size_t>(proxy) >= m_nodes.size()) return;
        if (!m_nodes[proxy].is_leaf() || m_nodes[proxy].height < 0) return;
        remove_leaf(proxy);
        free_node(proxy);
        if (m_leaf_count > 0) --m_leaf_count;
    }

    // Returns true if the fat AABB was updated (object moved outside its fat margin)
    auto update(std::int32_t proxy, const AABB& tight_box, const Vector<float, 3>& displacement = { 0.0f, 0.0f, 0.0f }) -> bool
    {
        if (proxy < 0 || static_cast<std::size_t>(proxy) >= m_nodes.size()) return false;
        if (bvh_detail::aabb_contains(m_nodes[proxy].box, tight_box)) return false;

        remove_leaf(proxy);

        const Vector<float, 3> r(fat_margin, fat_margin, fat_margin);
        AABB fat(tight_box.min - r, tight_box.max + r);
        const Vector<float, 3> d = displacement * displacement_multiplier;
        if (d.x() < 0.0f) fat.min[0] += d.x(); else fat.max[0] += d.x();
        if (d.y() < 0.0f) fat.min[1] += d.y(); else fat.max[1] += d.y();
        if (d.z() < 0.0f) fat.min[2] += d.z(); else fat.max[2] += d.z();

        m_nodes[proxy].box = fat;
        insert_leaf(proxy);
        return true;
    }

    auto fat_aabb(std::int32_t proxy) const -> AABB
    {
        return m_nodes[proxy].box;
    }

    auto user_data(std::int32_t proxy) const -> void*
    {
        return m_nodes[proxy].user_data;
    }

    auto mask(std::int32_t proxy) const -> std::uint32_t
    {
        return m_nodes[proxy].mask;
    }

    // Overlap query against an AABB with hierarchical category bitmask pruning
    template <typename Callback>
    auto query_aabb(const AABB& query_box, Callback&& on_leaf, std::uint32_t query_mask = SpatialMask::All) const -> void
    {
        if (m_root == NULL_NODE) return;
        std::vector<std::int32_t> stack;
        stack.reserve(64);
        stack.push_back(m_root);

        while (!stack.empty())
        {
            const std::int32_t idx = stack.back();
            stack.pop_back();
            const Node& node = m_nodes[idx];
            if ((node.mask & query_mask) == 0u) continue;
            if (!bvh_detail::aabb_intersects(node.box, query_box)) continue;

            if (node.is_leaf())
            {
                if (!on_leaf(idx, node.user_data)) return;
            }
            else
            {
                stack.push_back(node.left);
                stack.push_back(node.right);
            }
        }
    }

    // Coarse front-to-back ray query; callback returns updated max_dist (or <= 0 to stop)
    template <typename Callback>
    auto query_ray(const Ray& ray, float max_dist, Callback&& on_leaf, std::uint32_t query_mask = SpatialMask::All) const -> void
    {
        if (m_root == NULL_NODE) return;
        if ((m_nodes[m_root].mask & query_mask) == 0u) return;

        const Vector<float, 3> inv_dir = bvh_detail::safe_inv_dir(ray.direction);

        float root_t = 0.0f;
        if (!bvh_detail::ray_aabb_slab(ray, inv_dir, m_nodes[m_root].box, max_dist, root_t)) return;

        struct Entry { std::int32_t idx; float t; };
        std::vector<Entry> stack;
        stack.reserve(64);
        stack.push_back(Entry{ m_root, root_t });

        while (!stack.empty())
        {
            const Entry cur = stack.back();
            stack.pop_back();
            if (cur.t > max_dist) continue;

            const Node& node = m_nodes[cur.idx];
            if ((node.mask & query_mask) == 0u) continue;

            if (node.is_leaf())
            {
                max_dist = on_leaf(cur.idx, node.user_data, max_dist);
                if (max_dist <= 0.0f) return;
            }
            else
            {
                float tl = 0.0f, tr = 0.0f;
                const bool hl = ((m_nodes[node.left].mask & query_mask) != 0u) &&
                    bvh_detail::ray_aabb_slab(ray, inv_dir, m_nodes[node.left].box, max_dist, tl);
                const bool hr = ((m_nodes[node.right].mask & query_mask) != 0u) &&
                    bvh_detail::ray_aabb_slab(ray, inv_dir, m_nodes[node.right].box, max_dist, tr);
                if (hl && hr)
                {
                    if (tl < tr)
                    {
                        stack.push_back(Entry{ node.right, tr });
                        stack.push_back(Entry{ node.left, tl });
                    }
                    else
                    {
                        stack.push_back(Entry{ node.left, tl });
                        stack.push_back(Entry{ node.right, tr });
                    }
                }
                else if (hl) stack.push_back(Entry{ node.left, tl });
                else if (hr) stack.push_back(Entry{ node.right, tr });
            }
        }
    }

    // 3-state Frustum + distance culling traversal on the shared Scene TLAS:
    // When an internal node is FullyInside the frustum, all descendants skip frustum plane tests.
    template <typename Callback>
    auto query_frustum(
        const Frustum& frustum, const Vector<float, 3>& camera_pos, float max_dist,
        Callback&& on_leaf, std::uint32_t query_mask = SpatialMask::Renderable
    ) const -> void
    {
        if (m_root == NULL_NODE) return;
        const float max_dist_sq = max_dist * max_dist;

        struct StackItem { std::int32_t idx; bool fully_inside; };
        std::vector<StackItem> stack;
        stack.reserve(64);
        stack.push_back(StackItem{ m_root, false });

        while (!stack.empty())
        {
            const StackItem item = stack.back();
            stack.pop_back();
            const Node& node = m_nodes[item.idx];
            if ((node.mask & query_mask) == 0u) continue;
            if (bvh_detail::aabb_min_dist_sq(node.box, camera_pos) > max_dist_sq) continue;

            bool inside = item.fully_inside;
            if (!inside)
            {
                const FrustumResult res = frustum.test_aabb(node.box);
                if (res == FrustumResult::Outside) continue;
                inside = (res == FrustumResult::FullyInside);
            }

            if (node.is_leaf())
            {
                on_leaf(item.idx, node.user_data, node.box);
            }
            else
            {
                stack.push_back(StackItem{ node.left, inside });
                stack.push_back(StackItem{ node.right, inside });
            }
        }
    }

    // Generic top-down pruning traversal (for Hi-Z occlusion culling, custom LoD cuts, etc.)
    template <typename NodePredicate, typename LeafCallback>
    auto traverse(NodePredicate&& should_descend, LeafCallback&& on_leaf, std::uint32_t query_mask = SpatialMask::All) const -> void
    {
        if (m_root == NULL_NODE) return;
        std::vector<std::int32_t> stack;
        stack.reserve(64);
        stack.push_back(m_root);

        while (!stack.empty())
        {
            const std::int32_t idx = stack.back();
            stack.pop_back();
            const Node& node = m_nodes[idx];
            if ((node.mask & query_mask) == 0u) continue;
            if (!should_descend(node)) continue;

            if (node.is_leaf())
            {
                on_leaf(idx, node.user_data, node.box);
            }
            else
            {
                stack.push_back(node.left);
                stack.push_back(node.right);
            }
        }
    }

private:
    std::vector<Node> m_nodes;
    std::int32_t m_root = NULL_NODE;
    std::int32_t m_free_list = NULL_NODE;
    std::size_t m_leaf_count = 0;

    auto allocate_node() -> std::int32_t
    {
        if (m_free_list != NULL_NODE)
        {
            const std::int32_t idx = m_free_list;
            m_free_list = m_nodes[idx].parent_or_next;
            m_nodes[idx] = Node{};
            m_nodes[idx].height = 0;
            return idx;
        }
        const std::int32_t idx = static_cast<std::int32_t>(m_nodes.size());
        m_nodes.push_back(Node{});
        m_nodes[idx].height = 0;
        return idx;
    }

    auto free_node(std::int32_t idx) -> void
    {
        m_nodes[idx].parent_or_next = m_free_list;
        m_nodes[idx].height = -1;
        m_nodes[idx].user_data = nullptr;
        m_free_list = idx;
    }

    auto insert_leaf(std::int32_t leaf) -> void
    {
        if (m_root == NULL_NODE)
        {
            m_root = leaf;
            m_nodes[m_root].parent_or_next = NULL_NODE;
            return;
        }

        // Find best sibling using SAH cost
        const AABB leaf_box = m_nodes[leaf].box;
        std::int32_t index = m_root;
        while (!m_nodes[index].is_leaf())
        {
            const std::int32_t left = m_nodes[index].left;
            const std::int32_t right = m_nodes[index].right;
            const float area = bvh_detail::surface_area(m_nodes[index].box);

            const AABB combined = m_nodes[index].box.merge(leaf_box);
            const float combined_area = bvh_detail::surface_area(combined);
            const float cost = 2.0f * combined_area;
            const float inheritance_cost = 2.0f * (combined_area - area);

            auto child_cost = [&](std::int32_t child) -> float {
                const AABB merged = leaf_box.merge(m_nodes[child].box);
                const float merged_area = bvh_detail::surface_area(merged);
                if (m_nodes[child].is_leaf()) return merged_area + inheritance_cost;
                return (merged_area - bvh_detail::surface_area(m_nodes[child].box)) + inheritance_cost;
            };

            const float cost_l = child_cost(left);
            const float cost_r = child_cost(right);
            if (cost < cost_l && cost < cost_r) break;
            index = (cost_l < cost_r) ? left : right;
        }

        const std::int32_t sibling = index;
        const std::int32_t old_parent = m_nodes[sibling].parent_or_next;
        const std::int32_t new_parent = allocate_node();
        m_nodes[new_parent].parent_or_next = old_parent;
        m_nodes[new_parent].box = leaf_box.merge(m_nodes[sibling].box);
        m_nodes[new_parent].mask = m_nodes[leaf].mask | m_nodes[sibling].mask;
        m_nodes[new_parent].height = m_nodes[sibling].height + 1;
        m_nodes[new_parent].left = sibling;
        m_nodes[new_parent].right = leaf;
        m_nodes[sibling].parent_or_next = new_parent;
        m_nodes[leaf].parent_or_next = new_parent;

        if (old_parent != NULL_NODE)
        {
            if (m_nodes[old_parent].left == sibling) m_nodes[old_parent].left = new_parent;
            else m_nodes[old_parent].right = new_parent;
        }
        else
        {
            m_root = new_parent;
        }

        // Walk up refitting AABBs, masks, and applying surface-area rotations
        refit_and_rotate_up(m_nodes[leaf].parent_or_next);
    }

    auto remove_leaf(std::int32_t leaf) -> void
    {
        if (leaf == m_root)
        {
            m_root = NULL_NODE;
            return;
        }

        const std::int32_t parent = m_nodes[leaf].parent_or_next;
        const std::int32_t grand_parent = m_nodes[parent].parent_or_next;
        const std::int32_t sibling = (m_nodes[parent].left == leaf) ? m_nodes[parent].right : m_nodes[parent].left;

        if (grand_parent != NULL_NODE)
        {
            if (m_nodes[grand_parent].left == parent) m_nodes[grand_parent].left = sibling;
            else m_nodes[grand_parent].right = sibling;
            m_nodes[sibling].parent_or_next = grand_parent;
            free_node(parent);

            refit_and_rotate_up(grand_parent);
        }
        else
        {
            m_root = sibling;
            m_nodes[sibling].parent_or_next = NULL_NODE;
            free_node(parent);
        }
    }

    auto refit_and_rotate_up(std::int32_t cur) -> void
    {
        while (cur != NULL_NODE)
        {
            const std::int32_t l = m_nodes[cur].left;
            const std::int32_t r = m_nodes[cur].right;
            m_nodes[cur].height = 1 + std::max(m_nodes[l].height, m_nodes[r].height);
            m_nodes[cur].box = m_nodes[l].box.merge(m_nodes[r].box);
            m_nodes[cur].mask = m_nodes[l].mask | m_nodes[r].mask;

            // Surface-area-driven rotation (Box2D v3 / Bittner et al.)
            rotate_surface_area(cur);

            cur = m_nodes[cur].parent_or_next;
        }
    }

    // Evaluates all 4 single-step tree rotations at node ia and applies the one
    // that strictly reduces child surface area the most (falling back to height balance
    // only on severe height skew >= 4 to prevent degenerate chains).
    auto rotate_surface_area(std::int32_t ia) -> void
    {
        Node& a = m_nodes[ia];
        if (a.is_leaf() || a.height < 2) return;

        const std::int32_t ib = a.left;
        const std::int32_t ic = a.right;
        Node& b = m_nodes[ib];
        Node& c = m_nodes[ic];

        const float area_b = bvh_detail::surface_area(b.box);
        const float area_c = bvh_detail::surface_area(c.box);

        int best_rot = 0; // 1=B<->F, 2=B<->G, 3=C<->D, 4=C<->E
        float best_gain = 0.0f;

        if (!c.is_leaf())
        {
            const std::int32_t if_idx = c.left;
            const std::int32_t ig_idx = c.right;
            const float gain_bf = area_c - bvh_detail::surface_area(b.box.merge(m_nodes[ig_idx].box));
            const float gain_bg = area_c - bvh_detail::surface_area(b.box.merge(m_nodes[if_idx].box));
            if (gain_bf > best_gain) { best_gain = gain_bf; best_rot = 1; }
            if (gain_bg > best_gain) { best_gain = gain_bg; best_rot = 2; }
        }

        if (!b.is_leaf())
        {
            const std::int32_t id_idx = b.left;
            const std::int32_t ie_idx = b.right;
            const float gain_cd = area_b - bvh_detail::surface_area(c.box.merge(m_nodes[ie_idx].box));
            const float gain_ce = area_b - bvh_detail::surface_area(c.box.merge(m_nodes[id_idx].box));
            if (gain_cd > best_gain) { best_gain = gain_cd; best_rot = 3; }
            if (gain_ce > best_gain) { best_gain = gain_ce; best_rot = 4; }
        }

        // Severe height-skew fallback if no SA gain exists (e.g. coinciding boxes)
        if (best_rot == 0)
        {
            const std::int32_t skew = c.height - b.height;
            if (skew >= 4 && !c.is_leaf())
            {
                best_rot = (m_nodes[c.left].height >= m_nodes[c.right].height) ? 1 : 2;
            }
            else if (skew <= -4 && !b.is_leaf())
            {
                best_rot = (m_nodes[b.left].height >= m_nodes[b.right].height) ? 3 : 4;
            }
            else
            {
                return;
            }
        }

        switch (best_rot)
        {
        case 1: // Swap B with F (= C.left)
        {
            const std::int32_t if_idx = c.left;
            const std::int32_t ig_idx = c.right;
            a.left = if_idx;
            m_nodes[if_idx].parent_or_next = ia;
            c.left = ib;
            b.parent_or_next = ic;
            c.box = b.box.merge(m_nodes[ig_idx].box);
            c.mask = b.mask | m_nodes[ig_idx].mask;
            c.height = 1 + std::max(b.height, m_nodes[ig_idx].height);
            a.height = 1 + std::max(m_nodes[if_idx].height, c.height);
            break;
        }
        case 2: // Swap B with G (= C.right)
        {
            const std::int32_t if_idx = c.left;
            const std::int32_t ig_idx = c.right;
            a.left = ig_idx;
            m_nodes[ig_idx].parent_or_next = ia;
            c.right = ib;
            b.parent_or_next = ic;
            c.box = m_nodes[if_idx].box.merge(b.box);
            c.mask = m_nodes[if_idx].mask | b.mask;
            c.height = 1 + std::max(m_nodes[if_idx].height, b.height);
            a.height = 1 + std::max(m_nodes[ig_idx].height, c.height);
            break;
        }
        case 3: // Swap C with D (= B.left)
        {
            const std::int32_t id_idx = b.left;
            const std::int32_t ie_idx = b.right;
            a.right = id_idx;
            m_nodes[id_idx].parent_or_next = ia;
            b.left = ic;
            c.parent_or_next = ib;
            b.box = c.box.merge(m_nodes[ie_idx].box);
            b.mask = c.mask | m_nodes[ie_idx].mask;
            b.height = 1 + std::max(c.height, m_nodes[ie_idx].height);
            a.height = 1 + std::max(b.height, m_nodes[id_idx].height);
            break;
        }
        case 4: // Swap C with E (= B.right)
        {
            const std::int32_t id_idx = b.left;
            const std::int32_t ie_idx = b.right;
            a.right = ie_idx;
            m_nodes[ie_idx].parent_or_next = ia;
            b.right = ic;
            c.parent_or_next = ib;
            b.box = m_nodes[id_idx].box.merge(c.box);
            b.mask = m_nodes[id_idx].mask | c.mask;
            b.height = 1 + std::max(m_nodes[id_idx].height, c.height);
            a.height = 1 + std::max(b.height, m_nodes[ie_idx].height);
            break;
        }
        default:
            break;
        }
    }
};

// =========================================================================
// 2. Static Mesh BLAS (Binned-SAH BVH2 -> SoA BVH8 with AVX2 Traversal)
//    Ported from accel.cpp for:
//      - Fast CPU raycasts (8-wide AVX2 BVH8)
//      - Fast TriangleMesh collision narrowphase (BVH2 AABB queries)
//      - GPU-ready flat BVH2 nodes for Slang compute raytracing
// =========================================================================

struct alignas(32) BVH2Node
{
    AABB bbox{};
    std::uint32_t index = 0;      // Left child index (internal) or first primitive offset (leaf)
    std::uint32_t primitives = 0; // 0 = internal node, >0 = leaf triangle count

    auto is_leaf() const -> bool { return primitives > 0; }
};

struct alignas(32) BVH8Node
{
    float min_x[8]{};
    float min_y[8]{};
    float min_z[8]{};
    float max_x[8]{};
    float max_y[8]{};
    float max_z[8]{};
    std::uint32_t children[8]{}; // Internal: child BVH8 idx; Leaf: (prim_count << 25) | (prim_offset & 0x01FFFFFF)
    std::uint8_t valid_children = 0;
    std::uint8_t _pad[31]{};     // Exact 256 bytes (4 cache lines)
};

struct MeshRayHit
{
    bool hit = false;
    float t = std::numeric_limits<float>::infinity();
    float u = 0.0f;
    float v = 0.0f;
    std::uint32_t triangle_index = 0;
    Vector<float, 3> normal{ 0.0f, 1.0f, 0.0f };
};

class StaticMeshBVH
{
public:
    static constexpr std::uint32_t LEAF_THRESHOLD = 4;
    static constexpr std::uint32_t MAX_LEAF_PRIMS = 127; // Fits in 7 bits of BVH8 child payload
    static constexpr std::size_t SAH_BUCKETS = 24;

    auto empty() const -> bool { return m_bvh2_nodes.empty(); }
    auto bvh2_nodes() const -> const std::vector<BVH2Node>& { return m_bvh2_nodes; }
    auto bvh8_nodes() const -> const std::vector<BVH8Node>& { return m_bvh8_nodes; }
    auto triangle_indices() const -> const std::vector<std::uint32_t>& { return m_tri_order; }

    template <typename VertexT>
    auto build(const std::vector<VertexT>& vertices, const std::vector<std::uint32_t>& indices) -> void
    {
        m_bvh2_nodes.clear();
        m_bvh8_nodes.clear();
        m_tri_order.clear();
        m_tris.clear();
        m_ordered_tris.clear();

        const std::uint32_t tri_count = static_cast<std::uint32_t>(indices.size() / 3);
        if (tri_count == 0) return;

        m_tris.resize(tri_count);
        m_tri_order.resize(tri_count);
        for (std::uint32_t t = 0; t < tri_count; ++t)
        {
            const Vector<float, 3>& v0 = vertices[indices[t * 3 + 0]].pos;
            const Vector<float, 3>& v1 = vertices[indices[t * 3 + 1]].pos;
            const Vector<float, 3>& v2 = vertices[indices[t * 3 + 2]].pos;
            TriData td;
            td.v0 = v0;
            td.e1 = v1 - v0;
            td.e2 = v2 - v0;
            td.bbox = AABB(
                Vector<float, 3>::min(v0, Vector<float, 3>::min(v1, v2)),
                Vector<float, 3>::max(v0, Vector<float, 3>::max(v1, v2))
            );
            td.centroid = (v0 + v1 + v2) * (1.0f / 3.0f);
            m_tris[t] = td;
            m_tri_order[t] = t;
        }

        m_bvh2_nodes.resize(2 * tri_count);
        m_total_nodes = 1;
        m_bvh2_nodes[0].index = 0;
        m_bvh2_nodes[0].primitives = tri_count;

        build_recursive(0);
        m_bvh2_nodes.resize(m_total_nodes);

        // Reorder triangles into leaf-contiguous layout for L1 cache locality during traversal
        m_ordered_tris.resize(tri_count);
        for (std::uint32_t i = 0; i < tri_count; ++i)
        {
            m_ordered_tris[i] = m_tris[m_tri_order[i]];
        }
        m_tris.clear();
        m_tris.shrink_to_fit();

        m_bvh8_nodes.reserve(std::max<std::size_t>(1, m_total_nodes / 4));
        flatten_to_bvh8(0);
    }

    // Fast AABB query over triangles in mesh-local space (used by Kadabra TriangleMesh collision)
    template <typename Callback>
    auto query_aabb(const AABB& local_box, Callback&& on_triangle) const -> void
    {
        if (m_bvh2_nodes.empty()) return;
        std::uint32_t stack[128];
        int sp = 0;
        stack[sp++] = 0;

        while (sp > 0)
        {
            const BVH2Node& node = m_bvh2_nodes[stack[--sp]];
            if (!bvh_detail::aabb_intersects(node.bbox, local_box)) continue;

            if (node.is_leaf())
            {
                for (std::uint32_t i = 0; i < node.primitives; ++i)
                {
                    const std::uint32_t ordered_idx = node.index + i;
                    if (bvh_detail::aabb_intersects(m_ordered_tris[ordered_idx].bbox, local_box))
                    {
                        on_triangle(m_tri_order[ordered_idx]);
                    }
                }
            }
            else
            {
                stack[sp++] = node.index;
                stack[sp++] = node.index + 1;
            }
        }
    }

    // Fast local-space ray intersection using SoA BVH8 (+ AVX2 FMA & front-to-back ordered traversal)
    auto ray_intersect(const Ray& local_ray, float max_dist, bool shadow_ray = false) const -> MeshRayHit
    {
        MeshRayHit best;
        if (m_bvh8_nodes.empty()) return best;

        float closest_t = max_dist;
        const Vector<float, 3> inv_dir = bvh_detail::safe_inv_dir(local_ray.direction);

#if defined(__AVX2__)
        const __m256 ray_idx = _mm256_set1_ps(inv_dir.x());
        const __m256 ray_idy = _mm256_set1_ps(inv_dir.y());
        const __m256 ray_idz = _mm256_set1_ps(inv_dir.z());
        const __m256 neg_ox_idx = _mm256_set1_ps(-local_ray.origin.x() * inv_dir.x());
        const __m256 neg_oy_idy = _mm256_set1_ps(-local_ray.origin.y() * inv_dir.y());
        const __m256 neg_oz_idz = _mm256_set1_ps(-local_ray.origin.z() * inv_dir.z());
        const __m256 ray_tmin = _mm256_set1_ps(local_ray.t_min);
#endif

        struct StackEntry { std::uint32_t node_idx; float tmin; };
        StackEntry stack[256];
        int sp = 0;
        stack[sp++] = StackEntry{ 0, local_ray.t_min };

        while (sp > 0)
        {
            const StackEntry cur = stack[--sp];
            if (cur.tmin > closest_t) continue;

            const BVH8Node& node = m_bvh8_nodes[cur.node_idx];

            alignas(32) float child_tmin[8];
            int hit_mask = 0;
#if defined(__AVX2__)
            const __m256 t1x = _mm256_fmadd_ps(_mm256_load_ps(node.min_x), ray_idx, neg_ox_idx);
            const __m256 t2x = _mm256_fmadd_ps(_mm256_load_ps(node.max_x), ray_idx, neg_ox_idx);
            const __m256 t1y = _mm256_fmadd_ps(_mm256_load_ps(node.min_y), ray_idy, neg_oy_idy);
            const __m256 t2y = _mm256_fmadd_ps(_mm256_load_ps(node.max_y), ray_idy, neg_oy_idy);
            const __m256 t1z = _mm256_fmadd_ps(_mm256_load_ps(node.min_z), ray_idz, neg_oz_idz);
            const __m256 t2z = _mm256_fmadd_ps(_mm256_load_ps(node.max_z), ray_idz, neg_oz_idz);

            __m256 tmin = _mm256_max_ps(_mm256_min_ps(t1x, t2x), _mm256_max_ps(_mm256_min_ps(t1y, t2y), _mm256_min_ps(t1z, t2z)));
            __m256 tmax = _mm256_min_ps(_mm256_max_ps(t1x, t2x), _mm256_min_ps(_mm256_max_ps(t1y, t2y), _mm256_max_ps(t1z, t2z)));

            tmin = _mm256_max_ps(tmin, ray_tmin);
            tmax = _mm256_min_ps(tmax, _mm256_set1_ps(closest_t));
            _mm256_store_ps(child_tmin, tmin);
            hit_mask = _mm256_movemask_ps(_mm256_cmp_ps(tmin, tmax, _CMP_LE_OQ));
            hit_mask &= (1 << node.valid_children) - 1;
#else
            for (std::uint8_t c = 0; c < node.valid_children; ++c)
            {
                const AABB child_box(
                    Vector<float, 3>(node.min_x[c], node.min_y[c], node.min_z[c]),
                    Vector<float, 3>(node.max_x[c], node.max_y[c], node.max_z[c])
                );
                float t_hit = 0.0f;
                if (bvh_detail::ray_aabb_slab(local_ray, inv_dir, child_box, closest_t, t_hit))
                {
                    child_tmin[c] = t_hit;
                    hit_mask |= (1 << c);
                }
            }
#endif

            // Collect hit internal children for front-to-back ordering; intersect leaves immediately
            StackEntry internal_hits[8];
            int internal_count = 0;

            while (hit_mask)
            {
#if defined(_MSC_VER)
                unsigned long child_idx = 0;
                _BitScanForward(&child_idx, static_cast<unsigned long>(hit_mask));
#else
                const std::uint32_t child_idx = static_cast<std::uint32_t>(__builtin_ctz(hit_mask));
#endif
                hit_mask &= hit_mask - 1;

                if (child_tmin[child_idx] > closest_t) continue;

                const std::uint32_t data = node.children[child_idx];
                const std::uint32_t prims = data >> 25;
                if (prims == 0)
                {
                    internal_hits[internal_count++] = StackEntry{ data, child_tmin[child_idx] };
                    continue;
                }

                const std::uint32_t offset = data & 0x01FFFFFFu;
                for (std::uint32_t i = 0; i < prims; ++i)
                {
                    const std::uint32_t ordered_idx = offset + i;
                    const TriData& tri = m_ordered_tris[ordered_idx];
                    float t = 0.0f, u = 0.0f, v = 0.0f;
                    if (intersect_triangle(tri, local_ray, closest_t, t, u, v))
                    {
                        closest_t = t;
                        best.hit = true;
                        best.t = t;
                        best.u = u;
                        best.v = v;
                        best.triangle_index = m_tri_order[ordered_idx];
                        best.normal = tri.e1.cross(tri.e2).normalize();
                        if (best.normal.dot(local_ray.direction) > 0.0f) best.normal = -best.normal;
                        if (shadow_ray) return best;
                    }
                }
            }

            // Sort internal hits descending by tmin (insertion sort for <= 8 items) so nearest is popped first
            for (int i = 1; i < internal_count; ++i)
            {
                const StackEntry key = internal_hits[i];
                int j = i - 1;
                while (j >= 0 && internal_hits[j].tmin < key.tmin)
                {
                    internal_hits[j + 1] = internal_hits[j];
                    --j;
                }
                internal_hits[j + 1] = key;
            }

            for (int i = 0; i < internal_count; ++i)
            {
                if (internal_hits[i].tmin <= closest_t && sp < 256)
                {
                    stack[sp++] = internal_hits[i];
                }
            }
        }
        return best;
    }

private:
    struct TriData
    {
        Vector<float, 3> v0;
        Vector<float, 3> e1;
        Vector<float, 3> e2;
        AABB bbox;
        Vector<float, 3> centroid;
    };

    std::vector<TriData> m_tris;
    std::vector<TriData> m_ordered_tris;
    std::vector<std::uint32_t> m_tri_order;
    std::vector<BVH2Node> m_bvh2_nodes;
    std::vector<BVH8Node> m_bvh8_nodes;
    std::uint32_t m_total_nodes = 0;

    static auto intersect_triangle(
        const TriData& tri, const Ray& ray, float max_t,
        float& out_t, float& out_u, float& out_v
    ) -> bool
    {
        const Vector<float, 3> h = ray.direction.cross(tri.e2);
        const float a = tri.e1.dot(h);
        if (std::abs(a) < 1e-8f) return false;
        const float f = 1.0f / a;
        const Vector<float, 3> s = ray.origin - tri.v0;
        const float u = f * s.dot(h);
        if (u < 0.0f || u > 1.0f) return false;
        const Vector<float, 3> q = s.cross(tri.e1);
        const float v = f * ray.direction.dot(q);
        if (v < 0.0f || u + v > 1.0f) return false;
        const float t = f * tri.e2.dot(q);
        if (t < ray.t_min || t >= max_t) return false;
        out_t = t;
        out_u = u;
        out_v = v;
        return true;
    }

    auto compute_node_bbox(std::uint32_t node_idx) -> void
    {
        BVH2Node& node = m_bvh2_nodes[node_idx];
        AABB box = m_tris[m_tri_order[node.index]].bbox;
        for (std::uint32_t i = 1; i < node.primitives; ++i)
        {
            box = box.merge(m_tris[m_tri_order[node.index + i]].bbox);
        }
        node.bbox = box;
    }

    auto build_recursive(std::uint32_t node_idx) -> void
    {
        compute_node_bbox(node_idx);
        BVH2Node& node = m_bvh2_nodes[node_idx];
        if (node.primitives <= LEAF_THRESHOLD) return;

        // Compute centroid bounds across all 3 axes
        Vector<float, 3> cmin = m_tris[m_tri_order[node.index]].centroid;
        Vector<float, 3> cmax = cmin;
        for (std::uint32_t i = 1; i < node.primitives; ++i)
        {
            const Vector<float, 3>& c = m_tris[m_tri_order[node.index + i]].centroid;
            cmin = Vector<float, 3>::min(cmin, c);
            cmax = Vector<float, 3>::max(cmax, c);
        }

        const Vector<float, 3> extent = cmax - cmin;
        const float parent_area = std::max(bvh_detail::surface_area(node.bbox), 1e-8f);

        // Evaluate 24-bin SAH across all 3 axes in O(B) via prefix/suffix scans
        int best_axis = -1;
        std::size_t best_bucket = 0;
        float best_cost = std::numeric_limits<float>::max();

        struct Bucket { AABB bbox; std::uint32_t count = 0; bool valid = false; };
        std::array<Bucket, SAH_BUCKETS> buckets{};
        std::array<float, SAH_BUCKETS - 1> left_area{};
        std::array<std::uint32_t, SAH_BUCKETS - 1> left_count{};

        for (int axis = 0; axis < 3; ++axis)
        {
            if (extent[axis] <= 1e-7f) continue;

            buckets.fill(Bucket{});
            const float inv_ext = 1.0f / extent[axis];

            for (std::uint32_t i = 0; i < node.primitives; ++i)
            {
                const TriData& tri = m_tris[m_tri_order[node.index + i]];
                const float norm = (tri.centroid[axis] - cmin[axis]) * inv_ext;
                const std::size_t b = std::min(static_cast<std::size_t>(norm * static_cast<float>(SAH_BUCKETS)), SAH_BUCKETS - 1);
                buckets[b].bbox = buckets[b].valid ? buckets[b].bbox.merge(tri.bbox) : tri.bbox;
                buckets[b].valid = true;
                ++buckets[b].count;
            }

            // Left-to-right prefix scan
            AABB running_box;
            bool running_valid = false;
            std::uint32_t running_count = 0;
            for (std::size_t s = 0; s < SAH_BUCKETS - 1; ++s)
            {
                if (buckets[s].valid)
                {
                    running_box = running_valid ? running_box.merge(buckets[s].bbox) : buckets[s].bbox;
                    running_valid = true;
                    running_count += buckets[s].count;
                }
                left_area[s] = running_valid ? bvh_detail::surface_area(running_box) : 0.0f;
                left_count[s] = running_count;
            }

            // Right-to-left suffix scan + cost evaluation
            running_valid = false;
            running_count = 0;
            for (std::size_t s = SAH_BUCKETS - 1; s > 0; --s)
            {
                if (buckets[s].valid)
                {
                    running_box = running_valid ? running_box.merge(buckets[s].bbox) : buckets[s].bbox;
                    running_valid = true;
                    running_count += buckets[s].count;
                }
                const std::size_t split_idx = s - 1;
                const std::uint32_t cl = left_count[split_idx];
                const std::uint32_t cr = running_count;
                if (cl == 0 || cr == 0) continue;

                const float ra = running_valid ? bvh_detail::surface_area(running_box) : 0.0f;
                const float cost = 0.125f + (left_area[split_idx] * static_cast<float>(cl) + ra * static_cast<float>(cr)) / parent_area;
                if (cost < best_cost)
                {
                    best_cost = cost;
                    best_axis = axis;
                    best_bucket = split_idx;
                }
            }
        }

        std::uint32_t split_count = std::numeric_limits<std::uint32_t>::max();
        if (best_axis >= 0 && (best_cost < static_cast<float>(node.primitives) || node.primitives > MAX_LEAF_PRIMS))
        {
            const float inv_ext = 1.0f / extent[best_axis];
            auto begin_it = m_tri_order.begin() + node.index;
            auto end_it = begin_it + node.primitives;
            auto mid_it = std::partition(begin_it, end_it, [&](std::uint32_t tri_idx) {
                const float norm = (m_tris[tri_idx].centroid[best_axis] - cmin[best_axis]) * inv_ext;
                const std::size_t b = std::min(static_cast<std::size_t>(norm * static_cast<float>(SAH_BUCKETS)), SAH_BUCKETS - 1);
                return b <= best_bucket;
            });
            split_count = static_cast<std::uint32_t>(std::distance(begin_it, mid_it));
            if (split_count == 0 || split_count == node.primitives)
            {
                if (node.primitives > MAX_LEAF_PRIMS) split_count = node.primitives / 2;
                else return;
            }
        }
        else if (node.primitives > MAX_LEAF_PRIMS)
        {
            split_count = node.primitives / 2;
        }
        else
        {
            return;
        }

        const std::uint32_t left_idx = m_total_nodes++;
        const std::uint32_t right_idx = m_total_nodes++;
        m_bvh2_nodes[left_idx].index = node.index;
        m_bvh2_nodes[left_idx].primitives = split_count;
        m_bvh2_nodes[right_idx].index = node.index + split_count;
        m_bvh2_nodes[right_idx].primitives = node.primitives - split_count;

        node.index = left_idx;
        node.primitives = 0;

        build_recursive(left_idx);
        build_recursive(right_idx);
    }

    auto flatten_to_bvh8(std::uint32_t bvh2_root) -> std::uint32_t
    {
        const std::uint32_t bvh8_idx = static_cast<std::uint32_t>(m_bvh8_nodes.size());
        m_bvh8_nodes.push_back(BVH8Node{});

        std::uint32_t children[8]{};
        std::uint32_t count = 1;
        children[0] = bvh2_root;

        while (count < 8)
        {
            int largest_i = -1;
            float largest_area = -1.0f;
            for (std::uint32_t i = 0; i < count; ++i)
            {
                const BVH2Node& c = m_bvh2_nodes[children[i]];
                if (c.is_leaf()) continue;
                const float area = bvh_detail::surface_area(c.bbox);
                if (area > largest_area)
                {
                    largest_area = area;
                    largest_i = static_cast<int>(i);
                }
            }
            if (largest_i < 0) break;

            const BVH2Node& split_node = m_bvh2_nodes[children[largest_i]];
            children[largest_i] = split_node.index;
            children[count++] = split_node.index + 1;
        }

        BVH8Node out{};
        out.valid_children = static_cast<std::uint8_t>(count);
        for (std::uint32_t i = 0; i < 8; ++i)
        {
            if (i < count)
            {
                const BVH2Node& c = m_bvh2_nodes[children[i]];
                out.min_x[i] = c.bbox.min.x();
                out.min_y[i] = c.bbox.min.y();
                out.min_z[i] = c.bbox.min.z();
                out.max_x[i] = c.bbox.max.x();
                out.max_y[i] = c.bbox.max.y();
                out.max_z[i] = c.bbox.max.z();
                out.children[i] = c.is_leaf()
                    ? ((c.primitives << 25) | (c.index & 0x01FFFFFFu))
                    : flatten_to_bvh8(children[i]);
            }
            else
            {
                out.min_x[i] = std::numeric_limits<float>::infinity();
                out.min_y[i] = std::numeric_limits<float>::infinity();
                out.min_z[i] = std::numeric_limits<float>::infinity();
                out.max_x[i] = -std::numeric_limits<float>::infinity();
                out.max_y[i] = -std::numeric_limits<float>::infinity();
                out.max_z[i] = -std::numeric_limits<float>::infinity();
                out.children[i] = 0;
            }
        }
        m_bvh8_nodes[bvh8_idx] = out;
        return bvh8_idx;
    }
};

EXPORT_END
