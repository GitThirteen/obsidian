module;
#include <vulkan/vulkan_raii.hpp>
#include <external/stb/stb_image.h>
#include <native/macros.h>

// =========================== //
//    SCENE - ASSETS MODULE    //
// =========================== //

export module Obsidian.Scene.Assets;

import std;
import Obsidian.Core.Result;
import Obsidian.Core.Logger;
import Obsidian.Magma.Vector;
import Obsidian.Magma.Matrix;
import Obsidian.Magma.Geometry;
import Obsidian.Magma.BVH;
import Obsidian.Magma.Simplify;
import Obsidian.Engine.ResourceManager;

EXPORT(obsidian)

struct Vertex
{
    Vector<float, 3> pos;
    Vector<float, 3> normal;
    Vector<float, 2> uv;
    Vector<float, 4> tangent{ 1.0f, 0.0f, 0.0f, 1.0f };
};

struct GeometryData
{
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
};

struct alignas(16) CameraData
{
    Matrix4x4 view_proj = Matrix4x4::identity();
    Vector<float, 4> global_camera_pos{ 0.0f, 0.0f, 0.0f, 1.0f };
};

struct alignas(16) MaterialUniforms
{
    Vector<float, 4> base_color{ 1.0f, 1.0f, 1.0f, 1.0f };
    Vector<float, 4> params{ 0.0f, 1.0f, 0.0f, 0.0f }; // x = metallic, y = roughness
    std::uint32_t albedo_tex = INVALID_TEXTURE_ID;
    std::uint32_t normal_tex = INVALID_TEXTURE_ID;
    std::uint32_t roughness_tex = INVALID_TEXTURE_ID;
    std::uint32_t ao_tex = INVALID_TEXTURE_ID;
    std::uint32_t height_tex = INVALID_TEXTURE_ID;
    std::array<std::uint32_t, 3> _pad{};
};

// Simplified mesh level generated via unified Probabilistic Quadrics (Trettner & Kobbelt,
// Eurographics 2020) + Attribute/Seam Quadrics (Hoppe, IEEE Vis 1999) + Volume-Preserving
// Optimal Placement (Lindstrom & Turk, SIGGRAPH 1998).
struct MeshLOD
{
    AllocatedBuffer vertex_buffer;
    AllocatedBuffer index_buffer;
    uint32_t index_count = 0;
    float local_error = 0.0f;
};

struct MeshDrawSlice
{
    vk::Buffer vertex_buffer = nullptr;
    vk::Buffer index_buffer = nullptr;
    uint32_t index_count = 0;
};

struct MeshAsset
{
    GeometryData data;
    AABB local_bounds;
    std::shared_ptr<StaticMeshBVH> blas;
    AllocatedBuffer vertex_buffer;
    AllocatedBuffer index_buffer;
    uint32_t index_count = 0;
    std::vector<MeshLOD> simplified_lods; // LOD1..LODN (LOD0 uses vertex_buffer / index_buffer)

    auto lod_count() const -> std::size_t { return 1 + simplified_lods.size(); }

    auto lod_error(std::size_t lod) const -> float
    {
        if (lod == 0 || lod > simplified_lods.size()) return 0.0f;
        return simplified_lods[lod - 1].local_error;
    }

    auto lod_draw_data(std::size_t lod) const -> MeshDrawSlice
    {
        if (lod == 0 || lod > simplified_lods.size())
        {
            return MeshDrawSlice{ vertex_buffer.buffer, index_buffer.buffer, index_count };
        }
        const auto& l = simplified_lods[lod - 1];
        return MeshDrawSlice{ l.vertex_buffer.buffer, l.index_buffer.buffer, l.index_count };
    }
};

struct TextureAsset
{
    AllocatedImage image;
    vk::raii::ImageView view = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    vk::Format format = vk::Format::eUndefined;
    uint32_t bindless_id = INVALID_TEXTURE_ID;
};

struct MaterialAsset
{
    std::string name;
    Vector<float, 4> base_color{ 1.0f, 1.0f, 1.0f, 1.0f };
    float metallic = 0.0f;
    float roughness = 1.0f;

    AllocatedBuffer ubo;

    std::shared_ptr<TextureAsset> albedo_map;
    std::shared_ptr<TextureAsset> normal_map;
    std::shared_ptr<TextureAsset> roughness_map;
    std::shared_ptr<TextureAsset> ao_map;
    std::shared_ptr<TextureAsset> height_map;
};

