// Host tests of the VirGL probe (#46): capability sets and 3D contexts,
// against a simulated virtio-gpu control queue. Run with the address and
// undefined-behaviour sanitizers:   cmake --build <build> --target virtio_tests
//
// The simulated device keeps its capsets and the contexts that exist, checks
// every command it gets (sizes, ids, a context created twice or destroyed
// when absent) and can refuse a chosen command or stop answering at it, as a
// timed-out queue does. After it stops answering it answers nothing more: the
// driver has reset it, and it holds no context any longer.

#include <drivers/gpu/virgl_probe.hpp>
#include <drivers/gpu/virtio_gpu_proto.hpp>

#include <cstdio>
#include <cstring>
#include <vector>
#include <set>
#include <cstdint>

using namespace kos::drivers::gpu::virtio_gpu;
using kos::common::uint8_t;
using kos::common::uint32_t;

static int g_failed = 0, g_checks = 0;
#define EXPECT(...) do { ++g_checks; if (!(__VA_ARGS__)) { std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct Capset {
    uint32_t id, version;
    std::vector<uint8_t> data;
};

static void put32(std::vector<uint8_t>& d, uint32_t off, uint32_t v) {
    for (int i = 0; i < 4; ++i) d[off + i] = (uint8_t)(v >> (8 * i));
}

// A virgl_caps_v1 (308 bytes) or v2 (QEMU 8.2's 1384 bytes) with a few fields set
static Capset virgl(uint32_t id, const char* renderer = nullptr) {
    Capset c;
    c.id = id;
    c.version = id == capset::VIRGL2 ? 2 : 1;
    c.data.assign(id == capset::VIRGL2 ? 1384 : kVirglCapsV1Size, 0);
    put32(c.data, 0, c.version);           // max_version
    put32(c.data, 264, 450);               // glsl_level
    put32(c.data, 280, 8);                 // max_render_targets
    put32(c.data, 284, 4);                 // max_samples
    if (id == capset::VIRGL2) {
        put32(c.data, kVirglCapsV2Texture2d, 16384);
        put32(c.data, kVirglCapsV2Bits2, CAP_V2_MEMINFO);
        put32(c.data, kVirglCapsV2Bits, CAP_COMPUTE_SHADER);
        if (renderer) std::memcpy(&c.data[kVirglCapsV2Renderer], renderer, std::strlen(renderer));
    }
    return c;
}

struct FakeGpu final : CommandPort {
    std::vector<Capset> capsets;
    std::set<uint32_t> contexts;           // live context ids
    std::vector<uint32_t> log;             // command types, in order
    std::vector<uint32_t> ctx_log;         // their hdr.ctx_id
    uint32_t refuse = 0;                   // answer this command with ERR_UNSPEC
    uint32_t refuse_with = resp::ERR_UNSPEC;
    uint32_t hang = 0;                     // stop answering at this command
    bool dead = false;
    uint32_t short_capset = 0;             // when set: GET_CAPSET returns only this many bytes
    int protocol_errors = 0;               // malformed commands it received
    CtxCreate last_create = {};

