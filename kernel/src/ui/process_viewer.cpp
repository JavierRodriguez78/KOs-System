#include <ui/process_viewer.hpp>
#include <ui/framework.hpp>
#include <process/thread_manager.hpp>
#include <graphics/framebuffer.hpp>
#include <lib/string.hpp>
#include <console/tty.hpp>

using namespace kos::ui;
using namespace kos::gfx;
using namespace kos::process;

// Static member definitions
uint32_t ProcessViewer::s_win_id = 0;
bool     ProcessViewer::s_ready = false;
ProcessViewer::ProcessInfo ProcessViewer::s_processes[ProcessViewer::MAX_PROCESSES];
uint32_t ProcessViewer::s_process_count = 0;
uint32_t ProcessViewer::s_selected_index = 0;
uint32_t ProcessViewer::s_scroll_offset = 0;
ProcessViewer::SortMode ProcessViewer::s_sort_mode = ProcessViewer::SortMode::ByPriority;

namespace {
static constexpr uint32_t kRuntimeSnapshotCap = 16u;

struct RuntimeSnapshot {
    uint32_t thread_id;
    uint32_t runtime_ticks;
};

static RuntimeSnapshot g_prev_runtime[kRuntimeSnapshotCap];
static uint32_t g_prev_runtime_count = 0;
static uint32_t g_prev_total_runtime_sum = 0;

static uint32_t FindPrevRuntime(uint32_t threadId) {
    for (uint32_t i = 0; i < g_prev_runtime_count; ++i) {
        if (g_prev_runtime[i].thread_id == threadId) {
            return g_prev_runtime[i].runtime_ticks;
        }
    }
    return 0;
}
}

void ProcessViewer::Initialize(uint32_t windowId) {
    s_win_id = windowId;
    s_ready = (s_win_id != 0);
    s_selected_index = 0;
    s_scroll_offset = 0;
    s_process_count = 0;
    RefreshProcessList();
}

