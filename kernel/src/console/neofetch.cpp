// `hello` / `neofetch`: the KOs logo with the system's details beside it
#include <console/neofetch.hpp>
#include <console/logo.hpp>
#include <console/tty.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <drivers/gpu/virtio_gpu.hpp>
#include <fs/filesystem.hpp>
#include <graphics/framebuffer.hpp>
#include <graphics/terminal.hpp>
#include <kernel/globals.hpp>
#include <lib/stdio.hpp>
#include <memory/heap.hpp>
#include <process/timer.hpp>
#include <services/user_service.hpp>

using namespace kos::common;

namespace kos {
    namespace console {

        namespace {

        constexpr uint8_t kPlain = 0x07, kAccent = 0x0B, kBright = 0x0F;   // grey, light cyan, white
        constexpr uint32_t kLogoCols = 30, kGap = 3;

        struct Line {
            const char* label;    // nullptr: the value alone (title, rule, colours)
            char value[96];
            uint8_t kind;         // see enum below
        };
        enum : uint8_t { kField, kTitle, kRule, kBlank, kColours0, kColours1 };

        struct Info {
            Line lines[20];
            uint32_t count;
            uint32_t width;       // columns left for the text
            uint32_t title_user;  // length of the user's name in the title
        };

        Line& Add(Info& info, const char* label, uint8_t kind = kField) {
            Line& l = info.lines[info.count < 20 ? info.count++ : 19];
            l.label = label;
            l.value[0] = 0;
            l.kind = kind;
            return l;
        }

        uint32_t Length(const char* s) { uint32_t n = 0; while (s && s[n]) ++n; return n; }

        void Copy(char* dst, uint32_t size, const char* src) {
            uint32_t i = 0;
            while (src && src[i] && i + 1 < size) { dst[i] = src[i]; ++i; }
            dst[i] = 0;
        }

        void Append(char* dst, uint32_t size, const char* src) {
            const uint32_t n = Length(dst);
            if (n < size) Copy(dst + n, size - n, src);
        }

        void Cpuid(uint32_t leaf, uint32_t regs[4]) {
            __asm__ __volatile__("cpuid"
                                 : "=a"(regs[0]), "=b"(regs[1]), "=c"(regs[2]), "=d"(regs[3])
                                 : "a"(leaf), "c"(0));
        }

        // The hypervisor's CPUID signature, else the bare machine
        void Host(char* out, uint32_t size) {
            uint32_t r[4];
            Cpuid(1, r);
            if (!(r[2] & (1u << 31))) { Copy(out, size, "PC (no hypervisor)"); return; }
            Cpuid(0x40000000u, r);
            char sig[13];
            ((uint32_t*)sig)[0] = r[1];
            ((uint32_t*)sig)[1] = r[2];
            ((uint32_t*)sig)[2] = r[3];
            sig[12] = 0;
            static const struct { const char* sig; const char* name; } known[] = {
                {"TCGTCGTCGTCG", "QEMU (TCG)"},
                {"KVMKVMKVM",    "QEMU/KVM"},
                {"Microsoft Hv", "Hyper-V"},
                {"VMwareVMware", "VMware"},
                {"VBoxVBoxVBox", "VirtualBox"},
                {"XenVMMXenVMM", "Xen"},
                {"bhyve bhyve ", "bhyve"},
            };
            for (const auto& k : known) {
                uint32_t i = 0;
                while (k.sig[i] && k.sig[i] == sig[i]) ++i;
                if (!k.sig[i] && (i == 12 || !sig[i])) { Copy(out, size, k.name); return; }
            }
            Copy(out, size, "Virtual machine (");
            Append(out, size, sig);
            Append(out, size, ")");
        }

        void Uptime(char* out, uint32_t size) {
            const uint32_t hz = kos::process::PIT::GetFrequency();
            const uint32_t secs = hz ? kos::process::PIT::TickCount() / hz : 0;
            const uint32_t days = secs / 86400, hours = secs / 3600 % 24, mins = secs / 60 % 60;
            out[0] = 0;
            char part[24];
            if (days) {
                kos::sys::snprintf(part, sizeof part, "%u day%s, ", days, days == 1 ? "" : "s");
                Append(out, size, part);
            }
            if (hours) {
                kos::sys::snprintf(part, sizeof part, "%u hour%s, ", hours, hours == 1 ? "" : "s");
                Append(out, size, part);
            }
            if (days || hours || mins)
                kos::sys::snprintf(part, sizeof part, "%u min%s", mins, mins == 1 ? "" : "s");
            else
                kos::sys::snprintf(part, sizeof part, "%u secs", secs);
            Append(out, size, part);
        }

