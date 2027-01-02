#pragma once
#include <drivers/gpu/native_pci.hpp>

namespace kos::drivers::gpu::native_pci {

// Conventional PCI-to-PCI bridge forwarding evidence. These are bus address
// windows, never an exclusive BAR allocation or CPU physical translation.
// There is deliberately no conversion to a verified Resource.
enum class WindowState : uint8_t { Disabled, Declared, Invalid };
struct BridgeWindow {
    WindowState state;
    uint64_t first, last; // inclusive, no wrap-around length
};

inline BridgeWindow DecodeBridgeMemory(uint32_t raw) {
    if (raw & 0x000f000fu) return {WindowState::Invalid,0,0};
    const uint64_t first=uint64_t(raw&0xfff0u)<<16;
    const uint64_t last=uint64_t(raw&0xfff00000u)|0xfffffu;
    if (first>last) return {};
    return {WindowState::Declared,first,last};
}

inline BridgeWindow DecodeBridgePrefetch(uint32_t raw,uint32_t base_hi,uint32_t limit_hi) {
    const unsigned base_type=raw&15u, limit_type=(raw>>16)&15u;
    if (base_type!=limit_type || base_type>1) return {WindowState::Invalid,0,0};
    uint64_t first=uint64_t(raw&0xfff0u)<<16;
    uint64_t last=uint64_t(raw&0xfff00000u)|0xfffffu;
    if (base_type==1) {
        first|=uint64_t(base_hi)<<32;
        last|=uint64_t(limit_hi)<<32;
    }
    if (first>last) return {};
    return {WindowState::Declared,first,last};
}

// Conventional type-1 BAR0/BAR1 and expansion ROM at 0x38, not
// forwarding windows. No extent probing or writes are permitted.
struct BridgeResources {
    bool stable=false;
    Bar bars[2]{};
    Rom rom{};
};
inline BridgeResources DecodeBridgeResources(uint32_t lo,uint32_t hi,uint32_t rom) {
    const uint32_t raw[6]={lo,hi,0,0,0,0};
    Bar decoded[6]{};DecodeBars(raw,decoded);
    // A 64-bit BAR in the last slot would consume the bus-number
    // register, not a BAR. Never decode or use that register as its high half.
    if(decoded[1].kind==BarKind::Mem64)decoded[1]={BarKind::Invalid,0,false};
    BridgeResources r{};r.stable=true;r.bars[0]=decoded[0];r.bars[1]=decoded[1];
    r.rom=DecodeRom(rom);return r;
}

struct Bridge {
    uint8_t bus, slot, function, secondary, subordinate;
    bool memory_enabled;
    BridgeWindow memory, prefetch;
    BridgeResources resources{};
};

// Identity observed while classifying a non-type-0 function. This binds
// the later type-1 capture to the same BDF rather than a count of headers.
struct OtherHeaderIdentity {
    uint32_t id=0;
    uint8_t bus=0,slot=0,function=0,header=0;
};

template<class Read32>
bool CaptureBridge(Read32 read,uint8_t bus,uint8_t slot,uint8_t fn,Bridge& out,
                   const OtherHeaderIdentity* expected=nullptr) {
    out={};
    if (slot>=32 || fn>=8) return false;
    if (expected && (expected->bus!=bus || expected->slot!=slot ||
                     expected->function!=fn || (expected->header&0x7fu)!=1u))
        return false;
    const uint32_t id=read(0);
    if (!(id&0xffffu) || (id&0xffffu)==0xffffu) return false;
    const uint32_t cls=read(8), header=read(0x0c);
    if(expected && (id!=expected->id || uint8_t(header>>16)!=expected->header))
        return false;
    // Only positive-decode PCI/PCIe bridges; subtractive forwarding,
    // host bridges, CardBus and other headers need different authority.
    if ((cls>>8)!=0x060400u || ((header>>16)&0x7fu)!=1u) return false;
    const uint32_t buses=read(0x18), command=read(4), control=read(0x3c);
    if (buses==0xffffffffu || command==0xffffffffu || control==0xffffffffu ||
        (control&0x00400000u)) return false; // secondary bus in reset
    const uint8_t primary=uint8_t(buses), secondary=uint8_t(buses>>8),
                  subordinate=uint8_t(buses>>16);
    if (primary!=bus || secondary<=primary || subordinate<secondary) return false;
    const uint32_t memory=read(0x20), prefetch=read(0x24);
    const auto mem=DecodeBridgeMemory(memory);
    const bool wide=(prefetch&15u)==1u && ((prefetch>>16)&15u)==1u;
    const uint32_t base_hi=wide?read(0x28):0, limit_hi=wide?read(0x2c):0;
    const auto pref=DecodeBridgePrefetch(prefetch,base_hi,limit_hi);
    if (mem.state==WindowState::Invalid || pref.state==WindowState::Invalid) return false;
    const uint32_t bar0=read(0x10),bar1=read(0x14),rom=read(0x38);
    const bool resources_stable=read(0x10)==bar0 && read(0x14)==bar1 && read(0x38)==rom;
    // Refuse inconsistent topology/identity snapshots; this is not a live reservation.
    if (read(0)!=id || read(8)!=cls || ((read(0x0c)^header)&0x00ff0000u) ||
        read(0x18)!=buses || read(4)!=command ||
        read(0x3c)!=control || read(0x20)!=memory || read(0x24)!=prefetch ||
        (wide && (read(0x28)!=base_hi || read(0x2c)!=limit_hi))) return false;
    out={bus,slot,fn,secondary,subordinate,(command&2u)!=0,mem,pref};
    if(resources_stable)out.resources=DecodeBridgeResources(bar0,bar1,rom);
    return true;
}

constexpr unsigned BridgeLimit=64;
enum class RouteState : uint8_t { RootUnverified, Routed, MissingParent, Ambiguous, Incomplete };
enum class ForwardState : uint8_t {
    Unknown, RootUnverified, Covered, Disabled, OutsideWindow, ConflictingWindow, BadRange, Above4G
};

struct BridgeRoute {
    RouteState state;
    uint8_t depth;
    uint8_t indices[BridgeLimit];
};

struct BridgeTable {
    Bridge entries[BridgeLimit]{};
    unsigned count=0;
    bool incomplete=false;
    constexpr BridgeTable() {}
    void Add(const Bridge& b) {
        if (count>=BridgeLimit || b.slot>=32 || b.function>=8 ||
            b.secondary<=b.bus || b.subordinate<b.secondary ||
            b.memory.state==WindowState::Invalid || b.prefetch.state==WindowState::Invalid) {
            incomplete=true;return;
        }
        entries[count++]=b;
    }
    void Reject(){incomplete=true;}

