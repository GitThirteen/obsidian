module;
#include <vulkan/vulkan_raii.hpp>
#include <native/macros.h>

// ================================== //
// GRAPHICS - PIPELINE BARRIER MODULE //
// ================================== //

export module Obsidian.Graphics.PipelineBarrier;

import std;
import Obsidian.Graphics.ImageBarrier;
import Obsidian.Graphics.MemoryBarrier;

EXPORT(obsidian)

struct PipelineBarrierOptions
{
    vk::DependencyFlags dependency{};
};

struct PipelineBarrierData
{
    const vk::raii::CommandBuffer* cmd = nullptr;
    PipelineBarrierOptions options{};
    vk::PipelineStageFlags src_stage{};
    vk::PipelineStageFlags dst_stage{};
    std::vector<vk::MemoryBarrier> memory_barriers;
    std::vector<vk::BufferMemoryBarrier> buffer_barriers;
    std::vector<vk::ImageMemoryBarrier> image_barriers;
};

class PipelineBarrierReady
{
public:
    explicit PipelineBarrierReady(PipelineBarrierData data) : m_data(std::move(data)) {}

    auto from(vk::PipelineStageFlags stage) && -> PipelineBarrierReady
    {
        m_data.src_stage |= stage;
        return std::move(*this);
    }

    auto to(vk::PipelineStageFlags stage) && -> PipelineBarrierReady
    {
        m_data.dst_stage |= stage;
        return std::move(*this);
    }

    auto add(const vk::MemoryBarrier& barrier) && -> PipelineBarrierReady
    {
        m_data.memory_barriers.push_back(barrier);
        return std::move(*this);
    }

    auto add(const MemoryBarrierTo& builder) && -> PipelineBarrierReady
    {
        m_data.memory_barriers.push_back(builder.build());
        m_data.src_stage |= builder.src_stage();
        m_data.dst_stage |= builder.dst_stage();
        return std::move(*this);
    }

    auto add(const vk::BufferMemoryBarrier& barrier) && -> PipelineBarrierReady
    {
        m_data.buffer_barriers.push_back(barrier);
        return std::move(*this);
    }

    auto add(const BufferBarrierTo& builder) && -> PipelineBarrierReady
    {
        m_data.buffer_barriers.push_back(builder.build());
        m_data.src_stage |= builder.src_stage();
        m_data.dst_stage |= builder.dst_stage();
        return std::move(*this);
    }

    auto add(const vk::ImageMemoryBarrier& barrier) && -> PipelineBarrierReady
    {
        m_data.image_barriers.push_back(barrier);
        return std::move(*this);
    }

    auto add(const ImageBarrierTo& builder) && -> PipelineBarrierReady
    {
        m_data.image_barriers.push_back(builder.build());
        m_data.src_stage |= builder.src_stage();
        m_data.dst_stage |= builder.dst_stage();
        return std::move(*this);
    }

    auto commit() const -> void
    {
        if (!m_data.cmd) return;
        const vk::PipelineStageFlags src = m_data.src_stage
            ? m_data.src_stage
            : vk::PipelineStageFlags{ vk::PipelineStageFlagBits::eTopOfPipe };
        const vk::PipelineStageFlags dst = m_data.dst_stage
            ? m_data.dst_stage
            : vk::PipelineStageFlags{ vk::PipelineStageFlagBits::eBottomOfPipe };

        m_data.cmd->pipelineBarrier(
            src,
            dst,
            m_data.options.dependency,
            m_data.memory_barriers,
            m_data.buffer_barriers,
            m_data.image_barriers
        );
    }

private:
    PipelineBarrierData m_data;
};

class PipelineBarrierFrom
{
public:
    explicit PipelineBarrierFrom(PipelineBarrierData data) : m_data(std::move(data)) {}

    auto to(vk::PipelineStageFlags stage) && -> PipelineBarrierReady
    {
        m_data.dst_stage |= stage;
        return PipelineBarrierReady(std::move(m_data));
    }

private:
    PipelineBarrierData m_data;
};

class PipelineBarrierStart
{
public:
    explicit PipelineBarrierStart(const vk::raii::CommandBuffer& cmd)
    {
        m_data.cmd = &cmd;
    }

    auto with(PipelineBarrierOptions options) && -> PipelineBarrierStart
    {
        m_data.options = options;
        return std::move(*this);
    }

    auto from(vk::PipelineStageFlags stage) && -> PipelineBarrierFrom
    {
        m_data.src_stage |= stage;
        return PipelineBarrierFrom(std::move(m_data));
    }

    auto add(const MemoryBarrierTo& builder) && -> PipelineBarrierReady
    {
        return PipelineBarrierReady(std::move(m_data)).add(builder);
    }

    auto add(const BufferBarrierTo& builder) && -> PipelineBarrierReady
    {
        return PipelineBarrierReady(std::move(m_data)).add(builder);
    }

    auto add(const ImageBarrierTo& builder) && -> PipelineBarrierReady
    {
        return PipelineBarrierReady(std::move(m_data)).add(builder);
    }

private:
    PipelineBarrierData m_data;
};

EXPORT_END

EXPORT(obsidian, pipeline_barrier)

auto record(const vk::raii::CommandBuffer& cmd) -> PipelineBarrierStart
{
    return PipelineBarrierStart(cmd);
}

EXPORT_END
