#pragma once

// Backend of the application graphics API (<kos/gfx.h>, kernel/docs/gfx_api.md).
//
// Programs call these through the syscall table from their own threads. The
// desktop windows behind them are created, drawn and destroyed only on the
// window manager's thread (Service), so the API never touches the window
// framework directly. That split is what a later IPC backend would keep.

#include <kos/gfx.h>

namespace kos { namespace ui { namespace appgfx {

int32_t Open(const kos_gfx_window_desc_t* desc, kos_gfx_window_t* out);
int32_t OpenQueued(const kos_gfx_window_desc_t* desc, kos_gfx_window_t* out);
// Nonblocking Ring 3 path; surface descriptor is kernel memory, pixels are not.
int32_t PresentUser(kos_gfx_window_t window, const kos_gfx_surface_t* surface);
bool Available();
int32_t Present(kos_gfx_window_t window, const kos_gfx_surface_t* surface);
// A frame a 3D device holds (#52): `surface` is a handle of gfx3d_device,
// never a pointer. The window shows the device's newest frame of it until
// the next present of either kind; when it is gone the window is black.
int32_t PresentSurface(kos_gfx_window_t window, uint32_t surface, uint32_t width, uint32_t height);
// Would a frame of that size be taken? KOS_GFX_OK or Present's error
int32_t CheckWindow(kos_gfx_window_t window, uint32_t width, uint32_t height);
// The caller's window is still waiting for the desktop to create it
bool WindowPending(kos_gfx_window_t window);
int32_t NextEvent(kos_gfx_window_t window, kos_gfx_event_t* out, uint32_t timeout_ms);
int32_t Close(kos_gfx_window_t window);

// Every keyboard scancode byte (set 1) the driver reads, prefixes included.
// Safe in the keyboard interrupt: it only queues the byte for Service.
void OnScancode(uint8_t byte);

// The window is a program's window (its keys are not offered elsewhere).
bool IsAppWindow(uint32_t windowId);

// A program (address space `pd`) ended: close the windows it left open.
void ProcessExit(uint32_t pd);

// The desktop window of a program window that holds the mouse (a button
// pressed over it and not released yet), or 0. Mouse events go there
// instead of to the window under the pointer.
uint32_t MouseCapture();

// Window manager tick: create requested windows, tear down closed ones and
// those of programs that are gone.
void Service(bool desktop_menu_captures_keys = false);

// Windows of programs currently open (for diagnostics).
uint32_t OpenCount();

}}}
