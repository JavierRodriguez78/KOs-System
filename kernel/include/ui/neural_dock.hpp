// Desktop widget: the adaptive CPU model at work (#79, #82). It draws the
// 6-8-5 network with the values of its last real inference; pulses run along
// the connections once per inference and stop when there is none.
#ifndef KOS_UI_NEURAL_DOCK_HPP
#define KOS_UI_NEURAL_DOCK_HPP

#include <ui/system_components.hpp>
#include <process/cpu_adaptive_service.hpp>

namespace kos { namespace ui {

class NeuralDockComponent : public BaseSystemComponent {
public:
    NeuralDockComponent() : BaseSystemComponent("NeuralNet") {}

    void Render() override;
    bool OnInputEvent(const input::InputEvent& event) override { (void)event; return false; }
    // True when there is something new to draw: a change, or the next step of
    // the pulses. At most one step every kStepMs, so it costs little.
    bool WantsFrame(uint64_t now_us);

private:
    enum class Mode : uint8_t { Stopped, NoModel, Waiting, Working };
    static constexpr uint32_t kStepMs = 100;
    static constexpr uint32_t kPulseMs = 800;       // inputs to outputs
    static constexpr uint32_t kRecentMs = 2500;     // inferences come once a second

    static Mode ModeOf(const process::adaptive::View& v, uint64_t now_us);
    void Draw();                                    // the still picture, into pixels_
    void Plot(int32_t x, int32_t y, uint32_t color);
    void Line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t color);
    void Node(int32_t x, int32_t y, uint32_t fill, uint32_t ring);
    void Text(int32_t x, int32_t y, const char* text, uint32_t color);
    void At(uint32_t layer, uint32_t index, int32_t& x, int32_t& y) const;

    process::adaptive::View view_;
    Mode mode_ = Mode::Stopped;
    uint64_t next_step_us_ = 0;
    uint32_t drawn_serial_ = 0;
    Mode drawn_mode_ = Mode::Stopped;
    uint32_t* pixels_ = nullptr;
    uint32_t w_ = 0, h_ = 0;
    bool stale_ = true;
};

}}  // namespace kos::ui

#endif
