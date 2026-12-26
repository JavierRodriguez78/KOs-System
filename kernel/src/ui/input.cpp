#include <ui/input.hpp>
#include <graphics/framebuffer.hpp>
#include <fs/filesystem.hpp>
#include <graphics/gpu_accel.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <kernel/globals.hpp>
#include <kos/user_syscall.h>

using namespace kos::ui;

namespace kos { namespace ui {

static int g_mx = 10; // default cursor position
static int g_my = 10;
static uint8_t g_mb = 0; // buttons bitset
static int g_sens_num = 1; // sensitivity numerator
static int g_sens_den = 1; // sensitivity denominator
static int g_space_w = 0; // logical desktop width for mapping
static int g_space_h = 0; // logical desktop height for mapping
static int32_t g_lx_fp = 0; // logical X in Q24.8 fixed-point
static int32_t g_ly_fp = 0; // logical Y in Q24.8 fixed-point
static constexpr int32_t kFpShift = 8;
static constexpr int32_t kFpOne = (1 << kFpShift);
namespace smp = kos::arch::x86::smp;
static smp::SpinLock g_input_lock;
struct InputGuard {
    uint32_t flags=smp::SpinLockIrqSave(g_input_lock);
    ~InputGuard(){smp::SpinUnlockIrqRestore(g_input_lock,flags);}
};
static uint32_t g_session_uid = 0xffffffffu;
static uint32_t g_session_epoch=0;
static int g_base_w=0,g_base_h=0;


struct DesktopProfile {
    int w;
    int h;
};

static const int8_t* kMouseCfgPathUpper = (const int8_t*)"/ETC/MOUSE.CFG";
static const int8_t* kMouseCfgPathLower = (const int8_t*)"/etc/mouse.cfg";

static inline int32_t Clamp32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline int32_t Abs32(int32_t v) {
    return (v < 0) ? -v : v;
}

static bool AspectNear(int w, int h, int num, int den) {
    if (w <= 0 || h <= 0 || num <= 0 || den <= 0) return false;
    int32_t lhs = (int32_t)(w * den);
    int32_t rhs = (int32_t)(h * num);
    int32_t diff = Abs32(lhs - rhs);
    // Around 5% tolerance so common VESA modes still match.
    return diff * 20 <= rhs;
}

static bool ParseMouseCfg(const uint8_t* buf, uint32_t len, int& outW, int& outH) {
    if (!buf || len == 0) return false;

    uint32_t i = 0;
    while (i < len) {
        while (i < len && (buf[i] == ' ' || buf[i] == '\t' || buf[i] == '\r' || buf[i] == '\n')) ++i;
        if (i >= len) break;
        // Skip comments
        if (buf[i] == '#') {
            while (i < len && buf[i] != '\n') ++i;
            continue;
        }

        int w = 0;
        bool hasW = false;
        while (i < len && buf[i] >= '0' && buf[i] <= '9') {
            hasW = true;
            if (w>819) return false;
            w = w * 10 + (int)(buf[i] - '0');
            ++i;
        }
        if (!hasW || i >= len || !(buf[i] == 'x' || buf[i] == 'X')) {
            while (i < len && buf[i] != '\n') ++i;
            continue;
        }
        ++i; // skip x

        int h = 0;
        bool hasH = false;
        while (i < len && buf[i] >= '0' && buf[i] <= '9') {
            hasH = true;
            if (h>819) return false;
            h = h * 10 + (int)(buf[i] - '0');
            ++i;
        }

        if (hasH && kos_mouse_dims((uint32_t)w,(uint32_t)h) &&
            (i==len || buf[i]==' ' || buf[i]=='\r' || buf[i]=='\n' || buf[i]=='\t')) {
            outW = w;
            outH = h;
            return true;
        }

        while (i < len && buf[i] != '\n') ++i;
    }

    return false;
}

static void PickProfileAtLeast(const DesktopProfile* profiles, int count, int fbw, int fbh, int& outW, int& outH) {
    outW = fbw;
    outH = fbh;
    for (int i = 0; i < count; ++i) {
        if (profiles[i].w >= fbw && profiles[i].h >= fbh) {
            outW = profiles[i].w;
            outH = profiles[i].h;
            return;
        }
    }
}

static void EnsureDesktopSpace() {
    if (!kos::gfx::IsAvailable()) return;
    const auto& fb = kos::gfx::GetInfo();
    if (fb.width == 0 || fb.height == 0) return;
    if (g_space_w <= 0) g_space_w = (int)fb.width;
    if (g_space_h <= 0) g_space_h = (int)fb.height;
}

static void ProjectLogicalToScreen() {
    if (!kos::gfx::IsAvailable()) return;
    const auto& fb = kos::gfx::GetInfo();
    if (fb.width == 0 || fb.height == 0) return;
    EnsureDesktopSpace();

    int32_t max_space_x = (g_space_w > 1) ? (g_space_w - 1) : 0;
    int32_t max_space_y = (g_space_h > 1) ? (g_space_h - 1) : 0;
    int32_t max_space_x_fp = (max_space_x << kFpShift);
    int32_t max_space_y_fp = (max_space_y << kFpShift);
    if (g_lx_fp < 0) g_lx_fp = 0;
    if (g_ly_fp < 0) g_ly_fp = 0;
    if (g_lx_fp > max_space_x_fp) g_lx_fp = max_space_x_fp;
    if (g_ly_fp > max_space_y_fp) g_ly_fp = max_space_y_fp;

    int32_t logical_x = (g_lx_fp >> kFpShift);
    int32_t logical_y = (g_ly_fp >> kFpShift);
    if (g_space_w > 1 && fb.width > 1) {
        g_mx = (int)(((uint32_t)logical_x * (uint32_t)(fb.width - 1)) / (uint32_t)(g_space_w - 1));
    } else {
        g_mx = 0;
    }
    if (g_space_h > 1 && fb.height > 1) {
        g_my = (int)(((uint32_t)logical_y * (uint32_t)(fb.height - 1)) / (uint32_t)(g_space_h - 1));
    } else {
        g_my = 0;
    }

    g_mx = Clamp32(g_mx, 0, (int32_t)fb.width - 1);
    g_my = Clamp32(g_my, 0, (int32_t)fb.height - 1);
}

static void ProjectScreenToLogical(int x, int y) {
    if (!kos::gfx::IsAvailable()) return;
    const auto& fb = kos::gfx::GetInfo();
    if (fb.width == 0 || fb.height == 0) return;
    EnsureDesktopSpace();

    x = Clamp32(x, 0, (int32_t)fb.width - 1);
    y = Clamp32(y, 0, (int32_t)fb.height - 1);

    int32_t lx = 0;
    int32_t ly = 0;
    if (fb.width > 1 && g_space_w > 1) {
        lx = (int32_t)(((uint32_t)x * (uint32_t)(g_space_w - 1)) / (uint32_t)(fb.width - 1));
    }
    if (fb.height > 1 && g_space_h > 1) {
        ly = (int32_t)(((uint32_t)y * (uint32_t)(g_space_h - 1)) / (uint32_t)(fb.height - 1));
    }

    g_lx_fp = (lx << kFpShift);
    g_ly_fp = (ly << kFpShift);
}

void InitInput() {
    InputGuard guard;
    g_mx = 10;
    g_my = 10;
    g_mb = 0;
    g_sens_num = 1;
    g_sens_den = 1;
    if (kos::gfx::IsAvailable()) {
        const auto& fb = kos::gfx::GetInfo();
        g_space_w = (int)fb.width;
        g_space_h = (int)fb.height;
        g_lx_fp = (g_mx << kFpShift);
        g_ly_fp = (g_my << kFpShift);
    } else {
        g_space_w = 0;
        g_space_h = 0;
        g_lx_fp = 0;
        g_ly_fp = 0;
    }
}

void MouseMove(int dx, int dy) {
    int x,y;
    {
        InputGuard guard;
        if (!kos::gfx::IsAvailable()) return;
        EnsureDesktopSpace();
        if (g_sens_den <= 0) g_sens_den = 1;
        g_lx_fp += (dx * g_sens_num * kFpOne) / g_sens_den;
        g_ly_fp += (dy * g_sens_num * kFpOne) / g_sens_den;
        ProjectLogicalToScreen();
        x=g_mx;y=g_my;
    }
    kos::gfx::gpu::MoveHardwareCursor(x,y);
}

static volatile bool s_desktop_menu_active = false;
void SetDesktopMenuActive(bool active) { s_desktop_menu_active = active; }
bool DesktopMenuActive() { return s_desktop_menu_active; }

void MouseButtonDown(uint8_t button) {
    InputGuard guard;
    if (button < 1 || button > 3) return;
    g_mb |= (1u << (button - 1));
}

void MouseButtonUp(uint8_t button) {
    InputGuard guard;
    if (button < 1 || button > 3) return;
    g_mb &= ~(1u << (button - 1));
}

void GetMouseState(int& x, int& y, uint8_t& buttons) {
    InputGuard guard;
    x = g_mx; y = g_my; buttons = g_mb;
}

void SetCursorPos(int x, int y) {
    {
        InputGuard guard;
        if (!kos::gfx::IsAvailable()) return;
        const auto& fb = kos::gfx::GetInfo();
        if (x < 0) x = 0; if (y < 0) y = 0;
        if (x >= (int)fb.width) x = (int)fb.width - 1;
        if (y >= (int)fb.height) y = (int)fb.height - 1;
        g_mx = x; g_my = y;
        ProjectScreenToLogical(x, y);
    }
    kos::gfx::gpu::MoveHardwareCursor(x,y);
}

void SetMouseSensitivity(int num, int den) {
    InputGuard guard;
    if (num <= 0) num = 1; if (den <= 0) den = 1;
    g_sens_num = num; g_sens_den = den;
}

static bool SetDesktopSpaceLocked(int width, int height) {
    if (!kos::gfx::IsAvailable()) return false;
    const auto& fb = kos::gfx::GetInfo();
    if (!kos_mouse_scale((uint32_t)width,(uint32_t)height,fb.width,fb.height))return false;
    g_space_w = width; g_space_h = height;
    // Keep the visible pointer in place; only rescale subsequent relative motion.
    ProjectScreenToLogical(g_mx, g_my);
    return true;
}
void SetMouseDesktopSpace(int width, int height) {
    InputGuard guard;
    (void)SetDesktopSpaceLocked(width,height);
}

void GetMouseDesktopSpace(int& width, int& height) {
    InputGuard guard;
    EnsureDesktopSpace();
    width = g_space_w;
    height = g_space_h;
}

static void SuggestMouseSpace(int fbw,int fbh,int& targetW,int& targetH) {

    static const DesktopProfile kProfiles16x9[] = {
        {1280, 720}, {1366, 768}, {1600, 900}, {1920, 1080}, {2560, 1440}, {3840, 2160}
    };
    static const DesktopProfile kProfiles16x10[] = {
        {1280, 800}, {1440, 900}, {1680, 1050}, {1920, 1200}, {2560, 1600}
    };
    static const DesktopProfile kProfiles4x3[] = {
        {1024, 768}, {1280, 960}, {1400, 1050}, {1600, 1200}, {2048, 1536}
    };

    targetW = fbw;
    targetH = fbh;
    if (AspectNear(fbw, fbh, 16, 9)) {
        PickProfileAtLeast(kProfiles16x9, (int)(sizeof(kProfiles16x9) / sizeof(kProfiles16x9[0])), fbw, fbh, targetW, targetH);
    } else if (AspectNear(fbw, fbh, 16, 10)) {
        PickProfileAtLeast(kProfiles16x10, (int)(sizeof(kProfiles16x10) / sizeof(kProfiles16x10[0])), fbw, fbh, targetW, targetH);
    } else if (AspectNear(fbw, fbh, 4, 3)) {
        PickProfileAtLeast(kProfiles4x3, (int)(sizeof(kProfiles4x3) / sizeof(kProfiles4x3[0])), fbw, fbh, targetW, targetH);
    }

}
void AutoCalibrateMouseDesktopSpace() {
    InputGuard guard;
    if (!kos::gfx::IsAvailable()) return;
    const auto& fb=kos::gfx::GetInfo();
    int w,h;SuggestMouseSpace((int)fb.width,(int)fb.height,w,h);
    (void)SetDesktopSpaceLocked(w,h);
}

static void NextSessionLocked(uint32_t uid) {
    // Capture trusted boot calibration once. Each login/logout invalidates
    // pending grants and restores the baseline rather than persisting a change.
    EnsureDesktopSpace();
    if (!g_base_w && !g_base_h) {g_base_w=g_space_w;g_base_h=g_space_h;}
    if (++g_session_epoch==0) ++g_session_epoch;
    g_session_uid=uid;
    if(g_base_w&&g_base_h)(void)SetDesktopSpaceLocked(g_base_w,g_base_h);
}
void BeginMouseSession(uint32_t uid) {InputGuard guard;NextSessionLocked(uid);}
void EndMouseSession() {InputGuard guard;NextSessionLocked(0xffffffffu);}
uint32_t MouseSessionEpoch(uint32_t uid) {
    InputGuard guard;
    return uid!=0xffffffffu&&g_session_uid==uid?g_session_epoch:0;
}
kos_mouse_info_t MouseInfo() {
    InputGuard guard;
    kos_mouse_info_t i{};
    i.size=sizeof(i);i.version=KOS_MOUSE_INFO_VERSION;
    if (auto* mouse=::kos::g_mouse_driver_ptr) {
        i.flags|=KOS_MOUSE_PRESENT;
        if(mouse->IsAbsolute())i.flags|=KOS_MOUSE_ABSOLUTE;
        if(mouse->HasWheel())i.flags|=KOS_MOUSE_WHEEL;
    }
    if (kos::gfx::IsAvailable()) {
        const auto& fb=kos::gfx::GetInfo();
        if(kos_mouse_dims(fb.width,fb.height)){
            EnsureDesktopSpace();
            i.flags|=KOS_MOUSE_GRAPHICS;i.framebuffer_w=fb.width;i.framebuffer_h=fb.height;
            i.logical_w=(uint32_t)g_space_w;i.logical_h=(uint32_t)g_space_h;
            int w,h;SuggestMouseSpace((int)fb.width,(int)fb.height,w,h);
            i.suggested_w=(uint32_t)w;i.suggested_h=(uint32_t)h;
        }
    }
    return i;
}
int32_t ApplyMouseCalibration(uint32_t epoch,kos_mouse_request_t request) {
    InputGuard guard;
    if(!epoch||epoch!=g_session_epoch||g_session_uid!=0)return KOS_SC_E_ACCESS;
    if(!kos_mouse_mutation(request))return KOS_SC_E_ARGUMENT;
    if(!kos::gfx::IsAvailable())return KOS_SC_E_UNAVAILABLE;
    const auto& fb=kos::gfx::GetInfo();
    int w=(int)request.w,h=(int)request.h;
    if(request.op==KOS_MOUSE_AUTO)SuggestMouseSpace((int)fb.width,(int)fb.height,w,h);
    return SetDesktopSpaceLocked(w,h)?KOS_SC_OK:KOS_SC_E_ARGUMENT;
}

bool LoadMouseDesktopSpaceConfig() {
    if (!kos::gfx::IsAvailable() || !kos::fs::g_fs_ptr) return false;

    uint8_t buf[128];
    int32_t n = kos::fs::g_fs_ptr->ReadFile(kMouseCfgPathUpper, buf, sizeof(buf));
    if (n <= 0) {
        n = kos::fs::g_fs_ptr->ReadFile(kMouseCfgPathLower, buf, sizeof(buf));
    }
    if (n <= 0) return false;

    int w = 0;
    int h = 0;
    if (!ParseMouseCfg(buf, (uint32_t)n, w, h)) return false;

    InputGuard guard;
    return SetDesktopSpaceLocked(w,h);
}

bool SaveMouseDesktopSpaceConfig() {
    if (!kos::gfx::IsAvailable() || !kos::fs::g_fs_ptr) return false;

    int w = 0;
    int h = 0;
    GetMouseDesktopSpace(w, h);
    if (w <= 0 || h <= 0) return false;

    char out[64];
    int p = 0;
    auto put = [&](char c) {
        if (p < (int)sizeof(out) - 1) out[p++] = c;
    };
    auto putDec = [&](int v) {
        if (v <= 0) { put('0'); return; }
        char rev[12];
        int ri = 0;
        while (v > 0 && ri < (int)sizeof(rev)) {
            rev[ri++] = (char)('0' + (v % 10));
            v /= 10;
        }
        while (ri > 0) put(rev[--ri]);
    };

    putDec(w);
    put('x');
    putDec(h);
    put('\n');
    out[p] = 0;

    if (kos::fs::g_fs_ptr->WriteFile(kMouseCfgPathUpper, (const uint8_t*)out, (uint32_t)p)) return true;
    return kos::fs::g_fs_ptr->WriteFile(kMouseCfgPathLower, (const uint8_t*)out, (uint32_t)p);
}

}} // namespace
