#ifndef KOS_UI_INPUT_HPP
#define KOS_UI_INPUT_HPP

#include <common/types.hpp>
#include <kos/mouse_control.h>
using namespace kos::common;

namespace kos { namespace ui {

// Initialize input subsystem (cursor position and button state)
void InitInput();

// Update mouse by relative delta and button state changes
void MouseMove(int dx, int dy);
void MouseButtonDown(uint8_t button);
void MouseButtonUp(uint8_t button);
void SetDesktopMenuActive(bool active);
bool DesktopMenuActive();

// Retrieve current cursor x,y and buttons bitmask (bit0=left, bit1=right, bit2=middle)
void GetMouseState(int& x, int& y, uint8_t& buttons);

// Set cursor absolute position (clamped to screen)
void SetCursorPos(int x, int y);

// Set sensitivity scaling: applied as dx * num / den, dy * num / den (defaults 1/1)
void SetMouseSensitivity(int num, int den);

// Configure logical desktop space used to project mouse movement onto framebuffer.
// Set to framebuffer size for 1:1 mapping.
void SetMouseDesktopSpace(int width, int height);
void GetMouseDesktopSpace(int& width, int& height);

// Auto-select a desktop-space profile based on current framebuffer aspect/size.
void AutoCalibrateMouseDesktopSpace();

// The single active desktop session owns temporary calibration; old grants
// cannot survive login or logout, and no user command updates /etc/mouse.cfg.
void BeginMouseSession(uint32_t uid);
void EndMouseSession();
uint32_t MouseSessionEpoch(uint32_t uid);
kos_mouse_info_t MouseInfo();
int32_t ApplyMouseCalibration(uint32_t epoch, kos_mouse_request_t request);

// Persistent configuration helpers. They read/write /etc mouse calibration data.
bool LoadMouseDesktopSpaceConfig();
bool SaveMouseDesktopSpaceConfig();

}}

#endif // KOS_UI_INPUT_HPP
