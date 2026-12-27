#pragma once

namespace kos::lib::system_bin {
    enum class Capability { None, RootTcpDiagnostic, TraceDiagnostic, ForegroundConsole, ProjectCompiler, RunUserDemo, PrivateExec, ProcessControl, CpuTelemetry, CpuLoad, CpuAdmin, GpuInventory, GpuCompute, Ipinfo, CursorAdmin, MouseAdmin, AccountAdmin, SessionControl };
    enum class Image { HelloUser, Portcheck, Traceroute, Browser, KCurses, Help, KccUser, RunKcc, Ps, Threads, Kill, Suspend, Resume, Sleep, Yield, Netstats, Rxsnap, Cpustat, Cpuload, Cpumodel, Cpuquota, Cpuadapt, Gpuinfo, Gputri, Gpuscene, Gpucompute, Ipinfo, Gfxinfo, Logo, LogoWindow, Gfxinit, Gfxclear, Cursor, Mousedbg, Mousespace, HdaInfo, HdaTone, Pipes, Mkpipe, Rmpipe, Mqueues, Mkmq, Rmmq, Mqsend, Mqrecv, Whoami, Adduser, Passwd, Su, Logout };
    enum class Format { Elf32I386 };

    struct Entry {
        const char* name;
        const char* path;
        const char* alias;
        const char* alias2;
        unsigned version;
        Capability capability;
        Image image;
        Format format;
        bool enabled;
    };

#ifdef KOS_USER_PORTCHECK
    constexpr bool PortcheckEnabled = true;
#else
    constexpr bool PortcheckEnabled = false;
#endif

    constexpr bool AlwaysEnabled = true;

    constexpr Entry Manifest[] = {
#define KOS_SYSTEM_BIN(name, path, alias, alias2, version, capability, image, enabled) \
        {name, path, alias, alias2, version, Capability::capability, Image::image, Format::Elf32I386, enabled},
#include <lib/system_bin_manifest.inc>
#undef KOS_SYSTEM_BIN
    };
    constexpr unsigned Count = sizeof(Manifest) / sizeof(Manifest[0]);

