#ifndef KOS_UI_PROCESS_VIEWER_HPP
#define KOS_UI_PROCESS_VIEWER_HPP

#include <common/types.hpp>

using kos::common::uint32_t;
using kos::common::int32_t;
using kos::common::int8_t;

namespace kos { namespace ui {

/**
 * The desktop's System Process Monitor: CPU use per core, memory, and the
 * threads with their CPU share, time, stack and disk I/O. Threads can be
 * selected with the mouse or the keyboard, sorted by any column, ended,
 * stopped, resumed and reprioritised (the same rules as top: threads the
 * system needs are refused).
 */
class ProcessViewer {
public:
    // Draw into windowId (called again when the window is made anew)
    static void Initialize(uint32_t windowId);
    // Take a new sample of the threads and CPUs
    static void RefreshProcessList();
    // Draw the window's client area
    static void Render();
    // A KOs key code (characters, 0xF1.. navigation keys); true if used
    static bool OnKeyDown(int8_t c);
    // A left-button press at screen coordinates; true if used
    static bool OnMouseDown(int32_t x, int32_t y);
    // Mouse wheel: `rows` > 0 scrolls the list down, < 0 up
    static bool OnWheel(int32_t rows);
};

}}

#endif // KOS_UI_PROCESS_VIEWER_HPP
