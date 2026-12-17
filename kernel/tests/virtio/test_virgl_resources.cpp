// Host tests of VirGL resources, transfers and fences (#47), against a
// simulated virtio-gpu. Run with the address and undefined-behaviour
// sanitizers:   cmake --build <build> --target virtio_tests
// The device and the memory are in fake_virgl.hpp.

#include "fake_virgl.hpp"

// ---------------------------------------------------------------- tests

static void test_lifecycle() {
    std::printf("create, transfer, fence, destroy\n");
    Rig t;
    EXPECT(t.g3d.Ready() && !t.g3d.Lost());
    const uint32_t c = t.Open();
    EXPECT(t.gpu.contexts.count(c) == 1);

    uint32_t vb = 0, ib = 0, cb = 0, db = 0;
    EXPECT(t.g3d.CreateResource(c, ResourceKind::Vertex, 5000, 1, &vb) == Gpu3dResult::Ok);
    EXPECT(t.g3d.CreateResource(c, ResourceKind::Index, 600, 1, &ib) == Gpu3dResult::Ok);
    EXPECT(t.g3d.CreateResource(c, ResourceKind::Color, 100, 30, &cb) == Gpu3dResult::Ok);
    EXPECT(t.g3d.CreateResource(c, ResourceKind::Depth, 64, 64, &db) == Gpu3dResult::Ok);
    EXPECT(vb && ib && cb && db && vb != ib && ib != cb && cb != db);
    EXPECT(t.gpu.res.size() == 4);
    // What the device was asked to create
    const FakeGpu::Res& v = t.gpu.res[vb];
    EXPECT(v.target == virgl_hw::TARGET_BUFFER && v.format == virgl_hw::FORMAT_R8_UNORM);
    EXPECT(v.bind == virgl_hw::BIND_VERTEX_BUFFER && v.width == 5000 && v.height == 1);
    EXPECT(t.gpu.res[ib].bind == virgl_hw::BIND_INDEX_BUFFER);
    const FakeGpu::Res& col = t.gpu.res[cb];
    EXPECT(col.target == virgl_hw::TARGET_TEXTURE_2D && col.format == virgl_hw::FORMAT_B8G8R8A8_UNORM);
    EXPECT(col.bind == (virgl_hw::BIND_RENDER_TARGET | virgl_hw::BIND_SAMPLER_VIEW));
    EXPECT(t.gpu.res[db].format == virgl_hw::FORMAT_Z24_UNORM_S8_UINT && t.gpu.res[db].bind == virgl_hw::BIND_DEPTH_STENCIL);
    // Backing: one range (contiguous pages) of exactly the size used, attached to the context
    EXPECT(v.backing.size() == 1 && v.backing[0].length == 5000);
    EXPECT(col.backing.size() == 1 && col.backing[0].length == 100 * 30 * 4);
    EXPECT(v.in.count(c) && col.in.count(c));
    const Gpu3d::Stats& s = t.g3d.GetStats();
    EXPECT(s.resources == 4 && s.contexts == 1 && s.created == 4);
    EXPECT(s.bytes == 8192 + 4096 + 12288 + 16384);
    EXPECT(t.mem.LiveBytes() == s.bytes);

    // The guest copy starts zeroed (the allocator gave 0xEE)
    uint32_t n = 0, stride = 1;
    uint8_t* d = t.g3d.Data(c, vb, &n, &stride);
    EXPECT(d && n == 5000 && stride == 0);
    bool zero = true;
    for (uint32_t i = 0; i < n; ++i) zero &= d[i] == 0;
    EXPECT(zero);
    // Upload the vertex buffer whole
    for (uint32_t i = 0; i < n; ++i) d[i] = (uint8_t)(i * 7 + 3);
    EXPECT(t.g3d.Upload(c, vb) == Gpu3dResult::Ok);
    EXPECT(std::memcmp(t.gpu.res[vb].host.data(), d, n) == 0);
    // Part of a buffer: bytes 100..199
    for (uint32_t i = 100; i < 200; ++i) d[i] = 0xAB;
    Region part = { 100, 0, 100, 1 };
    EXPECT(t.g3d.Upload(c, vb, &part) == Gpu3dResult::Ok);
    EXPECT(t.gpu.last_transfer.offset == 100 && t.gpu.last_transfer.box.w == 100);
    EXPECT(t.gpu.res[vb].host[150] == 0xAB && t.gpu.res[vb].host[99] == (uint8_t)(99 * 7 + 3));
    // Part of a texture: rows 10..14, columns 20..49
    uint8_t* cd = t.g3d.Data(c, cb, &n, &stride);
    EXPECT(n == 12000 && stride == 400);
    for (uint32_t i = 0; i < n; ++i) cd[i] = (uint8_t)i;
    Region box = { 20, 10, 30, 5 };
    EXPECT(t.g3d.Upload(c, cb, &box) == Gpu3dResult::Ok);
    EXPECT(t.gpu.last_transfer.offset == 10 * 400 + 20 * 4 && t.gpu.last_transfer.stride == 400);
    EXPECT(t.gpu.res[cb].host[(12 * 100 + 25) * 4] == cd[(12 * 100 + 25) * 4]);
    EXPECT(t.gpu.res[cb].host[(9 * 100 + 25) * 4] == 0 && t.gpu.res[cb].host[(12 * 100 + 19) * 4] == 0);
    EXPECT(t.gpu.count(cmd::TRANSFER_TO_HOST_3D) == 3);

    // A fence, then reading back: fenced, with increasing ids
    EXPECT(t.g3d.Fence(c) == Gpu3dResult::Ok);
    EXPECT(s.fences == 1 && s.last_fence == 1);
    std::memset(cd, 0, n);
    EXPECT(t.g3d.Download(c, cb) == Gpu3dResult::Ok);
    EXPECT(t.gpu.last_transfer.hdr.flags == FLAG_FENCE && t.gpu.last_transfer.hdr.fence_id == 2);
    EXPECT(std::memcmp(cd, t.gpu.res[cb].host.data(), n) == 0);
    EXPECT(s.fences == 2 && s.last_fence == 2 && s.transfers == 4);
    // Depth: up, but never back (virglrenderer returns zeros): nothing sent
    uint8_t* dd = t.g3d.Data(c, db, &n);
    for (uint32_t i = 0; i < n; ++i) dd[i] = (uint8_t)(i * 13);
    EXPECT(t.g3d.Upload(c, db) == Gpu3dResult::Ok);
    EXPECT(t.gpu.res[db].host[777] == (uint8_t)(777 * 13));
    const size_t sent_before = t.gpu.log.size();
    EXPECT(t.g3d.Download(c, db) == Gpu3dResult::BadArgs && t.gpu.log.size() == sent_before);

    // Destroy one: detached, unreferenced, memory freed
    const uint32_t before = t.mem.LiveBytes();
    EXPECT(t.g3d.DestroyResource(c, ib) == Gpu3dResult::Ok);
    EXPECT(!t.gpu.res.count(ib) && t.mem.LiveBytes() == before - 4096);
    EXPECT(t.g3d.Data(c, ib) == nullptr);
    EXPECT(t.g3d.DestroyResource(c, ib) == Gpu3dResult::BadResource);
    // Close: the other three go first
    EXPECT(t.g3d.CloseContext(c) == Gpu3dResult::Ok);
    EXPECT(t.gpu.count(cmd::RESOURCE_UNREF) == 4 && t.gpu.count(cmd::CTX_DETACH_RESOURCE) == 4);
    EXPECT(t.gpu.log.back() == cmd::CTX_DESTROY);
    EXPECT(t.Clean() && t.mem.bad_frees == 0 && t.gpu.protocol_errors == 0);
    EXPECT(s.destroyed == 4 && s.stuck == 0 && s.abandoned_bytes == 0);
    EXPECT(t.g3d.CloseContext(c) == Gpu3dResult::BadContext);
}