    int Parent(uint8_t bus) const {
        int result=-1;
        for (unsigned i=0;i<count;++i) {
            if (entries[i].secondary!=bus) continue;
            if (result>=0) return -2;
            result=int(i);
        }
        return result;
    }

    BridgeRoute Trace(uint8_t bus) const {
        BridgeRoute r{};
        r.state=RouteState::RootUnverified;
        uint8_t farthest=bus;
        while(bus) {
            if(r.depth>=BridgeLimit) {r.state=RouteState::Ambiguous;return r;}
            const int parent=Parent(bus);
            if(parent<0) {
                r.state=parent==-2?RouteState::Ambiguous:RouteState::MissingParent;
                return r;
            }
            const auto& b=entries[parent];
            if(b.bus>=bus || b.subordinate<farthest) {
                r.state=RouteState::Ambiguous;return r;
            }
            r.indices[r.depth++]=uint8_t(parent);
            farthest=b.subordinate;bus=b.bus;
        }
        if(r.depth) r.state=RouteState::Routed;
        return r;
    }

    bool IsAncestor(unsigned ancestor,unsigned child) const {
        const auto route=Trace(entries[child].bus);
        if(route.state!=RouteState::Routed) return false;
        for(unsigned i=0;i<route.depth;++i) if(route.indices[i]==ancestor) return true;
        return false;
    }