void ProcessViewer::RefreshProcessList() {
    s_process_count = 0;

    auto appendTask = [&](Thread* task, uint32_t pidHint, const char* altName) {
        if (!task || task->state == TASK_TERMINATED) return;
        if (s_process_count >= MAX_PROCESSES) return;

        for (uint32_t i = 0; i < s_process_count; ++i) {
            if (s_processes[i].thread_id == task->task_id) return;
        }

        ProcessInfo& proc = s_processes[s_process_count++];
        proc.thread_id = task->task_id;
        proc.pid = pidHint;

        const char* name = task->name ? task->name : altName;
        if (name) {
            int j = 0;
            while (name[j] && j < 31) {
                proc.name[j] = name[j];
                ++j;
            }
            proc.name[j] = 0;
        } else {
            proc.name[0] = 0;
        }

        proc.state = (uint8_t)task->state;
        proc.priority = (uint8_t)task->priority;
        proc.runtime_ticks = task->total_runtime;
        proc.ram_kb = (task->stack_size + 1023u) / 1024u;
        proc.cpu_pct = 0;
        proc.disk_kb = 0;
        if (g_thread_manager) {
            uint64_t rd = 0, wr = 0;
            if (g_thread_manager->GetThreadDiskIO(task->task_id, rd, wr)) {
                uint64_t total = rd + wr;
                proc.disk_kb = (uint32_t)((total + 1023u) / 1024u);
            }
        }
    };

    if (g_thread_manager) {
        ThreadEntry* entry = g_thread_manager->GetThreadRegistryHead();
        while (entry && s_process_count < MAX_PROCESSES) {
            Thread* task = entry->thread;
            appendTask(task, entry->pid, entry->description);
            entry = entry->next;
        }
    }

    // Fallback path for runtime modes where thread manager is unavailable/empty.
    if (s_process_count == 0 && g_scheduler) {
        appendTask(g_scheduler->GetCurrentTask(),
                   g_thread_manager ? g_thread_manager->GetPid(g_scheduler->GetCurrentTask() ? g_scheduler->GetCurrentTask()->task_id : 0) : 0,
                   nullptr);

        for (int prio = 0; prio < 5 && s_process_count < MAX_PROCESSES; ++prio) {
            Thread* task = g_scheduler->GetReadyQueue(prio);
            while (task && s_process_count < MAX_PROCESSES) {
                uint32_t pid = g_thread_manager ? g_thread_manager->GetPid(task->task_id) : 0;
                appendTask(task, pid, nullptr);
                task = task->next;
            }
        }

        Thread* sleeping = g_scheduler->GetSleepingTasks();
        while (sleeping && s_process_count < MAX_PROCESSES) {
            uint32_t pid = g_thread_manager ? g_thread_manager->GetPid(sleeping->task_id) : 0;
            appendTask(sleeping, pid, nullptr);
            sleeping = sleeping->next;
        }
    }

    if (s_process_count > 1) {
        auto comesBefore = [&](const ProcessInfo& a, const ProcessInfo& b) {
            if (s_sort_mode == SortMode::ByPriority) {
                // Lower numeric value means higher scheduler priority (Critical=0 ... Idle=4).
                if (a.priority != b.priority) return a.priority < b.priority;
                // For equal priority, show most active task first.
                if (a.runtime_ticks != b.runtime_ticks) return a.runtime_ticks > b.runtime_ticks;
            } else {
                // Runtime mode: most active task first.
                if (a.runtime_ticks != b.runtime_ticks) return a.runtime_ticks > b.runtime_ticks;
                // Secondary key keeps high-priority tasks ahead for identical runtime.
                if (a.priority != b.priority) return a.priority < b.priority;
            }
            // Stable tie-breaker.
            return a.thread_id < b.thread_id;
        };

        // Small fixed-size list: insertion sort is simple and deterministic.
        for (uint32_t i = 1; i < s_process_count; ++i) {
            ProcessInfo key = s_processes[i];
            uint32_t j = i;
            while (j > 0 && comesBefore(key, s_processes[j - 1])) {
                s_processes[j] = s_processes[j - 1];
                --j;
            }
            s_processes[j] = key;
        }
    }

    uint32_t total_runtime_sum = 0;
    for (uint32_t i = 0; i < s_process_count; ++i) {
        total_runtime_sum += s_processes[i].runtime_ticks;
    }

    uint32_t delta_total = 0;
    if (total_runtime_sum >= g_prev_total_runtime_sum) {
        delta_total = total_runtime_sum - g_prev_total_runtime_sum;
    }

    if (delta_total > 0) {
        for (uint32_t i = 0; i < s_process_count; ++i) {
            uint32_t prev = FindPrevRuntime(s_processes[i].thread_id);
            uint32_t delta = (s_processes[i].runtime_ticks >= prev) ? (s_processes[i].runtime_ticks - prev) : 0;
            uint32_t pct = (delta * 100u) / delta_total;
            if (pct > 100u) pct = 100u;
            s_processes[i].cpu_pct = (uint8_t)pct;
        }
    }

    g_prev_runtime_count = s_process_count;
    for (uint32_t i = 0; i < s_process_count; ++i) {
        g_prev_runtime[i].thread_id = s_processes[i].thread_id;
        g_prev_runtime[i].runtime_ticks = s_processes[i].runtime_ticks;
    }
    g_prev_total_runtime_sum = total_runtime_sum;
    
    // Reset selection if needed
    if (s_selected_index >= s_process_count && s_process_count > 0) {
        s_selected_index = s_process_count - 1;
    }
}

void ProcessViewer::drawText(uint32_t x, uint32_t y, const char* text, uint32_t fg, uint32_t bg) {
    if (!text) return;
    for (uint32_t i = 0; text[i]; ++i) {
        char ch = text[i];
        if (ch < 32 || ch > 127) ch = '?';
        const uint8_t* glyph = kFont8x8Basic[ch - 32];
        Compositor::DrawGlyph8x8(x + i * 8, y, glyph, fg, bg);
    }
}

void ProcessViewer::drawTextN(uint32_t x, uint32_t y, const char* text, uint32_t len, uint32_t fg, uint32_t bg) {
    if (!text) return;
    for (uint32_t i = 0; i < len && text[i]; ++i) {
        char ch = text[i];
        if (ch < 32 || ch > 127) ch = '?';
        const uint8_t* glyph = kFont8x8Basic[ch - 32];
        Compositor::DrawGlyph8x8(x + i * 8, y, glyph, fg, bg);
    }
}

