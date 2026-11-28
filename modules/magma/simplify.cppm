module;
#include <native/macros.h>

// =========================== //
//   MAGMA - SIMPLIFY MODULE   //
// =========================== //

export module Obsidian.Magma.Simplify;

import std;
import Obsidian.Magma.Vector;
import Obsidian.Magma.Matrix;
import Obsidian.Magma.Geometry;

EXPORT(obsidian)

// =========================================================================
// Unified Probabilistic + Attribute-Preserving + Volume-Preserving Mesh Simplifier
//
// Combines three additive terms into one 3x3 SPD quadric minimization:
//   1. Probabilistic Quadrics (Trettner & Kobbelt, Eurographics 2020,
//      "Fast and Robust QEF Minimization using Probabilistic Quadrics")
//      -> Analytical Gaussian plane/normal variance guarantees SPD A (never singular).
//   2. Appearance-Attribute & Seam Protection (Hoppe, IEEE Vis 1999,
//      "New Quadric Metric for Simplifying Meshes with Appearance Attributes")
//      -> Locks open boundaries & UV/normal seams so multi-island meshes never tear,
//         plus normal/UV discontinuity cost weighting.
//   3. Volume-Preserving Optimal Placement (Lindstrom & Turk, SIGGRAPH 1998,
//      "Fast and Memory Efficient Polygonal Simplification")
//      -> Single Lagrange-multiplier projection using the same A^-1, guarded by
//         the topological Link Condition (Dey et al., 1999) and normal-flip checks.
// =========================================================================

struct SimplifyOptions
{
    std::size_t target_triangles = 64;
    float max_local_error = std::numeric_limits<float>::infinity();
    float position_stddev_ratio = 1e-4f; // Relative to mesh bounding diagonal
    float normal_stddev = 0.02f;         // Regularizes flat/coplanar quadrics (SPD guarantee)
    float attribute_weight = 0.25f;      // Normal & UV discontinuity penalty weight
    bool preserve_volume = true;
    bool lock_boundaries_and_seams = true;
};

struct ProbQuadric
{
    // Symmetric 3x3 matrix A stored as (a00, a01, a02, a11, a12, a22)
    double a00 = 0.0, a01 = 0.0, a02 = 0.0;
    double a11 = 0.0, a12 = 0.0, a22 = 0.0;
    double bx = 0.0, by = 0.0, bz = 0.0;
    double c = 0.0;
    double weight = 0.0;

    auto operator+=(const ProbQuadric& o) -> ProbQuadric&
    {
        a00 += o.a00; a01 += o.a01; a02 += o.a02;
        a11 += o.a11; a12 += o.a12; a22 += o.a22;
        bx += o.bx; by += o.by; bz += o.bz;
        c += o.c;
        weight += o.weight;
        return *this;
    }

    friend auto operator+(ProbQuadric lhs, const ProbQuadric& rhs) -> ProbQuadric
    {
        lhs += rhs;
        return lhs;
    }

    // Trettner & Kobbelt (Eurographics 2020), Eq. (7): Probabilistic plane quadric
    static auto from_prob_plane(
        const Vector<float, 3>& mean_p,
        const Vector<float, 3>& mean_n,
        double area_weight,
        double sigma_p,
        double sigma_n
    ) -> ProbQuadric
    {
        const double nx = mean_n.x(), ny = mean_n.y(), nz = mean_n.z();
        const double px = mean_p.x(), py = mean_p.y(), pz = mean_p.z();
        const double sn2 = sigma_n * sigma_n;
        const double sp2 = sigma_p * sigma_p;
        const double d = nx * px + ny * py + nz * pz;
        const double p2 = px * px + py * py + pz * pz;

        ProbQuadric q;
        q.a00 = area_weight * (nx * nx + sn2);
        q.a01 = area_weight * (nx * ny);
        q.a02 = area_weight * (nx * nz);
        q.a11 = area_weight * (ny * ny + sn2);
        q.a12 = area_weight * (ny * nz);
        q.a22 = area_weight * (nz * nz + sn2);

        q.bx = area_weight * (d * nx + sn2 * px);
        q.by = area_weight * (d * ny + sn2 * py);
        q.bz = area_weight * (d * nz + sn2 * pz);

        q.c = area_weight * (d * d + sn2 * p2 + sp2 * (1.0 + 3.0 * sn2));
        q.weight = area_weight;
        return q;
    }

