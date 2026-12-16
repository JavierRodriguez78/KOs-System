#include <fs/vfat_name.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace kos::fs::vfat;

static void Slot(uint8_t* e, const uint16_t* name, unsigned n, unsigned ordinal, unsigned total, uint8_t sum) {
    std::memset(e,0,32);
    e[0] = ordinal | (ordinal == total ? 0x40 : 0);
    e[11] = 15; e[13] = sum;
    for (unsigned j = 0; j < 13; ++j) {
        unsigned i = (ordinal-1)*13+j;
        unsigned c = i<n ? name[i] : i==n ? 0 : 0xffff;
        e[UnitOffsets[j]] = c & 255;
        e[UnitOffsets[j]+1] = c >> 8;
    }
}

int main() {
    uint8_t alias[32]{};
    std::memcpy(alias,"EDICIO~1TXT",11);
    uint8_t e[32], e2[32];
    int8_t output[MaxNameBytes+1];
    const uint16_t name[] = {'T','e','x','t','o',' ','d','e',' ','e','d','i','c','i',0xf3,'n',' ',0xd83c,0xdf0a,'.','t','x','t'};
    const unsigned n = sizeof(name)/sizeof(name[0]);
    const uint8_t sum = Checksum(alias);
    Slot(e,name,n,2,2,sum);
    Slot(e2,name,n,1,2,sum);
    LongName l;
    l.Add(e);
    assert(!l.Decode(alias,output));
    l.Add(e2);
    assert(l.Decode(alias,output));
    assert(std::strcmp(output,"Texto de edición 🌊.txt") == 0);
    const char* upper = "TEXTO DE EDICIÓN 🌊.TXT";
    assert(Equal(output,upper,std::strlen(upper)));
    alias[0] = 'A';
    assert(!l.Decode(alias,output));
    alias[0] = 'E';
    l.Reset(); l.Add(e2); assert(!l.Decode(alias,output));
    l.Add(e); l.Reset(); l.Add(e2); assert(!l.Decode(alias,output));
    e2[12] = 1; l.Add(e); l.Add(e2); assert(!l.Decode(alias,output)); e2[12]=0;
    e2[26] = 1; l.Add(e); l.Add(e2); assert(!l.Decode(alias,output)); e2[26]=0;
    e[UnitOffsets[12]] = 42; l.Add(e); l.Add(e2); assert(!l.Decode(alias,output));
    Slot(e,name,n,2,2,sum);
    e[UnitOffsets[4]] = 'a'; e[UnitOffsets[4]+1] = 0;
    l.Add(e); l.Add(e2); assert(!l.Decode(alias,output));  // isolated low surrogate
    uint16_t big[256];
    for (auto& c:big) c = 0x0800;
    auto build = [&](unsigned len, unsigned total) {
        l.Reset();
        for (unsigned s=total; s; --s) { Slot(e,big,len,s,total,sum); l.Add(e); }
        return l.Decode(alias,output);
    };
    assert(build(255,20));
    assert(std::strlen(output) == MaxNameBytes && ValidateComponent(output,MaxNameBytes));
    assert(!build(256,20));
    assert(build(13,1));  // full slot with no NUL/padding
    assert(!build(13,2)); // redundant slot
    assert(!ValidateComponent("foo.",4));
    assert(!ValidateComponent("foo ",4));
    assert(!ValidateComponent("foo/bar",7));
    assert(!ValidateComponent("\xc0\xaf",2));
    assert(!ValidateComponent("\xed\xa0\x80",3));
    assert(!ValidateComponent("\xf4\x90\x80\x80",4));
    uint16_t encoded[MaxUnits];
    unsigned count = 0;
    const char* titled = "Edición 🌊.txt";
    assert(Encode(titled,std::strlen(titled),encoded,count));
    assert(count == 14 && encoded[8] == 0xd83c && encoded[9] == 0xdf0a);
    uint8_t shortName[11]; bool lfn;
    auto taken = [](const char* shortAlias) { return std::strcmp(shortAlias,"EDICI_~1.TXT")==0; };
    const char* accented = "Edición nueva.txt";
    assert(MakeAlias(accented,std::strlen(accented),taken,shortName,lfn) && lfn);
    char outAlias[13]; FormatAlias(shortName,outAlias);
    assert(std::strcmp(outAlias,"EDICI_~2.TXT")==0);
    assert(MakeAlias("README.TXT",10,taken,shortName,lfn) && !lfn);
    assert(MakeAlias("R&D-2026.TXT",12,taken,shortName,lfn) && !lfn);
    assert(MakeAlias("readme.txt",10,taken,shortName,lfn) && lfn);
    assert(!MakeAlias("COM1.txt",8,taken,shortName,lfn));
    assert(!MakeAlias("LPT².log",9,taken,shortName,lfn));
    assert(!MakeAlias("foo\xf0\x80\x80\x80",7,taken,shortName,lfn));
    NamePlan plan;
    // The first generated alias is blocked only by an existing long name;
    // the second only by a short alias. Neither candidate may be reused.
    auto occupied = [](const char* n, unsigned len) {
        return Equal("EDICI_~1.TXT",n,len) || Equal("EDICI_~2.TXT",n,len) ||
               Equal("Edición anterior.txt",n,len)
            ? NameAvailability::Occupied : NameAvailability::Free;
    };
    assert(PlanNewName(accented,std::strlen(accented),occupied,plan) == NamePlanStatus::Ready);
    FormatAlias(plan.alias,outAlias);
    assert(plan.needsLfn && std::strcmp(outAlias,"EDICI_~3.TXT") == 0);
    const char* sameName = "EDICIÓN ANTERIOR.TXT";
    assert(PlanNewName(sameName,std::strlen(sameName),occupied,plan) == NamePlanStatus::Exists);
    assert(PlanNewName("edici_~1.txt",12,occupied,plan) == NamePlanStatus::Exists);
    const char* ext = "Edición nueva.documento";
    assert(PlanNewName(ext,std::strlen(ext),occupied,plan) == NamePlanStatus::Ready);
    FormatAlias(plan.alias,outAlias);
    assert(std::strcmp(outAlias,"EDICI_~1.DOC") == 0);
    auto ioError = [](const char* n, unsigned len) {
        return Equal("EDICI_~1.TXT",n,len) ? NameAvailability::Unreadable : NameAvailability::Free;
    };
    assert(PlanNewName(accented,std::strlen(accented),ioError,plan) == NamePlanStatus::Unreadable);
    assert(!plan.alias[0]);
    unsigned probes = 0;
    auto exhausted = [&](const char*, unsigned) {
        return probes++ ? NameAvailability::Occupied : NameAvailability::Free;
    };
    assert(PlanNewName(accented,std::strlen(accented),exhausted,plan) == NamePlanStatus::NoAlias);
    assert(probes == 10000);
    std::puts("VFAT codec: all checks passed");
}
