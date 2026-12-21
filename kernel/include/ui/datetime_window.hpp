// The desktop's "Date and Time" window (builtin:clock): a clock with hands,
// the month's calendar and the time zone, which can be changed there.
// kernel/docs/date_time.md.
#ifndef KOS_UI_DATETIME_WINDOW_HPP
#define KOS_UI_DATETIME_WINDOW_HPP

#include <ui/system_components.hpp>

namespace kos { namespace ui {

class DateTimeComponent : public BaseSystemComponent {
public:
    DateTimeComponent() : BaseSystemComponent("DateTime") {}

    void Render() override;
    bool OnInputEvent(const input::InputEvent& event) override;
    void OnWindowResized(uint32_t, uint32_t) override { InvalidateContent(); }

private:
    struct Box { uint32_t x = 0, y = 0, w = 0, h = 0; bool In(uint32_t px, uint32_t py) const; };
    void DrawClock(uint32_t cx, uint32_t cy, uint32_t r, uint32_t hour, uint32_t minute, uint32_t second);
    void DrawCalendar(uint32_t x, uint32_t y, uint32_t w, uint32_t h, int32_t year, uint32_t month, uint32_t day);
    void ShiftMonth(int32_t delta);

    // The month shown; 0: the current one
    int32_t view_year_ = 0;
    uint32_t view_month_ = 0;
    Box prev_month_, next_month_, today_, prev_zone_, next_zone_;
    bool today_shown_ = false;
    const char* zone_note_ = nullptr;
};

}}  // namespace kos::ui

#endif
