#pragma once
#include <common/types.hpp>
#include <drivers/gpu/native_pci_bridge.hpp>

namespace kos::drivers::gpu::native_root {
using namespace kos::common;

// Bounded ACPI _CRS resource-template decoder (not AML, not discovery).
// An independently identified root bridge is still required. This is only
// candidate address-translation evidence, never verified allocation authority.
constexpr uint32_t MaxTemplate = 4096;
constexpr unsigned MaxDescriptors = 128, MaxWindows = 32;
constexpr uint64_t MaxAddress = ~uint64_t(0);
enum class State : uint8_t { Unavailable, Invalid, Incomplete, Ambiguous, Declared };
enum class Match : uint8_t { Unknown, WrongRoot, BadRange, Outside, AttributeMismatch, AboveLimit, RouteDenied, Candidate };
struct Span { uint64_t first, last; };  // inclusive
struct Identity { uint16_t segment; uint8_t root_bus; };
struct Window { Span bus, cpu; bool prefetchable, writable; };
inline bool Overlaps(Span a, Span b) { return a.first <= b.last && b.first <= a.last; }
inline bool Contains(Span a, Span b) { return a.first <= b.first && a.last >= b.last; }

struct Evidence {
    State state=State::Unavailable;
    Identity root{};
    bool has_buses=false;
    uint8_t first_bus=0,last_bus=0;
    unsigned count=0;
    Window windows[MaxWindows]{};