const char* ProcessViewer::getStateString(uint8_t state) {
    switch (state) {
        case 0: return "Ready";
        case 1: return "Running";
        case 2: return "Blocked";
        case 3: return "Sleeping";
        case 4: return "Suspended";
        case 5: return "Terminated";
        default: return "Unknown";
    }
}

const char* ProcessViewer::getPriorityString(uint8_t priority) {
    switch (priority) {
        case 0: return "Critical";
        case 1: return "High";
        case 2: return "Normal";
        case 3: return "Low";
        case 4: return "Idle";
        default: return "Unknown";
    }
}

uint32_t ProcessViewer::getStateColor(uint8_t state) {
    switch (state) {
        case 0: return 0xFF86EFACu; // Green - Ready
        case 1: return 0xFF4ADE80u; // Bright green - Running
        case 2: return 0xFFFACC15u; // Yellow - Blocked
        case 3: return 0xFFFB923Cu; // Orange - Sleeping
        case 4: return 0xFFF87171u; // Red - Suspended
        case 5: return 0xFF64748Bu; // Gray - Terminated
        default: return 0xFFFFFFFFu;
    }
}

void ProcessViewer::drawHeader() {
    WindowDesc d;
    if (!GetWindowDesc(s_win_id, d)) return;
    
    const uint32_t th = TitleBarHeight();
    const uint32_t padX = 4;
    const uint32_t padY = 4;
    uint32_t y = d.y + th + padY;
    
    // Clear header area
    Compositor::FillRect(d.x, y, d.w, ROW_HEIGHT + 2, HEADER_COLOR);
    
    // Column headers
    uint32_t x = d.x + padX;
    drawText(x, y + 2, "ID", TEXT_COLOR, HEADER_COLOR);
    x += 4u * 8u;
    drawText(x, y + 2, "Name", TEXT_COLOR, HEADER_COLOR);
    x += 16u * 8u;
    drawText(x, y + 2, "State", TEXT_COLOR, HEADER_COLOR);
    x += 10u * 8u;
    drawText(x, y + 2, "Priority", TEXT_COLOR, HEADER_COLOR);
    x += 10u * 8u;
    drawText(x, y + 2, "Runtime", TEXT_COLOR, HEADER_COLOR);
    x += 8u * 8u;
    drawText(x, y + 2, "RAM", TEXT_COLOR, HEADER_COLOR);
    x += 8u * 8u;
    drawText(x, y + 2, "CPU", TEXT_COLOR, HEADER_COLOR);
    x += 6u * 8u;
    drawText(x, y + 2, "Disk", TEXT_COLOR, HEADER_COLOR);
}