namespace detail
{
    struct RawImage
    {
        uint32_t width = 0;
        uint32_t height = 0;
        vk::Format format = vk::Format::eR8G8B8A8Unorm;
        std::vector<std::byte> bytes;
    };

    auto read_binary_file(std::string_view filepath) -> Result<std::vector<std::uint8_t>>
    {
        std::ifstream file(std::string(filepath), std::ios::binary | std::ios::ate);
        if (!file.is_open())
        {
            return std::unexpected(std::format("Failed to open file: {}", filepath));
        }

        const auto size = file.tellg();
        if (size <= 0) return std::unexpected(std::format("Empty file: {}", filepath));

        std::vector<std::uint8_t> data(static_cast<std::size_t>(size));
        file.seekg(0);
        file.read(reinterpret_cast<char*>(data.data()), size);
        return data;
    }

    auto load_hdr(std::string_view filepath) -> Result<RawImage>
    {
        auto file_res = read_binary_file(filepath);
        if (!file_res) return std::unexpected(file_res.error());
        const auto& data = file_res.inner.value();

        std::size_t pos = 0;
        auto read_line = [&]() -> std::string {
            std::string line;
            while (pos < data.size() && data[pos] != '\n')
            {
                if (data[pos] != '\r') line.push_back(static_cast<char>(data[pos]));
                ++pos;
            }
            if (pos < data.size() && data[pos] == '\n') ++pos;
            return line;
        };

        const std::string magic = read_line();
        if (!magic.starts_with("#?RADIANCE") && !magic.starts_with("#?RGBE"))
        {
            return std::unexpected(std::format("Invalid HDR header in '{}'.", filepath));
        }

        while (pos < data.size())
        {
            const std::string line = read_line();
            if (line.empty()) break;
        }

        const std::string res_line = read_line();
        uint32_t width = 0;
        uint32_t height = 0;
        {
            std::istringstream ss(res_line);
            std::string y_tag, x_tag;
            ss >> y_tag >> height >> x_tag >> width;
        }

        if (width == 0 || height == 0)
        {
            return std::unexpected(std::format("Invalid HDR dimensions in '{}': {}", filepath, res_line));
        }

        std::vector<float> pixels(static_cast<std::size_t>(width) * height * 4, 1.0f);
        std::vector<std::uint8_t> scanline(static_cast<std::size_t>(width) * 4);

        auto rgbe_to_float = [](std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t e, float* out) {
            if (e == 0)
            {
                out[0] = out[1] = out[2] = 0.0f;
            }
            else
            {
                const float f = std::ldexp(1.0f, static_cast<int>(e) - 128 - 8);
                out[0] = static_cast<float>(r) * f;
                out[1] = static_cast<float>(g) * f;
                out[2] = static_cast<float>(b) * f;
            }
            out[3] = 1.0f;
        };

        for (uint32_t y = 0; y < height; ++y)
        {
            if (pos + 4 > data.size()) break;

            const std::uint8_t b0 = data[pos];
            const std::uint8_t b1 = data[pos + 1];
            const std::uint8_t b2 = data[pos + 2];
            const std::uint8_t b3 = data[pos + 3];

            const bool is_rle = (b0 == 2 && b1 == 2 && ((b2 << 8) | b3) == static_cast<int>(width) && width >= 8 && width <= 0x7fff);
            if (!is_rle)
            {
                for (uint32_t x = 0; x < width && pos + 4 <= data.size(); ++x)
                {
                    rgbe_to_float(data[pos], data[pos + 1], data[pos + 2], data[pos + 3], &pixels[(y * width + x) * 4]);
                    pos += 4;
                }
                continue;
            }

            pos += 4;
            for (int ch = 0; ch < 4; ++ch)
            {
                uint32_t x = 0;
                while (x < width && pos < data.size())
                {
                    const std::uint8_t count = data[pos++];
                    if (count > 128)
                    {
                        const uint32_t run = count - 128;
                        const std::uint8_t val = (pos < data.size()) ? data[pos++] : 0;
                        for (uint32_t k = 0; k < run && x < width; ++k, ++x)
                        {
                            scanline[ch * width + x] = val;
                        }
                    }
                    else
                    {
                        const uint32_t run = count;
                        for (uint32_t k = 0; k < run && x < width && pos < data.size(); ++k, ++x)
                        {
                            scanline[ch * width + x] = data[pos++];
                        }
                    }
                }
            }

            for (uint32_t x = 0; x < width; ++x)
            {
                rgbe_to_float(
                    scanline[x],
                    scanline[width + x],
                    scanline[2 * width + x],
                    scanline[3 * width + x],
                    &pixels[(y * width + x) * 4]
                );
            }
        }

        RawImage img;
        img.width = width;
        img.height = height;
        img.format = vk::Format::eR32G32B32A32Sfloat;
        img.bytes.resize(pixels.size() * sizeof(float));
        std::memcpy(img.bytes.data(), pixels.data(), img.bytes.size());
        return img;
    }

