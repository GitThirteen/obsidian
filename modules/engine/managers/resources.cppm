module;
#include <vulkan/vulkan_raii.hpp>
#include <vk_mem_alloc.h>
#include <native/macros.h>

// ================================ //
// ENGINE - RESOURCE MANAGER MODULE //
// ================================ //

export module Obsidian.Engine.ResourceManager;

import std;
import Obsidian.Core.Manager;
import Obsidian.Core.Result;
import Obsidian.Core.Logger;
import Obsidian.Core.Types;
import Obsidian.Core.Config;
import Obsidian.Graphics.ImageBarrier;

EXPORT(obsidian)

constexpr uint32_t MAX_BINDLESS_TEXTURES = 1024;
constexpr uint32_t INVALID_TEXTURE_ID = std::numeric_limits<uint32_t>::max();

struct AllocatedBuffer
{
    VmaAllocator allocator = nullptr;
    vk::Buffer buffer = nullptr;
    VmaAllocation allocation = nullptr;
    vk::DeviceSize size = 0;

    AllocatedBuffer() = default;
    AllocatedBuffer(VmaAllocator alloc, vk::Buffer buf, VmaAllocation allocation_handle, vk::DeviceSize sz)
        : allocator(alloc), buffer(buf), allocation(allocation_handle), size(sz) { }

    AllocatedBuffer(const AllocatedBuffer&) = delete;
    auto operator=(const AllocatedBuffer&) -> AllocatedBuffer& = delete;

    AllocatedBuffer(AllocatedBuffer&& other) noexcept
        : allocator(other.allocator), buffer(other.buffer), allocation(other.allocation), size(other.size)
    {
        other.allocator = nullptr;
        other.buffer = nullptr;
        other.allocation = nullptr;
        other.size = 0;
    }

    auto operator=(AllocatedBuffer&& other) noexcept -> AllocatedBuffer&
    {
        if (this != &other)
        {
            destroy();
            allocator = other.allocator;
            buffer = other.buffer;
            allocation = other.allocation;
            size = other.size;
            other.allocator = nullptr;
            other.buffer = nullptr;
            other.allocation = nullptr;
            other.size = 0;
        }
        return *this;
    }

    ~AllocatedBuffer() { destroy(); }

    auto destroy() -> void
    {
        if (allocator && buffer)
        {
            vmaDestroyBuffer(allocator, static_cast<VkBuffer>(buffer), allocation);
            buffer = nullptr;
            allocation = nullptr;
        }
    }

    auto write(const void* data, std::size_t byte_size, std::size_t offset = 0) const -> Result<void>
    {
        if (!allocator || !allocation) return std::unexpected<std::string>("Cannot write to uninitialized buffer.");
        void* mapped = nullptr;
        if (vmaMapMemory(allocator, allocation, &mapped) != VK_SUCCESS)
        {
            return std::unexpected<std::string>("Failed to map VMA buffer memory.");
        }
        std::memcpy(static_cast<std::byte*>(mapped) + offset, data, byte_size);
        vmaUnmapMemory(allocator, allocation);
        return {};
    }
};

struct AllocatedImage
{
    VmaAllocator allocator = nullptr;
    vk::Image image = nullptr;
    VmaAllocation allocation = nullptr;
    vk::Extent3D extent{};
    vk::Format format = vk::Format::eUndefined;

    AllocatedImage() = default;
    AllocatedImage(VmaAllocator alloc, vk::Image img, VmaAllocation allocation_handle, vk::Extent3D ext, vk::Format fmt)
        : allocator(alloc), image(img), allocation(allocation_handle), extent(ext), format(fmt) { }

    AllocatedImage(const AllocatedImage&) = delete;
    auto operator=(const AllocatedImage&) -> AllocatedImage& = delete;

    AllocatedImage(AllocatedImage&& other) noexcept
        : allocator(other.allocator), image(other.image), allocation(other.allocation), extent(other.extent), format(other.format)
    {
        other.allocator = nullptr;
        other.image = nullptr;
        other.allocation = nullptr;
    }

    auto operator=(AllocatedImage&& other) noexcept -> AllocatedImage&
    {
        if (this != &other)
        {
            destroy();
            allocator = other.allocator;
            image = other.image;
            allocation = other.allocation;
            extent = other.extent;
            format = other.format;
            other.allocator = nullptr;
            other.image = nullptr;
            other.allocation = nullptr;
        }
        return *this;
    }

