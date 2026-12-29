#ifndef KOS_UI_SYSTEM_COMPONENTS_HPP
#define KOS_UI_SYSTEM_COMPONENTS_HPP

#include <ui/component.hpp>
#include <kos/context_menu.h>
#include <fs/filesystem.hpp>
#include <graphics/compositor.hpp>
#include <hwinfo/hardware_tab.hpp>

namespace kos { namespace ui {

/**
 * Base class for built-in system UI components.
 * Provides common functionality for components like Clock, HUD, FileManager.
 */
class BaseSystemComponent : public IUIComponent {
public:
    explicit BaseSystemComponent(const char* name) : name_(name) {}
    virtual ~BaseSystemComponent() = default;
    
    uint32_t GetWindowId() const override final { return window_id_; }
    const char* GetName() const override final { return name_; }
    
    void InvalidateContent() override final {
        needs_redraw_ = true;
    }
    
    bool NeedsRedraw() const { return needs_redraw_; }
    void ClearRedrawFlag() { needs_redraw_ = false; }
    void BindWindow(uint32_t id) { SetWindowId(id); }
    
protected:
    void SetWindowId(uint32_t id) { window_id_ = id; }
    
private:
    uint32_t window_id_ = 0;
    const char* name_ = "Component";
    bool needs_redraw_ = true;
};

/**
 * Wrapper component for the system Clock widget.
 */
class ClockComponent : public BaseSystemComponent {
public:
    ClockComponent() : BaseSystemComponent("Clock") {}
    
    void Render() override;
    bool OnInputEvent(const input::InputEvent& event) override;
    
private:
    // Component state, if needed
};

/**
 * Wrapper component for the System HUD (CPU/Memory stats).
 */
class SystemHudComponent : public BaseSystemComponent {
public:
    SystemHudComponent() : BaseSystemComponent("SystemHUD") {}
    
    void Render() override;
    bool OnInputEvent(const input::InputEvent& event) override;

    // Widget height for `cpus` processors: CPU/MEM/BAT rows, GPU/VRAM rows
    // when `gpu`, plus one meter per core (2 per row, 4 per row past 8
    // cores) when there is more than one.
    static uint32_t HeightFor(uint32_t cpus, bool gpu);

private:
    static constexpr uint32_t kHistoryLen = 128u;
    static constexpr uint32_t kMaxCores = 16u;
    static constexpr uint32_t kCoreHistoryLen = 48u;
    uint32_t prev_total_runtime_ = 0;
    uint32_t prev_idle_runtime_ = 0;
    uint8_t last_cpu_pct_ = 0;
    uint8_t last_mem_pct_ = 0;
    int16_t last_bat_pct_ = -1;
    uint32_t last_heap_used_ = 0;
    uint32_t last_heap_size_ = 0;
    uint8_t cpu_history_[kHistoryLen] = {};
    uint8_t mem_history_[kHistoryLen] = {};
    uint8_t bat_history_[kHistoryLen] = {};
    // With a 3D device only: how busy KOs keeps it, and the host card's memory
    uint8_t last_gpu_pct_ = 0;
    int16_t last_vram_pct_ = -1;        // -1: the host does not say
    uint32_t prev_gpu_busy_us_ = 0;
    uint32_t prev_gpu_sample_us_ = 0;
    uint8_t gpu_history_[kHistoryLen] = {};
    uint8_t vram_history_[kHistoryLen] = {};
    uint32_t history_head_ = 0;
    uint32_t prev_core_busy_[kMaxCores] = {};
    uint32_t prev_core_idle_[kMaxCores] = {};
    uint8_t core_pct_[kMaxCores] = {};
    uint8_t core_history_[kMaxCores][kCoreHistoryLen] = {};
    uint32_t core_history_head_ = 0;
    uint32_t last_sample_ms_ = 0;
    uint8_t sample_fallback_div_ = 0;
};

/**
 * Desktop network widget: interface state, IP/prefix, gateway, MAC and DNS.
 */
class NetworkHudComponent : public BaseSystemComponent {
public:
    NetworkHudComponent() : BaseSystemComponent("NetworkHUD") {}