    auto load_tga(std::string_view filepath) -> Result<RawImage>
    {
        auto file_res = read_binary_file(filepath);
        if (!file_res) return std::unexpected(file_res.error());
        const auto& data = file_res.inner.value();

        if (data.size() < 18) return std::unexpected(std::format("Invalid TGA header in '{}'.", filepath));

        const std::uint8_t id_len = data[0];
        const std::uint8_t img_type = data[2];
        const uint32_t width = static_cast<uint32_t>(data[12]) | (static_cast<uint32_t>(data[13]) << 8);
        const uint32_t height = static_cast<uint32_t>(data[14]) | (static_cast<uint32_t>(data[15]) << 8);
        const std::uint8_t bpp = data[16];
        const bool top_down = (data[17] & 0x20) != 0;

        if ((img_type != 2 && img_type != 10) || (bpp != 24 && bpp != 32) || width == 0 || height == 0)
        {
            return std::unexpected(std::format("Unsupported TGA format in '{}' (type={}, bpp={}).", filepath, img_type, bpp));
        }

        const std::size_t bytes_per_pixel = bpp / 8;
        std::size_t pos = 18 + id_len;
        const std::size_t total_pixels = static_cast<std::size_t>(width) * height;
        std::vector<std::uint8_t> rgba(total_pixels * 4, 255);

        auto write_pixel = [&](std::size_t idx, const std::uint8_t* p) {
            const std::size_t row = idx / width;
            const std::size_t col = idx % width;
            const std::size_t dst_row = top_down ? row : (height - 1 - row);
            const std::size_t dst = (dst_row * width + col) * 4;
            rgba[dst + 0] = p[2];
            rgba[dst + 1] = p[1];
            rgba[dst + 2] = p[0];
            rgba[dst + 3] = (bytes_per_pixel == 4) ? p[3] : 255;
        };

        if (img_type == 2)
        {
            for (std::size_t i = 0; i < total_pixels && pos + bytes_per_pixel <= data.size(); ++i, pos += bytes_per_pixel)
            {
                write_pixel(i, &data[pos]);
            }
        }
        else
        {
            std::size_t i = 0;
            while (i < total_pixels && pos < data.size())
            {
                const std::uint8_t header = data[pos++];
                const std::size_t count = (header & 0x7F) + 1;
                if (header & 0x80)
                {
                    if (pos + bytes_per_pixel > data.size()) break;
                    const std::uint8_t* p = &data[pos];
                    pos += bytes_per_pixel;
                    for (std::size_t k = 0; k < count && i < total_pixels; ++k, ++i) write_pixel(i, p);
                }
                else
                {
                    for (std::size_t k = 0; k < count && i < total_pixels && pos + bytes_per_pixel <= data.size(); ++k, ++i, pos += bytes_per_pixel)
                    {
                        write_pixel(i, &data[pos]);
                    }
                }
            }
        }

        RawImage img;
        img.width = width;
        img.height = height;
        img.format = vk::Format::eR8G8B8A8Unorm;
        img.bytes.resize(rgba.size());
        std::memcpy(img.bytes.data(), rgba.data(), rgba.size());
        return img;
    }