        // Programs in /bin (*.elf)
        int32_t Packages() {
            auto* fs = kos::fs::g_fs_ptr;
            if (!fs) return -1;
            uint32_t count = 0;
            const int32_t n = fs->EnumDir((const int8_t*)"/bin", [](const kos::fs::DirEntry* e, void* ctx) {
                if (e->isDir) return true;
                const uint32_t len = Length((const char*)e->name);
                if (len > 4) {
                    const char* x = (const char*)e->name + len - 4;
                    if (x[0] == '.' && (x[1] | 0x20) == 'e' && (x[2] | 0x20) == 'l' && (x[3] | 0x20) == 'f')
                        ++*static_cast<uint32_t*>(ctx);
                }
                return true;
            }, &count);
            return n < 0 ? -1 : (int32_t)count;
        }

        void Cpu(char* out, uint32_t size) {
            // The brand string (CPUID 0x80000002-4), else the vendor
            uint32_t r[4];
            char text[49];
            text[0] = text[48] = 0;
            Cpuid(0x80000000u, r);
            if (r[0] >= 0x80000004u)
                for (uint32_t i = 0; i < 3; ++i) {
                    Cpuid(0x80000002u + i, r);
                    for (uint32_t k = 0; k < 4; ++k) ((uint32_t*)text)[4 * i + k] = r[k];
                }
            const char* brand = text;
            while (*brand == ' ') ++brand;
            if (!*brand) {
                Cpuid(0, r);
                ((uint32_t*)text)[0] = r[1];
                ((uint32_t*)text)[1] = r[3];
                ((uint32_t*)text)[2] = r[2];
                text[12] = 0;
                brand = text;
            }
            Copy(out, size, *brand ? brand : "unknown");
            // Brands pad with spaces too, at the end
            for (uint32_t n = Length(out); n && out[n - 1] == ' '; --n) out[n - 1] = 0;
            char count[16];
            kos::sys::snprintf(count, sizeof count, " (%u)", kos::arch::x86::smp::OnlineCount());
            Append(out, size, count);
        }

        // The first display controller on the PCI bus, by name where known
        void Gpu(char* out, uint32_t size) {
            uint32_t vendor = 0, device = 0;
            for (uint32_t bus = 0; bus < 8 && !vendor; ++bus)
                for (uint32_t dev = 0; dev < 32 && !vendor; ++dev) {
                    const uint32_t id = kos::sys::pci_cfg_read((uint8_t)bus, (uint8_t)dev, 0, 0);
                    if ((id & 0xFFFF) == 0xFFFF || (id & 0xFFFF) == 0) continue;
                    const uint32_t cls = kos::sys::pci_cfg_read((uint8_t)bus, (uint8_t)dev, 0, 8);
                    if ((cls >> 24) != 0x03) continue;               // display controller
                    vendor = id & 0xFFFF;
                    device = id >> 16;
                }
            static const struct { uint16_t vendor, device; const char* name; } known[] = {
                {0x1234, 0x1111, "QEMU standard VGA"},
                {0x1AF4, 0x1050, "virtio-gpu"},
                {0x1B36, 0x0100, "QXL paravirtual graphics"},
                {0x1013, 0x00B8, "Cirrus Logic GD 5446"},
                {0x15AD, 0x0405, "VMware SVGA II"},
                {0x80EE, 0xBEEF, "VirtualBox Graphics Adapter"},
                {0x1414, 0x5353, "Hyper-V virtual VGA"},
            };
            out[0] = 0;
            for (const auto& k : known)
                if (k.vendor == vendor && k.device == device) Copy(out, size, k.name);
            if (!out[0] && vendor) {
                const char* maker = vendor == 0x8086 ? "Intel" : vendor == 0x10DE ? "NVIDIA"
                                  : vendor == 0x1002 ? "AMD" : "Display controller";
                kos::sys::snprintf(out, size, "%s [%x:%x]", maker, vendor, device);
            }
            if (!out[0]) Copy(out, size, kos::gfx::IsAvailable() ? "Framebuffer" : "VGA text mode");
            using kos::drivers::gpu::virtio_gpu::VirtioGpuDriver;
            if (VirtioGpuDriver::Ready3d()) Append(out, size, " (VirGL 3D)");
        }

        void Memory(char* out, uint32_t size) {
            auto* t = kos::sys::table();
            const uint32_t total = t->get_total_frames ? t->get_total_frames() : 0;
            const uint32_t free = t->get_free_frames ? t->get_free_frames() : 0;
            const uint32_t used = total > free ? total - free : 0;
            kos::sys::snprintf(out, size, "%uMiB / %uMiB", used / 256, total / 256);   // 4 KiB frames
        }

