// Host tests of the card memory query (virgl_memory), on the simulated
// device of fake_virgl.hpp.

#include "fake_virgl.hpp"
#include <drivers/gpu/virgl_memory.hpp>

// The renderer: answers GET_MEMORY_INFO as virglrenderer does, writing to
// the start of the resource's backing the fields it knows
struct Host {
    Rig& t;
    uint32_t total, avail;
    bool knows_total = true, knows_free = true;
    int asked = 0, wrong = 0;
    Host(Rig& rig, uint32_t a, uint32_t b) : t(rig), total(a), avail(b) {
        t.gpu.on_submit = [this](uint32_t ctx, const uint32_t* d, uint32_t n) {
            ++asked;
            if (n != 2 || d[0] != (50u | 1u << 16)) { ++wrong; return; }
            auto it = t.gpu.res.find(d[1]);
            if (it == t.gpu.res.end() || !it->second.in.count(ctx) || it->second.backing.empty()) { ++wrong; return; }
            uint32_t* g = (uint32_t*)t.mem.Resolve(it->second.backing[0].addr, 24);
            if (!g) { ++wrong; return; }
            if (knows_total) g[0] = total;
            if (knows_free) g[1] = avail;
        };
    }
};

int main() {
    std::printf("card memory\n");
    HostMemory m;
    {
        Rig t;
        Host h(t, 6291456, 4506624);
        MemoryMonitor mon;
        EXPECT(mon.Read(t.g3d, &m) == Gpu3dResult::Ok && m.total_kib == 6291456 && m.free_kib == 4506624);
        // Again: the new value, nothing new created
        h.avail = 1000;
        const uint32_t created = t.g3d.GetStats().created;
        for (int i = 0; i < 100; ++i) EXPECT(mon.Read(t.g3d, &m) == Gpu3dResult::Ok);
        EXPECT(m.free_kib == 1000 && t.g3d.GetStats().created == created);
        EXPECT(t.g3d.GetStats().contexts == 1 && t.g3d.GetStats().resources == 1 &&
               t.g3d.GetStats().bytes == MemoryMonitor::kBytes && t.g3d.GetStats().draws == 0);
        // More free than there is: cut to the total
        h.avail = 7000000;
        EXPECT(mon.Read(t.g3d, &m) == Gpu3dResult::Ok && m.free_kib == m.total_kib);
        // Only one of the two known: the old answer must not show through
        h.knows_free = false;
        EXPECT(mon.Read(t.g3d, &m) == Gpu3dResult::Ok && m.total_kib == 6291456 && m.free_kib == kMemoryUnknown);
        h.knows_free = true; h.knows_total = false; h.avail = 55;
        EXPECT(mon.Read(t.g3d, &m) == Gpu3dResult::Ok && m.total_kib == kMemoryUnknown && m.free_kib == 55);
        EXPECT(h.asked == 104 && h.wrong == 0);
        mon.Close(t.g3d);
        EXPECT(!mon.Open() && t.Clean() && t.gpu.protocol_errors == 0);
    }
    {
        // The host writes nothing: closed, and unknown
        Rig t;
        MemoryMonitor mon;
        EXPECT(mon.Read(t.g3d, &m) == Gpu3dResult::Mismatch && m.total_kib == kMemoryUnknown && m.free_kib == kMemoryUnknown);
        EXPECT(!mon.Open() && t.Clean());
    }
    for (uint32_t c : { cmd::CTX_CREATE, cmd::RESOURCE_CREATE_3D, cmd::SUBMIT_3D }) {
        // Refused: nothing left behind, and it works afterwards
        Rig t;
        Host h(t, 10, 5);
        MemoryMonitor mon;
        t.gpu.refuse = c;
        EXPECT(mon.Read(t.g3d, &m) == Gpu3dResult::Refused && m.total_kib == kMemoryUnknown);
        EXPECT(!mon.Open() && t.Clean());
        EXPECT(mon.Read(t.g3d, &m) == Gpu3dResult::Ok && m.total_kib == 10);
    }
    {
        // The device is lost while the monitor is open
        Rig t;
        Host h(t, 10, 5);
        MemoryMonitor mon;
        EXPECT(mon.Read(t.g3d, &m) == Gpu3dResult::Ok);
        t.gpu.hang = cmd::SUBMIT_3D;
        EXPECT(mon.Read(t.g3d, &m) == Gpu3dResult::Lost && !mon.Open());
        EXPECT(mon.Read(t.g3d, &m) == Gpu3dResult::Lost && !mon.Open());
    }
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