static void test_cycles() {
    std::printf("many consecutive cycles\n");
    Rig t;
    SelfTestReport r;
    EXPECT(SelfTest(t.g3d, 25, &r));
    EXPECT(r.result == Gpu3dResult::Ok && r.step == nullptr && r.cycles_done == 25);
    // a cycle: 4 uploads, a fence, 3 downloads (fenced)
    EXPECT(r.resources == 100 && r.transfers == 25 * 7 && r.fences == 25 * 4);
    EXPECT(t.Clean() && t.gpu.protocol_errors == 0 && t.mem.bad_frees == 0);
    EXPECT(t.mem.allocs == 100 && t.mem.frees == 100);
    // Ids are reused, fence ids keep growing
    EXPECT(t.g3d.GetStats().last_fence == 100 && t.gpu.last_fence == 100);
    // And again on the same object
    EXPECT(SelfTest(t.g3d, 3, &r) && t.Clean());
}

static void test_backing() {
    std::printf("backing ranges\n");
    {
        // Scattered pages: one range each
        Rig t;
        t.mem.scattered = true;
        const uint32_t c = t.Open();
        uint32_t id = 0;
        EXPECT(t.g3d.CreateResource(c, ResourceKind::Color, 256, 40, &id) == Gpu3dResult::Ok);
        EXPECT(t.gpu.last_entries == 10);
        uint8_t* d = t.g3d.Data(c, id);
        for (uint32_t i = 0; i < 256 * 40 * 4; ++i) d[i] = (uint8_t)(i ^ (i >> 9));
        EXPECT(t.g3d.Upload(c, id) == Gpu3dResult::Ok);
        std::memset(d, 0, 256 * 40 * 4);
        EXPECT(t.g3d.Download(c, id) == Gpu3dResult::Ok);
        EXPECT(d[40000] == (uint8_t)(40000 ^ (40000 >> 9)) && t.gpu.protocol_errors == 0);
        // The most that fits one ATTACH_BACKING ...
        uint32_t big = 0;
        EXPECT(t.g3d.CreateResource(c, ResourceKind::Vertex, Gpu3d::kMaxBackingRanges * 4096, 1, &big) ==
               Gpu3dResult::Ok);
        EXPECT(t.gpu.max_entries == Gpu3d::kMaxBackingRanges);
        // ... and one page more: refused before anything is sent, memory back
        const size_t sent = t.gpu.log.size();
        uint32_t more = 7;
        EXPECT(t.g3d.CreateResource(c, ResourceKind::Vertex, Gpu3d::kMaxBackingRanges * 4096 + 1, 1, &more) ==
               Gpu3dResult::Fragmented);
        EXPECT(more == 0 && t.gpu.log.size() == sent && t.mem.live.size() == 2);
        EXPECT(t.g3d.CloseContext(c) == Gpu3dResult::Ok && t.Clean());
    }
    {
        // Contiguous: a large resource is a single range
        Rig t;
        const uint32_t c = t.Open();
        uint32_t id = 0;
        EXPECT(t.g3d.CreateResource(c, ResourceKind::Color, 1920, 1080, &id) == Gpu3dResult::Ok);
        EXPECT(t.gpu.last_entries == 1 && t.gpu.res[id].backing[0].length == 1920 * 1080 * 4);
        EXPECT(t.g3d.CloseContext(c) == Gpu3dResult::Ok && t.Clean());
    }
    {
        // No memory, or a page without a physical address: nothing sent, nothing kept
        Rig t;
        const uint32_t c = t.Open();
        const size_t sent = t.gpu.log.size();
        uint32_t id = 0;
        t.mem.fail_alloc = true;
        EXPECT(t.g3d.CreateResource(c, ResourceKind::Color, 8, 8, &id) == Gpu3dResult::NoMemory);
        t.mem.fail_alloc = false;
        t.mem.fail_phys = true;
        EXPECT(t.g3d.CreateResource(c, ResourceKind::Color, 8, 8, &id) == Gpu3dResult::NoMemory);
        EXPECT(t.gpu.log.size() == sent && t.mem.live.empty() && t.g3d.GetStats().resources == 0);
        t.mem.fail_phys = false;
        EXPECT(t.g3d.CloseContext(c) == Gpu3dResult::Ok && t.Clean());
    }
}

