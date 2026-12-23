#include <drivers/vga/vga.hpp>
#include <drivers/vga/vga_constants.hpp>

using namespace kos::drivers;
using namespace kos::common;
using namespace kos::drivers::vga;

uint16_t* VGA::VideoMemory = (uint16_t*)VGA_TEXT_BUFFER;
uint8_t VGA::x = 0;
uint8_t VGA::y = 0;
uint8_t VGA::attr = VGA_COLOR_DEFAULT;  

VGA::VGA(){
    
}

VGA::~VGA(){

}

void VGA::Init(){
    Clear();
}

namespace {
constexpr uint32_t kHistoryRows = 256;
constexpr uint32_t kScreenCells = VGA_WIDTH * VGA_HEIGHT;
uint16_t history[kHistoryRows][VGA_WIDTH];
uint16_t live[kScreenCells];  // Snapshot of the live screen while looking back.
uint32_t oldest = 0, retained = 0, back = 0;
uint32_t panel_owner = 0;

struct IrqGuard {
    uint32_t flags;
    IrqGuard() { asm volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory"); }
    ~IrqGuard() { if (flags & 0x200u) asm volatile("sti" ::: "memory"); }
};

// The blinking hardware cursor goes where the next character will be
// written; off the screen while looking back or while a panel covers it.
void PlaceHardwareCursor(uint32_t col, uint32_t row) {
#ifdef KOS_BUILD_APPS
    (void)col; (void)row;                 // programs have no port access
#else
    const uint32_t pos = (back || panel_owner || row >= VGA_HEIGHT) ? kScreenCells : row * VGA_WIDTH + col;
    asm volatile("outb %0, %1" :: "a"((uint8_t)0x0F), "Nd"((uint16_t)0x3D4));
    asm volatile("outb %0, %1" :: "a"((uint8_t)(pos & 0xFF)), "Nd"((uint16_t)0x3D5));
    asm volatile("outb %0, %1" :: "a"((uint8_t)0x0E), "Nd"((uint16_t)0x3D4));
    asm volatile("outb %0, %1" :: "a"((uint8_t)(pos >> 8)), "Nd"((uint16_t)0x3D5));
#endif
}

void RenderView(volatile uint16_t* video) {
    for (uint32_t row = 0; row < VGA_HEIGHT; ++row) {
        const auto logical = retained - back + row;
        const auto* src = logical < retained
            ? history[(oldest + logical) % kHistoryRows]
            : &live[(logical - retained) * VGA_WIDTH];
        for (uint32_t col = 0; col < VGA_WIDTH; ++col)
            video[row * VGA_WIDTH + col] = src[col];
    }
}
}

bool VGA::ShowTopPanel(uint32_t owner, const uint16_t* cells) {
    IrqGuard guard;
    if (!owner || !cells || (panel_owner && panel_owner != owner)) return false;
    volatile uint16_t* video = VideoMemory;
    if (!panel_owner && !back)
        for (uint32_t i = 0; i < kScreenCells; ++i) live[i] = video[i];
    panel_owner = owner;
    for (uint32_t i = 0; i < kScreenCells; ++i) video[i] = cells[i];
    PlaceHardwareCursor(0, 0);
    return true;
}

void VGA::HideTopPanel(uint32_t owner) {
    IrqGuard guard;
    if (!owner || panel_owner != owner) return;
    panel_owner = 0;
    RenderView(VideoMemory);
    PlaceHardwareCursor(x, y);
}

void VGA::Clear() {
    IrqGuard guard;
    oldest = retained = back = 0;
    const uint16_t blank = ((uint16_t)attr << 8) | VGA_BLANK_CHAR;
    volatile uint16_t* video = VideoMemory;
    for (uint32_t i = 0; i < kScreenCells; ++i) {
        if (panel_owner) live[i] = blank; else video[i] = blank;
    }
    x = y = 0;
    PlaceHardwareCursor(x, y);
}

void VGA::ScrollBack(bool older) {
    IrqGuard guard;
    if (panel_owner) return;
    constexpr uint32_t page = VGA_HEIGHT - 1;
    const uint32_t next = older ? (back + page < retained ? back + page : retained)
                                : (back > page ? back - page : 0);
    if (next == back) return;
    volatile uint16_t* video = VideoMemory;
    if (!back) for (uint32_t i = 0; i < kScreenCells; ++i) live[i] = video[i];
    back = next;
    RenderView(video);
    PlaceHardwareCursor(x, y);
}

void VGA::FollowOutput() {
    IrqGuard guard;
    if (!back || panel_owner) return;
    back = 0;
    RenderView(VideoMemory);
    PlaceHardwareCursor(x, y);
}

void VGA::PutChar(int8_t c) {
    IrqGuard guard;
    volatile uint16_t* cells = (back || panel_owner) ? live : VideoMemory;
    if (c == '\n') {
        x = 0;
        ++y;
    } else if (c == '\b') {
        if (x > 0) --x;
        else if (y > 0) { --y; x = VGA_WIDTH - 1; }
        cells[y * VGA_WIDTH + x] = ((uint16_t)attr << 8) | ' ';
    } else {
        cells[y * VGA_WIDTH + x] = ((uint16_t)attr << 8) | (uint8_t)c;
        if (++x >= VGA_WIDTH) { x = 0; ++y; }
    }
    if (y < VGA_HEIGHT) { PlaceHardwareCursor(x, y); return; }

    const uint32_t slot = (oldest + retained) % kHistoryRows;
    for (uint32_t col = 0; col < VGA_WIDTH; ++col) history[slot][col] = cells[col];
    if (retained < kHistoryRows) ++retained;
    else oldest = (oldest + 1) % kHistoryRows;

    for (uint32_t i = 0; i < kScreenCells - VGA_WIDTH; ++i) cells[i] = cells[i + VGA_WIDTH];
    const uint16_t blank = ((uint16_t)attr << 8) | ' ';
    for (uint32_t i = kScreenCells - VGA_WIDTH; i < kScreenCells; ++i) cells[i] = blank;
    y = VGA_HEIGHT - 1;
    if (back) {
        if (back < retained) ++back;
        if (!panel_owner) RenderView(VideoMemory);
    }
    PlaceHardwareCursor(x, y);
}

void VGA::Write(const int8_t* str) {
    if (str) while (*str) PutChar(*str++);
}

void VGA::WriteHex(uint8_t key){
    int8_t foo[] = "00";
    const int8_t* hex = "0123456789ABCDEF";
    foo[0] = hex[(key >> 4) & 0xF];
    foo[1] = hex[key & 0xF];
    Write(foo);
}

void VGA::SetColor(uint8_t fg, uint8_t bg){
    attr = MakeAttr(fg, bg);
}

void VGA::SetAttr(uint8_t a){
    attr = a;
}

void VGA::SetCursor(uint8_t cx, uint8_t cy) {
    if (cx >= VGA_WIDTH) cx = VGA_WIDTH - 1;
    if (cy >= VGA_HEIGHT) cy = VGA_HEIGHT - 1;
    x = cx;
    y = cy;
    IrqGuard guard;
    PlaceHardwareCursor(x, y);
}