    RouteState Topology() const {
        if(incomplete || count>BridgeLimit) return RouteState::Incomplete;
        for(unsigned i=0;i<count;++i) {
            const auto& a=entries[i];
            if(Parent(a.secondary)==-2) return RouteState::Ambiguous;
            const auto parent=Trace(a.bus);
            if(parent.state==RouteState::MissingParent || parent.state==RouteState::Ambiguous)
                return parent.state;
            if(parent.depth && entries[parent.indices[0]].subordinate<a.subordinate)
                return RouteState::Ambiguous;
            for(unsigned j=i+1;j<count;++j) {
                const auto& b=entries[j];
                if(a.bus==b.bus && a.slot==b.slot && a.function==b.function)
                    return RouteState::Ambiguous;
                if(a.secondary<=b.subordinate && b.secondary<=a.subordinate &&
                    !IsAncestor(i,j) && !IsAncestor(j,i)) return RouteState::Ambiguous;
            }
        }
        return RouteState::RootUnverified;
    }

    BridgeRoute Route(uint8_t bus) const {
        const auto state=Topology();
        if(state!=RouteState::RootUnverified) {
            BridgeRoute failure{};failure.state=state;return failure;
        }
        return Trace(bus);
    }

    ForwardState Forward(uint8_t bus,uint64_t first,uint64_t size,bool prefetchable) const {
        if(!first || !size || first>~uint64_t(0)-(size-1)) return ForwardState::BadRange;
        const uint64_t last=first+size-1;
        if(last>0xffffffffull) return ForwardState::Above4G;
        const auto route=Route(bus);
        if(route.state!=RouteState::Routed && route.state!=RouteState::RootUnverified)
            return ForwardState::Unknown;
        const auto intersects=[&](const BridgeWindow& w) {
            return w.state==WindowState::Declared && first<=w.last && w.first<=last;
        };
        for(unsigned i=0;i<route.depth;++i) {
            const auto& b=entries[route.indices[i]];
            const auto& window=prefetchable?b.prefetch:b.memory;
            // Do not infer use of the other window or legacy/subtractive decode.
            if(!b.memory_enabled || window.state==WindowState::Disabled)
                return ForwardState::Disabled;
            if(window.state!=WindowState::Declared) return ForwardState::Unknown;
            if(first<window.first || last>window.last) return ForwardState::OutsideWindow;
            // Do not assume precedence if two independently programmed
            // memory windows on the same bridge both claim the interval.
            const auto& other=prefetchable?b.memory:b.prefetch;
            if(intersects(other))return ForwardState::ConflictingWindow;
        }
        // A non-path bridge that advertises an overlapping active window
        // is contradictory forwarding evidence, even on a different bus.
        // For bus zero every bridge is off path; a root endpoint is not
        // exempt. This is NOT a global endpoint BAR/resource alias check.
        for(unsigned j=0;j<count;++j) {
            bool on_path=false;
            for(unsigned i=0;i<route.depth;++i) if(route.indices[i]==j) on_path=true;
            const auto& b=entries[j];
            if(on_path || !b.memory_enabled) continue;
            const BridgeWindow windows[]={b.memory,b.prefetch};
            for(const auto& w:windows)
                if(intersects(w))return ForwardState::ConflictingWindow;
        }
        return route.state==RouteState::RootUnverified?ForwardState::RootUnverified:ForwardState::Covered;
    }
};

inline const char* RouteDescription(RouteState s) {
    switch(s) {
        case RouteState::RootUnverified:return "root-unverified";
        case RouteState::Routed:return "routed";
        case RouteState::MissingParent:return "missing-parent";
        case RouteState::Ambiguous:return "ambiguous";
        case RouteState::Incomplete:return "incomplete";
    }
    return "incomplete";
}
inline const char* ForwardDescription(ForwardState s) {
    switch(s) {
        case ForwardState::Unknown:return "unknown";
        case ForwardState::RootUnverified:return "root-unverified";
        case ForwardState::Covered:return "covered";
        case ForwardState::Disabled:return "disabled";
        case ForwardState::OutsideWindow:return "outside";
        case ForwardState::ConflictingWindow:return "conflicting-window";
        case ForwardState::BadRange:return "bad-range";
        case ForwardState::Above4G:return "above4G";
    }
    return "unknown";
}
}