static void test_limits() {
    std::printf("limits and bad arguments\n");
    Rig t(1024);
    const uint32_t c = t.Open();
    uint32_t id = 99;
    const size_t sent = t.gpu.log.size();
    EXPECT(t.g3d.CreateResource(c, ResourceKind::Vertex, 0, 1, &id) == Gpu3dResult::BadArgs && id == 0);
    EXPECT(t.g3d.CreateResource(c, ResourceKind::Vertex, 64, 2, &id) == Gpu3dResult::BadArgs);
    EXPECT(t.g3d.CreateResource(c, ResourceKind::Color, 64, 0, &id) == Gpu3dResult::BadArgs);
    EXPECT(t.g3d.CreateResource(c, ResourceKind::Color, 1025, 16, &id) == Gpu3dResult::BadArgs);
    EXPECT(t.g3d.CreateResource(c, ResourceKind::Depth, 16, 1025, &id) == Gpu3dResult::BadArgs);
    EXPECT(t.g3d.CreateResource(c, ResourceKind::Vertex, Gpu3d::kMaxResourceBytes + 1, 1, &id) ==
           Gpu3dResult::BadArgs);
    EXPECT(t.g3d.CreateResource(c, (ResourceKind)9, 4, 1, &id) == Gpu3dResult::BadArgs);
    EXPECT(t.g3d.CreateResource(c, ResourceKind::Vertex, 4, 1, nullptr) == Gpu3dResult::BadArgs);
    EXPECT(t.g3d.CreateResource(c + 1, ResourceKind::Vertex, 4, 1, &id) == Gpu3dResult::BadContext);
    EXPECT(t.g3d.CreateResource(0, ResourceKind::Vertex, 4, 1, &id) == Gpu3dResult::BadContext);
    EXPECT(t.gpu.log.size() == sent && t.mem.live.empty());

    // Regions
    uint32_t cb = 0;
    EXPECT(t.g3d.CreateResource(c, ResourceKind::Color, 16, 8, &cb) == Gpu3dResult::Ok);
    const Region bad[] = { { 0, 0, 0, 1 }, { 0, 0, 1, 0 }, { 16, 0, 1, 1 }, { 0, 8, 1, 1 }, { 10, 0, 7, 1 },
                           { 0xFFFFFFFFu, 0, 2, 1 }, { 0, 0xFFFFFFF0u, 1, 0x20 } };
    for (const Region& r : bad) {
        EXPECT(t.g3d.Upload(c, cb, &r) == Gpu3dResult::BadArgs);
        EXPECT(t.g3d.Download(c, cb, &r) == Gpu3dResult::BadArgs);
    }
    uint32_t vb = 0;
    EXPECT(t.g3d.CreateResource(c, ResourceKind::Vertex, 100, 1, &vb) == Gpu3dResult::Ok);
    const Region row2 = { 0, 1, 10, 1 };
    EXPECT(t.g3d.Upload(c, vb, &row2) == Gpu3dResult::BadArgs);
    const Region whole_edge = { 99, 0, 1, 1 };
    EXPECT(t.g3d.Upload(c, vb, &whole_edge) == Gpu3dResult::Ok);
    EXPECT(t.gpu.protocol_errors == 0);

    // Resources of another context are not this one's
    const uint32_t c2 = t.Open();
    EXPECT(t.g3d.Upload(c2, cb) == Gpu3dResult::BadResource);
    EXPECT(t.g3d.DestroyResource(c2, cb) == Gpu3dResult::BadResource);
    EXPECT(t.g3d.Data(c2, cb) == nullptr && t.g3d.Fence(77) == Gpu3dResult::BadContext);
    EXPECT(t.g3d.CloseContext(c2) == Gpu3dResult::Ok);
    EXPECT(t.g3d.CloseContext(c) == Gpu3dResult::Ok && t.Clean());

    // Per context: 32 resources
    {
        Rig u;
        const uint32_t k = u.Open();
        for (uint32_t i = 0; i < Gpu3d::kMaxResourcesPerContext; ++i)
            EXPECT(u.g3d.CreateResource(k, ResourceKind::Index, 64, 1, &id) == Gpu3dResult::Ok);
        EXPECT(u.g3d.CreateResource(k, ResourceKind::Index, 64, 1, &id) == Gpu3dResult::TooMany);
        EXPECT(u.g3d.CloseContext(k) == Gpu3dResult::Ok && u.Clean());
    }
    // Device-wide: 128 resource ids, 32 MiB of backing, 32 contexts
    {
        Rig u;
        uint32_t k[5];
        for (uint32_t& x : k) x = u.Open();
        for (uint32_t j = 0; j < 4; ++j)
            for (uint32_t i = 0; i < 32; ++i)
                EXPECT(u.g3d.CreateResource(k[j], ResourceKind::Index, 16, 1, &id) == Gpu3dResult::Ok);
        EXPECT(u.g3d.CreateResource(k[4], ResourceKind::Index, 16, 1, &id) == Gpu3dResult::TooMany);
        for (uint32_t x : k) EXPECT(u.g3d.CloseContext(x) == Gpu3dResult::Ok);
        EXPECT(u.Clean());

        const uint32_t a = u.Open();
        for (int i = 0; i < 4; ++i)
            EXPECT(u.g3d.CreateResource(a, ResourceKind::Vertex, Gpu3d::kMaxResourceBytes, 1, &id) == Gpu3dResult::Ok);
        const uint32_t last = id;
        EXPECT(u.g3d.CreateResource(a, ResourceKind::Vertex, 1, 1, &id) == Gpu3dResult::NoMemory && id == 0);
        EXPECT(u.g3d.DestroyResource(a, last) == Gpu3dResult::Ok);
        EXPECT(u.g3d.CreateResource(a, ResourceKind::Vertex, 1, 1, &id) == Gpu3dResult::Ok);
        EXPECT(u.g3d.CloseContext(a) == Gpu3dResult::Ok && u.Clean());

        std::vector<uint32_t> all;
        for (uint32_t i = 0; i < Gpu3d::kMaxContexts; ++i) all.push_back(u.Open());
        uint32_t extra = 5;
        EXPECT(u.g3d.OpenContext("x", &extra) == Gpu3dResult::TooMany && extra == 0);
        for (uint32_t x : all) EXPECT(u.g3d.CloseContext(x) == Gpu3dResult::Ok);
        EXPECT(u.Clean() && u.gpu.protocol_errors == 0);
    }
    // Without Init, or without memory
    {
        Gpu3d none;
        uint32_t x = 3;
        EXPECT(none.OpenContext("x", &x) == Gpu3dResult::NotReady && x == 0 && !none.Ready());
        FakeGpu g;
        none.Init(&g, nullptr, 0);
        EXPECT(!none.Ready() && none.OpenContext("x", &x) == Gpu3dResult::NotReady && g.log.empty());
    }
}