void ProcessViewer::drawProcessRow(uint32_t row, uint32_t y, const ProcessInfo& proc, bool selected) {
    WindowDesc d;
    if (!GetWindowDesc(s_win_id, d)) return;
    
    const uint32_t padX = 4;
    uint32_t bg = selected ? SELECT_COLOR : BG_COLOR;
    uint32_t fg = selected ? 0xFFFFFFFFu : TEXT_COLOR;
    
    // Draw background highlight if selected
    Compositor::FillRect(d.x, y, d.w, ROW_HEIGHT, bg);
    
    uint32_t x = d.x + padX;
    
    // Thread ID
    char id_str[8];
    int id_len = 0;
    {
        uint32_t v = proc.thread_id;
        char rev[8];
        int ri = 0;
        if (v == 0) rev[ri++] = '0';
        else {
            while (v && ri < 8) { rev[ri++] = char('0' + (v % 10)); v /= 10; }
        }
        while (ri > 0) id_str[id_len++] = rev[--ri];
        id_str[id_len] = 0;
    }
    drawText(x, y + 1, id_str, fg, bg);
    x += 4u * 8u;
    
    // Process Name
    drawTextN(x, y + 1, proc.name, 15, fg, bg);
    x += 16u * 8u;
    
    // State (with color)
    const char* state_str = getStateString(proc.state);
    uint32_t state_color = getStateColor(proc.state);
    drawText(x, y + 1, state_str, state_color, bg);
    x += 10u * 8u;
    
    // Priority
    const char* prio_str = getPriorityString(proc.priority);
    drawText(x, y + 1, prio_str, fg, bg);
    x += 10u * 8u;
    
    // Runtime (in ticks)
    char runtime_str[12];
    int rt_len = 0;
    {
        uint32_t v = proc.runtime_ticks;
        char rev[12];
        int ri = 0;
        if (v == 0) rev[ri++] = '0';
        else {
            while (v && ri < 12) { rev[ri++] = char('0' + (v % 10)); v /= 10; }
        }
        while (ri > 0) runtime_str[rt_len++] = rev[--ri];
        runtime_str[rt_len] = 0;
    }
    drawText(x, y + 1, runtime_str, fg, bg);
    x += 8u * 8u;

    // RAM (approximate, allocated stack)
    char ram_str[10];
    int ram_len = 0;
    {
        uint32_t v = proc.ram_kb;
        char rev[8];
        int ri = 0;
        if (v == 0) rev[ri++] = '0';
        else {
            while (v && ri < 8) { rev[ri++] = char('0' + (v % 10)); v /= 10; }
        }
        while (ri > 0) ram_str[ram_len++] = rev[--ri];
        ram_str[ram_len++] = 'K';
        ram_str[ram_len] = 0;
    }
    drawText(x, y + 1, ram_str, fg, bg);
    x += 8u * 8u;

    // CPU usage (% over last sampling window)
    char cpu_str[6];
    int cpu_len = 0;
    {
        uint32_t v = proc.cpu_pct;
        char rev[4];
        int ri = 0;
        if (v == 0) rev[ri++] = '0';
        else {
            while (v && ri < 4) { rev[ri++] = char('0' + (v % 10)); v /= 10; }
        }
        while (ri > 0) cpu_str[cpu_len++] = rev[--ri];
        cpu_str[cpu_len++] = '%';
        cpu_str[cpu_len] = 0;
    }
    drawText(x, y + 1, cpu_str, fg, bg);
    x += 6u * 8u;

    // Disk I/O total (read + write), accumulated since process start.
    char disk_str[10];
    int dk_len = 0;
    {
        uint32_t v = proc.disk_kb;
        char rev[8];
        int ri = 0;
        if (v == 0) rev[ri++] = '0';
        else {
            while (v && ri < 8) { rev[ri++] = char('0' + (v % 10)); v /= 10; }
        }
        while (ri > 0) disk_str[dk_len++] = rev[--ri];
        disk_str[dk_len++] = 'K';
        disk_str[dk_len] = 0;
    }
    drawText(x, y + 1, disk_str, fg, bg);
}