    auto load_bmp(std::string_view filepath) -> Result<RawImage>
    {
        auto file_res = read_binary_file(filepath);
        if (!file_res) return std::unexpected(file_res.error());
        const auto& data = file_res.inner.value();

        if (data.size() < 54 || data[0] != 'B' || data[1] != 'M')
        {
            return std::unexpected(std::format("Invalid BMP header in '{}'.", filepath));
        }

        auto read_u32 = [&](std::size_t off) -> uint32_t {
            return static_cast<uint32_t>(data[off]) |
                   (static_cast<uint32_t>(data[off + 1]) << 8) |
                   (static_cast<uint32_t>(data[off + 2]) << 16) |
                   (static_cast<uint32_t>(data[off + 3]) << 24);
        };

        const uint32_t pixel_offset = read_u32(10);
        const int32_t raw_w = static_cast<int32_t>(read_u32(18));
        const int32_t raw_h = static_cast<int32_t>(read_u32(22));
        const uint16_t bpp = static_cast<uint16_t>(data[28]) | (static_cast<uint16_t>(data[29]) << 8);

        if (raw_w <= 0 || raw_h == 0 || (bpp != 24 && bpp != 32))
        {
            return std::unexpected(std::format("Unsupported BMP format in '{}' (bpp={}).", filepath, bpp));
        }

        const uint32_t width = static_cast<uint32_t>(raw_w);
        const uint32_t height = static_cast<uint32_t>(raw_h < 0 ? -raw_h : raw_h);
        const bool top_down = raw_h < 0;
        const std::size_t bytes_per_pixel = bpp / 8;
        const std::size_t row_stride = ((width * bytes_per_pixel) + 3) & ~std::size_t(3);

        std::vector<std::uint8_t> rgba(static_cast<std::size_t>(width) * height * 4, 255);
        for (uint32_t y = 0; y < height; ++y)
        {
            const std::size_t src_row = top_down ? y : (height - 1 - y);
            const std::size_t row_start = pixel_offset + src_row * row_stride;
            if (row_start + width * bytes_per_pixel > data.size()) break;

            for (uint32_t x = 0; x < width; ++x)
            {
                const std::size_t src = row_start + x * bytes_per_pixel;
                const std::size_t dst = (static_cast<std::size_t>(y) * width + x) * 4;
                rgba[dst + 0] = data[src + 2];
                rgba[dst + 1] = data[src + 1];
                rgba[dst + 2] = data[src + 0];
                rgba[dst + 3] = (bytes_per_pixel == 4) ? data[src + 3] : 255;
            }
        }

        RawImage img;
        img.width = width;
        img.height = height;
        img.format = vk::Format::eR8G8B8A8Unorm;
        img.bytes.resize(rgba.size());
        std::memcpy(img.bytes.data(), rgba.data(), rgba.size());
        return img;
    }
}

struct Primitives
{
    static auto plane() -> GeometryData
    {
        GeometryData g;
        g.vertices = {
            { { -0.5f, 0.0f,  0.5f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f } },
            { {  0.5f, 0.0f,  0.5f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f } },
            { {  0.5f, 0.0f, -0.5f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 1.0f } },
            { { -0.5f, 0.0f, -0.5f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 1.0f } }
        };
        g.indices = { 0, 1, 2, 0, 2, 3 };
        return g;
    }

    static auto cube() -> GeometryData
    {
        GeometryData g;
        auto add_face = [&](Vector<float, 3> n, Vector<float, 3> p0, Vector<float, 3> p1, Vector<float, 3> p2, Vector<float, 3> p3) {
            const uint32_t base = static_cast<uint32_t>(g.vertices.size());
            g.vertices.push_back({ p0, n, { 0.0f, 0.0f } });
            g.vertices.push_back({ p1, n, { 1.0f, 0.0f } });
            g.vertices.push_back({ p2, n, { 1.0f, 1.0f } });
            g.vertices.push_back({ p3, n, { 0.0f, 1.0f } });
            g.indices.insert(g.indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
        };

        add_face({  0,  0,  1 }, { -0.5f, -0.5f,  0.5f }, {  0.5f, -0.5f,  0.5f }, {  0.5f,  0.5f,  0.5f }, { -0.5f,  0.5f,  0.5f });
        add_face({  0,  0, -1 }, {  0.5f, -0.5f, -0.5f }, { -0.5f, -0.5f, -0.5f }, { -0.5f,  0.5f, -0.5f }, {  0.5f,  0.5f, -0.5f });
        add_face({  1,  0,  0 }, {  0.5f, -0.5f,  0.5f }, {  0.5f, -0.5f, -0.5f }, {  0.5f,  0.5f, -0.5f }, {  0.5f,  0.5f,  0.5f });
        add_face({ -1,  0,  0 }, { -0.5f, -0.5f, -0.5f }, { -0.5f, -0.5f,  0.5f }, { -0.5f,  0.5f,  0.5f }, { -0.5f,  0.5f, -0.5f });
        add_face({  0,  1,  0 }, { -0.5f,  0.5f,  0.5f }, {  0.5f,  0.5f,  0.5f }, {  0.5f,  0.5f, -0.5f }, { -0.5f,  0.5f, -0.5f });
        add_face({  0, -1,  0 }, { -0.5f, -0.5f, -0.5f }, {  0.5f, -0.5f, -0.5f }, {  0.5f, -0.5f,  0.5f }, { -0.5f, -0.5f,  0.5f });
        return g;
    }

    static auto sphere(int sectors = 24, int stacks = 16) -> GeometryData
    {
        GeometryData g;
        constexpr float pi = 3.14159265358979323846f;
        const float radius = 0.5f;

        for (int i = 0; i <= stacks; ++i)
        {
            const float stack_angle = pi * 0.5f - static_cast<float>(i) * (pi / static_cast<float>(stacks));
            const float xy = radius * std::cos(stack_angle);
            const float z = radius * std::sin(stack_angle);

            for (int j = 0; j <= sectors; ++j)
            {
                const float sector_angle = static_cast<float>(j) * (2.0f * pi / static_cast<float>(sectors));
                const float x = xy * std::cos(sector_angle);
                const float y = xy * std::sin(sector_angle);
                Vector<float, 3> pos(x, z, y);
                Vector<float, 3> normal = pos.normalize();
                Vector<float, 2> uv(static_cast<float>(j) / sectors, static_cast<float>(i) / stacks);
                g.vertices.push_back({ pos, normal, uv });
            }
        }

        for (int i = 0; i < stacks; ++i)
        {
            uint32_t k1 = static_cast<uint32_t>(i * (sectors + 1));
            uint32_t k2 = k1 + static_cast<uint32_t>(sectors + 1);
            for (int j = 0; j < sectors; ++j, ++k1, ++k2)
            {
                if (i != 0) g.indices.insert(g.indices.end(), { k1, k1 + 1, k2 });
                if (i != stacks - 1) g.indices.insert(g.indices.end(), { k1 + 1, k2 + 1, k2 });
            }
        }
        return g;
    }
};

class AssetManager
{
public:
    explicit AssetManager(ResourceManager& resources) : m_resources(&resources) {}

