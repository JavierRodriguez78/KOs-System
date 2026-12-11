#ifndef KOS_UI_THEME_HPP
#define KOS_UI_THEME_HPP

#include <common/types.hpp>

// Central desktop palette (ARGB). Keep window chrome, taskbar, widgets and
// the login screen visually consistent by pulling colors from here instead of
// hard-coding them per component.
namespace kos {
    namespace ui {
        namespace theme {

            using kos::common::uint32_t;

            // Desktop background (vertical gradient)
            constexpr uint32_t kDesktopTop      = 0xFF243047u;
            constexpr uint32_t kDesktopBottom   = 0xFF0F1521u;

            // Login backdrop (vertical gradient)
            constexpr uint32_t kLoginTop        = 0xFF1B2540u;
            constexpr uint32_t kLoginBottom     = 0xFF0B0F1Au;

            // Accent
            constexpr uint32_t kAccent          = 0xFF3B82F6u;
            constexpr uint32_t kAccentHover     = 0xFF60A5FAu;

            // Text
            constexpr uint32_t kTextPrimary     = 0xFFE2E8F0u;
            constexpr uint32_t kTextSecondary   = 0xFF94A3B8u;
            constexpr uint32_t kTextMuted       = 0xFF64748Bu;
            constexpr uint32_t kTextError       = 0xFFF87171u;

            // Surfaces
            constexpr uint32_t kSurface         = 0xFF161C27u; // panels / widgets
            constexpr uint32_t kSurfaceRaised   = 0xFF1E2633u; // inputs / buttons
            constexpr uint32_t kSurfaceHover    = 0xFF2A3445u;
            constexpr uint32_t kBorder          = 0xFF2C3647u;
            constexpr uint32_t kBorderStrong    = 0xFF44526Au;

            // Window chrome
            constexpr uint32_t kTitleActiveTop    = 0xFF323D52u;
            constexpr uint32_t kTitleActiveBottom = 0xFF283246u;
            constexpr uint32_t kTitleInactive     = 0xFF1F2632u;
            constexpr uint32_t kTitleTextActive   = 0xFFF1F5F9u;
            constexpr uint32_t kTitleTextInactive = 0xFF7C8799u;
            constexpr uint32_t kTitleSeparator    = 0xFF121720u;
            constexpr uint32_t kFrameActive       = 0xFF4A5A75u;
            constexpr uint32_t kFrameInactive     = 0xFF2A323Fu;

            // Window control buttons (circles)
            constexpr uint32_t kBtnClose        = 0xFFEF5F57u;
            constexpr uint32_t kBtnMaximize     = 0xFF3FB950u;
            constexpr uint32_t kBtnMinimize     = 0xFFF2B33Du;
            constexpr uint32_t kBtnInactive     = 0xFF3F4757u;
            constexpr uint32_t kBtnGlyph        = 0xFF2A1512u;

            // Taskbar
            constexpr uint32_t kTaskbarTop      = 0xFF1A2130u;
            constexpr uint32_t kTaskbarBottom   = 0xFF121823u;
            constexpr uint32_t kTaskbarEdge     = 0xFF323C4Eu;
            constexpr uint32_t kTaskBtn         = 0xFF222B3Au;
            constexpr uint32_t kTaskBtnFocused  = 0xFF30405Au;
            constexpr uint32_t kTaskBtnMinimized= 0xFF181E29u;

            // Status colors
            constexpr uint32_t kOk              = 0xFF4ADE80u;
            constexpr uint32_t kWarn            = 0xFFFACC15u;
            constexpr uint32_t kDanger          = 0xFFF87171u;

        }
    }
}

#endif // KOS_UI_THEME_HPP