static void test_refusals() {
    std::printf("refused commands\n");
    {
        // CTX_CREATE refused: no context, its id still free
        Rig t;
        t.gpu.refuse = cmd::CTX_CREATE;
        uint32_t c = 9;
        EXPECT(t.g3d.OpenContext("x", &c) == Gpu3dResult::Refused && c == 0);
        EXPECT(t.g3d.GetStats().last_command == cmd::CTX_CREATE && t.g3d.GetStats().last_response == resp::ERR_UNSPEC);
        EXPECT(t.g3d.GetStats().contexts == 0 && t.Open() == 1);
    }
    // A refusal at each step of creating: the earlier steps undone, the memory freed
    const uint32_t steps[] = { cmd::RESOURCE_CREATE_3D, cmd::RESOURCE_ATTACH_BACKING, cmd::CTX_ATTACH_RESOURCE };
    for (uint32_t step : steps) {
        Rig t;
        const uint32_t c = t.Open();
        t.gpu.refuse = step;
        t.gpu.refuse_with = resp::ERR_OUT_OF_MEMORY;
        uint32_t id = 4;
        EXPECT(t.g3d.CreateResource(c, ResourceKind::Color, 32, 32, &id) == Gpu3dResult::Refused && id == 0);
        EXPECT(t.g3d.GetStats().last_command == step && t.g3d.GetStats().last_response == resp::ERR_OUT_OF_MEMORY);
        EXPECT(t.gpu.res.empty() && t.mem.live.empty() && t.g3d.GetStats().resources == 0);
        EXPECT(t.gpu.count(cmd::RESOURCE_UNREF) == (step == cmd::RESOURCE_CREATE_3D ? 0u : 1u));
        // The next one works and reuses the id
        EXPECT(t.g3d.CreateResource(c, ResourceKind::Color, 32, 32, &id) == Gpu3dResult::Ok && id == 1);
        EXPECT(t.g3d.CloseContext(c) == Gpu3dResult::Ok && t.Clean() && t.gpu.protocol_errors == 0);
    }
    {
        // CTX_ATTACH refused, then its UNREF refused: stuck, backing abandoned
        Rig t;
        t.gpu.refuse = cmd::CTX_ATTACH_RESOURCE;
        struct Both final : CommandPort {
            FakeGpu* g;
            uint32_t Command(const void* cmd, uint32_t n, void* r, uint32_t rn, uint32_t* w) override {
                if (((const CtrlHeader*)cmd)->type == cmd::RESOURCE_UNREF) {
                    std::memset(r, 0, rn);
                    ((CtrlHeader*)r)->type = resp::ERR_INVALID_RESOURCE_ID;
                    return resp::ERR_INVALID_RESOURCE_ID;
                }
                return g->Command(cmd, n, r, rn, w);
            }
        } both;
        both.g = &t.gpu;
        t.g3d.Init(&both, &t.mem, 0);
        uint32_t c2 = 0;
        EXPECT(t.g3d.OpenContext("b", &c2) == Gpu3dResult::Ok);
        uint32_t id = 0;
        EXPECT(t.g3d.CreateResource(c2, ResourceKind::Index, 32, 1, &id) == Gpu3dResult::Refused);
        EXPECT(t.g3d.GetStats().stuck == 1 && t.g3d.GetStats().abandoned_bytes == 4096);
        EXPECT(t.g3d.GetStats().resources == 0 && t.g3d.GetStats().bytes == 0);
        EXPECT(t.mem.live.size() == 1);            // abandoned, not freed
        // Its id is not handed out again
        t.gpu.refuse = 0;
        EXPECT(t.g3d.CreateResource(c2, ResourceKind::Index, 32, 1, &id) == Gpu3dResult::Ok && id == 2);
        // The same with ATTACH_BACKING refused: the memory is freed
        t.gpu.refuse = cmd::RESOURCE_ATTACH_BACKING;
        t.gpu.refuse_skip = 0;
        const size_t live = t.mem.live.size();
        EXPECT(t.g3d.CreateResource(c2, ResourceKind::Index, 32, 1, &id) == Gpu3dResult::Refused);
        EXPECT(t.g3d.GetStats().stuck == 2 && t.g3d.GetStats().abandoned_bytes == 4096);
        EXPECT(t.mem.live.size() == live);
    }
    {
        // Destroy: detach refused but unref works (the resource is gone);
        // unref refused (stuck, backing abandoned)
        Rig t;
        const uint32_t c = t.Open();
        uint32_t a = 0, b = 0;
        EXPECT(t.g3d.CreateResource(c, ResourceKind::Vertex, 64, 1, &a) == Gpu3dResult::Ok);
        EXPECT(t.g3d.CreateResource(c, ResourceKind::Vertex, 64, 1, &b) == Gpu3dResult::Ok);
        t.gpu.refuse = cmd::CTX_DETACH_RESOURCE;
        EXPECT(t.g3d.DestroyResource(c, a) == Gpu3dResult::Refused);
        EXPECT(!t.gpu.res.count(a) && t.mem.live.size() == 1 && t.g3d.GetStats().resources == 1);
        t.gpu.refuse = cmd::RESOURCE_UNREF;
        t.gpu.refuse_skip = 0;
        EXPECT(t.g3d.DestroyResource(c, b) == Gpu3dResult::Refused);
        EXPECT(t.g3d.GetStats().stuck == 1 && t.g3d.GetStats().abandoned_bytes == 4096);
        EXPECT(t.g3d.Data(c, b) == nullptr && t.g3d.GetStats().resources == 0);
        // CTX_DESTROY refused: the id is free anyway
        t.gpu.refuse = cmd::CTX_DESTROY;
        t.gpu.refuse_skip = 0;
        EXPECT(t.g3d.CloseContext(c) == Gpu3dResult::Refused && t.g3d.GetStats().contexts == 0);
    }
    {
        // Transfers and fences refused
        Rig t;
        const uint32_t c = t.Open();
        uint32_t id = 0;
        EXPECT(t.g3d.CreateResource(c, ResourceKind::Color, 8, 8, &id) == Gpu3dResult::Ok);
        t.gpu.refuse = cmd::TRANSFER_TO_HOST_3D;
        EXPECT(t.g3d.Upload(c, id) == Gpu3dResult::Refused);
        t.gpu.refuse = cmd::TRANSFER_FROM_HOST_3D;
        t.gpu.refuse_skip = 0;
        EXPECT(t.g3d.Download(c, id) == Gpu3dResult::Refused);
        t.gpu.refuse = cmd::SUBMIT_3D;
        t.gpu.refuse_skip = 0;
        EXPECT(t.g3d.Fence(c) == Gpu3dResult::Refused && t.g3d.GetStats().fences == 0);
        t.gpu.refuse = 0;
        // An answer without its fence
        t.gpu.no_fence_echo = true;
        EXPECT(t.g3d.Fence(c) == Gpu3dResult::BadFence);
        EXPECT(t.g3d.Download(c, id) == Gpu3dResult::BadFence);
        t.gpu.no_fence_echo = false;
        EXPECT(t.g3d.Fence(c) == Gpu3dResult::Ok);
        EXPECT(t.g3d.GetStats().fences == 1 && t.g3d.GetStats().transfers == 0);
        EXPECT(t.g3d.CloseContext(c) == Gpu3dResult::Ok && t.Clean() && t.gpu.protocol_errors == 0);
    }
}

