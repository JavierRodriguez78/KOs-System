#pragma once
#include <common/types.hpp>

namespace kos::memory::boot_map {
using namespace kos::common;
constexpr uint64_t Limit = 0x100000000ull;
constexpr uint32_t Page = 4096;
constexpr uint32_t MaxBytes = 65536;
constexpr uint32_t MaxEntries = 256;
enum class Status { Missing, Valid, Invalid };
struct Region { uint64_t first, end; uint32_t type; };
inline uint32_t U32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
inline uint64_t U64(const uint8_t* p) { return uint64_t(U32(p)) | uint64_t(U32(p+4)) << 32; }
struct Map {
    Region entries[MaxEntries]{};
    uint32_t count=0;
    bool valid=false;
    void Clear() { count=0; valid=false; }
    bool Add(uint64_t first, uint64_t length, uint32_t type) {
        if (!length) return true;
        if (length > ~uint64_t(0)-first || count==MaxEntries) return false;
        entries[count++]={first,first+length,type};
        return true;
    }
    bool Finish() {
        for (uint32_t i=0;i<count;++i)
            if (entries[i].type==1 && entries[i].first<Limit) return valid=true;
        return false;
    }
    // Multiboot v1 map consists of length-prefixed entries, excluding the
    // length field. No unaligned struct reads or assumed fixed stride.
    Status ParseV1(const uint8_t* data,uint32_t bytes) {
        Clear();
        if (!data || !bytes || bytes>MaxBytes) return Status::Invalid;
        for (uint32_t at=0;at<bytes;) {
            if (bytes-at<4) return Status::Invalid;
            const uint32_t size=U32(data+at);
            if (size<20 || size>bytes-at-4) return Status::Invalid;
            const auto* p=data+at+4;
            if (!Add(U64(p),U64(p+8),U32(p+16))) return Status::Invalid;
            at+=size+4;
        }
        return Finish()?Status::Valid:Status::Invalid;
    }
    // Multiboot2 information block: bounded, aligned tags and exact end tag.
    Status ParseV2(const uint8_t* data,uint32_t bytes) {
        Clear();
        if (!data || bytes<16 || bytes>MaxBytes || (bytes&7u) ||
            U32(data)!=bytes) return Status::Invalid;
        bool seen=false;
        for (uint32_t at=8;at<bytes;) {
            if (bytes-at<8) return Status::Invalid;
            const uint32_t type=U32(data+at), size=U32(data+at+4);
            if (size<8 || size>bytes-at) return Status::Invalid;
            const uint32_t next=(size+7u)&~7u;
            if (next>bytes-at) return Status::Invalid;
            if (type==0) {
                if (size!=8 || at+8!=bytes) return Status::Invalid;
                return !seen?Status::Missing:Finish()?Status::Valid:Status::Invalid;
            }
            if (type==6) {
                if (seen || size<16) return Status::Invalid;
                seen=true;
                const uint32_t stride=U32(data+at+8), version=U32(data+at+12);
                if (version!=0 || stride<24 || (stride&7u) || (size-16)%stride)
                    return Status::Invalid;
                for (uint32_t n=16;n<size;n+=stride) {
                    const auto* p=data+at+n;
                    if (!Add(U64(p),U64(p+8),U32(p+16))) return Status::Invalid;
                }
            } else if (type==3) {
                if (size<16) return Status::Invalid;
                const uint32_t first=U32(data+at+8),end=U32(data+at+12);
                if (end<first || !Add(first,uint64_t(end)-first,2)) return Status::Invalid;
            }
            at+=next;
        }
        return Status::Invalid;
    }
    // Firmware ACPI tables may only be copied from explicitly described
    // ACPI reclaimable/NVS memory. An untyped reserved hole is not RAM,
    // and overlap with any other type denies the entire read.
    bool AcpiRange(uint64_t first,uint64_t size) const {
        if (!valid || !size || first>=Limit || size>Limit-first) return false;
        const uint64_t end=first+size;
        bool covered=false;
        for (uint32_t i=0;i<count;++i) {
            const auto& r=entries[i];
            if (r.first>=end || first>=r.end) continue;
            if (r.type!=3 && r.type!=4) return false;
            if (r.first<=first && end<=r.end) covered=true;
        }
        return covered;
    }
    // Conservative physical conflict test. Overlap with any RAM entry
    // (even if also reserved) must prevent treating a range as MMIO.
    bool RamOverlap(uint64_t first,uint64_t size) const {
        if (!valid || !size || first>=Limit || size>Limit-first) return true;
        const uint64_t end=first+size;
        for (uint32_t i=0;i<count;++i) {
            const auto& r=entries[i];
            if (r.type==1 && r.first<end && first<r.end) return true;
        }
        return false;
    }
};
inline void Paint(uint32_t* words,uint32_t cap,uint64_t first,uint64_t end,bool allow) {
    const uint64_t ceiling=uint64_t(cap)*Page;
    if (first>=ceiling || end<=first) return;
    if (end>ceiling) end=ceiling;
    uint32_t lo=uint32_t((first+(allow?Page-1:0))>>12);
    uint32_t hi=uint32_t((end+(allow?0:Page-1))>>12);
    if (hi>cap) hi=cap;
    for (uint32_t f=lo;f<hi;++f) {
        const uint32_t bit=1u<<(f&31u);
        if (allow) words[f>>5]|=bit; else words[f>>5]&=~bit;
    }
}
inline void Eligibility(const Map& map,uint32_t* words,uint32_t cap) {
    for (uint32_t w=0;w<(cap+31u)/32u;++w) words[w]=0;
    if (!map.valid) return;
    // Available complete frames only; any other descriptor wins even when
    // records are unordered or overlap. Gaps remain permanently reserved.
    for (uint32_t i=0;i<map.count;++i) {
        const auto& r=map.entries[i];
        if (r.type==1) Paint(words,cap,r.first,r.end,true);
    }
    for (uint32_t i=0;i<map.count;++i) {
        const auto& r=map.entries[i];
        if (r.type!=1) Paint(words,cap,r.first,r.end,false);
    }
}
}