    ~AllocatedImage() { destroy(); }

    auto destroy() -> void
    {
        if (allocator && image)
        {
            vmaDestroyImage(allocator, static_cast<VkImage>(image), allocation);
            image = nullptr;
            allocation = nullptr;
        }
    }
};

struct OffscreenTarget
{
    AllocatedImage color_image;
    vk::raii::ImageView color_view = nullptr;
    AllocatedImage depth_image;
    vk::raii::ImageView depth_view = nullptr;
    vk::Format color_format = DEFAULT_COLOR_FORMAT;
    vk::Format depth_format = vk::Format::eUndefined;
    vk::ImageLayout current_layout = vk::ImageLayout::eUndefined;
    uint32_t bindless_id = INVALID_TEXTURE_ID;
};

class ResourceManager : public Manager
{
public:
    ResourceManager(
        const vk::raii::Instance& instance,
        const vk::raii::PhysicalDevice& physical_device,
        const vk::raii::Device& device,
        const vk::raii::Queue& graphics_queue,
        const vk::raii::CommandPool& command_pool,
        uint32_t graphics_queue_family
    ) :
        m_instance(&instance),
        m_physical_device(&physical_device),
        m_device(&device),
        m_graphics_queue(&graphics_queue),
        m_command_pool(&command_pool),
        m_graphics_queue_family(graphics_queue_family)
    { }

    ~ResourceManager() override
    {
        m_offscreen_targets.clear();
        m_depth_image_view = nullptr;
        m_depth_image.destroy();
        m_default_sampler = nullptr;
        m_bindless_set = nullptr;
        m_bindless_pool = nullptr;
        m_bindless_layout = nullptr;
        m_swapchain_image_views.clear();
        m_swapchain = nullptr;

        if (m_allocator)
        {
            vmaDestroyAllocator(m_allocator);
            m_allocator = nullptr;
        }
    }

    auto initialize() -> Result<void> override
    {
        log::info("Creating VMA allocator, bindless descriptors, and synchronization...");
        
        try
        {
            VmaAllocatorCreateInfo alloc_info{};
            alloc_info.instance = **m_instance;
            alloc_info.physicalDevice = **m_physical_device;
            alloc_info.device = **m_device;
            alloc_info.vulkanApiVersion = VK_API_VERSION_1_4;

            if (vmaCreateAllocator(&alloc_info, &m_allocator) != VK_SUCCESS)
            {
                return std::unexpected<std::string>("Failed to create VMA allocator.");
            }

            m_frames_in_flight = static_cast<uint32_t>(std::clamp(Config::get<int>("buffering").unwrap_or(FRAMES_IN_FLIGHT), 1, 4));
            m_image_available_semaphores.reserve(m_frames_in_flight);
            m_in_flight_fences.reserve(m_frames_in_flight);

            for (uint32_t i = 0; i < m_frames_in_flight; ++i)
            {
                m_image_available_semaphores.emplace_back(*m_device, vk::SemaphoreCreateInfo{});
                m_in_flight_fences.emplace_back(
                    *m_device, vk::FenceCreateInfo{ vk::FenceCreateFlagBits::eSignaled }
                );
            }

            vk::SamplerCreateInfo sampler_info{};
            sampler_info.setMagFilter(vk::Filter::eLinear);
            sampler_info.setMinFilter(vk::Filter::eLinear);
            sampler_info.setMipmapMode(vk::SamplerMipmapMode::eLinear);
            sampler_info.setAddressModeU(vk::SamplerAddressMode::eRepeat);
            sampler_info.setAddressModeV(vk::SamplerAddressMode::eRepeat);
            sampler_info.setAddressModeW(vk::SamplerAddressMode::eRepeat);
            sampler_info.setMinLod(0.0f);
            sampler_info.setMaxLod(16.0f);
            if (m_physical_device->getFeatures().samplerAnisotropy)
            {
                const float max_aniso = m_physical_device->getProperties().limits.maxSamplerAnisotropy;
                sampler_info.setAnisotropyEnable(VK_TRUE);
                sampler_info.setMaxAnisotropy(std::min(16.0f, max_aniso));
            }
            m_default_sampler = vk::raii::Sampler(*m_device, sampler_info);

            init_bindless_descriptors();
            
            return {};
        } 
        catch (const std::exception& e)
        {
            return std::unexpected(std::format("Failed to initialize ResourceManager: {}", e.what()));
        }
    }

