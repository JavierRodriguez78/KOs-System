//View https://wiki.osdev.org/Mouse_Input

#include <services/service_manager.hpp>
#include <drivers/mouse/mouse_driver.hpp>
#include <drivers/mouse/mouse_constants.hpp>
#include <drivers/mouse/mouse_stats.hpp>
#include <drivers/ps2/ps2.hpp>
#include <console/logger.hpp>
#include <console/tty.hpp>
#include <kernel/globals.hpp>
#include <kernel/input_debug.hpp>
#include <lib/serial.hpp>
#include <graphics/framebuffer.hpp>
#include <ui/input.hpp>
#include <input/event_queue.hpp>

using namespace kos::common;
using namespace kos::console;
using namespace kos::drivers;
using namespace kos::drivers::mouse;

namespace {
static inline void enqueue_mouse_event(kos::input::EventType type, uint8_t changed = 0) {
    int mx = 0, my = 0;
    uint8_t buttons = 0;
    kos::ui::GetMouseState(mx, my, buttons);

    kos::input::InputEvent ev{};
    ev.type = type;
    ev.timestamp_ms = kos::services::ServiceManager::UptimeMs();
    ev.target_window = 0;
    ev.mouse_data.x = mx;
    ev.mouse_data.y = my;
    ev.mouse_data.buttons = buttons;
    ev.mouse_data.changed_button = changed;
    (void)kos::input::InputEventQueue::Instance().Enqueue(ev);
}

// The wheel turned `notches` (> 0: away from the user, scroll up)
static inline void enqueue_scroll(int32_t notches) {
    if (!notches) return;
    int mx = 0, my = 0;
    uint8_t buttons = 0;
    kos::ui::GetMouseState(mx, my, buttons);
    kos::input::InputEvent ev{};
    ev.type = kos::input::EventType::MouseScroll;
    ev.timestamp_ms = kos::services::ServiceManager::UptimeMs();
    ev.scroll_data.x = mx;
    ev.scroll_data.y = my;
    ev.scroll_data.dy = notches;
    (void)kos::input::InputEventQueue::Instance().Enqueue(ev);
}

// One command byte to the mouse; true if it answered ACK
static bool mouse_command(uint8_t b) {
    auto& ps2 = kos::drivers::ps2::PS2Controller::Instance();
    ps2.WriteToMouse(b);
    for (volatile int i = 0; i < 10000; ++i) {}
    ps2.WaitRead();
    return ps2.ReadData() == 0xFA;
}

// ---------------------------------------------------------------------------
// VMware backdoor / vmmouse protocol (implemented by QEMU's vmport + vmmouse,
// enabled by default on the i440fx "pc" machine, and by VMware/VirtualBox).
// Reports absolute coordinates in 0..0xFFFF, so the guest cursor follows the
// host pointer 1:1 without grabbing it. The PS/2 IRQ12 is still raised for
// every event (a fake PS/2 packet); we use it only as a "data ready" signal.
// ---------------------------------------------------------------------------
constexpr uint32_t kVmMagic             = 0x564D5868; // 'VMXh'
constexpr uint16_t kVmPort              = 0x5658;     // 'VX'
constexpr uint32_t kVmCmdGetVersion     = 10;
constexpr uint32_t kVmCmdAbsPointerData = 39;
constexpr uint32_t kVmCmdAbsPointerStat = 40;
constexpr uint32_t kVmCmdAbsPointerCmd  = 41;
constexpr uint32_t kVmMouseEnable       = 0x45414552; // "READ_ID"
constexpr uint32_t kVmMouseDisable      = 0x000000F5;
constexpr uint32_t kVmMouseAbsolute     = 0x53424152;
constexpr uint32_t kVmMouseVersionId    = 0x3442554A;
constexpr uint32_t kVmStatusError       = 0xFFFF0000;
constexpr uint32_t kVmRelativePacket    = 0x00010000;
constexpr uint32_t kVmLeftButton        = 0x20;
constexpr uint32_t kVmRightButton       = 0x10;
constexpr uint32_t kVmMiddleButton      = 0x08;

struct VmRegs { uint32_t eax, ebx, ecx, edx; };

static inline VmRegs vm_backdoor(uint32_t cmd, uint32_t arg) {
    VmRegs r;
    uint32_t esi_dummy, edi_dummy;
    // The hypervisor may rewrite eax..edi, so all of them are outputs.
    asm volatile("inl %%dx, %%eax"
                 : "=a"(r.eax), "=b"(r.ebx), "=c"(r.ecx), "=d"(r.edx),
                   "=S"(esi_dummy), "=D"(edi_dummy)
                 : "a"(kVmMagic), "b"(arg), "c"(cmd), "d"((uint32_t)kVmPort),
                   "S"(0u), "D"(0u)
                 : "memory");
    (void)esi_dummy; (void)edi_dummy;
    return r;
}

static inline void screen_size(int32_t& w, int32_t& h) {
    w = 1024; h = 768;
    if (kos::gfx::IsAvailable()) {
        const auto& fb = kos::gfx::GetInfo();
        if (fb.width)  w = (int32_t)fb.width;
        if (fb.height) h = (int32_t)fb.height;
    }
}
} // namespace


