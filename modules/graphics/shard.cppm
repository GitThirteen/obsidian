module;
#include <vulkan/vulkan_raii.hpp>
#include <native/macros.h>

// =============================== //
//    GRAPHICS - SHARD MODULE      //
// =============================== //

export module Obsidian.Graphics.Shard;

import std;
import Obsidian.Core;

EXPORT(obsidian)

struct ShardOptions 
{
    vk::PrimitiveTopology topology = vk::PrimitiveTopology::eTriangleList;
    vk::PolygonMode polygon_mode = vk::PolygonMode::eFill;
    vk::CullModeFlags cull_mode = vk::CullModeFlagBits::eBack;
    vk::FrontFace front_face = vk::FrontFace::eCounterClockwise;
    vk::CompareOp compare_operation = vk::CompareOp::eGreaterOrEqual;
    bool depth_test = true;
    bool depth_write = true;
    std::string blending = "none";

    enum class Type { Default, Wireframe, Transparent, Additive };

    static auto create_default() -> ShardOptions
    {
        return ShardOptions{};
    }

    static auto create_wireframe() -> ShardOptions
    {
        ShardOptions options;
        options.polygon_mode = vk::PolygonMode::eLine;
        options.cull_mode = vk::CullModeFlagBits::eNone;
        return options;
    }

    static auto create_transparent(const std::string& blend = "alpha") -> ShardOptions
    {
        ShardOptions options;
        options.depth_test = false;
        options.depth_write = false;
        options.blending = blend;
        return options;
    }
};

struct ShardKey 
{
    std::string name;
    std::vector<vk::Format> colors;
    vk::Format depth;
    ShardOptions::Type type;

    auto operator==(const ShardKey& other) const -> bool {
        return name == other.name && colors == other.colors && depth == other.depth && type == other.type;
    }
};

struct ShardKeyHash 
{
    auto operator()(const ShardKey& key) const -> std::size_t {
        std::size_t h = std::hash<std::string>{}(key.name);
        for (auto f : key.colors) h ^= std::hash<int>{}(static_cast<int>(f));
        h ^= std::hash<int>{}(static_cast<int>(key.depth));
        h ^= std::hash<int>{}(static_cast<int>(key.type));
        return h;
    }
};

struct ShaderSlot
{
    vk::ShaderStageFlagBits stage = vk::ShaderStageFlagBits::eVertex;
    std::string path;
    std::string entry_point = "main";
    bool enabled = true;
};

enum class ShardType
{
    Graphics,
    Compute
};

struct DescriptorBindingInfo
{
    std::string name;
    uint32_t set = 0;
    uint32_t binding = 0;
    uint32_t count = 1;
    vk::DescriptorType type = vk::DescriptorType::eUniformBuffer;
    vk::ShaderStageFlags stages{};
};

struct CompiledShader
{
    vk::ShaderStageFlagBits stage = vk::ShaderStageFlagBits::eVertex;
    std::string path;
    std::string entry_point = "main";
    std::vector<uint32_t> spirv;
    bool has_vertex_inputs = false;
};

struct ShardBlueprint
{
    std::string name;
    ShardType type = ShardType::Graphics;
    std::vector<CompiledShader> shaders;
    std::vector<DescriptorBindingInfo> bindings;
    uint32_t push_constant_size = 0;
    vk::ShaderStageFlags push_constant_stages{};
};

class Shard 
{
private:
    vk::raii::Pipeline m_pipeline = nullptr;
    vk::raii::PipelineLayout m_layout = nullptr;
    std::vector<vk::raii::DescriptorSetLayout> m_descriptor_layouts;
    vk::PipelineBindPoint m_bind_point = vk::PipelineBindPoint::eGraphics;
    ShardType m_type = ShardType::Graphics;
    std::vector<ShaderSlot> m_shaders;
    bool m_enabled = true;
    bool m_dirty = false;
    bool m_uses_bindless = false;
    bool m_has_vertex_inputs = false;
    uint32_t m_set0_binding_count = 0;
    uint32_t m_push_constant_size = 0;
    vk::ShaderStageFlags m_push_constant_stages{};

public:
    Shard() = default;
    