    void Render() override;
    bool OnInputEvent(const input::InputEvent& event) override;
};

/**
 * Wrapper component for Hardware Info (tabbed dashboard).
 */
class HardwareInfoComponent : public BaseSystemComponent {
public:
    HardwareInfoComponent() : BaseSystemComponent("HardwareInfo") {}
    
    void Render() override;
    bool OnInputEvent(const input::InputEvent& event) override;
    void OnWindowResized(uint32_t width, uint32_t height) override;
    
private:
    struct PciDeviceSummary {
        bool valid;
        uint8_t bus;
        uint8_t dev;
        uint8_t fn;
        uint16_t vendor;
        uint16_t device;
        uint8_t subclass;
    };

    struct PciListEntry {
        uint8_t bus;
        uint8_t dev;
        uint8_t fn;
        uint8_t cls;
        uint8_t subclass;
        uint8_t progIf;
        uint16_t vendor;
        uint16_t device;
    };

    struct HardwareSnapshot {
        char cpuVendor[13];
        char cpuBrand[49];
        uint32_t cpuFamily;
        uint32_t cpuModel;
        uint32_t cpuStepping;
        uint32_t cpuLogical;
        uint32_t totalFrames;
        uint32_t freeFrames;
        uint32_t heapSize;
        uint32_t heapUsed;
        PciDeviceSummary display;
        uint32_t displayCount;
        PciDeviceSummary storage;
        uint32_t storageCount;
        PciDeviceSummary network;
        uint32_t networkCount;
        PciDeviceSummary audio;     // first PCI multimedia device (class 04)
        uint32_t audioCount;
        bool vmsvgaReady;
        const char* renderBackend;
        bool keyboardDriverReady;
        bool mouseDriverReady;
        const char* keyboardInput;
        const char* mouseInput;
        uint32_t mousePackets;
        bool filesystemMounted;
    };

    enum class HardwareTab : uint8_t {
        Overview = 0,
        Hardware,       // the inventory (#334): computer, board, BIOS/UEFI, memory, disks, PCI
        CPU,
        Graphics,
        Memory,
        Storage,
        Network,
        Audio,
        PCI,
        Controllers,
        Count
    };

    static constexpr uint32_t kPciPageSize = 9u;
    static constexpr uint32_t kHwTabStripH = 18u;
    static constexpr uint32_t kHwTabs = static_cast<uint32_t>(HardwareTab::Count);

    HardwareSnapshot snapshot_{};
    HardwareTab active_tab_ = HardwareTab::Overview;
    char lines_[24][112]{};
    uint32_t line_count_ = 0;
    PciListEntry pci_entries_[96]{};
    uint32_t pci_entry_count_ = 0;
    uint32_t pci_page_ = 0;
    kos::gfx::Rect pci_prev_btn_ = {0, 0, 0, 0};
    kos::gfx::Rect pci_next_btn_ = {0, 0, 0, 0};
    bool pci_btns_visible_ = false;
    uint32_t refresh_ticks_ = 0;    // uptime ms of last snapshot (0 = never)

    // Hardware tab (#334). Identifiers are shown only after an administrator
    // presses Reveal IDs, for kRevealMs at most, and never survive a change
    // of view or tab.
    static constexpr uint32_t kRevealMs = 60000u;
    static constexpr uint32_t kHwActions = 5u;   // Copy summary, Reveal/Hide, Copy IDs, previous, next
    kos::hwinfo::tab::Lines hw_lines_{};
    kos::hwinfo::tab::View hw_view_ = kos::hwinfo::tab::View::System;
    uint32_t hw_page_ = 0;
    uint32_t hw_rows_ = 1;          // rows per page at the last render
    bool hw_reveal_ = false;
    uint32_t hw_reveal_at_ = 0;
    char hw_status_[96]{};
    kos::gfx::Rect hw_view_btn_[kos::hwinfo::tab::kViews]{};
    kos::gfx::Rect hw_action_btn_[kHwActions]{};

