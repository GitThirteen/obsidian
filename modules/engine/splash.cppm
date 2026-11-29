module;
#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>
#include <vulkan/vulkan_raii.hpp>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_vulkan.h>
#include <external/stb/stb_image.h>
#include <native/macros.h>

// =============================== //
//     ENGINE - SPLASH MODULE      //
// =============================== //

export module Obsidian.Engine.Splash;

import std;
import Obsidian.Core;
import Obsidian.Platform;
import Obsidian.Graphics.Mantle;
import Obsidian.Graphics.ImageBarrier;
import Obsidian.Engine.ResourceManager;

EXPORT(obsidian)

class SplashScreen
{
public:
    SplashScreen() = default;
    ~SplashScreen() { shutdown(); }

    SplashScreen(const SplashScreen&) = delete;
    auto operator=(const SplashScreen&) -> SplashScreen& = delete;

    auto initialize(const Mantle& mantle, WindowManager& window, ResourceManager& resources) -> bool
    {
        if (m_active) return true;
        
        m_mantle = &mantle;
        m_window = &window;
        m_resources = &resources;

        try
        {
            IMGUI_CHECKVERSION();
            ImGui::CreateContext();
            ImGui::StyleColorsDark();

            ImGuiIO& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.LogFilename = nullptr;

            if (!ImGui_ImplGlfw_InitForVulkan(window.handle(), false))
            {
                ImGui::DestroyContext();
                return false;
            }

            const uint32_t img_count = std::max<uint32_t>(2, static_cast<uint32_t>(resources.swapchain_images().size()));
            m_color_format = static_cast<VkFormat>(resources.swapchain_format());

            VkPipelineRenderingCreateInfoKHR rendering_info{};
            rendering_info.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
            rendering_info.colorAttachmentCount = 1;
            rendering_info.pColorAttachmentFormats = &m_color_format;

            ImGui_ImplVulkan_InitInfo init_info{};
            init_info.ApiVersion = VK_API_VERSION_1_3;
            init_info.Instance = static_cast<VkInstance>(**mantle.instance);
            init_info.PhysicalDevice = static_cast<VkPhysicalDevice>(**mantle.physical_device);
            init_info.Device = static_cast<VkDevice>(**mantle.device);
            init_info.QueueFamily = mantle.graphics_queue_family;
            init_info.Queue = static_cast<VkQueue>(**mantle.graphics_queue);
            init_info.DescriptorPoolSize = 16;
            init_info.MinImageCount = img_count;
            init_info.ImageCount = img_count;
            init_info.UseDynamicRendering = true;
            init_info.PipelineInfoMain.PipelineRenderingCreateInfo = rendering_info;

            if (!ImGui_ImplVulkan_Init(&init_info))
            {
                ImGui_ImplGlfw_Shutdown();
                ImGui::DestroyContext();
                return false;
            }

            vk::CommandBufferAllocateInfo alloc_info{};
            alloc_info.setCommandPool(**mantle.command_pool);
            alloc_info.setLevel(vk::CommandBufferLevel::ePrimary);
            alloc_info.setCommandBufferCount(1);
            auto cmds = vk::raii::CommandBuffers(*mantle.device, alloc_info);
            m_cmd = std::move(cmds[0]);

            // Render-finished semaphores are borrowed per swapchain image from the ResourceManager (see present())
            m_acquire_sem = vk::raii::Semaphore(*mantle.device, vk::SemaphoreCreateInfo{});
            m_fence = vk::raii::Fence(*mantle.device, vk::FenceCreateInfo{});

            load_logo();

            m_active = true;
            return true;
        }
        catch (const std::exception& e)
        {
            log::warn("SplashScreen init skipped: {}", e.what());
            shutdown();

            return false;
        }
    }