    uint32_t Command(const void* cmd, uint32_t cmd_len, void* resp, uint32_t resp_len,
                     uint32_t* written) override {
        if (written) *written = 0;
        if (dead) return 0;
        const CtrlHeader* h = (const CtrlHeader*)cmd;
        log.push_back(h->type);
        ctx_log.push_back(h->ctx_id);
        if (h->type == hang) {
            dead = true;
            contexts.clear();              // the reset that follows drops them
            return 0;
        }
        std::memset(resp, 0, resp_len);
        CtrlHeader* r = (CtrlHeader*)resp;
        uint32_t n = sizeof(CtrlHeader);
        auto answer = [&](uint32_t type) {
            r->type = type;
            if (written) *written = n;
            return type;
        };
        if (h->type == refuse) return answer(refuse_with);
        switch (h->type) {
            case cmd::GET_CAPSET_INFO: {
                const GetCapsetInfo* q = (const GetCapsetInfo*)cmd;
                if (cmd_len != sizeof *q || resp_len < sizeof(RespCapsetInfo)) { ++protocol_errors; break; }
                if (q->capset_index >= capsets.size()) break;
                RespCapsetInfo* a = (RespCapsetInfo*)resp;
                a->capset_id = capsets[q->capset_index].id;
                a->capset_max_version = capsets[q->capset_index].version;
                a->capset_max_size = (uint32_t)capsets[q->capset_index].data.size();
                n = sizeof *a;
                return answer(resp::OK_CAPSET_INFO);
            }
            case cmd::GET_CAPSET: {
                const GetCapset* q = (const GetCapset*)cmd;
                if (cmd_len != sizeof *q) { ++protocol_errors; break; }
                for (const Capset& c : capsets) {
                    if (c.id != q->capset_id) continue;
                    if (q->capset_version > c.version) break;
                    uint32_t len = short_capset ? short_capset : (uint32_t)c.data.size();
                    if (sizeof(CtrlHeader) + len > resp_len) { ++protocol_errors; len = resp_len - sizeof(CtrlHeader); }
                    std::memcpy((uint8_t*)resp + sizeof(CtrlHeader), c.data.data(), len);
                    n += len;
                    return answer(resp::OK_CAPSET);
                }
                break;
            }
            case cmd::CTX_CREATE: {
                if (cmd_len != sizeof(CtxCreate)) { ++protocol_errors; break; }
                last_create = *(const CtxCreate*)cmd;
                if (h->ctx_id == 0 || contexts.count(h->ctx_id)) { ++protocol_errors; break; }
                contexts.insert(h->ctx_id);
                return answer(resp::OK_NODATA);
            }
            case cmd::SUBMIT_3D: {
                if (cmd_len < sizeof(CmdSubmit)) { ++protocol_errors; break; }
                if (!contexts.count(h->ctx_id)) return answer(resp::ERR_INVALID_CONTEXT_ID);
                return answer(resp::OK_NODATA);
            }
            case cmd::CTX_DESTROY: {
                if (!contexts.count(h->ctx_id)) { ++protocol_errors; return answer(resp::ERR_INVALID_CONTEXT_ID); }
                contexts.erase(h->ctx_id);
                return answer(resp::OK_NODATA);
            }
        }
        return answer(resp::ERR_UNSPEC);
    }

    size_t count(uint32_t type) const {
        size_t k = 0;
        for (uint32_t t : log) k += t == type;
        return k;
    }
};

static uint8_t g_scratch[4096];

static VirglReport probe(FakeGpu& g, bool virgl = true, int num = -1, uint32_t scratch = sizeof g_scratch) {
    VirglReport r;
    std::memset(&r, 0xA5, sizeof r);       // Probe must set everything
    Probe(g, virgl, num < 0 ? (uint32_t)g.capsets.size() : (uint32_t)num, 7, g_scratch, scratch, &r);
    return r;
}