    static const char* kTabTitles[kHwTabs];
    uint32_t PciCfgRead(uint8_t bus, uint8_t device, uint8_t function, uint8_t offset) const;
    void AppendLine(const char* line);
    void AppendKV(const char* key, const char* value);
    void FormatPciLocation(char* out, uint32_t outSize, uint8_t bus, uint8_t dev, uint8_t fn) const;
    void FormatPciId(char* out, uint32_t outSize, uint16_t vendor, uint16_t device) const;
    void FormatPciSummary(char* out, uint32_t outSize, const char* vendorName,
                          uint8_t bus, uint8_t dev, uint8_t fn,
                          uint16_t vendor, uint16_t device) const;
    void FormatPciTableRow(char* out, uint32_t outSize, const PciListEntry& e) const;
    const char* PciClassName(uint8_t cls, uint8_t subclass) const;
    const char* PciVendorName(uint16_t vendor, uint16_t device) const;
    uint32_t PciClassRowColor(uint8_t cls) const;
    void ScanPciClass(uint8_t wantedClass, PciDeviceSummary& first, uint32_t& count);
    void ScanPciAllDevices();
    void CpuidRegs(uint32_t eaxIn, uint32_t ecxIn, uint32_t regs[4]) const;
    const char* InputSourceName(uint8_t src) const;
    const char* CodecVendorName(uint16_t vendor) const;
    void BuildAudioLines(char* buf, uint32_t bufSize);
    void FormatAudioOverview(char* out, uint32_t outSize);
    void BuildGraphicsLines(char* buf, uint32_t bufSize);
    void Format3dOverview(char* out, uint32_t outSize);
    void RefreshSnapshot();
    void BuildLinesForTab(HardwareTab tab);
    bool GetTabLayout(const kos::gfx::WindowDesc& d,
                      uint32_t& cx, uint32_t& cy, uint32_t& cw, uint32_t& ch,
                      uint32_t& tabX, uint32_t& tabY, uint32_t& tabW) const;
    bool HandleTabClick(int mx, int my);
    bool HandlePciPagerClick(int mx, int my);
    void BuildHardware();
    void RenderHardware(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
    bool HandleHardwareClick(int mx, int my);
    void HardwareAction(uint32_t action);
    void HideIdentifiers();
};

/**
 * Wrapper component for File Browser.
 */
class FileBrowserComponent : public BaseSystemComponent {
public:
    FileBrowserComponent() : BaseSystemComponent("FileBrowser") {}
    
    void Render() override;
    bool OnInputEvent(const input::InputEvent& event) override;
    void OnWindowResized(uint32_t width, uint32_t height) override;
    void OnFocusChanged(bool focused) override;
    bool OnCloseRequested() override;
    
private:
    static constexpr uint32_t kMaxVisibleRows = 128u;   // rows on screen at most
    static constexpr uint32_t kSidebarWidth = 80u;
    static constexpr uint32_t kNavHeight = 24u;          // Back, Forward, Up, Refresh, Home, path
    static constexpr uint32_t kRowHeight = 12u;
    static constexpr uint32_t kBookmarkCount = 6u;
    static constexpr uint32_t kHistory = 8u;            // folders Back and Forward remember
    static constexpr int32_t kParentRow = -2;           // the ".." row (selected_, RowAt)

    struct Bookmark {
        const char* label;
        const char* path;
    };

    static constexpr uint32_t kMaxEntries = 128u;
    enum class Action : uint8_t { None, NewFolder, Rename, Delete };
    enum class Menu : uint8_t { Open, Copy, Paste, Rename, Delete, NewFolder, Refresh };
    enum Nav : uint8_t { NavBack, NavForward, NavUp, NavRefresh, NavHome, NavCount };
    static constexpr unsigned kMenuCount = 7;
    static constexpr uint32_t kCopyLimit = 1024u * 1024u;
    char current_path_[kos::fs::vfat::MaxPathBytes + 1] = {'/', '\0'};
    kos::fs::DirEntryV2* entries_ = nullptr;
    uint32_t entry_count_ = 0;
    uint32_t top_ = 0;                // first row shown (the ".." row counts)
    uint32_t rows_shown_ = 1;         // rows that fit in the list
    int32_t selected_ = -1;
    bool needs_refresh_ = true;
    bool has_more_ = false;
    bool list_error_ = false;
    Action action_ = Action::None;
    const char* status_ = nullptr;
    // At most eight ASCII characters per UTF-16 unit in escaped input.
    char input_[8u * kos::fs::vfat::MaxUnits + 1]{};
    uint32_t input_size_ = 0;

