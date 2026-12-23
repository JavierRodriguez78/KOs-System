#ifndef KOS_UI_LOGIN_SCREEN_HPP
#define KOS_UI_LOGIN_SCREEN_HPP

#include <common/types.hpp>
#include <graphics/compositor.hpp>
#include <graphics/font8x8_basic.hpp>

namespace kos { namespace ui {

class LoginScreen {
public:
    // The login card's size: the window manager opens a frameless window
    // this big for it
    static const uint32_t kWidth = 360;
    static const uint32_t kHeight = 476;
    // Initialize with a window id to render into
    static void Initialize(uint32_t windowId);
    // Render the login UI contents into the window
    static void Render();
    // Process a key press (ASCII, special: '\n' enter, '\b' backspace, 0x09 tab)
    static void OnKeyDown(int8_t c);
    // Handle mouse click in absolute screen coordinates
    static void OnPointerDown(int x, int y);
    // Returns true once authentication succeeded
    static bool Authenticated();
    // Get entered username (for post-login greeting)
    static const char* Username();
private:
    static uint32_t s_win_id;
    static bool s_ready;
    static bool s_authenticated;
    static const int kMaxListedUsers = 16;
    static char s_users[kMaxListedUsers][32];
    static int  s_user_count;
    static int  s_selected_user;
    static char s_user[32];
    static int  s_user_len;
    static char s_pass[32];
    static int  s_pass_len;
    static bool s_focus_user; // true=user field, false=pass field
    static uint8_t s_session_idx; // selected desktop session
    static char s_message[96]; // status / error text
    static bool s_message_ok;  // the message reports success
    static bool s_user_menu_open;
    static void loadUsersFromService();
    static void selectUser(int idx);
    static bool tryAuthenticate();
    static void setMessage(const char* text, bool ok);
};

}}

#endif // KOS_UI_LOGIN_SCREEN_HPP