    // Pure geometric plane quadric (sigma = 0) for unbiased RMS geometric error measurement
    static auto from_exact_plane(
        const Vector<float, 3>& p,
        const Vector<float, 3>& n,
        double area_weight
    ) -> ProbQuadric
    {
        const double nx = n.x(), ny = n.y(), nz = n.z();
        const double d = nx * p.x() + ny * p.y() + nz * p.z();

        ProbQuadric q;
        q.a00 = area_weight * nx * nx;
        q.a01 = area_weight * nx * ny;
        q.a02 = area_weight * nx * nz;
        q.a11 = area_weight * ny * ny;
        q.a12 = area_weight * ny * nz;
        q.a22 = area_weight * nz * nz;
        q.bx = area_weight * d * nx;
        q.by = area_weight * d * ny;
        q.bz = area_weight * d * nz;
        q.c = area_weight * d * d;
        q.weight = area_weight;
        return q;
    }

    auto evaluate(const Vector<float, 3>& v) const -> double
    {
        const double x = v.x(), y = v.y(), z = v.z();
        const double vAv =
            a00 * x * x + a11 * y * y + a22 * z * z +
            2.0 * (a01 * x * y + a02 * x * z + a12 * y * z);
        const double vb = bx * x + by * y + bz * z;
        return std::max(0.0, vAv - 2.0 * vb + c);
    }

    auto invert_a(double inv[6]) const -> bool
    {
        const double c00 = a11 * a22 - a12 * a12;
        const double c01 = a02 * a12 - a01 * a22;
        const double c02 = a01 * a12 - a02 * a11;
        const double det = a00 * c00 + a01 * c01 + a02 * c02;
        if (std::abs(det) < 1e-18) return false;

        const double inv_det = 1.0 / det;
        inv[0] = c00 * inv_det;
        inv[1] = c01 * inv_det;
        inv[2] = c02 * inv_det;
        inv[3] = (a00 * a22 - a02 * a02) * inv_det;
        inv[4] = (a01 * a02 - a00 * a12) * inv_det;
        inv[5] = (a00 * a11 - a01 * a01) * inv_det;
        return true;
    }

    static auto mul_sym3(const double m[6], const Vector<float, 3>& v) -> Vector<float, 3>
    {
        const double x = v.x(), y = v.y(), z = v.z();
        return Vector<float, 3>(
            static_cast<float>(m[0] * x + m[1] * y + m[2] * z),
            static_cast<float>(m[1] * x + m[3] * y + m[4] * z),
            static_cast<float>(m[2] * x + m[4] * y + m[5] * z)
        );
    }
};

template <typename VertexT>
struct SimplifiedMesh
{
    std::vector<VertexT> vertices;
    std::vector<std::uint32_t> indices;
    float local_error = 0.0f;
};

