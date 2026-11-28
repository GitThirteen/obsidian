module;
#include <GLFW/glfw3.h>
#include <native/macros.h>

// ============================ //
//   PLATFORM - INPUT MODULE    //
// ============================ //

export module Obsidian.Platform.Input;

import std;
import Obsidian.Core.Manager;
import Obsidian.Core.Result;
import Obsidian.Magma.Vector;

EXPORT(obsidian)

class InputManager : public Manager
{
public:
    InputManager() = default;

    auto initialize() -> Result<void> override
    {
        return {};
    }

    auto bind(GLFWwindow* window) -> void
    {
        m_window = window;
        if (!m_window) return;

        glfwSetWindowUserPointer(m_window, this);

        glfwSetKeyCallback(m_window, [](GLFWwindow* win, int key, int, int action, int) {
            auto* self = static_cast<InputManager*>(glfwGetWindowUserPointer(win));
            if (!self || key < 0 || key > GLFW_KEY_LAST) return;
            self->m_keys[static_cast<std::size_t>(key)] = (action != GLFW_RELEASE);
        });

        glfwSetMouseButtonCallback(m_window, [](GLFWwindow* win, int button, int action, int) {
            auto* self = static_cast<InputManager*>(glfwGetWindowUserPointer(win));
            if (!self || button < 0 || button > GLFW_MOUSE_BUTTON_LAST) return;
            self->m_mouse_buttons[static_cast<std::size_t>(button)] = (action != GLFW_RELEASE);
        });

        glfwSetCursorPosCallback(m_window, [](GLFWwindow* win, double xpos, double ypos) {
            auto* self = static_cast<InputManager*>(glfwGetWindowUserPointer(win));
            if (!self) return;

            if (self->m_first_mouse)
            {
                self->m_last_mouse = Vector<double, 2>(xpos, ypos);
                self->m_first_mouse = false;
            }

            self->m_mouse_delta.x() += xpos - self->m_last_mouse.x();
            self->m_mouse_delta.y() += self->m_last_mouse.y() - ypos; // Inverted Y for camera pitch
            self->m_last_mouse = Vector<double, 2>(xpos, ypos);
        });

        glfwSetScrollCallback(m_window, [](GLFWwindow* win, double xoffset, double yoffset) {
            auto* self = static_cast<InputManager*>(glfwGetWindowUserPointer(win));
            if (!self) return;
            self->m_scroll_delta.x() += xoffset;
            self->m_scroll_delta.y() += yoffset;
        });
    }

    auto end_frame() -> void
    {
        m_prev_keys = m_keys;
        m_prev_mouse_buttons = m_mouse_buttons;
        m_mouse_delta = Vector<double, 2>(0.0, 0.0);
        m_scroll_delta = Vector<double, 2>(0.0, 0.0);
    }

    auto is_key_down(int key) const -> bool
    {
        if (key < 0 || key > GLFW_KEY_LAST) return false;
        return m_keys[static_cast<std::size_t>(key)];
    }

    auto was_key_pressed(int key) const -> bool
    {
        if (key < 0 || key > GLFW_KEY_LAST) return false;
        const auto idx = static_cast<std::size_t>(key);
        return m_keys[idx] && !m_prev_keys[idx];
    }

    auto is_mouse_down(int button) const -> bool
    {
        if (button < 0 || button > GLFW_MOUSE_BUTTON_LAST) return false;
        return m_mouse_buttons[static_cast<std::size_t>(button)];
    }

    auto was_mouse_pressed(int button) const -> bool
    {
        if (button < 0 || button > GLFW_MOUSE_BUTTON_LAST) return false;
        const auto idx = static_cast<std::size_t>(button);
        return m_mouse_buttons[idx] && !m_prev_mouse_buttons[idx];
    }

    auto mouse_position() const -> Vector<double, 2> { return m_last_mouse; }
    auto mouse_delta() const -> Vector<double, 2> { return m_mouse_delta; }
    auto scroll_delta() const -> Vector<double, 2> { return m_scroll_delta; }

    auto set_cursor_locked(bool locked) -> void
    {
        if (!m_window) return;
        glfwSetInputMode(m_window, GLFW_CURSOR, locked ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
        m_first_mouse = true;
    }

private:
    GLFWwindow* m_window = nullptr;
    std::array<bool, GLFW_KEY_LAST + 1> m_keys{};
    std::array<bool, GLFW_KEY_LAST + 1> m_prev_keys{};
    std::array<bool, GLFW_MOUSE_BUTTON_LAST + 1> m_mouse_buttons{};
    std::array<bool, GLFW_MOUSE_BUTTON_LAST + 1> m_prev_mouse_buttons{};

    bool m_first_mouse = true;
    Vector<double, 2> m_last_mouse{ 0.0, 0.0 };
    Vector<double, 2> m_mouse_delta{ 0.0, 0.0 };
    Vector<double, 2> m_scroll_delta{ 0.0, 0.0 };
};

EXPORT_END