    constexpr char Lower(char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; }
    constexpr bool Equal(const char* a, const char* b) {
        if (!a || !b) return false;
        while (*a && *b) if (Lower(*a++) != Lower(*b++)) return false;
        return !*a && !*b;
    }
    constexpr bool ValidCommand(const char* name) {
        if (!name || !*name) return false;
        unsigned n = 0;
        for (; *name; ++name, ++n) {
            if (n >= 48 || !((*name >= 'a' && *name <= 'z') ||
                (*name >= '0' && *name <= '9') || *name == '-' || *name == '_')) return false;
        }
        return true;
    }
    constexpr bool ValidPath(const char* path, const char* name) {
        const char* prefix = "/bin/";
        if (!path || !name) return false;
        while (*prefix) if (*path++ != *prefix++) return false;
        while (*name) if (*path++ != *name++) return false;
        return Equal(path, ".uelf");
    }
    constexpr bool MatchesName(const Entry& e, const char* name) {
        return Equal(e.name, name) || (e.alias && *e.alias && Equal(e.alias, name)) ||
            (e.alias2 && *e.alias2 && Equal(e.alias2, name));
    }
    constexpr bool ValidManifest(const Entry* entries, unsigned count) {
        for (unsigned i = 0; i < count; ++i) {
            const auto& e = entries[i];
            if (((e.capability == Capability::RootTcpDiagnostic) != (e.image == Image::Portcheck)) ||
                (e.capability == Capability::RootTcpDiagnostic && !Equal(e.name, "portcheck")) ||
                (e.capability == Capability::RunUserDemo && e.image != Image::HelloUser) ||
                ((e.capability == Capability::PrivateExec) != (e.image == Image::RunKcc)) ||
                ((e.capability == Capability::CpuTelemetry) != (e.image == Image::Cpustat)) ||
                ((e.capability == Capability::CpuLoad) != (e.image == Image::Cpuload)) ||
                ((e.capability == Capability::CpuAdmin) != (e.image == Image::Cpuquota || e.image == Image::Cpuadapt)) ||
                ((e.capability == Capability::GpuInventory) != (e.image == Image::Gpuinfo)) ||
                ((e.capability == Capability::GpuCompute) != (e.image == Image::Gpucompute)) ||
                ((e.capability == Capability::Ipinfo) != (e.image == Image::Ipinfo)) ||
                (e.capability == Capability::Ipinfo && !Equal(e.name, "ipinfo")) ||
                ((e.capability == Capability::CursorAdmin) != (e.image == Image::Cursor)) ||
                ((e.capability == Capability::SessionControl) != (e.image == Image::Su || e.image == Image::Logout)) ||
                (e.capability == Capability::SessionControl && !Equal(e.name, e.image == Image::Su ? "su" : "logout")) ||
                ((e.capability == Capability::AccountAdmin) != (e.image == Image::Adduser || e.image == Image::Passwd)) ||
                ((e.capability == Capability::MouseAdmin) != (e.image == Image::Mousespace)) ||
                (e.capability == Capability::MouseAdmin && !Equal(e.name, "mousespace")) ||
                ((e.capability == Capability::ProcessControl) !=
                 (e.image == Image::Kill || e.image == Image::Suspend || e.image == Image::Resume)) ||
                (e.capability == Capability::ProcessControl &&
                 !Equal(e.name, e.image == Image::Kill ? "kill" : e.image == Image::Suspend ? "suspend" : "resume")))
                return false;
            if (!ValidCommand(e.name) || !ValidPath(e.path, e.name) ||
                !e.alias || (*e.alias && (!ValidCommand(e.alias) || Equal(e.name, e.alias))) ||
                !e.alias2 || (*e.alias2 && (!ValidCommand(e.alias2) || Equal(e.name, e.alias2) || Equal(e.alias, e.alias2))) ||
                !e.version || e.format != Format::Elf32I386) return false;
            for (unsigned j = 0; j < i; ++j) {
                const auto& old = entries[j];
                if (MatchesName(old, e.name) || (*e.alias && MatchesName(old, e.alias)) ||
                    (*e.alias2 && MatchesName(old, e.alias2)) || Equal(old.path, e.path)) return false;
            }
        }
        return true;
    }
    static_assert(ValidManifest(Manifest, Count), "Ambiguous or invalid system /bin manifest");

    enum class Match { Missing, Found, Ambiguous };
    struct Resolution { Match match; const Entry* entry; };

    // The path input has already been normalized by the launcher. Bare command
    // names and exact absolute paths use distinct namespaces, not basenames.
    constexpr Resolution Resolve(const Entry* entries, unsigned count, const char* query, bool path) {
        const Entry* found = nullptr;
        for (unsigned i = 0; i < count; ++i) {
            const auto& e = entries[i];
            if (!(path ? Equal(e.path, query) : MatchesName(e, query))) continue;
            if (found) return {Match::Ambiguous, nullptr};
            found = &e;
        }
        return found ? Resolution{Match::Found, found} : Resolution{Match::Missing, nullptr};
    }
    constexpr Resolution Resolve(const char* query, bool path) {
        return Resolve(Manifest, Count, query, path);
    }
    constexpr bool Elf32I386(const unsigned char* bytes, unsigned size) {
        return bytes && size >= 52 && bytes[0] == 0x7f && bytes[1] == 'E' &&
            bytes[2] == 'L' && bytes[3] == 'F' && bytes[4] == 1 && bytes[5] == 1 &&
            bytes[6] == 1 && bytes[16] == 2 && bytes[17] == 0 &&
            bytes[18] == 3 && bytes[19] == 0;
    }
    inline bool TrustedBytes(const unsigned char* bytes, unsigned size,
                             const unsigned char* trusted, unsigned trustedSize) {
        if (size != trustedSize || !trusted || !Elf32I386(bytes, size)) return false;
        for (unsigned i = 0; i < size; ++i) if (bytes[i] != trusted[i]) return false;
        return true;
    }
}
