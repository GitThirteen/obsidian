module;
#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>
#include <vulkan/vulkan_raii.hpp>
#include <external/stb/stb_image.h>
#include <native/macros.h>

// ============================ //
//   GRAPHICS - WINDOW MODULE   //
// ============================ //

export module Obsidian.Platform.Window;

import std;
import Obsidian.Core.Result;
import Obsidian.Core.Config;
import Obsidian.Core.Logger;
import Obsidian.Magma.Vector;

EXPORT(obsidian)

class WindowManager
{
public:
    explicit WindowManager(const vk::raii::Instance& instance) : m_instance_ptr(&instance) { }
    ~WindowManager() { destroy(); }

    auto initialize() -> Result<void>
    {
        log::info("Initializing window...");

        if (!glfwInit() || !glfwVulkanSupported())
        {
            return std::unexpected<std::string>("Failed to initialize GLFW.");
        }

        const auto name = Config::get<std::string>("title").unwrap_or("Obsidian Engine");
        auto width = Config::get<int>("dimensions", "width").unwrap_or(1280);
        auto height = Config::get<int>("dimensions", "height").unwrap_or(920);
        const auto resizable = Config::get<bool>("resizable").unwrap_or(true);
        const auto fullscreen = Config::get<bool>("fullscreen").unwrap_or(false);
        m_windowed_w = width;
        m_windowed_h = height;
        m_fullscreen = fullscreen;

        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        glfwWindowHint(GLFW_RESIZABLE, resizable ? GLFW_TRUE : GLFW_FALSE);

        GLFWmonitor* monitor = nullptr;
        if (fullscreen)
        {
            monitor = glfwGetPrimaryMonitor();
            if (monitor)
            {
                if (const GLFWvidmode* mode = glfwGetVideoMode(monitor))
                {
                    width = mode->width;
                    height = mode->height;
                }
            }
        }

        m_window = glfwCreateWindow(width, height, name.c_str(), monitor, nullptr);
        if (!m_window)
        {
            return std::unexpected<std::string>("Failed to create GLFW window.");
        }

        s_windows[m_window] = this;
        glfwSetFramebufferSizeCallback(m_window, [](GLFWwindow* win, int, int) {
            if (auto it = s_windows.find(win); it != s_windows.end())
            {
                it->second->m_framebuffer_resized = true;
            }
        });

        try_load_icon();

        VkSurfaceKHR raw_surface;
        if (glfwCreateWindowSurface(**m_instance_ptr, m_window, nullptr, &raw_surface) != VK_SUCCESS)
        {
            return std::unexpected<std::string>("Failed to create window surface.");
        }

        m_surface = std::make_unique<vk::raii::SurfaceKHR>(*m_instance_ptr, raw_surface);

        return {};
    }

    auto destroy() -> void
    {
        m_surface.reset();

        if (m_window)
        {
            s_windows.erase(m_window);
            glfwDestroyWindow(m_window);
        	m_window = nullptr;
        }

        glfwTerminate();
    }

    auto should_close() const -> bool
    {
	    return glfwWindowShouldClose(m_window);
    }

	auto extent() const -> vk::Extent2D
    {
        int width, height;
        glfwGetFramebufferSize(m_window, &width, &height);
    	return { static_cast<uint32_t>(width), static_cast<uint32_t>(height) };
    }

    auto dimensions() const -> Vector<int, 2>
    {
        int width, height;
        glfwGetFramebufferSize(m_window, &width, &height);
        return Vector<int, 2>(width, height);
    }

    auto handle() const -> GLFWwindow*
    {
	    return m_window;
    }

    auto surface() const -> const vk::raii::SurfaceKHR&
    {
        return *m_surface;
    }

    auto consume_resized() -> bool
    {
        const bool was = m_framebuffer_resized;
        m_framebuffer_resized = false;
        return was;
    }

    auto is_fullscreen() const -> bool { return m_fullscreen; }

    auto toggle_fullscreen() -> void
    {
        if (!m_window) return;

        if (!m_fullscreen)
        {
            glfwGetWindowPos(m_window, &m_windowed_x, &m_windowed_y);
            glfwGetWindowSize(m_window, &m_windowed_w, &m_windowed_h);

            GLFWmonitor* monitor = glfwGetPrimaryMonitor();
            if (!monitor) return;
            const GLFWvidmode* mode = glfwGetVideoMode(monitor);
            if (!mode) return;

            glfwSetWindowMonitor(m_window, monitor, 0, 0, mode->width, mode->height, mode->refreshRate);
            m_fullscreen = true;
            m_framebuffer_resized = true;
        }
        else
        {
            glfwSetWindowMonitor(m_window, nullptr, m_windowed_x, m_windowed_y, m_windowed_w, m_windowed_h, 0);
            m_fullscreen = false;
            m_framebuffer_resized = true;
        }
    }

private:
    GLFWwindow* m_window = nullptr;
    const vk::raii::Instance* m_instance_ptr = nullptr;
    std::unique_ptr<vk::raii::SurfaceKHR> m_surface;
    bool m_framebuffer_resized = false;
    bool m_fullscreen = false;
    int m_windowed_x = 100;
    int m_windowed_y = 100;
    int m_windowed_w = 1280;
    int m_windowed_h = 920;
    inline static std::unordered_map<GLFWwindow*, WindowManager*> s_windows{};

    auto try_load_icon() -> void
    {
        const auto icon_path = Config::get<std::string>("icon").unwrap_or("");
        if (icon_path.empty() || !std::filesystem::exists(icon_path)) return;

        int w = 0, h = 0, channels = 0;
        stbi_set_flip_vertically_on_load(0);
        unsigned char* pixels = stbi_load(icon_path.c_str(), &w, &h, &channels, STBI_rgb_alpha);
        if (!pixels || w <= 0 || h <= 0)
        {
            log::warn("Failed to load window icon '{}': {}", icon_path, stbi_failure_reason() ? stbi_failure_reason() : "unknown error");
            if (pixels) stbi_image_free(pixels);
            return;
        }

        GLFWimage img{ w, h, pixels };
        glfwSetWindowIcon(m_window, 1, &img);
        stbi_image_free(pixels);
        log::info("Loaded window icon '{}' ({}x{}).", icon_path, w, h);
    }
};

EXPORT_END