    auto mesh(std::string_view name) const -> std::shared_ptr<MeshAsset>
    {
        auto it = m_meshes.find(std::string(name));
        return (it != m_meshes.end()) ? it->second : nullptr;
    }

    auto add_mesh(std::string_view name, std::string_view filepath_or_primitive) -> Result<std::shared_ptr<MeshAsset>>
    {
        const std::string key(name);
        if (m_meshes.contains(key)) return m_meshes.at(key);

        GeometryData geom;
        if (filepath_or_primitive == "OBSIDIAN_PLANE") geom = Primitives::plane();
        else if (filepath_or_primitive == "OBSIDIAN_CUBE") geom = Primitives::cube();
        else if (filepath_or_primitive == "OBSIDIAN_SPHERE") geom = Primitives::sphere();
        else
        {
            auto obj_res = load_obj(filepath_or_primitive);
            if (!obj_res) return std::unexpected(obj_res.error());
            geom = std::move(obj_res.inner.value());
        }

        if (geom.vertices.empty() || geom.indices.empty())
        {
            return std::unexpected(std::format("Mesh '{}' produced empty geometry.", key));
        }

        compute_tangents(geom);

        auto vb_res = m_resources->upload_buffer(
            geom.vertices.data(),
            geom.vertices.size() * sizeof(Vertex),
            vk::BufferUsageFlagBits::eVertexBuffer
        );
        if (!vb_res) return std::unexpected(vb_res.error());

        auto ib_res = m_resources->upload_buffer(
            geom.indices.data(),
            geom.indices.size() * sizeof(uint32_t),
            vk::BufferUsageFlagBits::eIndexBuffer
        );
        if (!ib_res) return std::unexpected(ib_res.error());

        auto asset = std::make_shared<MeshAsset>();
        asset->index_count = static_cast<uint32_t>(geom.indices.size());

        AABB bounds(geom.vertices[0].pos, geom.vertices[0].pos);
        for (std::size_t i = 1; i < geom.vertices.size(); ++i)
        {
            bounds = bounds.expand(geom.vertices[i].pos);
        }
        asset->local_bounds = bounds;

        asset->blas = std::make_shared<StaticMeshBVH>();
        asset->blas->build(geom.vertices, geom.indices);

        // Generate smooth multi-level LoD chain via Probabilistic Quadrics (Trettner & Kobbelt 2020)
        // + Attribute/Seam Protection (Hoppe 1999) + Volume-Preserving Placement (Lindstrom & Turk 1998).
        const std::size_t base_tri_count = geom.indices.size() / 3;
        if (base_tri_count > 128)
        {
            constexpr float target_ratios[4] = { 0.50f, 0.25f, 0.12f, 0.05f };
            const std::vector<Vertex>* src_verts = &geom.vertices;
            const std::vector<uint32_t>* src_indices = &geom.indices;
            std::vector<Vertex> prev_verts;
            std::vector<uint32_t> prev_indices;
            std::size_t prev_tri_count = base_tri_count;
            float accum_error = 0.0f;

            for (float ratio : target_ratios)
            {
                const std::size_t target_tris = std::max<std::size_t>(
                    64,
                    static_cast<std::size_t>(static_cast<float>(base_tri_count) * ratio)
                );
                if (target_tris >= prev_tri_count) continue;

                SimplifyOptions sopts{};
                sopts.target_triangles = target_tris;
                auto simplified = simplify_mesh(*src_verts, *src_indices, sopts);
                const std::size_t out_tris = simplified.indices.size() / 3;

                // Keep only meaningful reductions (>= 15% fewer triangles than previous level)
                if (out_tris < 1 || out_tris > static_cast<std::size_t>(static_cast<float>(prev_tri_count) * 0.85f))
                {
                    break;
                }

                auto lod_vb_res = m_resources->upload_buffer(
                    simplified.vertices.data(),
                    simplified.vertices.size() * sizeof(Vertex),
                    vk::BufferUsageFlagBits::eVertexBuffer
                );
                auto lod_ib_res = m_resources->upload_buffer(
                    simplified.indices.data(),
                    simplified.indices.size() * sizeof(uint32_t),
                    vk::BufferUsageFlagBits::eIndexBuffer
                );
                if (!lod_vb_res || !lod_ib_res) break;

                accum_error = std::max(accum_error + simplified.local_error, 1e-4f);

                MeshLOD lod;
                lod.vertex_buffer = std::move(lod_vb_res.inner.value());
                lod.index_buffer = std::move(lod_ib_res.inner.value());
                lod.index_count = static_cast<uint32_t>(simplified.indices.size());
                lod.local_error = accum_error;
                asset->simplified_lods.push_back(std::move(lod));

                prev_verts = std::move(simplified.vertices);
                prev_indices = std::move(simplified.indices);
                src_verts = &prev_verts;
                src_indices = &prev_indices;
                prev_tri_count = out_tris;
            }

            if (!asset->simplified_lods.empty())
            {
                log::info(
                    "Generated {} LoD(s) for '{}' (LOD0: {} tris -> LOD{}: {} tris, err={:.4f}).",
                    asset->simplified_lods.size(),
                    name,
                    base_tri_count,
                    asset->simplified_lods.size(),
                    asset->simplified_lods.back().index_count / 3,
                    asset->simplified_lods.back().local_error
                );
            }
        }

        asset->data = std::move(geom);
        asset->vertex_buffer = std::move(vb_res.inner.value());
        asset->index_buffer = std::move(ib_res.inner.value());

        m_meshes[key] = asset;
        return asset;
    }