    auto present(std::string_view status_line, float progress = -1.0f) -> void
    {
        if (!m_active || !m_mantle || !m_window || !m_resources) return;

        glfwPollEvents();
        if (m_window->should_close()) return;

        const vk::Extent2D extent = m_resources->swapchain_extent();
        if (extent.width == 0 || extent.height == 0) return;

        uint32_t image_index = 0;
        try
        {
            auto [res, idx] = m_resources->swapchain().acquireNextImage(
                std::numeric_limits<uint64_t>::max(),
                *m_acquire_sem,
                nullptr
            );

            if (res == vk::Result::eErrorOutOfDateKHR) return;
            image_index = idx;
        }
        catch (const std::exception&)
        {
            return;
        }

        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        draw_overlay(status_line, progress, extent);

        ImGui::Render();
        ImDrawData* draw_data = ImGui::GetDrawData();

        const vk::Image swapchain_image = m_resources->swapchain_images()[image_index];
        const vk::ImageView swapchain_view = *m_resources->swapchain_image_views()[image_index];

        m_mantle->device->resetFences(*m_fence);
        m_cmd.reset();
        m_cmd.begin(vk::CommandBufferBeginInfo{ vk::CommandBufferUsageFlagBits::eOneTimeSubmit });

        image_barrier::transition(m_cmd, swapchain_image)
            // srcStage matches the acquire semaphore's wait stage so the transition waits for the image
            .from(vk::ImageLayout::eUndefined, vk::AccessFlagBits::eNone, vk::PipelineStageFlagBits::eColorAttachmentOutput)
            .to(vk::ImageLayout::eColorAttachmentOptimal, vk::AccessFlagBits::eColorAttachmentWrite, vk::PipelineStageFlagBits::eColorAttachmentOutput)
            .commit();

        vk::RenderingAttachmentInfo color_att{};
        color_att.setImageView(swapchain_view);
        color_att.setImageLayout(vk::ImageLayout::eColorAttachmentOptimal);
        color_att.setLoadOp(vk::AttachmentLoadOp::eClear);
        color_att.setStoreOp(vk::AttachmentStoreOp::eStore);
        color_att.setClearValue(vk::ClearColorValue{ std::array<float, 4>{ 0.04f, 0.043f, 0.055f, 1.0f } });

        vk::RenderingInfo render_info{};
        render_info.setRenderArea({ { 0, 0 }, extent });
        render_info.setLayerCount(1);
        render_info.setColorAttachments(color_att);

        m_cmd.beginRendering(render_info);
        ImGui_ImplVulkan_RenderDrawData(draw_data, static_cast<VkCommandBuffer>(*m_cmd));
        m_cmd.endRendering();

        image_barrier::transition(m_cmd, swapchain_image)
            .from(vk::ImageLayout::eColorAttachmentOptimal, vk::AccessFlagBits::eColorAttachmentWrite, vk::PipelineStageFlagBits::eColorAttachmentOutput)
            .to(vk::ImageLayout::ePresentSrcKHR, vk::AccessFlagBits::eNone, vk::PipelineStageFlagBits::eBottomOfPipe)
            .commit();

        m_cmd.end();

        // One render-finished semaphore per swapchain image (shared with the main loop): the fence only proves
        // the GPU work finished, not that the previous present consumed its wait, so a single reused semaphore
        // could be re-signaled while a present still waits on it. Re-acquiring image N guarantees the present
        // that waited on semaphore N has completed. Borrowing them also means the splash never destroys a
        // semaphore that a pending present may still be waiting on.
        const vk::Semaphore render_sem = *m_resources->render_finished_semaphore(image_index);

        const vk::PipelineStageFlags wait_stage = vk::PipelineStageFlagBits::eColorAttachmentOutput;
        vk::SubmitInfo submit{};
        submit.setWaitSemaphores(*m_acquire_sem);
        submit.setWaitDstStageMask(wait_stage);
        submit.setCommandBuffers(*m_cmd);
        submit.setSignalSemaphores(render_sem);

        m_mantle->graphics_queue->submit(submit, *m_fence);
        (void)m_mantle->device->waitForFences(*m_fence, VK_TRUE, std::numeric_limits<uint64_t>::max());

        vk::PresentInfoKHR present_info{};
        present_info.setWaitSemaphores(render_sem);
        present_info.setSwapchains(*m_resources->swapchain());
        present_info.setImageIndices(image_index);

        try
        {
            (void)m_mantle->graphics_queue->presentKHR(present_info);
        }
        catch (const std::exception&) { }
    }

    auto shutdown() -> void
    {
        if (!m_active) return;

        if (m_mantle && m_mantle->device)
        {
            m_mantle->device->waitIdle();
        }

        if (m_logo_desc != VK_NULL_HANDLE)
        {
            ImGui_ImplVulkan_RemoveTexture(m_logo_desc);
            m_logo_desc = VK_NULL_HANDLE;
        }

        m_logo_view = nullptr;
        m_logo_image = AllocatedImage{};

        ImGui_ImplVulkan_Shutdown();
        ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext();

        m_fence = nullptr;
        m_acquire_sem = nullptr;
        m_cmd = nullptr;
        m_active = false;
    }

private:
    const Mantle* m_mantle = nullptr;
    WindowManager* m_window = nullptr;
    ResourceManager* m_resources = nullptr;
    VkFormat m_color_format = VK_FORMAT_B8G8R8A8_UNORM;