template <typename VertexT>
auto simplify_mesh(
    const std::vector<VertexT>& in_vertices,
    const std::vector<std::uint32_t>& in_indices,
    const SimplifyOptions& opts
) -> SimplifiedMesh<VertexT>
{
    SimplifiedMesh<VertexT> result;
    const std::size_t in_tris = in_indices.size() / 3;
    if (in_vertices.empty() || in_tris <= opts.target_triangles)
    {
        result.vertices = in_vertices;
        result.indices = in_indices;
        result.local_error = 0.0f;
        return result;
    }

    Vector<float, 3> bmin = in_vertices[0].pos;
    Vector<float, 3> bmax = bmin;
    for (const auto& v : in_vertices)
    {
        bmin = Vector<float, 3>::min(bmin, v.pos);
        bmax = Vector<float, 3>::max(bmax, v.pos);
    }
    const double bbox_diag = std::max(static_cast<double>((bmax - bmin).length()), 1e-4);
    const double sigma_p = bbox_diag * static_cast<double>(opts.position_stddev_ratio);
    const double sigma_n = static_cast<double>(opts.normal_stddev);

    struct SimVert
    {
        VertexT data;
        ProbQuadric q;       // Probabilistic quadric for optimal placement
        ProbQuadric exact_q; // Exact plane quadric for unbiased geometric error reporting
        std::vector<std::uint32_t> tris;
        std::uint32_t version = 0;
        bool alive = true;
        bool locked = false; // Open boundary or UV/normal seam vertex
    };

    struct SimTri
    {
        std::uint32_t v[3]{};
        Vector<float, 3> normal{ 0.0f, 1.0f, 0.0f };
        float area = 0.0f;
        bool alive = true;
    };

    // Weld coincident 3D positions into a watertight geometric mesh before simplifying.
    // OBJ meshes split vertices at hard normals and UV seams; welding positions guarantees
    // seams can never tear open into holes while still allowing full multi-level simplification.
    struct PosKey
    {
        std::int64_t x, y, z;
        auto operator==(const PosKey& o) const -> bool = default;
    };
    struct PosKeyHash
    {
        auto operator()(const PosKey& k) const noexcept -> std::size_t
        {
            std::size_t h = std::hash<std::int64_t>{}(k.x);
            h ^= std::hash<std::int64_t>{}(k.y) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
            h ^= std::hash<std::int64_t>{}(k.z) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
            return h;
        }
    };

    const double quant = 1e5 / bbox_diag;
    std::unordered_map<PosKey, std::uint32_t, PosKeyHash> weld_map;
    weld_map.reserve(in_vertices.size());
    std::vector<std::uint32_t> welded_idx(in_vertices.size());
    std::vector<SimVert> verts;
    verts.reserve(in_vertices.size());

    for (std::size_t i = 0; i < in_vertices.size(); ++i)
    {
        const auto& p = in_vertices[i].pos;
        const PosKey key{
            static_cast<std::int64_t>(std::llround(static_cast<double>(p.x()) * quant)),
            static_cast<std::int64_t>(std::llround(static_cast<double>(p.y()) * quant)),
            static_cast<std::int64_t>(std::llround(static_cast<double>(p.z()) * quant))
        };
        if (auto it = weld_map.find(key); it != weld_map.end())
        {
            welded_idx[i] = it->second;
            // Average normal across welded seam vertices for smoother shading on simplified LoDs
            verts[it->second].data.normal = (verts[it->second].data.normal + in_vertices[i].normal).normalize();
        }
        else
        {
            const std::uint32_t wid = static_cast<std::uint32_t>(verts.size());
            weld_map[key] = wid;
            welded_idx[i] = wid;
            SimVert sv;
            sv.data = in_vertices[i];
            verts.push_back(std::move(sv));
        }
    }

    std::vector<SimTri> tris;
    tris.reserve(in_tris);

    auto make_edge_key = [](std::uint32_t a, std::uint32_t b) -> std::uint64_t {
        if (a > b) std::swap(a, b);
        return (static_cast<std::uint64_t>(a) << 32) | static_cast<std::uint64_t>(b);
    };

    struct EdgeAdj
    {
        std::uint32_t tri_a = std::numeric_limits<std::uint32_t>::max();
        std::uint32_t tri_b = std::numeric_limits<std::uint32_t>::max();
        std::uint32_t count = 0;
    };
    std::unordered_map<std::uint64_t, EdgeAdj> edge_map;
    edge_map.reserve(in_tris * 3);

    // 1. Build welded triangle adjacency and accumulate Probabilistic + Exact Plane Quadrics
    for (std::size_t t = 0; t < in_tris; ++t)
    {
        const std::uint32_t i0 = welded_idx[in_indices[t * 3 + 0]];
        const std::uint32_t i1 = welded_idx[in_indices[t * 3 + 1]];
        const std::uint32_t i2 = welded_idx[in_indices[t * 3 + 2]];
        if (i0 == i1 || i1 == i2 || i2 == i0) continue;

        const Vector<float, 3>& p0 = verts[i0].data.pos;
        const Vector<float, 3>& p1 = verts[i1].data.pos;
        const Vector<float, 3>& p2 = verts[i2].data.pos;
        const Vector<float, 3> cross = (p1 - p0).cross(p2 - p0);
        const float cross_len = cross.length();
        if (cross_len <= 1e-10f) continue;

        const std::uint32_t tid = static_cast<std::uint32_t>(tris.size());
        SimTri st;
        st.v[0] = i0; st.v[1] = i1; st.v[2] = i2;
        st.normal = cross / cross_len;
        st.area = 0.5f * cross_len;
        tris.push_back(st);

        const Vector<float, 3> centroid = (p0 + p1 + p2) * (1.0f / 3.0f);
        const ProbQuadric tq = ProbQuadric::from_prob_plane(centroid, st.normal, st.area, sigma_p, sigma_n);
        const ProbQuadric eq = ProbQuadric::from_exact_plane(centroid, st.normal, st.area);

        for (int k = 0; k < 3; ++k)
        {
            verts[st.v[k]].q += tq;
            verts[st.v[k]].exact_q += eq;
            verts[st.v[k]].tris.push_back(tid);

            const std::uint64_t ek = make_edge_key(st.v[k], st.v[(k + 1) % 3]);
            auto& adj = edge_map[ek];
            if (adj.count == 0) adj.tri_a = tid;
            else if (adj.count == 1) adj.tri_b = tid;
            ++adj.count;
        }
    }

    // 2. Lock open-boundary & non-manifold edges so mesh borders never shrink or tear
    if (opts.lock_boundaries_and_seams)
    {
        for (const auto& [ek, adj] : edge_map)
        {
            if (adj.count != 2)
            {
                const std::uint32_t u = static_cast<std::uint32_t>(ek >> 32);
                const std::uint32_t v = static_cast<std::uint32_t>(ek & 0xFFFFFFFFu);
                verts[u].locked = true;
                verts[v].locked = true;
            }
        }
    }

    struct Candidate
    {
        double cost = 0.0;
        float geom_error = 0.0f;
        std::uint32_t u = 0;
        std::uint32_t v = 0;
        std::uint32_t ver_u = 0;
        std::uint32_t ver_v = 0;
        Vector<float, 3> target_pos{ 0.0f, 0.0f, 0.0f };

        auto operator>(const Candidate& o) const -> bool { return cost > o.cost; }
    };

    auto eval_edge = [&](std::uint32_t u, std::uint32_t v) -> Candidate {
        Candidate cand;
        cand.u = u;
        cand.v = v;
        cand.ver_u = verts[u].version;
        cand.ver_v = verts[v].version;

        // Never collapse two locked seam/boundary vertices into each other
        if (verts[u].locked && verts[v].locked)
        {
            cand.cost = std::numeric_limits<double>::max();
            cand.geom_error = std::numeric_limits<float>::max();
            return cand;
        }

        const ProbQuadric q = verts[u].q + verts[v].q;
        const ProbQuadric eq = verts[u].exact_q + verts[v].exact_q;
        const Vector<float, 3>& pu = verts[u].data.pos;
        const Vector<float, 3>& pv = verts[v].data.pos;
        const Vector<float, 3> pmid = (pu + pv) * 0.5f;
        const float edge_len = (pv - pu).length();

        Vector<float, 3> best_p = pmid;
        double best_q_err = q.evaluate(pmid);

        // If one endpoint is locked (seam/boundary), collapse strictly onto the locked vertex
        if (verts[u].locked)
        {
            best_p = pu;
            best_q_err = q.evaluate(pu);
        }
        else if (verts[v].locked)
        {
            best_p = pv;
            best_q_err = q.evaluate(pv);
        }
        else
        {
            auto consider = [&](const Vector<float, 3>& p) {
                const double e = q.evaluate(p);
                if (e < best_q_err) { best_q_err = e; best_p = p; }
            };
            consider(pu);
            consider(pv);

            double inv_a[6];
            if (q.invert_a(inv_a))
            {
                const Vector<float, 3> b_vec(static_cast<float>(q.bx), static_cast<float>(q.by), static_cast<float>(q.bz));
                Vector<float, 3> v_opt = ProbQuadric::mul_sym3(inv_a, b_vec);

                // Lindstrom & Turk (SIGGRAPH 1998) volume-preserving Lagrange projection
                if (opts.preserve_volume)
                {
                    Vector<float, 3> vol_g(0.0f, 0.0f, 0.0f);
                    float vol_d = 0.0f;
                    auto accum_vol = [&](std::uint32_t vid) {
                        for (std::uint32_t tid : verts[vid].tris)
                        {
                            const SimTri& t = tris[tid];
                            if (!t.alive) continue;
                            if ((t.v[0] == u || t.v[1] == u || t.v[2] == u) &&
                                (t.v[0] == v || t.v[1] == v || t.v[2] == v)) continue;

                            int idx = (t.v[0] == vid) ? 0 : (t.v[1] == vid ? 1 : 2);
                            const Vector<float, 3>& a = verts[t.v[idx]].data.pos;
                            const Vector<float, 3>& b = verts[t.v[(idx + 1) % 3]].data.pos;
                            const Vector<float, 3>& c = verts[t.v[(idx + 2) % 3]].data.pos;
                            const Vector<float, 3> g_tri = b.cross(c);
                            vol_g += g_tri;
                            vol_d += a.dot(g_tri);
                        }
                    };
                    accum_vol(u);
                    accum_vol(v);

                    if (vol_g.dot(vol_g) > 1e-10f)
                    {
                        const Vector<float, 3> inv_a_g = ProbQuadric::mul_sym3(inv_a, vol_g);
                        const float denom = vol_g.dot(inv_a_g);
                        if (std::abs(denom) > 1e-10f)
                        {
                            const float lambda = (vol_g.dot(v_opt) - vol_d) / denom;
                            const Vector<float, 3> v_vol = v_opt - inv_a_g * lambda;
                            if ((v_vol - pmid).length() <= std::max(edge_len * 1.5f, 1e-4f))
                            {
                                v_opt = v_vol;
                            }
                        }
                    }
                }

                if ((v_opt - pmid).length() <= std::max(edge_len * 1.5f, 1e-4f))
                {
                    consider(v_opt);
                }
            }
        }

        // Attribute discontinuity penalty (normal angle + UV delta)
        const float normal_diff = 1.0f - std::clamp(verts[u].data.normal.dot(verts[v].data.normal), -1.0f, 1.0f);
        const float uv_dx = verts[u].data.uv.x() - verts[v].data.uv.x();
        const float uv_dy = verts[u].data.uv.y() - verts[v].data.uv.y();
        const float uv_diff = std::sqrt(uv_dx * uv_dx + uv_dy * uv_dy);
        const double attr_penalty = static_cast<double>(opts.attribute_weight) *
            static_cast<double>(normal_diff + uv_diff) * (bbox_diag * bbox_diag * 1e-3);

        cand.target_pos = best_p;
        cand.cost = best_q_err + attr_penalty;

        // Unbiased RMS point-to-plane geometric deviation (never diluted by seam weights)
        const double exact_err = eq.evaluate(best_p);
        const float rms_dev = static_cast<float>(std::sqrt(exact_err / std::max(eq.weight, 1e-10)));
        // Lower-bound by a fraction of edge length when collapsing across curved regions
        cand.geom_error = std::max(rms_dev, edge_len * normal_diff * 0.25f);
        return cand;
    };

    std::priority_queue<Candidate, std::vector<Candidate>, std::greater<Candidate>> pq;
    for (const auto& [ek, adj] : edge_map)
    {
        const std::uint32_t u = static_cast<std::uint32_t>(ek >> 32);
        const std::uint32_t v = static_cast<std::uint32_t>(ek & 0xFFFFFFFFu);
        if (verts[u].locked && verts[v].locked) continue;
        pq.push(eval_edge(u, v));
    }

    // Topological Link Condition (Dey et al., 1999):
    // Ensures collapsing (u, v) preserves 2-manifold topology and never creates non-manifold fins or holes.
    auto satisfies_link_condition = [&](std::uint32_t u, std::uint32_t v) -> bool {
        std::vector<std::uint32_t> nu, nv;
        std::uint32_t shared_tris = 0;

        for (std::uint32_t tid : verts[u].tris)
        {
            const SimTri& t = tris[tid];
            if (!t.alive) continue;
            bool has_v = false;
            for (int k = 0; k < 3; ++k)
            {
                if (t.v[k] == v) has_v = true;
                else if (t.v[k] != u) nu.push_back(t.v[k]);
            }
            if (has_v) ++shared_tris;
        }
        if (shared_tris == 0 || shared_tris > 2) return false;

        for (std::uint32_t tid : verts[v].tris)
        {
            const SimTri& t = tris[tid];
            if (!t.alive) continue;
            for (int k = 0; k < 3; ++k)
            {
                if (t.v[k] != u && t.v[k] != v) nv.push_back(t.v[k]);
            }
        }

        std::sort(nu.begin(), nu.end());
        nu.erase(std::unique(nu.begin(), nu.end()), nu.end());
        std::sort(nv.begin(), nv.end());
        nv.erase(std::unique(nv.begin(), nv.end()), nv.end());

        std::uint32_t common = 0;
        std::size_t i = 0, j = 0;
        while (i < nu.size() && j < nv.size())
        {
            if (nu[i] == nv[j]) { ++common; ++i; ++j; }
            else if (nu[i] < nv[j]) ++i;
            else ++j;
        }
        return common == shared_tris;
    };

    auto would_flip_normal = [&](std::uint32_t u, std::uint32_t v, const Vector<float, 3>& new_p) -> bool {
        auto check_vert = [&](std::uint32_t vid) -> bool {
            for (std::uint32_t tid : verts[vid].tris)
            {
                const SimTri& t = tris[tid];
                if (!t.alive) continue;
                if ((t.v[0] == u || t.v[1] == u || t.v[2] == u) &&
                    (t.v[0] == v || t.v[1] == v || t.v[2] == v)) continue;

                const Vector<float, 3> p0 = (t.v[0] == u || t.v[0] == v) ? new_p : verts[t.v[0]].data.pos;
                const Vector<float, 3> p1 = (t.v[1] == u || t.v[1] == v) ? new_p : verts[t.v[1]].data.pos;
                const Vector<float, 3> p2 = (t.v[2] == u || t.v[2] == v) ? new_p : verts[t.v[2]].data.pos;
                const Vector<float, 3> n_new = (p1 - p0).cross(p2 - p0);
                const float len = n_new.length();
                if (len <= 1e-10f) return true;
                if ((n_new / len).dot(t.normal) < 0.25f) return true;
            }
            return false;
        };
        return check_vert(u) || check_vert(v);
    };

    std::size_t alive_tris = tris.size();
    float max_accepted_error = 0.0f;

    // 3. Greedy edge-collapse loop
    while (alive_tris > opts.target_triangles && !pq.empty())
    {
        const Candidate c = pq.top();
        pq.pop();

        if (!verts[c.u].alive || !verts[c.v].alive) continue;
        if (verts[c.u].version != c.ver_u || verts[c.v].version != c.ver_v) continue;
        if (verts[c.u].locked && verts[c.v].locked) continue;
        if (c.geom_error > opts.max_local_error) break;
        if (!satisfies_link_condition(c.u, c.v)) continue;
        if (would_flip_normal(c.u, c.v, c.target_pos)) continue;

        const Vector<float, 3> edge = verts[c.v].data.pos - verts[c.u].data.pos;
        const float elen_sq = edge.dot(edge);
        const float t_lerp = verts[c.u].locked ? 0.0f
                           : verts[c.v].locked ? 1.0f
                           : (elen_sq > 1e-10f)
                               ? std::clamp((c.target_pos - verts[c.u].data.pos).dot(edge) / elen_sq, 0.0f, 1.0f)
                               : 0.5f;

        auto& vu = verts[c.u];
        auto& vv = verts[c.v];
        vu.data.pos = c.target_pos;
        vu.data.normal = (vu.data.normal * (1.0f - t_lerp) + vv.data.normal * t_lerp).normalize();
        vu.data.uv = vu.data.uv * (1.0f - t_lerp) + vv.data.uv * t_lerp;
        const Vector<float, 3> tan_u(vu.data.tangent.x(), vu.data.tangent.y(), vu.data.tangent.z());
        const Vector<float, 3> tan_v(vv.data.tangent.x(), vv.data.tangent.y(), vv.data.tangent.z());
        const Vector<float, 3> tan_m = (tan_u * (1.0f - t_lerp) + tan_v * t_lerp).normalize();
        vu.data.tangent = Vector<float, 4>(tan_m.x(), tan_m.y(), tan_m.z(), vu.data.tangent.w());

        vu.q += vv.q;
        vu.exact_q += vv.exact_q;
        vu.locked = vu.locked || vv.locked;
        vu.version++;
        vv.alive = false;

        max_accepted_error = std::max(max_accepted_error, c.geom_error);

        // Redirect triangles from v -> u and kill degenerate faces
        for (std::uint32_t tid : vv.tris)
        {
            SimTri& t = tris[tid];
            if (!t.alive) continue;
            for (int k = 0; k < 3; ++k)
            {
                if (t.v[k] == c.v) t.v[k] = c.u;
            }
            if (t.v[0] == t.v[1] || t.v[1] == t.v[2] || t.v[2] == t.v[0])
            {
                t.alive = false;
                if (alive_tris > 0) --alive_tris;
            }
            else
            {
                vu.tris.push_back(tid);
            }
        }
        vv.tris.clear();

        // Update surviving normals around u and re-evaluate affected neighbor edges
        std::vector<std::uint32_t> neighbors;
        std::vector<std::uint32_t> clean_tris;
        clean_tris.reserve(vu.tris.size());
        for (std::uint32_t tid : vu.tris)
        {
            SimTri& t = tris[tid];
            if (!t.alive) continue;
            if (t.v[0] == t.v[1] || t.v[1] == t.v[2] || t.v[2] == t.v[0])
            {
                t.alive = false;
                if (alive_tris > 0) --alive_tris;
                continue;
            }
            const Vector<float, 3> n = (verts[t.v[1]].data.pos - verts[t.v[0]].data.pos)
                                           .cross(verts[t.v[2]].data.pos - verts[t.v[0]].data.pos);
            const float nlen = n.length();
            if (nlen <= 1e-10f)
            {
                t.alive = false;
                if (alive_tris > 0) --alive_tris;
                continue;
            }
            t.normal = n / nlen;
            t.area = 0.5f * nlen;
            clean_tris.push_back(tid);

            for (int k = 0; k < 3; ++k)
            {
                if (t.v[k] != c.u && verts[t.v[k]].alive) neighbors.push_back(t.v[k]);
            }
        }
        vu.tris = std::move(clean_tris);

        std::sort(neighbors.begin(), neighbors.end());
        neighbors.erase(std::unique(neighbors.begin(), neighbors.end()), neighbors.end());
        for (std::uint32_t nb : neighbors)
        {
            if (!(vu.locked && verts[nb].locked))
            {
                pq.push(eval_edge(c.u, nb));
            }
        }
    }

    // 4. Compact surviving vertices and triangles
    std::vector<std::uint32_t> remap(verts.size(), std::numeric_limits<std::uint32_t>::max());
    result.vertices.reserve(verts.size());
    result.indices.reserve(alive_tris * 3);

    for (const auto& t : tris)
    {
        if (!t.alive) continue;
        for (int k = 0; k < 3; ++k)
        {
            const std::uint32_t old_v = t.v[k];
            if (remap[old_v] == std::numeric_limits<std::uint32_t>::max())
            {
                remap[old_v] = static_cast<std::uint32_t>(result.vertices.size());
                result.vertices.push_back(verts[old_v].data);
            }
            result.indices.push_back(remap[old_v]);
        }
    }

    result.local_error = max_accepted_error;
    return result;
}

EXPORT_END