static void test_ready() {
    std::printf("a VirGL device\n");
    {
        // QEMU 8.2 with virtio-gpu-gl: VIRGL and VIRGL2, llvmpipe on the host
        FakeGpu g;
        g.capsets = { virgl(capset::VIRGL), virgl(capset::VIRGL2, "LLVMPIPE (LLVM 20.1.2, 256 bits)") };
        VirglReport r = probe(g);
        EXPECT(r.result == Virgl3d::Ready);
        EXPECT(r.failed_command == 0 && r.failed_response == 0);
        EXPECT(r.capset_count == 2 && r.capsets[0].id == capset::VIRGL && r.capsets[1].id == capset::VIRGL2);
        EXPECT(r.capsets[1].max_version == 2 && r.capsets[1].max_size == 1384);
        EXPECT(r.caps.capset_id == capset::VIRGL2 && r.caps.capset_version == 2 && r.caps.size == 1384);
        EXPECT(r.caps.max_version == 2 && r.caps.glsl_level == 450 && r.caps.max_render_targets == 8);
        EXPECT(r.caps.max_samples == 4 && r.caps.max_texture_2d_size == 16384);
        EXPECT(r.caps.bits_v2 == CAP_V2_MEMINFO && r.caps.bits == CAP_COMPUTE_SHADER && !r.caps.float_textures);
        EXPECT(std::strcmp(r.caps.renderer, "LLVMPIPE (LLVM 20.1.2, 256 bits)") == 0);
        EXPECT(r.host == HostRenderer::Software);
        // The sequence, the context id it was given, and nothing left behind
        const std::vector<uint32_t> want = { cmd::GET_CAPSET_INFO, cmd::GET_CAPSET_INFO, cmd::GET_CAPSET,
                                             cmd::CTX_CREATE, cmd::SUBMIT_3D, cmd::CTX_DESTROY };
        EXPECT(g.log == want);
        EXPECT(g.ctx_log[3] == 7 && g.ctx_log[4] == 7 && g.ctx_log[5] == 7);
        EXPECT(g.contexts.empty());
        EXPECT(g.protocol_errors == 0);
        EXPECT(g.last_create.nlen == 9 && std::memcmp(g.last_create.debug_name, "kos-probe", 10) == 0);
        EXPECT(g.last_create.context_init == 0);
    }
    {
        // VIRGL only (an older host): v1 caps, no renderer string
        FakeGpu g;
        g.capsets = { virgl(capset::VIRGL) };
        VirglReport r = probe(g);
        EXPECT(r.result == Virgl3d::Ready);
        EXPECT(r.caps.capset_id == capset::VIRGL && r.caps.size == kVirglCapsV1Size);
        EXPECT(r.caps.max_texture_2d_size == 0 && r.caps.renderer[0] == 0 && r.caps.bits_v2 == 0);
        EXPECT(r.host == HostRenderer::Unknown);
        EXPECT(g.contexts.empty() && g.protocol_errors == 0);
    }
    {
        // VIRGL2 listed first, Venus beside it: VIRGL2 is chosen; a GPU name is only "reported"
        FakeGpu g;
        Capset venus = { capset::VENUS, 1, std::vector<uint8_t>(160, 1) };
        g.capsets = { venus, virgl(capset::VIRGL2, "D3D12 (NVIDIA GeForce RTX 3060)") };
        VirglReport r = probe(g);
        EXPECT(r.result == Virgl3d::Ready && r.caps.capset_id == capset::VIRGL2);
        EXPECT(r.host == HostRenderer::Reported);
    }
    {
        // A renderer string with no NUL and control bytes: cut to 63, made printable
        FakeGpu g;
        // Float textures (RGBA32F is format 31) need both bits
        for (uint32_t have = 0; have < 4; ++have) {
            Capset f = virgl(capset::VIRGL2);
            if (have & 1) put32(f.data, kVirglCapsSampler, 1u << 31);
            if (have & 2) put32(f.data, kVirglCapsRender, 1u << 31);
            FakeGpu fg;
            fg.capsets = { f };
            EXPECT(probe(fg).caps.float_textures == (have == 3));
        }
        Capset c = virgl(capset::VIRGL2);
        for (uint32_t i = 0; i < 64; ++i) c.data[kVirglCapsV2Renderer + i] = (uint8_t)(i == 3 ? 0x07 : 'A' + i % 26);
        g.capsets = { c };
        VirglReport r = probe(g);
        EXPECT(r.result == Virgl3d::Ready);
        EXPECT(std::strlen(r.caps.renderer) == 63 && r.caps.renderer[3] == '?' && r.caps.renderer[0] == 'A');
    }
    {
        // More capsets than KOs keeps: only the first kMaxCapsets are asked for
        FakeGpu g;
        for (int i = 0; i < 12; ++i) g.capsets.push_back(virgl(capset::VIRGL));
        VirglReport r = probe(g);
        EXPECT(r.result == Virgl3d::Ready && r.capset_count == kMaxCapsets);
        EXPECT(g.count(cmd::GET_CAPSET_INFO) == kMaxCapsets);
    }
}