static void test_lost() {
    std::printf("the device stops answering\n");
    // Silence at each command of a cycle, and at the second of its kind
    const uint32_t at[] = { cmd::CTX_CREATE, cmd::RESOURCE_CREATE_3D, cmd::RESOURCE_ATTACH_BACKING,
                            cmd::CTX_ATTACH_RESOURCE, cmd::TRANSFER_TO_HOST_3D, cmd::SUBMIT_3D,
                            cmd::TRANSFER_FROM_HOST_3D, cmd::CTX_DETACH_RESOURCE, cmd::RESOURCE_UNREF,
                            cmd::CTX_DESTROY };
    for (uint32_t c : at) {
        for (uint32_t skip = 0; skip < 2; ++skip) {
            Rig t;
            t.gpu.hang = c;
            t.gpu.hang_skip = skip;
            SelfTestReport r;
            EXPECT(!SelfTest(t.g3d, 2, &r));
            EXPECT(r.result == Gpu3dResult::Lost && r.step != nullptr);
            EXPECT(t.g3d.Lost() && !t.g3d.Ready());
            EXPECT(t.g3d.GetStats().last_command == c && t.g3d.GetStats().last_response == 0);
            // Nothing sent after the silence; bookkeeping empty
            EXPECT(t.gpu.log.back() == c);
            const Gpu3d::Stats& s = t.g3d.GetStats();
            EXPECT(s.resources == 0 && s.bytes == 0 && s.contexts == 0);
            // Memory the device had is abandoned, nothing else
            EXPECT(t.mem.LiveBytes() == s.abandoned_bytes);
            EXPECT(t.gpu.protocol_errors == 0);
        }
    }
    {
        // Once lost, everything says so; closing still frees the context id
        Rig t;
        const uint32_t c = t.Open();
        uint32_t id = 0;
        EXPECT(t.g3d.CreateResource(c, ResourceKind::Color, 8, 8, &id) == Gpu3dResult::Ok);
        t.gpu.hang = cmd::SUBMIT_3D;
        EXPECT(t.g3d.Fence(c) == Gpu3dResult::Lost);
        const size_t sent = t.gpu.log.size();
        uint32_t x = 1;
        EXPECT(t.g3d.OpenContext("x", &x) == Gpu3dResult::Lost && x == 0);
        EXPECT(t.g3d.CreateResource(c, ResourceKind::Color, 8, 8, &x) == Gpu3dResult::Lost);
        EXPECT(t.g3d.Upload(c, id) == Gpu3dResult::Lost && t.g3d.Download(c, id) == Gpu3dResult::Lost);
        EXPECT(t.g3d.DestroyResource(c, id) == Gpu3dResult::Lost && t.g3d.Data(c, id) == nullptr);
        EXPECT(t.g3d.CloseContext(c) == Gpu3dResult::Lost && t.g3d.GetStats().contexts == 0);
        EXPECT(t.g3d.CloseContext(c) == Gpu3dResult::BadContext);
        EXPECT(t.gpu.log.size() == sent);
        EXPECT(t.g3d.GetStats().abandoned_bytes == 4096 && t.mem.LiveBytes() == 4096);
    }
    {
        // Lost while creating, before the device saw the memory: freed, not abandoned
        Rig t;
        const uint32_t c = t.Open();
        t.gpu.hang = cmd::RESOURCE_CREATE_3D;
        uint32_t id = 0;
        EXPECT(t.g3d.CreateResource(c, ResourceKind::Color, 8, 8, &id) == Gpu3dResult::Lost);
        EXPECT(t.mem.live.empty() && t.g3d.GetStats().abandoned_bytes == 0);
    }
}