MouseDriver::MouseDriver(InterruptManager* manager, MouseEventHandler* handler)
: InterruptHandler(manager, MOUSE_IRQ_VECTOR),
dataport(MOUSE_DATA_PORT),
commandport(MOUSE_COMMAND_PORT)
{
    this->handler = handler;
    // PS/2 controller already initialized in InitDrivers
}

MouseDriver::~MouseDriver()
{
}

void MouseDriver::Activate()
{
    offset = 0;
    poff = 0;
    buttons = 0;
    packetSize = MOUSE_PACKET_SIZE;
    vmAbsolute = false;
    vmButtons = 0;
    auto& ps2 = kos::drivers::ps2::PS2Controller::Instance();
    const char* hx = "0123456789ABCDEF";

#if KOS_INPUT_DEBUG
    kos::lib::serial_write("[MOUSE] Activate() start\n");
#endif

    // Flush pending output
    while (ps2.ReadStatus() & MOUSE_STATUS_OUTPUT_BUFFER) { (void)ps2.ReadData(); }

    // Enable auxiliary device
    ps2.WaitWrite(); ps2.WriteCommand(MOUSE_CMD_ENABLE_AUX);
#if KOS_INPUT_DEBUG
    kos::lib::serial_write("[MOUSE] 0xA8 sent\n");
#endif

    // Read config byte
    ps2.WaitWrite(); ps2.WriteCommand(MOUSE_CMD_READ_BYTE);
    ps2.WaitRead(); uint8_t cfgByte = ps2.ReadData();
#if KOS_INPUT_DEBUG
    kos::lib::serial_write("[MOUSE] cfg=0x");
    kos::lib::serial_putc(hx[(cfgByte >> 4) & 0xF]);
    kos::lib::serial_putc(hx[cfgByte & 0xF]);
    kos::lib::serial_write("\n");
#endif

    // Enable mouse IRQ (bit1) and ensure mouse clock enabled (clear disable bit5)
    cfgByte |= MOUSE_ENABLE_IRQ12_BIT;
    cfgByte &= ~(uint8_t)MOUSE_DISABLE_PORT2_BIT;

    // Write updated controller command byte back
    ps2.WaitWrite(); ps2.WriteCommand(MOUSE_CMD_WRITE_BYTE);
    ps2.WaitWrite(); ps2.WriteData(cfgByte);
#if KOS_INPUT_DEBUG
    kos::lib::serial_write("[MOUSE] new cfg=0x");
    kos::lib::serial_putc(hx[(cfgByte >> 4) & 0xF]);
    kos::lib::serial_putc(hx[cfgByte & 0xF]);
    kos::lib::serial_write("\n");
#endif

    // Small delay after config write
    for (volatile int i = 0; i < 10000; ++i) {}

    // Send Set Defaults (0xF6)
    ps2.WriteToMouse(MOUSE_CMD_SET_DEFAULTS);
    for (volatile int i = 0; i < 10000; ++i) {}
    ps2.WaitRead();
    uint8_t ack1 = ps2.ReadData();
#if KOS_INPUT_DEBUG
    kos::lib::serial_write("[MOUSE] F6 ack=0x");
    kos::lib::serial_putc(hx[(ack1 >> 4) & 0xF]);
    kos::lib::serial_putc(hx[ack1 & 0xF]);
    kos::lib::serial_write("\n");
#endif

    // A wheel, if the mouse has one: 4-byte packets from now on
    const bool wheel = EnableWheel();

    // Enable Data Reporting (0xF4)
    ps2.WriteToMouse(MOUSE_CMD_ENABLE_DATA_REPORTING);
    for (volatile int i = 0; i < 10000; ++i) {}
    ps2.WaitRead();
    uint8_t ack2 = ps2.ReadData();
#if KOS_INPUT_DEBUG
    kos::lib::serial_write("[MOUSE] F4 ack=0x");
    kos::lib::serial_putc(hx[(ack2 >> 4) & 0xF]);
    kos::lib::serial_putc(hx[ack2 & 0xF]);
    kos::lib::serial_write("\n");
#endif

#if KOS_INPUT_DEBUG
    if (ack1 == 0xFA && ack2 == 0xFA) {
        kos::lib::serial_write("[MOUSE] Activation OK\n");
    } else {
        kos::lib::serial_write("[MOUSE] Activation WARN - unexpected ACKs\n");
    }
#endif

    // Prefer the absolute vmmouse protocol when running under QEMU/VMware so the
    // guest cursor tracks the host pointer exactly. Falls back to PS/2 deltas.
    if (EnableVmMouse()) {
        Logger::LogKV("MOUSE", "vmmouse absolute");
    } else {
        Logger::LogKV("MOUSE", "ps2 relative");
    }
    Logger::LogKV("MOUSE wheel", wheel ? "yes" : "no");

    // Notify higher-level handler
    if (handler) handler->OnActivate();
}

