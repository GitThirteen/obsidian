module;
#include <vulkan/vulkan_raii.hpp>
#include <native/macros.h>

// ================================ //
// GRAPHICS - MEMORY BARRIER MODULE //
// ================================ //

export module Obsidian.Graphics.MemoryBarrier;

import std;

EXPORT(obsidian)

struct MemoryBarrierOptions
{
    vk::DependencyFlags dependency{};
};

struct MemoryBarrierData
{
    const vk::raii::CommandBuffer* cmd = nullptr;
    MemoryBarrierOptions options{};
    vk::AccessFlags src_access{};
    vk::AccessFlags dst_access{};
    vk::PipelineStageFlags src_stage = vk::PipelineStageFlagBits::eTopOfPipe;
    vk::PipelineStageFlags dst_stage = vk::PipelineStageFlagBits::eBottomOfPipe;
};

class MemoryBarrierTo
{
public:
    explicit MemoryBarrierTo(MemoryBarrierData data) : m_data(data) {}

    auto at(vk::PipelineStageFlags stage) && -> MemoryBarrierTo
    {
        m_data.dst_stage = stage;
        return std::move(*this);
    }

    auto build() const -> vk::MemoryBarrier
    {
        vk::MemoryBarrier barrier{};
        barrier.setSrcAccessMask(m_data.src_access)
               .setDstAccessMask(m_data.dst_access);
        return barrier;
    }

    auto src_stage() const -> vk::PipelineStageFlags { return m_data.src_stage; }
    auto dst_stage() const -> vk::PipelineStageFlags { return m_data.dst_stage; }

    auto commit() const -> void
    {
        if (!m_data.cmd) return;
        const vk::MemoryBarrier barrier = build();
        m_data.cmd->pipelineBarrier(
            m_data.src_stage,
            m_data.dst_stage,
            m_data.options.dependency,
            barrier,
            nullptr,
            nullptr
        );
    }

private:
    MemoryBarrierData m_data;
};

class MemoryBarrierFrom
{
public:
    explicit MemoryBarrierFrom(MemoryBarrierData data) : m_data(data) {}

    auto at(vk::PipelineStageFlags stage) && -> MemoryBarrierFrom
    {
        m_data.src_stage = stage;
        return std::move(*this);
    }

    auto to(vk::AccessFlags access) && -> MemoryBarrierTo
    {
        m_data.dst_access = access;
        return MemoryBarrierTo(m_data);
    }

    auto to(vk::AccessFlags access, vk::PipelineStageFlags stage) && -> MemoryBarrierTo
    {
        m_data.dst_access = access;
        m_data.dst_stage = stage;
        return MemoryBarrierTo(m_data);
    }

private:
    MemoryBarrierData m_data;
};

class MemoryBarrierStart
{
public:
    explicit MemoryBarrierStart(const vk::raii::CommandBuffer* cmd = nullptr)
    {
        m_data.cmd = cmd;
    }

    auto with(MemoryBarrierOptions options) && -> MemoryBarrierStart
    {
        m_data.options = options;
        return std::move(*this);
    }

    auto from(vk::AccessFlags access) && -> MemoryBarrierFrom
    {
        m_data.src_access = access;
        return MemoryBarrierFrom(m_data);
    }

    auto from(vk::AccessFlags access, vk::PipelineStageFlags stage) && -> MemoryBarrierFrom
    {
        m_data.src_access = access;
        m_data.src_stage = stage;
        return MemoryBarrierFrom(m_data);
    }

private:
    MemoryBarrierData m_data;
};

struct BufferBarrierOptions
{
    vk::DeviceSize offset = 0;
    vk::DeviceSize size = vk::WholeSize;
    uint32_t src_queue = VK_QUEUE_FAMILY_IGNORED;
    uint32_t dst_queue = VK_QUEUE_FAMILY_IGNORED;
    vk::DependencyFlags dependency{};
};