    // Back and Forward: the folders left, newest last
    char back_[kHistory][sizeof(current_path_)]{};
    char forward_[kHistory][sizeof(current_path_)]{};
    uint32_t back_count_ = 0, forward_count_ = 0;
    // After Up, the folder we came from is selected
    char reveal_[kos::fs::vfat::MaxNameBytes + 1]{};

    char copy_dir_[sizeof(current_path_)]{};
    kos::fs::DirEntryV2 copy_entry_{};
    bool has_copy_ = false;
    int32_t last_clicked_ = -1;
    uint32_t last_click_ms_ = 0;
    kos_context_menu_t menu_{};
    kos::gfx::Rect client_{}, list_area_{}, cancel_btn_{}, delete_btn_{};
    bool menu_left_ = false, confirm_left_ = false;

    kos::gfx::Rect nav_btns_[NavCount]{};
    kos::gfx::Rect& up_btn_ = nav_btns_[NavUp];
    kos::gfx::Rect sidebar_btns_[kBookmarkCount]{};
    kos::gfx::Rect action_btns_[3]{};
    kos::gfx::Rect item_rects_[kMaxVisibleRows]{};
    kos::gfx::Rect scroll_track_{};
    uint32_t visible_count_ = 0;

    static const Bookmark kBookmarks[kBookmarkCount];
    static bool EnumDirCallback(const kos::fs::DirEntryV2* entry, void* userdata);
    bool HasParent() const { return current_path_[0] && current_path_[1]; }
    uint32_t RowCount() const { return entry_count_ + (HasParent() ? 1u : 0u); }
    // The entry shown in row `row`: kParentRow for "..", -1 past the end
    int32_t RowEntry(uint32_t row) const;
    uint32_t EntryRow(int32_t entry) const;
    void ScrollBy(int32_t rows);
    void KeepVisible(int32_t entry);
    void Select(int32_t entry);
    void GoUp();
    void GoBack(bool forward);
    void GoHome();
    bool NavEnabled(Nav nav) const;
    void NavigateTo(const char* path, bool remember = true);
    void OpenEntry(uint32_t index);
    const char* EntryLabel(const kos::fs::DirEntryV2& entry) const;
    void RefreshEntries();
    void StartAction(Action action);
    void ApplyAction();
    void CopySelection();
    void Paste();
    bool MenuEnabled(Menu action) const;
    bool IsProgram(const kos::fs::DirEntryV2& entry) const;   // .uelf, or a bundled program of /bin
    void ChooseMenu(int row);
    bool HandleOverlay(const input::InputEvent& event);
    bool HandleMouseClick(int mx, int my);
    int32_t RowAt(int mx, int my) const;
    void RenderOverlay();
    bool HandleKey(uint8_t key);
#ifdef KOS_VFAT_READ_TEST
    friend void RunVfatExplorerProbe(FileBrowserComponent&);
#endif
};

/**
 * Wrapper component for Process Monitor/Viewer.
 */
class ProcessMonitorComponent : public BaseSystemComponent {
public:
    ProcessMonitorComponent() : BaseSystemComponent("ProcessMonitor") {}
    