bool MouseDriver::EnableWheel()
{
    // The IntelliMouse knock: sample rates 200, 100, 80, then the ID is 3
    // (https://wiki.osdev.org/PS/2_Mouse). Other mice keep ID 0.
    static const uint8_t kKnock[3] = {200, 100, 80};
    for (uint8_t rate : kKnock) {
        if (!mouse_command(MOUSE_CMD_SET_SAMPLE_RATE) || !mouse_command(rate)) return false;
    }
    if (!mouse_command(MOUSE_CMD_GET_ID)) return false;
    auto& ps2 = kos::drivers::ps2::PS2Controller::Instance();
    ps2.WaitRead();
    const uint8_t id = ps2.ReadData();
    // Back to the default rate (100 samples a second)
    (void)mouse_command(MOUSE_CMD_SET_SAMPLE_RATE);
    (void)mouse_command(100);
    if (id != MOUSE_ID_WHEEL) return false;
    packetSize = MOUSE_WHEEL_PACKET_SIZE;
    return true;
}

bool MouseDriver::EnableVmMouse()
{
    // Detect the backdoor: on real hardware the port read returns garbage
    // and EBX will not echo the magic value.
    VmRegs v = vm_backdoor(kVmCmdGetVersion, ~kVmMagic);
    if (v.ebx != kVmMagic || v.eax == 0xFFFFFFFFu) return false;

    vm_backdoor(kVmCmdAbsPointerCmd, kVmMouseEnable);
    VmRegs st = vm_backdoor(kVmCmdAbsPointerStat, 0);
    if ((st.eax & 0xFFFF0000u) != 0 || (st.eax & 0xFFFFu) == 0) {
        vm_backdoor(kVmCmdAbsPointerCmd, kVmMouseDisable);
        return false;
    }
    VmRegs id = vm_backdoor(kVmCmdAbsPointerData, 1);
    if (id.eax != kVmMouseVersionId) {
        vm_backdoor(kVmCmdAbsPointerCmd, kVmMouseDisable);
        return false;
    }
    vm_backdoor(kVmCmdAbsPointerCmd, kVmMouseAbsolute);
    vmAbsolute = true;
    vmButtons = 0;
    return true;
}