    Shard(
        vk::raii::Pipeline pipeline,
        vk::raii::PipelineLayout layout,
        std::vector<vk::raii::DescriptorSetLayout> desc_layouts,
        vk::PipelineBindPoint bind_point,
        ShardType type = ShardType::Graphics,
        std::vector<ShaderSlot> shaders = {},
        bool uses_bindless = false,
        bool has_vertex_inputs = false,
        uint32_t set0_binding_count = 0,
        uint32_t push_constant_size = 0,
        vk::ShaderStageFlags push_constant_stages = {}
    )
        : m_pipeline(std::move(pipeline)),
          m_layout(std::move(layout)),
          m_descriptor_layouts(std::move(desc_layouts)),
          m_bind_point(bind_point),
          m_type(type),
          m_shaders(std::move(shaders)),
          m_uses_bindless(uses_bindless),
          m_has_vertex_inputs(has_vertex_inputs),
          m_set0_binding_count(set0_binding_count),
          m_push_constant_size(push_constant_size),
          m_push_constant_stages(push_constant_stages) { }

    auto type() const -> ShardType { return m_type; }
    auto bind_point() const -> vk::PipelineBindPoint { return m_bind_point; }
    auto descriptor_layout_count() const -> std::size_t { return m_descriptor_layouts.size(); }
    auto uses_bindless() const -> bool { return m_uses_bindless; }
    auto has_vertex_inputs() const -> bool { return m_has_vertex_inputs; }
    auto set0_binding_count() const -> uint32_t { return m_set0_binding_count; }
    auto push_constant_size() const -> uint32_t { return m_push_constant_size; }
    auto push_constant_stages() const -> vk::ShaderStageFlags { return m_push_constant_stages; }

    auto is_enabled() const -> bool { return m_enabled; }
    auto set_enabled(bool enabled) -> void { m_enabled = enabled; }

    auto is_dirty() const -> bool { return m_dirty; }
    auto clear_dirty() -> void { m_dirty = false; }

    auto shaders() const -> const std::vector<ShaderSlot>& { return m_shaders; }

    auto set_shader_enabled(vk::ShaderStageFlagBits stage, bool enabled) -> bool
    {
        bool changed = false;
        for (auto& slot : m_shaders)
        {
            if (slot.stage == stage && slot.enabled != enabled)
            {
                slot.enabled = enabled;
                changed = true;
            }
        }
        if (changed) m_dirty = true;
        return changed;
    }

    auto is_shader_enabled(vk::ShaderStageFlagBits stage) const -> bool
    {
        for (const auto& slot : m_shaders)
        {
            if (slot.stage == stage) return slot.enabled;
        }
        return false;
    }

    auto has_active_shaders() const -> bool
    {
        if (m_shaders.empty()) return *m_pipeline != VK_NULL_HANDLE;
        for (const auto& slot : m_shaders)
        {
            if (slot.enabled) return true;
        }
        return false;
    }

    auto is_renderable() const -> bool
    {
        return m_enabled && *m_pipeline != VK_NULL_HANDLE && has_active_shaders();
    }

    auto bind_into(const vk::raii::CommandBuffer& cmd_buffer) const -> void
    {
        cmd_buffer.bindPipeline(m_bind_point, *m_pipeline);
    }

    auto layout_handle() const -> vk::PipelineLayout
    {
        return *m_layout;
    }

    auto make_descriptor_set(const vk::raii::Device& device, const vk::raii::DescriptorPool& pool, const uint32_t set_index = 0) const -> Result<vk::raii::DescriptorSet>
    {
        if (set_index >= m_descriptor_layouts.size())
        {
            return std::unexpected(std::format("Descriptor set index {} out of range (shard has {} sets).", set_index, m_descriptor_layouts.size()));
        }

        try
        {
            vk::DescriptorSetAllocateInfo alloc_info;
            alloc_info.setDescriptorPool(*pool);
            alloc_info.setSetLayouts(*m_descriptor_layouts[set_index]);
            
            vk::raii::DescriptorSets sets(device, alloc_info);
            return std::move(sets[0]);
        } 
        catch (const std::exception& e)
        {
            return std::unexpected(std::format("Failed to allocate descriptor set: {}", e.what()));
        }
    }
};

EXPORT_END