static void test_not_3d() {
    std::printf("no 3D\n");
    {
        // virtio-gpu-pci: VIRGL not negotiated. Not a single command is sent
        FakeGpu g;
        g.capsets = { virgl(capset::VIRGL2) };
        VirglReport r = probe(g, false);
        EXPECT(r.result == Virgl3d::NoVirglFeature && g.log.empty());
        EXPECT(r.capset_count == 0 && r.caps.capset_id == 0);
    }
    {
        FakeGpu g;
        VirglReport r = probe(g, true, 0);
        EXPECT(r.result == Virgl3d::NoCapsets && g.log.empty());
    }
    {
        // Only Venus and cross-domain: no VirGL capset, no context
        FakeGpu g;
        g.capsets = { { capset::VENUS, 1, std::vector<uint8_t>(160) },
                      { capset::CROSS_DOMAIN, 1, std::vector<uint8_t>(64) } };
        VirglReport r = probe(g);
        EXPECT(r.result == Virgl3d::NoVirglCapset && r.capset_count == 2);
        EXPECT(g.count(cmd::GET_CAPSET) == 0 && g.count(cmd::CTX_CREATE) == 0);
    }
    {
        // A VirGL capset with version 0 does not count
        FakeGpu g;
        Capset c = virgl(capset::VIRGL);
        c.version = 0;
        g.capsets = { c };
        VirglReport r = probe(g);
        EXPECT(r.result == Virgl3d::NoVirglCapset);
    }
}

static void test_capset_errors() {
    std::printf("capset errors\n");
    {
        FakeGpu g;
        g.capsets = { virgl(capset::VIRGL2) };
        g.refuse = cmd::GET_CAPSET_INFO;
        VirglReport r = probe(g);
        EXPECT(r.result == Virgl3d::CapsetRefused);
        EXPECT(r.failed_command == cmd::GET_CAPSET_INFO && r.failed_response == resp::ERR_UNSPEC);
        EXPECT(g.log.size() == 1);
    }
    {
        FakeGpu g;
        g.capsets = { virgl(capset::VIRGL2) };
        g.refuse = cmd::GET_CAPSET;
        g.refuse_with = resp::ERR_INVALID_PARAMETER;
        VirglReport r = probe(g);
        EXPECT(r.result == Virgl3d::CapsetRefused && r.failed_response == resp::ERR_INVALID_PARAMETER);
        EXPECT(g.count(cmd::CTX_CREATE) == 0);
    }
    {
        // Larger than the buffer: not asked for at all
        FakeGpu g;
        g.capsets = { virgl(capset::VIRGL2) };
        VirglReport r = probe(g, true, -1, 1000);
        EXPECT(r.result == Virgl3d::CapsetTooLarge && g.count(cmd::GET_CAPSET) == 0);
        EXPECT(g.protocol_errors == 0);
    }
    {
        // It returns less than virgl_caps_v1
        FakeGpu g;
        g.capsets = { virgl(capset::VIRGL2) };
        g.short_capset = 100;
        VirglReport r = probe(g);
        EXPECT(r.result == Virgl3d::BadCaps && r.caps.size == 100);
        EXPECT(g.count(cmd::CTX_CREATE) == 0);
    }
    {
        // VIRGL2 cut after v1: usable, without the v2 fields
        FakeGpu g;
        g.capsets = { virgl(capset::VIRGL2, "llvmpipe") };
        g.short_capset = kVirglCapsV1Size;
        VirglReport r = probe(g);
        EXPECT(r.result == Virgl3d::Ready && r.caps.max_texture_2d_size == 0 && r.caps.renderer[0] == 0);
    }
    {
        // max_version 0 inside the caps
        FakeGpu g;
        Capset c = virgl(capset::VIRGL);
        put32(c.data, 0, 0);
        g.capsets = { c };
        VirglReport r = probe(g);
        EXPECT(r.result == Virgl3d::BadCaps && g.count(cmd::CTX_CREATE) == 0);
    }
}