        void Collect(Info& info, uint32_t cols, uint32_t rows) {
            info.count = 0;
            const auto* users = kos::services::GetUserService();
            const char* user = users ? (const char*)users->CurrentUserName() : "user";
            if (!user || !*user) user = "user";

            Line& title = Add(info, nullptr, kTitle);
            Copy(title.value, sizeof title.value, user);
            info.title_user = Length(title.value);
            Append(title.value, sizeof title.value, "@kos");
            Line& rule = Add(info, nullptr, kRule);
            for (uint32_t i = 0; i < Length(title.value) && i + 1 < sizeof rule.value; ++i) rule.value[i] = '-', rule.value[i + 1] = 0;

            Copy(Add(info, "OS").value, sizeof(Line::value), "KOs System i386");
            Host(Add(info, "Host").value, sizeof(Line::value));
            kos::sys::snprintf(Add(info, "Kernel").value, sizeof(Line::value), "kos (built %s)", __DATE__);
            Uptime(Add(info, "Uptime").value, sizeof(Line::value));
            const int32_t packages = Packages();
            if (packages >= 0)
                kos::sys::snprintf(Add(info, "Packages").value, sizeof(Line::value), "%u (/bin)", (uint32_t)packages);
            Copy(Add(info, "Shell").value, sizeof(Line::value), "kos shell");
            const bool desktop = kos::g_display_mode == kos::kernel::DisplayMode::Graphics && kos::gfx::IsAvailable();
            if (kos::gfx::IsAvailable()) {
                const auto& fb = kos::gfx::GetInfo();
                kos::sys::snprintf(Add(info, "Resolution").value, sizeof(Line::value), "%ux%u", fb.width, fb.height);
            }
            if (desktop) Copy(Add(info, "DE").value, sizeof(Line::value), "KOs desktop");
            kos::sys::snprintf(Add(info, "Terminal").value, sizeof(Line::value), "%s (%ux%u)",
                               kos::gfx::Terminal::Current() != kos::gfx::Terminal::kNone ? "kos terminal" : "VGA text",
                               cols, rows);
            Cpu(Add(info, "CPU").value, sizeof(Line::value));
            Gpu(Add(info, "GPU").value, sizeof(Line::value));
            Memory(Add(info, "Memory").value, sizeof(Line::value));
            Add(info, nullptr, kBlank);
            Add(info, nullptr, kColours0);
            Add(info, nullptr, kColours1);
        }

        // Writes at most `room` characters of `s`
        uint32_t Put(const char* s, uint32_t room) {
            uint32_t n = 0;
            for (; s[n] && n < room; ++n) TTY::PutChar((int8_t)s[n]);
            return n;
        }

        void WriteLine(uint32_t index, void* ctx) {
            Info& info = *static_cast<Info*>(ctx);
            if (index >= info.count) return;
            const Line& l = info.lines[index];
            for (uint32_t i = 0; i < kGap; ++i) TTY::PutChar(' ');
            uint32_t room = info.width;
            switch (l.kind) {
            case kTitle:
                TTY::SetAttr(kAccent);
                for (uint32_t i = 0; i < info.title_user && room; ++i, --room) TTY::PutChar((int8_t)l.value[i]);
                TTY::SetAttr(kBright);
                if (room) { TTY::PutChar('@'); --room; }
                TTY::SetAttr(kAccent);
                Put(l.value + info.title_user + 1, room);
                break;
            case kRule:
                TTY::SetAttr(kPlain);
                Put(l.value, room);
                break;
            case kBlank:
                break;
            case kColours0:
            case kColours1:
                // Three full blocks per colour (0xDB: a full cell in both terminals)
                for (uint8_t c = 0; c < 8 && room >= 3; ++c, room -= 3) {
                    TTY::SetAttr((uint8_t)(l.kind == kColours0 ? c : c + 8));
                    for (int k = 0; k < 3; ++k) TTY::PutChar((int8_t)0xDB);
                }
                break;
            default:
                TTY::SetAttr(kAccent);
                room -= Put(l.label, room);
                TTY::SetAttr(kBright);
                if (room) { TTY::PutChar(':'); --room; }
                if (room) { TTY::PutChar(' '); --room; }
                TTY::SetAttr(kPlain);
                Put(l.value, room);
                break;
            }
            TTY::SetAttr(kPlain);
        }

        }  // namespace

        void PrintNeofetch() {
            uint32_t cols = 80, rows = 25;
            if (kos::gfx::Terminal::Current() != kos::gfx::Terminal::kNone)
                kos::gfx::Terminal::GetSize(cols, rows);
            // Narrow terminals get a narrower logo; the text needs ~40 columns
            uint32_t logo = kLogoCols;
            if (cols < logo + kGap + 1 + 40) logo = cols > kGap + 1 + 40 + 16 ? cols - (kGap + 1 + 40) : 16;
            // ~2 KiB: off the shell thread's stack, and one per caller (two
            // terminals may ask at once)
            Info* mem = static_cast<Info*>(kos::memory::Heap::Alloc(sizeof(Info)));
            if (!mem) { TTY::Write("hello: out of memory\n"); return; }
            Info& info = *mem;
            Collect(info, cols, rows);
            const uint32_t used = 1 + logo + kGap;
            // One column spare: writing the last one wraps in some terminals
            info.width = cols > used + 1 ? cols - used - 1 : 0;
            TTY::PutChar('\n');
            PrintLogoBeside(logo, &WriteLine, info.count, &info);
            TTY::PutChar('\n');
            kos::memory::Heap::Free(mem);
        }

    }
}
