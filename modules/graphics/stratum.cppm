module;
#include <vulkan/vulkan_raii.hpp>
#include <native/macros.h>

// =============================== //
//    GRAPHICS - STRATUM MODULE    //
// =============================== //

export module Obsidian.Graphics.Stratum;

import std;
import Obsidian.Core;
import Obsidian.Graphics.Shard;
import Obsidian.Utils.Yaml;

EXPORT(obsidian)

struct StratumAttachment 
{
    vk::Format format = vk::Format::eUndefined;
    vk::AttachmentLoadOp load_op = vk::AttachmentLoadOp::eDontCare;
    vk::AttachmentStoreOp store_op = vk::AttachmentStoreOp::eDontCare;
    vk::ImageLayout layout = vk::ImageLayout::eUndefined;
    std::array<float, 4> clear_color = { 0.0f, 0.0f, 0.0f, 1.0f };

    static auto default_color_attachment() -> StratumAttachment
    {
        StratumAttachment data;
        data.format = DEFAULT_COLOR_FORMAT;
        data.load_op = vk::AttachmentLoadOp::eClear;
        data.store_op = vk::AttachmentStoreOp::eStore;
        data.layout = vk::ImageLayout::eColorAttachmentOptimal;
        return data;
    }

    static auto default_depth_attachment() -> StratumAttachment
    {
        StratumAttachment data;
        data.format = DEFAULT_DEPTH_FORMAT;
        data.load_op = vk::AttachmentLoadOp::eClear;
        data.store_op = vk::AttachmentStoreOp::eDontCare;
        data.layout = vk::ImageLayout::eDepthStencilAttachmentOptimal;
        return data;
    }
};

struct ComputeDispatch
{
    uint32_t x = 1;
    uint32_t y = 1;
    uint32_t z = 1;
};

struct StratumShard
{
    std::string name;
    bool enabled = true;
    ComputeDispatch dispatch{};
};

struct Stratum 
{
    std::string name;
    std::string target = "screen";
    ShardOptions::Type options = ShardOptions::Type::Default;
    std::vector<StratumAttachment> color_attachments;
    StratumAttachment depth_attachment;
    std::vector<std::string> layers;
    std::vector<StratumShard> shards;
    bool is_swapchain_target = false;
    bool enabled = true;

    auto set_shard_enabled(std::string_view shard_name, bool state) -> bool
    {
        for (auto& shard : shards)
        {
            if (shard.name == shard_name)
            {
                shard.enabled = state;
                return true;
            }
        }
        return false;
    }

    auto is_shard_enabled(std::string_view shard_name) const -> bool
    {
        for (const auto& shard : shards)
        {
            if (shard.name == shard_name) return shard.enabled;
        }
        return false;
    }

    auto set_compute_dispatch(std::string_view shard_name, uint32_t x, uint32_t y = 1, uint32_t z = 1) -> bool
    {
        for (auto& shard : shards)
        {
            if (shard.name == shard_name)
            {
                shard.dispatch = ComputeDispatch{ x, y, z };
                return true;
            }
        }
        return false;
    }
};

namespace detail
{
    auto parse_load_op(std::string_view s) -> vk::AttachmentLoadOp
    {
        if (s == "clear") return vk::AttachmentLoadOp::eClear;
        if (s == "load") return vk::AttachmentLoadOp::eLoad;
        return vk::AttachmentLoadOp::eDontCare;
    }

    auto parse_store_op(std::string_view s) -> vk::AttachmentStoreOp
    {
        if (s == "store") return vk::AttachmentStoreOp::eStore;
        return vk::AttachmentStoreOp::eDontCare;
    }

    auto parse_options_type(std::string_view s) -> ShardOptions::Type
    {
        if (s == "wireframe") return ShardOptions::Type::Wireframe;
        if (s == "transparent") return ShardOptions::Type::Transparent;
        if (s == "additive") return ShardOptions::Type::Additive;
        return ShardOptions::Type::Default;
    }

    auto parse_clear_color(const yaml::Node& node) -> std::array<float, 4>
    {
        std::array<float, 4> color{ 0.0f, 0.0f, 0.0f, 1.0f };
        if (node.type == yaml::NodeType::Array)
        {
            for (std::size_t i = 0; i < std::min<std::size_t>(4, node.array_val.size()); ++i)
            {
                color[i] = node[i].as_float();
            }
        }
        return color;
    }
}

auto load_strata_from_config() -> std::vector<Stratum>
{
    const auto& root = Config::root();
    std::vector<Stratum> parsed;

    if (root.has("strata") && root["strata"].type == yaml::NodeType::Array)
    {
        for (const auto& node : root["strata"].array_val)
        {
            Stratum stratum;
            stratum.name = node["name"].as_string();
            stratum.target = node.has("target") ? node["target"].as_string() : "screen";
            stratum.is_swapchain_target = (stratum.target == "screen");
            stratum.options = detail::parse_options_type(node["options"].as_string());
            stratum.enabled = node.has("enabled") ? node["enabled"].as_bool() : true;

            const auto clear = detail::parse_clear_color(node["clear_color"]);

            if (node.has("attachments") && node["attachments"].type == yaml::NodeType::Array)
            {
                for (const auto& att : node["attachments"].array_val)
                {
                    const auto type = att["type"].as_string();
                    if (type == "depth")
                    {
                        StratumAttachment meta = StratumAttachment::default_depth_attachment();
                        meta.load_op = detail::parse_load_op(att["load"].as_string());
                        meta.store_op = detail::parse_store_op(att["store"].as_string());
                        stratum.depth_attachment = meta;
                    }
                    else
                    {
                        StratumAttachment meta = StratumAttachment::default_color_attachment();
                        meta.load_op = detail::parse_load_op(att["load"].as_string());
                        meta.store_op = detail::parse_store_op(att["store"].as_string());
                        meta.clear_color = clear;
                        stratum.color_attachments.push_back(meta);
                    }
                }
            }

            if (node.has("layers") && node["layers"].type == yaml::NodeType::Array)
            {
                for (const auto& layer : node["layers"].array_val)
                {
                    stratum.layers.push_back(layer.as_string());
                }
            }

            if (node.has("shards") && node["shards"].type == yaml::NodeType::Array)
            {
                for (const auto& shard : node["shards"].array_val)
                {
                    stratum.shards.push_back(StratumShard{ shard.as_string(), true });
                }
            }

            parsed.push_back(std::move(stratum));
        }
    }

    if (parsed.empty())
    {
        Stratum fallback;
        fallback.name = "default";
        fallback.target = "screen";
        fallback.is_swapchain_target = true;
        fallback.color_attachments.push_back(StratumAttachment::default_color_attachment());
        fallback.depth_attachment = StratumAttachment::default_depth_attachment();
        parsed.push_back(std::move(fallback));
        return parsed;
    }

    if (root.has("order") && root["order"].type == yaml::NodeType::Array)
    {
        std::vector<Stratum> ordered;
        ordered.reserve(parsed.size());
        for (const auto& name_node : root["order"].array_val)
        {
            const auto target_name = name_node.as_string();
            for (auto& stratum : parsed)
            {
                if (stratum.name == target_name)
                {
                    ordered.push_back(std::move(stratum));
                    break;
                }
            }
        }
        if (!ordered.empty()) return ordered;
    }

    return parsed;
}

EXPORT_END
