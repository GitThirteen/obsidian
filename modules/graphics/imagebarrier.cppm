module;
#include <vulkan/vulkan_raii.hpp>
#include <native/macros.h>

// =============================== //
// GRAPHICS - IMAGE BARRIER MODULE //
// =============================== //

export module Obsidian.Graphics.ImageBarrier;

import std;

EXPORT(obsidian)

struct ImageBarrierOptions
{
    vk::ImageAspectFlags aspect = vk::ImageAspectFlagBits::eColor;
    uint32_t base_mip = 0;
    uint32_t mips = 1;
    uint32_t base_layer = 0;
    uint32_t layers = 1;
    uint32_t src_queue = VK_QUEUE_FAMILY_IGNORED;
    uint32_t dst_queue = VK_QUEUE_FAMILY_IGNORED;
    vk::DependencyFlags dependency{};
};

struct ImageBarrierData
{
    const vk::raii::CommandBuffer* cmd = nullptr;
    vk::Image image = nullptr;
    ImageBarrierOptions options{};
    vk::ImageLayout old_layout = vk::ImageLayout::eUndefined;
    vk::ImageLayout new_layout = vk::ImageLayout::eUndefined;
    vk::AccessFlags src_access{};
    vk::AccessFlags dst_access{};
    vk::PipelineStageFlags src_stage = vk::PipelineStageFlagBits::eTopOfPipe;
    vk::PipelineStageFlags dst_stage = vk::PipelineStageFlagBits::eBottomOfPipe;
};

class ImageBarrierTo
{
public:
    explicit ImageBarrierTo(ImageBarrierData data) : m_data(data) {}

    auto as(vk::AccessFlags access, vk::PipelineStageFlags stage) && -> ImageBarrierTo
    {
        m_data.dst_access = access;
        m_data.dst_stage = stage;
        return std::move(*this);
    }

    auto build() const -> vk::ImageMemoryBarrier
    {
        const vk::ImageSubresourceRange range{
            m_data.options.aspect,
            m_data.options.base_mip,
            m_data.options.mips,
            m_data.options.base_layer,
            m_data.options.layers
        };

        vk::ImageMemoryBarrier barrier{};
        barrier.setSrcAccessMask(m_data.src_access)
               .setDstAccessMask(m_data.dst_access)
               .setOldLayout(m_data.old_layout)
               .setNewLayout(m_data.new_layout)
               .setSrcQueueFamilyIndex(m_data.options.src_queue)
               .setDstQueueFamilyIndex(m_data.options.dst_queue)
               .setImage(m_data.image)
               .setSubresourceRange(range);
        return barrier;
    }

    auto src_stage() const -> vk::PipelineStageFlags { return m_data.src_stage; }
    auto dst_stage() const -> vk::PipelineStageFlags { return m_data.dst_stage; }

    auto commit() const -> void
    {
        if (!m_data.cmd) return;
        const vk::ImageMemoryBarrier barrier = build();
        m_data.cmd->pipelineBarrier(
            m_data.src_stage,
            m_data.dst_stage,
            m_data.options.dependency,
            nullptr,
            nullptr,
            barrier
        );
    }

private:
    ImageBarrierData m_data;
};

class ImageBarrierFrom
{
public:
    explicit ImageBarrierFrom(ImageBarrierData data) : m_data(data) {}

    auto as(vk::AccessFlags access, vk::PipelineStageFlags stage) && -> ImageBarrierFrom
    {
        m_data.src_access = access;
        m_data.src_stage = stage;
        return std::move(*this);
    }

    auto to(vk::ImageLayout layout) && -> ImageBarrierTo
    {
        m_data.new_layout = layout;
        return ImageBarrierTo(m_data);
    }

    auto to(vk::ImageLayout layout, vk::AccessFlags access, vk::PipelineStageFlags stage) && -> ImageBarrierTo
    {
        m_data.new_layout = layout;
        m_data.dst_access = access;
        m_data.dst_stage = stage;
        return ImageBarrierTo(m_data);
    }

private:
    ImageBarrierData m_data;
};

class ImageBarrierStart
{
public:
    ImageBarrierStart(const vk::raii::CommandBuffer* cmd, vk::Image image)
    {
        m_data.cmd = cmd;
        m_data.image = image;
    }

    auto with(ImageBarrierOptions options) && -> ImageBarrierStart
    {
        m_data.options = options;
        return std::move(*this);
    }

    auto from(vk::ImageLayout layout) && -> ImageBarrierFrom
    {
        m_data.old_layout = layout;
        return ImageBarrierFrom(m_data);
    }

    auto from(vk::ImageLayout layout, vk::AccessFlags access, vk::PipelineStageFlags stage) && -> ImageBarrierFrom
    {
        m_data.old_layout = layout;
        m_data.src_access = access;
        m_data.src_stage = stage;
        return ImageBarrierFrom(m_data);
    }

private:
    ImageBarrierData m_data;
};

EXPORT_END

EXPORT(obsidian, image_barrier)

auto transition(const vk::raii::CommandBuffer& cmd, vk::Image image) -> ImageBarrierStart
{
    return ImageBarrierStart(&cmd, image);
}

auto create(vk::Image image) -> ImageBarrierStart
{
    return ImageBarrierStart(nullptr, image);
}

EXPORT_END