    auto texture(std::string_view name) const -> std::shared_ptr<TextureAsset>
    {
        auto it = m_textures.find(std::string(name));
        return (it != m_textures.end()) ? it->second : nullptr;
    }

    auto add_texture(std::string_view name, std::string_view filepath) -> Result<std::shared_ptr<TextureAsset>>
    {
        const std::string key(name);
        if (m_textures.contains(key)) return m_textures.at(key);

        std::string ext = std::filesystem::path(filepath).extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

        Result<detail::RawImage> img_res = std::unexpected(std::format("Unsupported texture extension '{}': {}", ext, filepath));
        if (ext == ".hdr")
        {
            img_res = detail::load_hdr(filepath);
        }
        else if (ext == ".tga")
        {
            img_res = detail::load_tga(filepath);
        }
        else if (ext == ".bmp")
        {
            img_res = detail::load_bmp(filepath);
        }
        else
        {
            int w = 0, h = 0, channels = 0;
            stbi_set_flip_vertically_on_load(0);
            const std::string path_str(filepath);
            unsigned char* pixels = stbi_load(path_str.c_str(), &w, &h, &channels, STBI_rgb_alpha);
            if (pixels && w > 0 && h > 0)
            {
                detail::RawImage raw_img{};
                raw_img.width = static_cast<uint32_t>(w);
                raw_img.height = static_cast<uint32_t>(h);
                raw_img.format = vk::Format::eR8G8B8A8Unorm;
                raw_img.bytes.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
                std::memcpy(raw_img.bytes.data(), pixels, raw_img.bytes.size());
                stbi_image_free(pixels);
                img_res = std::move(raw_img);
            }
            else
            {
                if (pixels) stbi_image_free(pixels);
                img_res = std::unexpected(std::format(
                    "Failed to decode texture '{}': {}",
                    filepath,
                    stbi_failure_reason() ? stbi_failure_reason() : "unsupported format"
                ));
            }
        }

        if (!img_res) return std::unexpected(img_res.error());
        const auto& raw = img_res.inner.value();

        auto gpu_res = m_resources->upload_image(raw.bytes.data(), raw.bytes.size(), raw.width, raw.height, raw.format);
        if (!gpu_res) return std::unexpected(gpu_res.error());

        auto& [gpu_img, gpu_view] = gpu_res.inner.value();
        auto bindless_res = m_resources->register_bindless_texture(*gpu_view);
        if (!bindless_res) return std::unexpected(bindless_res.error());

        auto asset = std::make_shared<TextureAsset>();
        asset->image = std::move(gpu_img);
        asset->view = std::move(gpu_view);
        asset->width = raw.width;
        asset->height = raw.height;
        asset->format = raw.format;
        asset->bindless_id = bindless_res.inner.value();

        m_textures[key] = asset;
        log::info("Loaded texture '{}' ({}x{}, bindless id {}).", key, raw.width, raw.height, asset->bindless_id);
        return asset;
    }