struct BufferBarrierData
{
    const vk::raii::CommandBuffer* cmd = nullptr;
    vk::Buffer buffer = nullptr;
    BufferBarrierOptions options{};
    vk::AccessFlags src_access{};
    vk::AccessFlags dst_access{};
    vk::PipelineStageFlags src_stage = vk::PipelineStageFlagBits::eTopOfPipe;
    vk::PipelineStageFlags dst_stage = vk::PipelineStageFlagBits::eBottomOfPipe;
};

class BufferBarrierTo
{
public:
    explicit BufferBarrierTo(BufferBarrierData data) : m_data(data) {}

    auto at(vk::PipelineStageFlags stage) && -> BufferBarrierTo
    {
        m_data.dst_stage = stage;
        return std::move(*this);
    }

    auto build() const -> vk::BufferMemoryBarrier
    {
        vk::BufferMemoryBarrier barrier{};
        barrier.setSrcAccessMask(m_data.src_access)
               .setDstAccessMask(m_data.dst_access)
               .setSrcQueueFamilyIndex(m_data.options.src_queue)
               .setDstQueueFamilyIndex(m_data.options.dst_queue)
               .setBuffer(m_data.buffer)
               .setOffset(m_data.options.offset)
               .setSize(m_data.options.size);
        return barrier;
    }

    auto src_stage() const -> vk::PipelineStageFlags { return m_data.src_stage; }
    auto dst_stage() const -> vk::PipelineStageFlags { return m_data.dst_stage; }

    auto commit() const -> void
    {
        if (!m_data.cmd) return;
        const vk::BufferMemoryBarrier barrier = build();
        m_data.cmd->pipelineBarrier(
            m_data.src_stage,
            m_data.dst_stage,
            m_data.options.dependency,
            nullptr,
            barrier,
            nullptr
        );
    }

private:
    BufferBarrierData m_data;
};

class BufferBarrierFrom
{
public:
    explicit BufferBarrierFrom(BufferBarrierData data) : m_data(data) {}

    auto at(vk::PipelineStageFlags stage) && -> BufferBarrierFrom
    {
        m_data.src_stage = stage;
        return std::move(*this);
    }

    auto to(vk::AccessFlags access) && -> BufferBarrierTo
    {
        m_data.dst_access = access;
        return BufferBarrierTo(m_data);
    }

    auto to(vk::AccessFlags access, vk::PipelineStageFlags stage) && -> BufferBarrierTo
    {
        m_data.dst_access = access;
        m_data.dst_stage = stage;
        return BufferBarrierTo(m_data);
    }

private:
    BufferBarrierData m_data;
};

class BufferBarrierStart
{
public:
    BufferBarrierStart(const vk::raii::CommandBuffer* cmd, vk::Buffer buffer)
    {
        m_data.cmd = cmd;
        m_data.buffer = buffer;
    }

    auto with(BufferBarrierOptions options) && -> BufferBarrierStart
    {
        m_data.options = options;
        return std::move(*this);
    }

    auto from(vk::AccessFlags access) && -> BufferBarrierFrom
    {
        m_data.src_access = access;
        return BufferBarrierFrom(m_data);
    }

    auto from(vk::AccessFlags access, vk::PipelineStageFlags stage) && -> BufferBarrierFrom
    {
        m_data.src_access = access;
        m_data.src_stage = stage;
        return BufferBarrierFrom(m_data);
    }

private:
    BufferBarrierData m_data;
};

EXPORT_END

EXPORT(obsidian, memory_barrier)

auto sync(const vk::raii::CommandBuffer& cmd) -> MemoryBarrierStart
{
    return MemoryBarrierStart(&cmd);
}

auto create() -> MemoryBarrierStart
{
    return MemoryBarrierStart(nullptr);
}

auto buffer(const vk::raii::CommandBuffer& cmd, vk::Buffer buf) -> BufferBarrierStart
{
    return BufferBarrierStart(&cmd, buf);
}

auto create_buffer(vk::Buffer buf) -> BufferBarrierStart
{
    return BufferBarrierStart(nullptr, buf);
}

EXPORT_END