    auto create_buffer(vk::DeviceSize size, vk::BufferUsageFlags usage, VmaMemoryUsage memory_usage = VMA_MEMORY_USAGE_AUTO, VmaAllocationCreateFlags flags = 0) const -> Result<AllocatedBuffer>
    {
        VkBufferCreateInfo buf_info{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        buf_info.size = size;
        buf_info.usage = static_cast<VkBufferUsageFlags>(usage);
        buf_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo alloc_info{};
        alloc_info.usage = memory_usage;
        alloc_info.flags = flags;

        VkBuffer raw_buf = VK_NULL_HANDLE;
        VmaAllocation allocation = nullptr;
        if (vmaCreateBuffer(m_allocator, &buf_info, &alloc_info, &raw_buf, &allocation, nullptr) != VK_SUCCESS)
        {
            return std::unexpected<std::string>("Failed to allocate VMA buffer.");
        }

        return AllocatedBuffer(m_allocator, vk::Buffer(raw_buf), allocation, size);
    }

    auto create_host_buffer(vk::DeviceSize size, vk::BufferUsageFlags usage) const -> Result<AllocatedBuffer>
    {
        return create_buffer(
            size,
            usage,
            VMA_MEMORY_USAGE_AUTO,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT
        );
    }

    auto upload_buffer(const void* data, vk::DeviceSize size, vk::BufferUsageFlags usage) const -> Result<AllocatedBuffer>
    {
        auto staging_res = create_buffer(
            size,
            vk::BufferUsageFlagBits::eTransferSrc,
            VMA_MEMORY_USAGE_AUTO,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT
        );
        if (!staging_res) return std::unexpected(staging_res.error());
        auto& staging = staging_res.inner.value();

        if (auto wr = staging.write(data, size); !wr) return std::unexpected(wr.error());

        auto gpu_res = create_buffer(size, usage | vk::BufferUsageFlagBits::eTransferDst, VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE);
        if (!gpu_res) return std::unexpected(gpu_res.error());
        auto& gpu_buf = gpu_res.inner.value();

        auto submit_res = immediate_submit([&](const vk::raii::CommandBuffer& cmd) {
            vk::BufferCopy copy{ 0, 0, size };
            cmd.copyBuffer(staging.buffer, gpu_buf.buffer, copy);
        });
        if (!submit_res) return std::unexpected(submit_res.error());

        return std::move(gpu_buf);
    }

    auto create_image(vk::Extent2D extent, vk::Format format, vk::ImageUsageFlags usage, uint32_t mip_levels = 1) const -> Result<AllocatedImage>
    {
        VkImageCreateInfo img_info{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        img_info.imageType = VK_IMAGE_TYPE_2D;
        img_info.format = static_cast<VkFormat>(format);
        img_info.extent = { extent.width, extent.height, 1 };
        img_info.mipLevels = mip_levels;
        img_info.arrayLayers = 1;
        img_info.samples = VK_SAMPLE_COUNT_1_BIT;
        img_info.tiling = VK_IMAGE_TILING_OPTIMAL;
        img_info.usage = static_cast<VkImageUsageFlags>(usage);
        img_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

        VmaAllocationCreateInfo alloc_info{};
        alloc_info.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;

        VkImage raw_img = VK_NULL_HANDLE;
        VmaAllocation allocation = nullptr;
        if (vmaCreateImage(m_allocator, &img_info, &alloc_info, &raw_img, &allocation, nullptr) != VK_SUCCESS)
        {
            return std::unexpected<std::string>("Failed to allocate VMA image.");
        }

        return AllocatedImage(m_allocator, vk::Image(raw_img), allocation, vk::Extent3D{ extent.width, extent.height, 1 }, format);
    }

    auto upload_image(const void* pixels, vk::DeviceSize byte_size, uint32_t width, uint32_t height, vk::Format format) const -> Result<std::pair<AllocatedImage, vk::raii::ImageView>>
    {
        auto staging_res = create_buffer(
            byte_size,
            vk::BufferUsageFlagBits::eTransferSrc,
            VMA_MEMORY_USAGE_AUTO,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT
        );
        if (!staging_res) return std::unexpected(staging_res.error());
        auto& staging = staging_res.inner.value();

        if (auto wr = staging.write(pixels, byte_size); !wr) return std::unexpected(wr.error());

        uint32_t mip_levels = 1;
        const auto fmt_props = m_physical_device->getFormatProperties(format);
        const bool can_blit = static_cast<bool>(fmt_props.optimalTilingFeatures & vk::FormatFeatureFlagBits::eSampledImageFilterLinear);
        if (can_blit && width > 1 && height > 1)
        {
            mip_levels = static_cast<uint32_t>(std::floor(std::log2(std::max(width, height)))) + 1;
        }

        auto img_res = create_image(
            { width, height },
            format,
            vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eSampled,
            mip_levels
        );
        if (!img_res) return std::unexpected(img_res.error());
        auto& img = img_res.inner.value();

        auto submit_res = immediate_submit([&](const vk::raii::CommandBuffer& cmd) {
            image_barrier::transition(cmd, img.image)
                .with({ .mips = mip_levels })
                .from(vk::ImageLayout::eUndefined)
                .as(vk::AccessFlagBits::eNone, vk::PipelineStageFlagBits::eTopOfPipe)
                .to(vk::ImageLayout::eTransferDstOptimal)
                .as(vk::AccessFlagBits::eTransferWrite, vk::PipelineStageFlagBits::eTransfer)
                .commit();

            vk::BufferImageCopy region{};
            region.setImageSubresource({ vk::ImageAspectFlagBits::eColor, 0, 0, 1 });
            region.setImageExtent({ width, height, 1 });
            cmd.copyBufferToImage(staging.buffer, img.image, vk::ImageLayout::eTransferDstOptimal, region);

            int32_t mip_w = static_cast<int32_t>(width);
            int32_t mip_h = static_cast<int32_t>(height);

            for (uint32_t i = 1; i < mip_levels; ++i)
            {
                image_barrier::transition(cmd, img.image)
                    .with({ .base_mip = i - 1 })
                    .from(vk::ImageLayout::eTransferDstOptimal, vk::AccessFlagBits::eTransferWrite, vk::PipelineStageFlagBits::eTransfer)
                    .to(vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits::eTransferRead, vk::PipelineStageFlagBits::eTransfer)
                    .commit();

                const int32_t next_w = std::max(1, mip_w / 2);
                const int32_t next_h = std::max(1, mip_h / 2);

                vk::ImageBlit blit{};
                blit.setSrcSubresource({ vk::ImageAspectFlagBits::eColor, i - 1, 0, 1 });
                blit.setSrcOffsets({ vk::Offset3D{ 0, 0, 0 }, vk::Offset3D{ mip_w, mip_h, 1 } });
                blit.setDstSubresource({ vk::ImageAspectFlagBits::eColor, i, 0, 1 });
                blit.setDstOffsets({ vk::Offset3D{ 0, 0, 0 }, vk::Offset3D{ next_w, next_h, 1 } });
                cmd.blitImage(img.image, vk::ImageLayout::eTransferSrcOptimal, img.image, vk::ImageLayout::eTransferDstOptimal, blit, vk::Filter::eLinear);

                image_barrier::transition(cmd, img.image)
                    .with({ .base_mip = i - 1 })
                    .from(vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits::eTransferRead, vk::PipelineStageFlagBits::eTransfer)
                    .to(vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits::eShaderRead, vk::PipelineStageFlagBits::eFragmentShader)
                    .commit();

                mip_w = next_w;
                mip_h = next_h;
            }

            image_barrier::transition(cmd, img.image)
                .with({ .base_mip = mip_levels - 1 })
                .from(vk::ImageLayout::eTransferDstOptimal, vk::AccessFlagBits::eTransferWrite, vk::PipelineStageFlagBits::eTransfer)
                .to(vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits::eShaderRead, vk::PipelineStageFlagBits::eFragmentShader)
                .commit();
        });
        if (!submit_res) return std::unexpected(submit_res.error());

        vk::ImageViewCreateInfo view_info{};
        view_info.setImage(img.image);
        view_info.setViewType(vk::ImageViewType::e2D);
        view_info.setFormat(format);
        view_info.setSubresourceRange({ vk::ImageAspectFlagBits::eColor, 0, mip_levels, 0, 1 });

        vk::raii::ImageView view(*m_device, view_info);
        return std::make_pair(std::move(img), std::move(view));
    }

    auto register_bindless_texture(vk::ImageView view, vk::Sampler sampler = nullptr, vk::ImageLayout layout = vk::ImageLayout::eShaderReadOnlyOptimal) -> Result<uint32_t>
    {
        if (m_next_bindless_index >= MAX_BINDLESS_TEXTURES)
        {
            return std::unexpected<std::string>("Bindless texture limit reached.");
        }

        const uint32_t index = m_next_bindless_index++;
        update_bindless_texture(index, view, sampler, layout);
        return index;
    }

    auto update_bindless_texture(uint32_t index, vk::ImageView view, vk::Sampler sampler = nullptr, vk::ImageLayout layout = vk::ImageLayout::eShaderReadOnlyOptimal) -> void
    {
        vk::DescriptorImageInfo img_info{
            sampler ? sampler : *m_default_sampler,
            view,
            layout
        };

        vk::WriteDescriptorSet write{};
        write.setDstSet(*m_bindless_set);
        write.setDstBinding(0);
        write.setDstArrayElement(index);
        write.setDescriptorCount(1);
        write.setDescriptorType(vk::DescriptorType::eCombinedImageSampler);
        write.setImageInfo(img_info);

        m_device->updateDescriptorSets(write, nullptr);
    }

    auto ensure_offscreen_target(const std::string& name, vk::Format color_format, vk::Format depth_format) -> Result<OffscreenTarget*>
    {
        const vk::Format actual_color_format = (color_format == DEFAULT_COLOR_FORMAT) ? vk::Format::eR8G8B8A8Unorm : color_format;

        auto it = m_offscreen_targets.find(name);
        if (it != m_offscreen_targets.end() &&
            it->second.color_image.extent.width == m_swapchain_extent.width &&
            it->second.color_image.extent.height == m_swapchain_extent.height)
        {
            return &it->second;
        }

        OffscreenTarget& target = m_offscreen_targets[name];
        target.color_format = actual_color_format;
        target.depth_format = depth_format;
        target.current_layout = vk::ImageLayout::eUndefined;
        target.color_view = nullptr;
        target.color_image.destroy();
        target.depth_view = nullptr;
        target.depth_image.destroy();

        auto col_res = create_image(
            m_swapchain_extent,
            actual_color_format,
            vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage
        );
        if (!col_res) return std::unexpected(col_res.error());
        target.color_image = std::move(col_res.inner.value());

        vk::ImageViewCreateInfo col_view_info{};
        col_view_info.setImage(target.color_image.image);
        col_view_info.setViewType(vk::ImageViewType::e2D);
        col_view_info.setFormat(actual_color_format);
        col_view_info.setSubresourceRange({ vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1 });
        target.color_view = vk::raii::ImageView(*m_device, col_view_info);

        if (depth_format != vk::Format::eUndefined)
        {
            auto dep_res = create_image(
                m_swapchain_extent,
                depth_format,
                vk::ImageUsageFlagBits::eDepthStencilAttachment
            );
            if (!dep_res) return std::unexpected(dep_res.error());
            target.depth_image = std::move(dep_res.inner.value());

            vk::ImageViewCreateInfo dep_view_info{};
            dep_view_info.setImage(target.depth_image.image);
            dep_view_info.setViewType(vk::ImageViewType::e2D);
            dep_view_info.setFormat(depth_format);
            dep_view_info.setSubresourceRange({ vk::ImageAspectFlagBits::eDepth, 0, 1, 0, 1 });
            target.depth_view = vk::raii::ImageView(*m_device, dep_view_info);
        }

        if (target.bindless_id == INVALID_TEXTURE_ID)
        {
            auto id_res = register_bindless_texture(*target.color_view);
            if (!id_res) return std::unexpected(id_res.error());
            target.bindless_id = id_res.inner.value();
        }
        else
        {
            update_bindless_texture(target.bindless_id, *target.color_view);
        }

        return &target;
    }

    auto offscreen_target(std::string_view name) const -> const OffscreenTarget*
    {
        auto it = m_offscreen_targets.find(std::string(name));
        return (it != m_offscreen_targets.end()) ? &it->second : nullptr;
    }

    auto bindless_layout() const -> const vk::raii::DescriptorSetLayout& { return m_bindless_layout; }
    auto bindless_set() const -> const vk::raii::DescriptorSet& { return m_bindless_set; }
    auto default_sampler() const -> const vk::raii::Sampler& { return m_default_sampler; }
    auto device() const -> const vk::raii::Device& { return *m_device; }

    auto create_swapchain(const vk::raii::SurfaceKHR& surface, vk::Extent2D window_extent) -> Result<void>
    {
        try
        {
            if (!m_physical_device->getSurfaceSupportKHR(m_graphics_queue_family, *surface))
            {
                return std::unexpected<std::string>("Graphics queue family does not support presentation to this surface.");
            }

            const auto capabilities = m_physical_device->getSurfaceCapabilitiesKHR(*surface);
            const auto formats = m_physical_device->getSurfaceFormatsKHR(*surface);
            const auto present_modes = m_physical_device->getSurfacePresentModesKHR(*surface);

            if (formats.empty() || present_modes.empty())
            {
                return std::unexpected<std::string>("Surface reported no supported formats or present modes.");
            }

            const auto surface_format = choose_surface_format(formats);
            const auto present_mode = choose_present_mode(present_modes);
            const auto extent = choose_extent(capabilities, window_extent);

            uint32_t image_count = std::max(m_frames_in_flight, capabilities.minImageCount);
            if (capabilities.maxImageCount > 0 && image_count > capabilities.maxImageCount)
            {
                image_count = capabilities.maxImageCount;
            }

            vk::SwapchainCreateInfoKHR create_info{};
            create_info.setSurface(*surface);
            create_info.setMinImageCount(image_count);
            create_info.setImageFormat(surface_format.format);
            create_info.setImageColorSpace(surface_format.colorSpace);
            create_info.setImageExtent(extent);
            create_info.setImageArrayLayers(1);
            create_info.setImageUsage(vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferDst);
            create_info.setImageSharingMode(vk::SharingMode::eExclusive);
            create_info.setPreTransform(capabilities.currentTransform);
            create_info.setCompositeAlpha(vk::CompositeAlphaFlagBitsKHR::eOpaque);
            create_info.setPresentMode(present_mode);
            create_info.setClipped(VK_TRUE);
            create_info.setOldSwapchain(*m_swapchain);

            vk::raii::SwapchainKHR new_swapchain(*m_device, create_info);
            m_swapchain_image_views.clear();
            m_render_finished_semaphores.clear();
            m_swapchain = std::move(new_swapchain);

            m_swapchain_format = surface_format.format;
            m_swapchain_extent = extent;
            m_swapchain_images = m_swapchain.getImages();

            m_swapchain_image_views.reserve(m_swapchain_images.size());
            m_render_finished_semaphores.reserve(m_swapchain_images.size());

            for (const auto& image : m_swapchain_images)
            {
                vk::ImageViewCreateInfo view_info{};
                view_info.setImage(image);
                view_info.setViewType(vk::ImageViewType::e2D);
                view_info.setFormat(m_swapchain_format);
                view_info.setSubresourceRange(vk::ImageSubresourceRange{
                    vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1
                });

                m_swapchain_image_views.emplace_back(*m_device, view_info);
                m_render_finished_semaphores.emplace_back(*m_device, vk::SemaphoreCreateInfo{});
            }

            log::info("Created swapchain ({}x{}, {} images).", m_swapchain_extent.width, m_swapchain_extent.height, m_swapchain_images.size());

            m_depth_image_view = nullptr;
            m_depth_image.destroy();
            auto depth_res = create_image(
                m_swapchain_extent,
                DEFAULT_DEPTH_FORMAT,
                vk::ImageUsageFlagBits::eDepthStencilAttachment | vk::ImageUsageFlagBits::eSampled
            );
            if (!depth_res) return std::unexpected(depth_res.error());
            m_depth_image = std::move(depth_res.inner.value());

            vk::ImageViewCreateInfo depth_view_info{};
            depth_view_info.setImage(m_depth_image.image);
            depth_view_info.setViewType(vk::ImageViewType::e2D);
            depth_view_info.setFormat(DEFAULT_DEPTH_FORMAT);
            depth_view_info.setSubresourceRange({ vk::ImageAspectFlagBits::eDepth, 0, 1, 0, 1 });
            m_depth_image_view = vk::raii::ImageView(*m_device, depth_view_info);

            if (m_depth_bindless_id == INVALID_TEXTURE_ID)
            {
                auto id_res = register_bindless_texture(*m_depth_image_view, nullptr, vk::ImageLayout::eDepthStencilReadOnlyOptimal);
                if (id_res) m_depth_bindless_id = id_res.inner.value();
            }
            else
            {
                update_bindless_texture(m_depth_bindless_id, *m_depth_image_view, nullptr, vk::ImageLayout::eDepthStencilReadOnlyOptimal);
            }

            return {};
        }
        catch (const std::exception& e)
        {
            return std::unexpected(std::format("Failed to create swapchain: {}", e.what()));
        }
    }

    auto recreate_swapchain(const vk::raii::SurfaceKHR& surface, vk::Extent2D window_extent) -> Result<void>
    {
        if (window_extent.width == 0 || window_extent.height == 0)
        {
            return {};
        }

        m_device->waitIdle();
        auto res = create_swapchain(surface, window_extent);
        if (!res) return res;

        for (auto& [name, target] : m_offscreen_targets)
        {
            auto target_res = ensure_offscreen_target(name, target.color_format, target.depth_format);
            if (!target_res) return std::unexpected(target_res.error());
        }

        return {};
    }

    auto frames_in_flight() const -> uint32_t { return m_frames_in_flight; }

    auto swapchain() const -> const vk::raii::SwapchainKHR& { return m_swapchain; }
    auto swapchain_format() const -> vk::Format { return m_swapchain_format; }
    auto swapchain_extent() const -> vk::Extent2D { return m_swapchain_extent; }
    auto swapchain_images() const -> const std::vector<vk::Image>& { return m_swapchain_images; }
    auto swapchain_image_views() const -> const std::vector<vk::raii::ImageView>& { return m_swapchain_image_views; }
    auto depth_image() const -> vk::Image { return m_depth_image.image; }
    auto depth_image_view() const -> vk::ImageView { return *m_depth_image_view; }
    auto depth_bindless_id() const -> uint32_t { return m_depth_bindless_id; }

    auto image_available_semaphore(uint32_t frame_index) const -> const vk::raii::Semaphore& { return m_image_available_semaphores[frame_index]; }
    auto render_finished_semaphore(uint32_t image_index) const -> const vk::raii::Semaphore& { return m_render_finished_semaphores[image_index]; }
    auto in_flight_fence(uint32_t frame_index) const -> const vk::raii::Fence& { return m_in_flight_fences[frame_index]; }

private:
    const vk::raii::Instance* m_instance = nullptr;
    const vk::raii::PhysicalDevice* m_physical_device = nullptr;
    const vk::raii::Device* m_device = nullptr;
    const vk::raii::Queue* m_graphics_queue = nullptr;
    const vk::raii::CommandPool* m_command_pool = nullptr;
    uint32_t m_graphics_queue_family = 0;

    VmaAllocator m_allocator = nullptr;

    vk::raii::SwapchainKHR m_swapchain = nullptr;
    vk::Format m_swapchain_format = DEFAULT_COLOR_FORMAT;
    vk::Extent2D m_swapchain_extent{};
    std::vector<vk::Image> m_swapchain_images;
    std::vector<vk::raii::ImageView> m_swapchain_image_views;

    AllocatedImage m_depth_image;
    vk::raii::ImageView m_depth_image_view = nullptr;
    uint32_t m_depth_bindless_id = INVALID_TEXTURE_ID;

    vk::raii::Sampler m_default_sampler = nullptr;
    vk::raii::DescriptorSetLayout m_bindless_layout = nullptr;
    vk::raii::DescriptorPool m_bindless_pool = nullptr;
    vk::raii::DescriptorSet m_bindless_set = nullptr;
    uint32_t m_next_bindless_index = 0;

    std::vector<vk::raii::Semaphore> m_image_available_semaphores;
    std::vector<vk::raii::Semaphore> m_render_finished_semaphores;
    std::vector<vk::raii::Fence> m_in_flight_fences;
    uint32_t m_frames_in_flight = FRAMES_IN_FLIGHT;
    std::unordered_map<std::string, OffscreenTarget> m_offscreen_targets;

    auto init_bindless_descriptors() -> void
    {
        vk::DescriptorSetLayoutBinding binding{};
        binding.setBinding(0);
        binding.setDescriptorType(vk::DescriptorType::eCombinedImageSampler);
        binding.setDescriptorCount(MAX_BINDLESS_TEXTURES);
        binding.setStageFlags(vk::ShaderStageFlagBits::eAll);

        vk::DescriptorBindingFlags flags =
            vk::DescriptorBindingFlagBits::ePartiallyBound |
            vk::DescriptorBindingFlagBits::eVariableDescriptorCount |
            vk::DescriptorBindingFlagBits::eUpdateAfterBind;

        vk::DescriptorSetLayoutBindingFlagsCreateInfo flags_info{};
        flags_info.setBindingFlags(flags);

        vk::DescriptorSetLayoutCreateInfo layout_info{};
        layout_info.setPNext(&flags_info);
        layout_info.setFlags(vk::DescriptorSetLayoutCreateFlagBits::eUpdateAfterBindPool);
        layout_info.setBindings(binding);
        m_bindless_layout = vk::raii::DescriptorSetLayout(*m_device, layout_info);

        vk::DescriptorPoolSize pool_size{ vk::DescriptorType::eCombinedImageSampler, MAX_BINDLESS_TEXTURES };
        vk::DescriptorPoolCreateInfo pool_info{};
        pool_info.setFlags(vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet | vk::DescriptorPoolCreateFlagBits::eUpdateAfterBind);
        pool_info.setMaxSets(1);
        pool_info.setPoolSizes(pool_size);
        m_bindless_pool = vk::raii::DescriptorPool(*m_device, pool_info);

        uint32_t max_binding = MAX_BINDLESS_TEXTURES;
        vk::DescriptorSetVariableDescriptorCountAllocateInfo count_info{};
        count_info.setDescriptorCounts(max_binding);

        vk::DescriptorSetAllocateInfo alloc_info{};
        alloc_info.setPNext(&count_info);
        alloc_info.setDescriptorPool(*m_bindless_pool);
        alloc_info.setSetLayouts(*m_bindless_layout);

        vk::raii::DescriptorSets sets(*m_device, alloc_info);
        m_bindless_set = std::move(sets[0]);
    }

    template <typename Fn>
    auto immediate_submit(Fn&& fn) const -> Result<void>
    {
        try
        {
            vk::CommandBufferAllocateInfo alloc_info{};
            alloc_info.setCommandPool(**m_command_pool);
            alloc_info.setLevel(vk::CommandBufferLevel::ePrimary);
            alloc_info.setCommandBufferCount(1);

            vk::raii::CommandBuffers cmds(*m_device, alloc_info);
            const auto& cmd = cmds[0];

            cmd.begin(vk::CommandBufferBeginInfo{ vk::CommandBufferUsageFlagBits::eOneTimeSubmit });
            fn(cmd);
            cmd.end();

            vk::raii::Fence fence(*m_device, vk::FenceCreateInfo{});
            vk::SubmitInfo submit{};
            submit.setCommandBuffers(*cmd);
            m_graphics_queue->submit(submit, *fence);
            (void)m_device->waitForFences(*fence, VK_TRUE, std::numeric_limits<uint64_t>::max());
            return {};
        }
        catch (const std::exception& e)
        {
            return std::unexpected(std::format("Immediate GPU submit failed: {}", e.what()));
        }
    }

    static auto choose_surface_format(const std::vector<vk::SurfaceFormatKHR>& available) -> vk::SurfaceFormatKHR
    {
        for (const auto& fmt : available)
        {
            if (fmt.format == DEFAULT_COLOR_FORMAT && fmt.colorSpace == DEFAULT_COLOR_SPACE)
            {
                return fmt;
            }
        }
        return available.front();
    }

    static auto choose_present_mode(const std::vector<vk::PresentModeKHR>& available) -> vk::PresentModeKHR
    {
        const bool vsync = Config::get<bool>("vsync").unwrap_or(false);
        if (!vsync)
        {
            for (const auto& mode : available)
            {
                if (mode == vk::PresentModeKHR::eMailbox)
                {
                    return mode;
                }
            }
            for (const auto& mode : available)
            {
                if (mode == vk::PresentModeKHR::eImmediate)
                {
                    return mode;
                }
            }
        }
        return vk::PresentModeKHR::eFifo;
    }

    static auto choose_extent(const vk::SurfaceCapabilitiesKHR& capabilities, vk::Extent2D window_extent) -> vk::Extent2D
    {
        if (capabilities.currentExtent.width != std::numeric_limits<uint32_t>::max())
        {
            return capabilities.currentExtent;
        }

        return vk::Extent2D{
            std::clamp(window_extent.width, capabilities.minImageExtent.width, capabilities.maxImageExtent.width),
            std::clamp(window_extent.height, capabilities.minImageExtent.height, capabilities.maxImageExtent.height)
        };
    }
};

EXPORT_END