    vk::raii::CommandBuffer m_cmd = nullptr;
    vk::raii::Semaphore m_acquire_sem = nullptr;
    vk::raii::Fence m_fence = nullptr;

    AllocatedImage m_logo_image;
    vk::raii::ImageView m_logo_view = nullptr;
    VkDescriptorSet m_logo_desc = VK_NULL_HANDLE;
    float m_logo_w = 0.0f;
    float m_logo_h = 0.0f;
    bool m_active = false;

    auto load_logo() -> void
    {
        const auto icon_path = Config::get<std::string>("icon").unwrap_or("resources/2d/icon.png");
        if (icon_path.empty() || !std::filesystem::exists(icon_path)) return;

        int w = 0, h = 0, channels = 0;
        stbi_set_flip_vertically_on_load(0);
        unsigned char* pixels = stbi_load(icon_path.c_str(), &w, &h, &channels, STBI_rgb_alpha);
        if (!pixels || w <= 0 || h <= 0)
        {
            if (pixels) stbi_image_free(pixels);
            return;
        }

        const std::size_t byte_size = static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4;
        auto gpu_res = m_resources->upload_image(pixels, byte_size, static_cast<uint32_t>(w), static_cast<uint32_t>(h), vk::Format::eR8G8B8A8Unorm);
        stbi_image_free(pixels);
        if (!gpu_res) return;

        auto& [img, view] = gpu_res.inner.value();
        m_logo_image = std::move(img);
        m_logo_view = std::move(view);
        m_logo_desc = ImGui_ImplVulkan_AddTexture(
            static_cast<VkImageView>(*m_logo_view),
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
        );

        const float max_dim = 112.0f;
        const float scale = std::min(max_dim / static_cast<float>(w), max_dim / static_cast<float>(h));
        m_logo_w = static_cast<float>(w) * scale;
        m_logo_h = static_cast<float>(h) * scale;
    }

    auto draw_overlay(std::string_view status_line, float progress, vk::Extent2D extent) -> void
    {
        const float fw = static_cast<float>(extent.width);
        const float fh = static_cast<float>(extent.height);

        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(fw, fh));

        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.04f, 0.043f, 0.055f, 1.0f));

        constexpr ImGuiWindowFlags flags =
            ImGuiWindowFlags_NoDecoration |
            ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoInputs;

        if (ImGui::Begin("##ObsidianSplash", nullptr, flags))
        {
            const float center_x = fw * 0.5f;
            const std::string status_str(status_line);
            const ImVec2 status_sz = ImGui::CalcTextSize(status_str.c_str());

            const float logo_block = (m_logo_desc != VK_NULL_HANDLE) ? (m_logo_h + 26.0f) : 0.0f;
            const float bar_block = (progress >= 0.0f) ? (2.0f + 16.0f) : 0.0f;
            const float total_h = logo_block + bar_block + status_sz.y;
            float cursor_y = (fh - total_h) * 0.5f;

            if (m_logo_desc != VK_NULL_HANDLE)
            {
                ImGui::SetCursorPos(ImVec2(center_x - m_logo_w * 0.5f, cursor_y));
                ImGui::Image(reinterpret_cast<ImTextureID>(m_logo_desc), ImVec2(m_logo_w, m_logo_h));
                cursor_y += m_logo_h + 26.0f;
            }

            // Minimalist 2px hairline progress bar
            if (progress >= 0.0f)
            {
                const float bar_w = std::min(220.0f, fw * 0.30f);
                const float bar_h = 2.0f;
                ImGui::SetCursorPos(ImVec2(center_x - bar_w * 0.5f, cursor_y));
                ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.12f, 0.13f, 0.16f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(0.76f, 0.78f, 0.86f, 1.0f));
                ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 1.0f);
                ImGui::ProgressBar(std::clamp(progress, 0.0f, 1.0f), ImVec2(bar_w, bar_h), "");
                ImGui::PopStyleVar();
                ImGui::PopStyleColor(2);
                cursor_y += bar_h + 16.0f;
            }

            // Single subtle status line
            if (!status_str.empty())
            {
                ImGui::SetCursorPos(ImVec2(center_x - status_sz.x * 0.5f, cursor_y));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.58f, 0.65f, 1.0f));
                ImGui::TextUnformatted(status_str.c_str());
                ImGui::PopStyleColor();
            }
        }

        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
    }
};

EXPORT_END