void ProcessViewer::drawProcessList() {
    WindowDesc d;
    if (!GetWindowDesc(s_win_id, d)) return;
    
    const uint32_t th = TitleBarHeight();
    const uint32_t padY = 4;
    
    // Calculate visible rows
    uint32_t header_y = d.y + th + padY;
    uint32_t content_start_y = header_y + ROW_HEIGHT + 2;
    uint32_t available_height = (d.y + d.h) - content_start_y;
    uint32_t visible_rows = available_height / ROW_HEIGHT;
    
    // Clear content area
    Compositor::FillRect(d.x, content_start_y, d.w, available_height, BG_COLOR);
    
    // Draw visible process rows
    for (uint32_t i = 0; i < visible_rows && (s_scroll_offset + i) < s_process_count; i++) {
        uint32_t proc_idx = s_scroll_offset + i;
        uint32_t row_y = content_start_y + (i * ROW_HEIGHT);
        bool is_selected = (proc_idx == s_selected_index);
        drawProcessRow(i, row_y, s_processes[proc_idx], is_selected);
    }
    
    // Draw footer with process and backend counts for quick runtime diagnostics.
    uint32_t footer_y = d.y + d.h - 10;
    char footer[96];
    int footer_len = 0;
    const char* prefix = "Processes: ";
    for (int i = 0; prefix[i] && footer_len < 60; i++) {
        footer[footer_len++] = prefix[i];
    }
    // Add count
    {
        uint32_t v = s_process_count;
        char rev[8];
        int ri = 0;
        if (v == 0) rev[ri++] = '0';
        else {
            while (v && ri < 8) { rev[ri++] = char('0' + (v % 10)); v /= 10; }
        }
        while (ri > 0 && footer_len < 60) footer[footer_len++] = rev[--ri];
    }

    const char* sortTag = (s_sort_mode == SortMode::ByPriority) ? " SORT:P" : " SORT:T";
    for (int i = 0; sortTag[i] && footer_len < 90; ++i) {
        footer[footer_len++] = sortTag[i];
    }

    const char* tmTag = " TM:";
    for (int i = 0; tmTag[i] && footer_len < 90; ++i) {
        footer[footer_len++] = tmTag[i];
    }
    if (g_thread_manager) {
        uint32_t v = g_thread_manager->GetThreadCount();
        char rev[8];
        int ri = 0;
        if (v == 0) rev[ri++] = '0';
        else {
            while (v && ri < 8) { rev[ri++] = char('0' + (v % 10)); v /= 10; }
        }
        while (ri > 0 && footer_len < 90) footer[footer_len++] = rev[--ri];
    } else if (footer_len < 90) {
        footer[footer_len++] = '-';
    }

    const char* schTag = " SCH:";
    for (int i = 0; schTag[i] && footer_len < 90; ++i) {
        footer[footer_len++] = schTag[i];
    }
    if (g_scheduler) {
        uint32_t v = g_scheduler->GetTaskCount();
        char rev[8];
        int ri = 0;
        if (v == 0) rev[ri++] = '0';
        else {
            while (v && ri < 8) { rev[ri++] = char('0' + (v % 10)); v /= 10; }
        }
        while (ri > 0 && footer_len < 90) footer[footer_len++] = rev[--ri];
    } else if (footer_len < 90) {
        footer[footer_len++] = '-';
    }

    footer[footer_len] = 0;
    drawText(d.x + 4, footer_y, footer, TEXT_COLOR, BG_COLOR);
}

void ProcessViewer::handleSelection() {
    // Refresh the process list to get latest information
    RefreshProcessList();
}

void ProcessViewer::OnKeyDown(int8_t c) {
    if (!s_ready) return;

    switch (c) {
        case 'P':
        case 'p':
            s_sort_mode = SortMode::ByPriority;
            RefreshProcessList();
            return;
        case 'T':
        case 't':
            s_sort_mode = SortMode::ByRuntime;
            RefreshProcessList();
            return;
        case 'S':
        case 's':
            s_sort_mode = (s_sort_mode == SortMode::ByPriority) ? SortMode::ByRuntime : SortMode::ByPriority;
            RefreshProcessList();
            return;
        default:
            break;
    }

    if (s_process_count == 0) return;
    
    switch (c) {
        case 'U': // Up arrow
        case 'u':
            if (s_selected_index > 0) {
                s_selected_index--;
                if (s_selected_index < s_scroll_offset) {
                    s_scroll_offset = s_selected_index;
                }
            }
            break;
            
        case 'D': // Down arrow
        case 'd':
            if (s_selected_index < s_process_count - 1) {
                s_selected_index++;
                // Adjust scroll if needed
                WindowDesc d;
                if (GetWindowDesc(s_win_id, d)) {
                    uint32_t th = TitleBarHeight();
                    uint32_t available_height = (d.y + d.h) - (d.y + th + 30);
                    uint32_t visible_rows = available_height / ROW_HEIGHT;
                    if (s_selected_index >= s_scroll_offset + visible_rows) {
                        s_scroll_offset = s_selected_index - visible_rows + 1;
                    }
                }
            }
            break;
            
        case 'R': // Refresh
        case 'r':
            handleSelection();
            break;
            
        case '\n': // Enter - could perform action on selected process
            // TODO: Show action menu or process details
            break;
    }
}

void ProcessViewer::Render() {
    if (!s_ready) return;
    
    WindowDesc d;
    if (!GetWindowDesc(s_win_id, d)) return;
    
    const uint32_t th = TitleBarHeight();
    
    // Clear entire client area
    Compositor::FillRect(d.x, d.y + th, d.w, d.h > th ? d.h - th : 0, BG_COLOR);
    
    // Draw header
    drawHeader();
    
    // Draw process list
    drawProcessList();
}