void MouseDriver::DrainVmMouse()
{
    int32_t w, h;
    screen_size(w, h);
    // Bounded loop: QEMU's queue holds at most 1024 words (256 packets).
    for (int guard = 0; guard < 256; ++guard) {
        VmRegs st = vm_backdoor(kVmCmdAbsPointerStat, 0);
        if (st.eax == kVmStatusError || (st.eax & 0xFFFF0000u) != 0) {
            // Device lost sync: try to re-arm, else fall back to PS/2 deltas.
            if (!EnableVmMouse()) {
                vmAbsolute = false;
                Logger::LogKV("MOUSE", "vmmouse lost, ps2 relative");
            }
            return;
        }
        uint32_t queued = st.eax & 0xFFFFu;
        if (queued < 4) return;

        VmRegs pkt = vm_backdoor(kVmCmdAbsPointerData, 4);
        uint32_t status = pkt.eax;

        if (handler) {
            if (status & kVmRelativePacket) {
                int dx = (int32_t)pkt.ebx;
                int dy = (int32_t)pkt.ecx;
                if (dx || dy) {
                    handler->OnMouseMove(dx, dy);
                    enqueue_mouse_event(kos::input::EventType::MouseMove);
                }
            } else {
                int32_t x = (int32_t)(((pkt.ebx & 0xFFFFu) * (uint32_t)w) >> 16);
                int32_t y = (int32_t)(((pkt.ecx & 0xFFFFu) * (uint32_t)h) >> 16);
                int mx = 0, my = 0; uint8_t mb = 0;
                kos::ui::GetMouseState(mx, my, mb);
                if (x != mx || y != my) {
                    handler->OnMouseAbsolute(x, y);
                    enqueue_mouse_event(kos::input::EventType::MouseMove);
                }
            }
            // The wheel, in EDX: negative when it turns away from the user
            enqueue_scroll(-(int32_t)(int8_t)(pkt.edx & 0xFFu));
            uint8_t mask = 0;
            if (status & kVmLeftButton)   mask |= 0x01;
            if (status & kVmRightButton)  mask |= 0x02;
            if (status & kVmMiddleButton) mask |= 0x04;
            DispatchButtons(mask);
        }
        ::kos::drivers::mouse::g_mouse_packets++;
    }
}

void MouseDriver::DispatchButtons(uint8_t newMask)
{
    for (uint8_t i = 0; i < 3; ++i) {
        uint8_t mask = (uint8_t)(1u << i);
        bool wasDown = (buttons & mask) != 0;
        bool isDown  = (newMask & mask) != 0;
        if (wasDown == isDown) continue;
        if (isDown) {
            handler->OnMouseDown(i + 1);
            enqueue_mouse_event(kos::input::EventType::MousePress, mask);
        } else {
            handler->OnMouseUp(i + 1);
            enqueue_mouse_event(kos::input::EventType::MouseRelease, mask);
        }
    }
    buttons = newMask & 0x07;
}

void MouseDriver::DispatchPacket(const uint8_t* pkt)
{
    // Standard PS/2 packet: 9-bit two's complement deltas, sign bits in the
    // header (bit4 = X, bit5 = Y). PS/2 Y grows upwards; screen Y grows down.
    int dx = (int)pkt[1] - ((pkt[0] & 0x10) ? 256 : 0);
    int dy = (int)pkt[2] - ((pkt[0] & 0x20) ? 256 : 0);
    dy = -dy;
    if (dx != 0 || dy != 0) {
        handler->OnMouseMove(dx, dy);
        enqueue_mouse_event(kos::input::EventType::MouseMove);
    }
    DispatchButtons(pkt[0] & 0x07);
    // IntelliMouse: the 4th byte is the wheel, negative away from the user
    if (packetSize == MOUSE_WHEEL_PACKET_SIZE) enqueue_scroll(-(int32_t)(int8_t)pkt[3]);
    ::kos::drivers::mouse::g_mouse_packets++;
}

