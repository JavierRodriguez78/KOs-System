#ifndef KOS_UI_IDE_COMPONENT_HPP
#define KOS_UI_IDE_COMPONENT_HPP

#include <ui/system_components.hpp>

namespace kos { namespace ui {

/**
 * Graphical IDE: a desktop window to write, compile (kcc) and run C programs.
 * Builds run in a background thread; programs run in a terminal window.
 */
class IdeComponent : public BaseSystemComponent {
public:
    IdeComponent() : BaseSystemComponent("IDE") {}

    void Render() override;
    bool OnInputEvent(const input::InputEvent& event) override;
    void OnWindowResized(uint32_t width, uint32_t height) override;

    void Bind(uint32_t windowId) { BindWindow(windowId); }
    // Load a file (asks nothing: callers check for unsaved changes)
    void Load(const char* path);
    bool IsModified() const;
    // Called every window-manager tick: finished builds, program launch.
    void Service();
};

namespace ide {
    // Open the IDE window (or bring it to the front). With a path, that file
    // is opened unless the current one has unsaved changes.
    void Open(const char* path = nullptr);
    // Per-tick work of the window manager (closed window, finished builds).
    void Service();
    // True for files the IDE opens from the file browser (.c, .h, .txt, .kcc)
    bool IsEditableFile(const char* name);
    bool CanOpenPath(const char* path);
}

}}  // namespace kos::ui

#endif