    Match Translate(Identity expected, uint8_t requester_bus, uint64_t first,
                    uint64_t size, bool prefetchable, bool write,
                    uint64_t cpu_limit, Span& output) const {
        output={};
        if(!first || !size || first>MaxAddress-(size-1)) return Match::BadRange;
        if(state!=State::Declared || !has_buses || count>MaxWindows) return Match::Unknown;
        if(expected.segment!=root.segment || expected.root_bus!=root.root_bus ||
           requester_bus<first_bus || requester_bus>last_bus) return Match::WrongRoot;
        const Span wanted{first,first+size-1};
        const Window* w=nullptr;
        for(unsigned i=0;i<count;++i) {
            if(!Overlaps(windows[i].bus,wanted)) continue;
            // Do not stitch adjacent apertures or cross a hole.
            if(!Contains(windows[i].bus,wanted) || w) return Match::Outside;
            w=&windows[i];
        }
        if(!w) return Match::Outside;
        if(prefetchable!=w->prefetchable || (write&&!w->writable)) return Match::AttributeMismatch;
        // The entire window was checked at decode; recheck candidate arithmetic.
        if(w->cpu.first>w->cpu.last || w->bus.first>w->bus.last ||
           w->cpu.last-w->cpu.first!=w->bus.last-w->bus.first) return Match::Unknown;
        const Span candidate{w->cpu.first+(wanted.first-w->bus.first),
                             w->cpu.first+(wanted.last-w->bus.first)};
        if(candidate.last>cpu_limit) return Match::AboveLimit;
        output=candidate;
        return Match::Candidate;
    }
};

inline uint64_t Value(const uint8_t* p,unsigned width) {
    uint64_t out=0;
    for(unsigned i=0;i<width;++i) out|=uint64_t(p[i])<<(8*i);
    return out;
}
inline Evidence Invalid() { Evidence e{};e.state=State::Invalid;return e; }

// Implements only positive-decode, min/max-fixed Word/DWord/QWord address
// descriptors with zero granularity, exact length and no ResourceSource.
// Unsupported descriptors make the entire template incomplete. Legacy
// descriptors' producer/consumer bit cannot prove forwarding; even a
// complete template needs independent provenance and exclusivity checks.
inline Evidence Decode(const uint8_t* bytes,uint32_t length,Identity root) {
    Evidence e{};e.root=root;
    if(!bytes && !length) return e;
    if(!bytes || length<2 || length>MaxTemplate) return Invalid();
    bool incomplete=false, ambiguous=false;
    unsigned descriptors=0;
    for(uint32_t pos=0;pos<length;) {
        if(++descriptors>MaxDescriptors) { e.state=State::Incomplete;return e; }
        const uint8_t tag=bytes[pos++];
        if(tag==0x79) { // small EndTag, one checksum byte (zero = not supplied)
            if(pos!=length-1) return Invalid();
            if(bytes[pos]) {
                uint8_t sum=0;
                for(uint32_t i=0;i<length;++i) sum=uint8_t(sum+bytes[i]);
                if(sum) return Invalid();
            }
            e.state=ambiguous?State::Ambiguous:incomplete||!e.has_buses?State::Incomplete:State::Declared;
            return e;
        }
        uint32_t n=tag&7;
        if(tag&0x80) {
            if(length-pos<2) return Invalid();
            n=uint32_t(bytes[pos])|(uint32_t(bytes[pos+1])<<8);
            pos+=2;
        }
        if(n>length-pos) return Invalid();
        const uint8_t* d=bytes+pos;
        pos+=n;
        if(!(tag&0x80) && (tag>>3)==15) return Invalid(); // malformed EndTag
        const unsigned width=tag==0x88?2:tag==0x87?4:tag==0x8a?8:0;
        if(!width) {incomplete=true;continue;} // e.g. extended attrs, fixed-memory consumers, dependent choices
        if(n<3+5*width) return Invalid();
        if(n!=3+5*width) {incomplete=true;continue;} // optional resource source not evaluated
        const uint8_t type=d[0],general=d[1],flags=d[2];
        if(general&0xf0) return Invalid();
        if(general!=0x0c) {incomplete=true;continue;}
        const uint64_t gran=Value(d+3,width), first=Value(d+3+width,width),
                       last=Value(d+3+2*width,width), offset=Value(d+3+3*width,width),
                       size=Value(d+3+4*width,width);
        if(first>last || !size || last-first!=size-1 || (gran&(gran+1))) return Invalid();
        if(gran) {incomplete=true;continue;}
        if(type==2) {
            if(flags || offset || last>255 || first!=root.root_bus) {incomplete=true;continue;}
            if(e.has_buses) {ambiguous=true;continue;}
            e.has_buses=true;e.first_bus=uint8_t(first);e.last_bus=uint8_t(last);
        } else if(type==1) {
            // Only ordinary port-I/O space; I/O-to-memory, sparse, and
            // translated ranges may alias MMIO and cannot be ignored.
            if((flags&0xfc) || !(flags&3) || offset || last>0xffff) incomplete=true;
        } else if(type==0) {
            if(flags&0xc0) return Invalid();
            if(flags&0x38) {incomplete=true;continue;} // nonordinary/translated to I/O
            // Support only nonnegative offsets representable at the descriptor
            // width; negative/ambiguous offsets and wrap are never guessed.
            const uint64_t width_limit=width==8?MaxAddress:(uint64_t(1)<<(width*8))-1;
            if(offset>(width_limit>>1) || last>width_limit-offset) {incomplete=true;continue;}
            Window w{{first,last},{first+offset,last+offset},(flags&6)!=0,(flags&1)!=0};
            for(unsigned i=0;i<e.count;++i)
                if(Overlaps(w.bus,e.windows[i].bus)||Overlaps(w.cpu,e.windows[i].cpu)) ambiguous=true;
            if(e.count==MaxWindows) {incomplete=true;continue;}
            e.windows[e.count++]=w;
        } else incomplete=true;
    }
    return Invalid(); // mandatory terminal EndTag missing
}

// Compose with the existing conventional segment-zero, bus-zero topology.
// Its i386 forwarding check also refuses bus addresses above 4 GiB. Both
// the full downstream range and the full translated primary range must fit;
// a positive result is still a candidate, not an exclusive BAR resource.
inline Match TranslateRouted(const Evidence& evidence,
                             const native_pci::BridgeTable& bridges,
                             Identity expected,uint8_t requester_bus,
                             uint64_t first,uint64_t size,bool prefetchable,
                             bool write,uint64_t cpu_limit,Span& output) {
    output={};
    if(expected.segment || expected.root_bus) return Match::WrongRoot;
    const auto f=bridges.Forward(requester_bus,first,size,prefetchable);
    if(f==native_pci::ForwardState::BadRange) return Match::BadRange;
    if(f==native_pci::ForwardState::Above4G) return Match::AboveLimit;
    if(f!=native_pci::ForwardState::Covered &&
       !(requester_bus==0 && f==native_pci::ForwardState::RootUnverified))
        return Match::RouteDenied;
    return evidence.Translate(expected,requester_bus,first,size,prefetchable,write,cpu_limit,output);
}
}