static void test_selftest_failures() {
    std::printf("self-test failures\n");
    {
        Rig t;
        t.gpu.corrupt_download = true;
        SelfTestReport r;
        EXPECT(!SelfTest(t.g3d, 3, &r));
        EXPECT(r.result == Gpu3dResult::Mismatch && std::strcmp(r.step, "compare") == 0);
        EXPECT(r.kind == ResourceKind::Vertex && r.cycles_done == 0);
        EXPECT(r.mismatch_offset == 0 && r.mismatch_got == 0x5A && r.mismatch_want == 1);
        EXPECT(t.Clean());
    }
    {
        // The depth resource refused in the second cycle
        Rig t;
        t.gpu.refuse = cmd::RESOURCE_CREATE_3D;
        t.gpu.refuse_skip = 4 + 3;
        SelfTestReport r;
        EXPECT(!SelfTest(t.g3d, 3, &r));
        EXPECT(r.result == Gpu3dResult::Refused && std::strcmp(r.step, "create") == 0);
        EXPECT(r.kind == ResourceKind::Depth && r.cycles_done == 1);
        EXPECT(t.Clean() && t.gpu.protocol_errors == 0);
    }
    {
        Gpu3d none;
        SelfTestReport r;
        EXPECT(!SelfTest(none, 1, &r) && r.result == Gpu3dResult::NotReady && std::strcmp(r.step, "open") == 0);
    }
}

static void test_names() {
    std::printf("names\n");
    EXPECT(std::strcmp(Gpu3dResultName(Gpu3dResult::Lost), "the device was lost") == 0);
    EXPECT(std::strcmp(Gpu3dResultName((Gpu3dResult)200), "?") == 0);
    EXPECT(std::strcmp(ResourceKindName(ResourceKind::Depth), "depth") == 0);
}

int main() {
    test_lifecycle();
    test_cycles();
    test_backing();
    test_limits();
    test_refusals();
    test_lost();
    test_selftest_failures();
    test_names();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