void MouseDriver::ProcessByte(uint8_t b, uint8_t* buf, uint8_t& off, uint8_t source)
{
    ::kos::g_mouse_input_source = source;

    // In absolute mode every PS/2 byte is just a "data ready" notification.
    if (vmAbsolute) {
        off = 0;
        // Status+data reads must not interleave between IRQ and poll paths,
        // otherwise the device reports an underrun and resets its queue.
        uint32_t flags;
        asm volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
        DrainVmMouse();
        if (flags & 0x200) asm volatile("sti" ::: "memory");
        return;
    }

    // ACK/RESEND/SELF_TEST are control bytes, not packet payload.
    if (b == 0xFA || b == 0xFE || b == 0xAA) {
        off = 0;
        return;
    }

    // First byte of a packet must have the always-one bit 3 set.
    if (off == 0 && (b & MOUSE_SYNC_BIT) == 0) return;

    if (dumpEnabled && dumpCount < 96) {
        const char* hex = "0123456789ABCDEF";
        char msg[20]; int i = 0;
        const char* tag = (source == 1) ? "[MD] IRQ b=0x" : "[MD] POL b=0x";
        while (*tag) msg[i++] = *tag++;
        msg[i++] = hex[(b >> 4) & 0xF]; msg[i++] = hex[b & 0xF]; msg[i] = 0;
        Logger::Log(msg);
        if (++dumpCount == 96) { Logger::Log("[MD] dump complete"); dumpEnabled = false; }
    }

    buf[off++] = b;
    if (off < packetSize) return;
    off = 0;

    if (handler == 0) return;
    // Discard packets with X/Y overflow (bits 6 and 7).
    if (buf[0] & 0xC0) return;
    DispatchPacket(buf);

    static uint32_t pkt = 0;
    if (++pkt == 1) Logger::LogKV("MOUSE", source == 1 ? "first-packet" : "first-packet-poll");
}

uint32_t MouseDriver::HandleInterrupt(uint32_t esp)
{
    auto& ps2 = kos::drivers::ps2::PS2Controller::Instance();
    uint8_t status = ps2.ReadStatus();
    if ((status & MOUSE_STATUS_OUTPUT_BUFFER) == 0)
        return esp;
    if ((status & MOUSE_STATUS_AUX) == 0)
        return esp;

    uint8_t b = ps2.ReadData();
#if KOS_INPUT_DEBUG
    static int irq_count = 0;
    if (irq_count < 5) {
        const char* hx2 = "0123456789ABCDEF";
        kos::lib::serial_write("[MOUSE-IRQ] b=0x");
        kos::lib::serial_putc(hx2[(b >> 4) & 0xF]);
        kos::lib::serial_putc(hx2[b & 0xF]);
        kos::lib::serial_write("\n");
        ++irq_count;
    }
#endif
    ProcessByte(b, buffer, offset, 1);
    return esp;
}

// Fallback polling when IRQ12 is not firing. Non-blocking: consumes at most one byte.
void MouseDriver::PollOnce()
{
    auto& ps2 = kos::drivers::ps2::PS2Controller::Instance();
    uint8_t status = ps2.ReadStatus();
    if ((status & MOUSE_STATUS_OUTPUT_BUFFER) == 0) return;
    if ((status & MOUSE_STATUS_AUX) == 0) return;

    uint8_t b = ps2.ReadData();
    ProcessByte(b, pbuf, poff, 2);
#if KOS_INPUT_DEBUG
    static bool s_mouse_poll_tty = false;
    if (!s_mouse_poll_tty) { kos::console::TTY::Write((const int8_t*)"[MOUSE] using POLL\n"); s_mouse_poll_tty = true; }
#endif
}