    auto material(std::string_view name) const -> std::shared_ptr<MaterialAsset>
    {
        auto it = m_materials.find(std::string(name));
        return (it != m_materials.end()) ? it->second : nullptr;
    }

    auto add_material(std::shared_ptr<MaterialAsset> mat) -> Result<std::shared_ptr<MaterialAsset>>
    {
        MaterialUniforms uniforms{};
        uniforms.base_color = mat->base_color;
        uniforms.params = Vector<float, 4>(mat->metallic, mat->roughness, 0.0f, 0.0f);
        uniforms.albedo_tex = mat->albedo_map ? mat->albedo_map->bindless_id : INVALID_TEXTURE_ID;
        uniforms.normal_tex = mat->normal_map ? mat->normal_map->bindless_id : INVALID_TEXTURE_ID;
        uniforms.roughness_tex = mat->roughness_map ? mat->roughness_map->bindless_id : INVALID_TEXTURE_ID;
        uniforms.ao_tex = mat->ao_map ? mat->ao_map->bindless_id : INVALID_TEXTURE_ID;
        uniforms.height_tex = mat->height_map ? mat->height_map->bindless_id : INVALID_TEXTURE_ID;

        auto buf_res = m_resources->upload_buffer(&uniforms, sizeof(MaterialUniforms), vk::BufferUsageFlagBits::eUniformBuffer);
        if (!buf_res) return std::unexpected(buf_res.error());

        mat->ubo = std::move(buf_res.inner.value());
        m_materials[mat->name] = mat;
        return mat;
    }