    void Render() override;
    bool OnInputEvent(const input::InputEvent& event) override;
    void OnWindowResized(uint32_t width, uint32_t height) override;
    
private:
    bool initialized_ = false;
    uint32_t refresh_counter_ = 0;  // uptime ms of last process-list refresh
    uint32_t bound_window_ = 0;     // window the viewer draws into
};

/**
 * Wrapper component for Mouse diagnostic window.
 */
class MouseDiagnosticComponent : public BaseSystemComponent {
public:
    MouseDiagnosticComponent() : BaseSystemComponent("MouseDiagnostic") {}
    
    void Render() override;
    bool OnInputEvent(const input::InputEvent& event) override;
    
private:
    uint32_t last_seen_packets_ = 0;
    uint8_t event_flash_frames_ = 0;
};

/**
 * The applications menu (the "A" taskbar button): a search field, the
 * desktop applications with their icons, and the session's buttons.
 * Typing filters the list by name and description.
 */
class AppMenuComponent : public BaseSystemComponent {
public:
    struct DesktopAppEntry {
        char name[48];
        char exec[96];
        char comment[64];
        bool autostart;
        uint32_t priority;
    };

    // The buttons at the bottom of the menu
    enum class SessionAction : uint8_t { None, LogOut, Restart, PowerOff };

    AppMenuComponent() : BaseSystemComponent("AppMenu") {}

    void Render() override;
    bool OnInputEvent(const input::InputEvent& event) override;

    // Set the app list from window manager
    void SetAppList(const DesktopAppEntry* apps, uint32_t count);

    // Window size that shows count entries (the list keeps that height while
    // a search hides some)
    static uint32_t ContentHeightFor(uint32_t count) {
        return kSearchHeight + kPadding + (count ? count : 1u) * kItemHeight + kFooterHeight;
    }
    static constexpr uint32_t kWidth = 340u;

    // Get selected app for launching
    const DesktopAppEntry* GetSelectedApp() const {
        return highlighted_index_ < shown_count_ ? &apps_[shown_[highlighted_index_]] : nullptr;
    }

    // An app was chosen (click or Enter)
    bool IsSelectionPending() const { return selection_pending_; }
    void ClearSelectionPending() { selection_pending_ = false; }
    // The menu should close (Esc)
    bool IsClosePending() const { return close_pending_; }
    void ClearClosePending() { close_pending_ = false; }
    // A session button was clicked; the window manager asks for confirmation
    SessionAction TakeSessionAction() {
        const SessionAction a = session_action_;
        session_action_ = SessionAction::None;
        return a;
    }
    // Screen rectangle of a session button (for a confirmation next to it)
    bool SessionButtonRect(SessionAction a, int32_t& x, int32_t& y, uint32_t& w, uint32_t& h) const;

    // Is the text a match for the search (case ignored, anywhere in it)?
    static bool Matches(const char* text, const char* query);

private:
    static constexpr uint32_t kMaxApps = 16u;
    static constexpr uint32_t kItemHeight = 32u;
    static constexpr uint32_t kIconSize = 24u;
    static constexpr uint32_t kPadding = 4u;
    static constexpr uint32_t kSearchHeight = 30u;
    static constexpr uint32_t kFooterHeight = 32u;
    static constexpr uint32_t kQueryMax = 32u;
    static constexpr uint32_t kButtons = 3u;

    DesktopAppEntry apps_[kMaxApps]{};
    uint32_t app_count_ = 0;
    uint8_t shown_[kMaxApps]{};       // the entries the search leaves, in order
    uint32_t shown_count_ = 0;
    uint32_t highlighted_index_ = 0;  // in shown_
    char query_[kQueryMax]{};
    uint32_t query_len_ = 0;
    bool selection_pending_ = false;
    bool close_pending_ = false;
    SessionAction session_action_ = SessionAction::None;
    int32_t pressed_index_ = -1;      // entry under the last press
    int32_t pressed_button_ = -1;     // session button under the last press
    int32_t hover_button_ = -1;

    void Filter();
    // Entry (in shown_) under screen point (mx, my), or -1
    int32_t ItemAt(int32_t mx, int32_t my) const;
    // Session button under screen point, or -1
    int32_t ButtonAt(int32_t mx, int32_t my) const;
};

}}  // namespace kos::ui

#endif
