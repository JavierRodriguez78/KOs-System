#ifndef KOS_UI_PROCESS_VIEWER_HPP
#define KOS_UI_PROCESS_VIEWER_HPP

#include <common/types.hpp>
#include <graphics/compositor.hpp>
#include <graphics/font8x8_basic.hpp>

namespace kos { namespace ui {

class ProcessViewer {
public:
    // Initialize with a window id to render into
    static void Initialize(uint32_t windowId);
    
    // Render the process list UI into the window
    static void Render();
    
    // Process keyboard input (ASCII, special: '\n' enter, '\b' backspace, arrow keys: 'U' up, 'D' down)
    static void OnKeyDown(int8_t c);
    
    // Refresh process list from system
    static void RefreshProcessList();
    
private:
    enum class SortMode : uint8_t {
        ByPriority = 0,
        ByRuntime = 1,
    };

    // Window and display state
    static uint32_t s_win_id;
    static bool s_ready;
    
    // Process list management
    static const uint32_t MAX_PROCESSES = 16;
    
    struct ProcessInfo {
        uint32_t thread_id;
        uint32_t pid;
        char name[32];
        uint8_t state;              // TaskState
        uint8_t priority;           // ThreadPriority
        uint32_t runtime_ticks;
        uint32_t ram_kb;            // Approximate RAM usage (allocated stack)
        uint8_t cpu_pct;            // CPU usage percentage in last sampling window
        uint32_t disk_kb;           // Accumulated disk I/O (read+write) in KB
    };
    
    static ProcessInfo s_processes[MAX_PROCESSES];
    static uint32_t s_process_count;
    static uint32_t s_selected_index;
    static uint32_t s_scroll_offset;
    static SortMode s_sort_mode;
    
    // UI Constants
    static const uint32_t COLUMN_WIDTH = 15;
    static const uint32_t ROW_HEIGHT = 10;
    static const uint32_t TEXT_COLOR = 0xFFE2E8F0u;      // theme::kTextPrimary
    static const uint32_t BG_COLOR = 0xFF161C27u;        // theme::kSurface
    static const uint32_t HEADER_COLOR = 0xFF232C3Bu;    // Muted header
    static const uint32_t SELECT_COLOR = 0xFF2B4A7Au;    // Muted accent selection
    static const uint32_t PADDING = 8;
    
    // Helper functions
    static void drawText(uint32_t x, uint32_t y, const char* text, uint32_t fg, uint32_t bg);
    static void drawTextN(uint32_t x, uint32_t y, const char* text, uint32_t len, uint32_t fg, uint32_t bg);
    static void drawProcessRow(uint32_t row, uint32_t y, const ProcessInfo& proc, bool selected);
    static void drawHeader();
    static void drawProcessList();
    static const char* getStateString(uint8_t state);
    static const char* getPriorityString(uint8_t priority);
    static uint32_t getStateColor(uint8_t state);
    static void handleSelection();
};

}}

#endif // KOS_UI_PROCESS_VIEWER_HPP