    static auto load_obj(std::string_view filepath) -> Result<GeometryData>
    {
        std::ifstream file{ std::string(filepath) };
        if (!file.is_open())
        {
            return std::unexpected(std::format("Failed to open OBJ file: {}", filepath));
        }

        std::vector<Vector<float, 3>> positions;
        std::vector<Vector<float, 3>> normals;
        std::vector<Vector<float, 2>> uvs;
        GeometryData geom;
        std::unordered_map<std::string, uint32_t> unique_verts;

        auto resolve_idx = [](int idx, std::size_t count) -> int {
            if (idx > 0) return idx - 1;
            if (idx < 0) return static_cast<int>(count) + idx;
            return -1;
        };

        std::string line;
        while (std::getline(file, line))
        {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream ss(line);
            std::string tag;
            ss >> tag;

            if (tag == "v")
            {
                float x = 0, y = 0, z = 0;
                ss >> x >> y >> z;
                positions.emplace_back(x, y, z);
            }
            else if (tag == "vn")
            {
                float x = 0, y = 0, z = 0;
                ss >> x >> y >> z;
                normals.emplace_back(x, y, z);
            }
            else if (tag == "vt")
            {
                float u = 0, v = 0;
                ss >> u >> v;
                uvs.emplace_back(u, 1.0f - v);
            }
            else if (tag == "f")
            {
                std::vector<uint32_t> face_indices;
                std::string token;
                while (ss >> token)
                {
                    if (auto it = unique_verts.find(token); it != unique_verts.end())
                    {
                        face_indices.push_back(it->second);
                        continue;
                    }

                    int vi = 0, ti = 0, ni = 0;
                    const auto s1 = token.find('/');
                    if (s1 == std::string::npos)
                    {
                        vi = std::stoi(token);
                    }
                    else
                    {
                        vi = std::stoi(token.substr(0, s1));
                        const auto s2 = token.find('/', s1 + 1);
                        if (s2 == std::string::npos)
                        {
                            if (s1 + 1 < token.size()) ti = std::stoi(token.substr(s1 + 1));
                        }
                        else
                        {
                            if (s2 > s1 + 1) ti = std::stoi(token.substr(s1 + 1, s2 - s1 - 1));
                            if (s2 + 1 < token.size()) ni = std::stoi(token.substr(s2 + 1));
                        }
                    }

                    Vertex vert{};
                    if (const int p = resolve_idx(vi, positions.size()); p >= 0 && p < static_cast<int>(positions.size()))
                        vert.pos = positions[p];
                    if (const int n = resolve_idx(ni, normals.size()); n >= 0 && n < static_cast<int>(normals.size()))
                        vert.normal = normals[n];
                    else
                        vert.normal = Vector<float, 3>(0.0f, 1.0f, 0.0f);
                    if (const int t = resolve_idx(ti, uvs.size()); t >= 0 && t < static_cast<int>(uvs.size()))
                        vert.uv = uvs[t];

                    const uint32_t new_idx = static_cast<uint32_t>(geom.vertices.size());
                    geom.vertices.push_back(vert);
                    unique_verts[token] = new_idx;
                    face_indices.push_back(new_idx);
                }

                for (std::size_t i = 1; i + 1 < face_indices.size(); ++i)
                {
                    geom.indices.push_back(face_indices[0]);
                    geom.indices.push_back(face_indices[i]);
                    geom.indices.push_back(face_indices[i + 1]);
                }
            }
        }

        return geom;
    }

private:
    static auto compute_tangents(GeometryData& geom) -> void
    {
        std::vector<Vector<float, 3>> tan1(geom.vertices.size());
        std::vector<Vector<float, 3>> tan2(geom.vertices.size());

        for (std::size_t i = 0; i + 2 < geom.indices.size(); i += 3)
        {
            const uint32_t i0 = geom.indices[i];
            const uint32_t i1 = geom.indices[i + 1];
            const uint32_t i2 = geom.indices[i + 2];

            const auto& p0 = geom.vertices[i0].pos;
            const auto& p1 = geom.vertices[i1].pos;
            const auto& p2 = geom.vertices[i2].pos;
            const auto& uv0 = geom.vertices[i0].uv;
            const auto& uv1 = geom.vertices[i1].uv;
            const auto& uv2 = geom.vertices[i2].uv;

            const Vector<float, 3> e1 = p1 - p0;
            const Vector<float, 3> e2 = p2 - p0;
            const float du1 = uv1.x() - uv0.x();
            const float dv1 = uv1.y() - uv0.y();
            const float du2 = uv2.x() - uv0.x();
            const float dv2 = uv2.y() - uv0.y();

            const float det = du1 * dv2 - du2 * dv1;
            if (std::abs(det) < 1e-8f) continue;
            const float inv = 1.0f / det;

            const Vector<float, 3> sdir((dv2 * e1.x() - dv1 * e2.x()) * inv, (dv2 * e1.y() - dv1 * e2.y()) * inv, (dv2 * e1.z() - dv1 * e2.z()) * inv);
            const Vector<float, 3> tdir((du1 * e2.x() - du2 * e1.x()) * inv, (du1 * e2.y() - du2 * e1.y()) * inv, (du1 * e2.z() - du2 * e1.z()) * inv);

            tan1[i0] += sdir; tan1[i1] += sdir; tan1[i2] += sdir;
            tan2[i0] += tdir; tan2[i1] += tdir; tan2[i2] += tdir;
        }

        for (std::size_t i = 0; i < geom.vertices.size(); ++i)
        {
            const auto& n = geom.vertices[i].normal;
            const auto& t = tan1[i];
            const Vector<float, 3> ortho = (t - n * n.dot(t)).normalize();
            const float handedness = (n.cross(t).dot(tan2[i]) < 0.0f) ? -1.0f : 1.0f;
            geom.vertices[i].tangent = Vector<float, 4>(ortho.x(), ortho.y(), ortho.z(), handedness);
        }
    }

    ResourceManager* m_resources = nullptr;
    std::unordered_map<std::string, std::shared_ptr<MeshAsset>> m_meshes;
    std::unordered_map<std::string, std::shared_ptr<TextureAsset>> m_textures;
    std::unordered_map<std::string, std::shared_ptr<MaterialAsset>> m_materials;
};

EXPORT_END