static void test_context_errors() {
    std::printf("context errors\n");
    {
        // Refused: nothing to destroy
        FakeGpu g;
        g.capsets = { virgl(capset::VIRGL2) };
        g.refuse = cmd::CTX_CREATE;
        VirglReport r = probe(g);
        EXPECT(r.result == Virgl3d::ContextRefused && r.failed_command == cmd::CTX_CREATE);
        EXPECT(g.count(cmd::CTX_DESTROY) == 0 && g.contexts.empty());
        EXPECT(r.caps.glsl_level == 450);   // the caps were read before
    }
    {
        // The submit is refused: the context is destroyed anyway
        FakeGpu g;
        g.capsets = { virgl(capset::VIRGL2) };
        g.refuse = cmd::SUBMIT_3D;
        VirglReport r = probe(g);
        EXPECT(r.result == Virgl3d::SubmitRefused && r.failed_command == cmd::SUBMIT_3D);
        EXPECT(g.count(cmd::CTX_DESTROY) == 1 && g.contexts.empty() && g.protocol_errors == 0);
    }
    {
        FakeGpu g;
        g.capsets = { virgl(capset::VIRGL2) };
        g.refuse = cmd::CTX_DESTROY;
        VirglReport r = probe(g);
        EXPECT(r.result == Virgl3d::DestroyRefused && r.failed_response == resp::ERR_UNSPEC);
    }
}

static void test_queue_failure() {
    std::printf("the device stops answering\n");
    const uint32_t at[] = { cmd::GET_CAPSET_INFO, cmd::GET_CAPSET, cmd::CTX_CREATE, cmd::SUBMIT_3D,
                            cmd::CTX_DESTROY };
    for (uint32_t c : at) {
        FakeGpu g;
        g.capsets = { virgl(capset::VIRGL2) };
        g.hang = c;
        VirglReport r = probe(g);
        EXPECT(r.result == Virgl3d::QueueFailed);
        EXPECT(r.failed_command == c && r.failed_response == 0);
        // Nothing sent after the silence: the probe returns at once
        EXPECT(g.log.back() == c);
        EXPECT(g.contexts.empty());
    }
}

static void test_contexts() {
    std::printf("contexts\n");
    FakeGpu g;
    EXPECT(CreateContext(g, 3, "a-name-longer-than-sixty-four-bytes-is-cut-to-sixty-three-plus-nul-xxxx") ==
           resp::OK_NODATA);
    EXPECT(g.last_create.nlen == 63 && g.last_create.debug_name[63] == 0);
    EXPECT(g.last_create.hdr.ctx_id == 3);
    EXPECT(CreateContext(g, 4, nullptr) == resp::OK_NODATA && g.last_create.nlen == 0);
    EXPECT(g.contexts.size() == 2);
    EXPECT(DestroyContext(g, 3) == resp::OK_NODATA);
    EXPECT(DestroyContext(g, 3) == resp::ERR_INVALID_CONTEXT_ID);
    EXPECT(DestroyContext(g, 4) == resp::OK_NODATA && g.contexts.empty());
    g.hang = cmd::CTX_CREATE;
    EXPECT(CreateContext(g, 5, "x") == 0);
}

static void test_renderer() {
    std::printf("host renderer\n");
    EXPECT(ClassifyRenderer(nullptr) == HostRenderer::Unknown);
    EXPECT(ClassifyRenderer("") == HostRenderer::Unknown);
    EXPECT(ClassifyRenderer("llvmpipe (LLVM 15.0.7, 256 bits)") == HostRenderer::Software);
    EXPECT(ClassifyRenderer("LLVMPIPE (LLVM 20.1.2, 256 bits)") == HostRenderer::Software);
    EXPECT(ClassifyRenderer("softpipe") == HostRenderer::Software);
    EXPECT(ClassifyRenderer("Mesa Software Rasterizer") == HostRenderer::Software);
    EXPECT(ClassifyRenderer("AMD Radeon RX 6600 (radeonsi, navi23)") == HostRenderer::Reported);
    EXPECT(ClassifyRenderer("D3D12 (Intel(R) UHD Graphics 620)") == HostRenderer::Reported);
}

int main() {
    test_ready();
    test_not_3d();
    test_capset_errors();
    test_context_errors();
    test_queue_failure();
    test_contexts();
    test_renderer();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
