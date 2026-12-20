// VirGL capability sets and contexts (#46). See
// include/drivers/gpu/virgl_probe.hpp and kernel/docs/virtio_gpu.md.

#include <drivers/gpu/virgl_probe.hpp>
#include <drivers/gpu/virtio_gpu_proto.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

namespace {

void Zero(void* p, uint32_t n) {
    uint8_t* b = (uint8_t*)p;
    for (uint32_t i = 0; i < n; ++i) b[i] = 0;
}

uint32_t Le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// Case-insensitive "does s contain word"
bool Contains(const char* s, const char* word) {
    for (; *s; ++s) {
        uint32_t i = 0;
        for (; word[i]; ++i) {
            char a = s[i], b = word[i];
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (a != b) break;
        }
        if (!word[i]) return true;
    }
    return false;
}

// End the probe: record the failing command and what it answered
bool Fail(VirglReport* out, Virgl3d why, uint32_t command, uint32_t response) {
    out->result = (response == 0 && command != 0) ? Virgl3d::QueueFailed : why;
    out->failed_command = command;
    out->failed_response = response;
    return false;
}

// Read the fields KOs uses; false when it is not a usable VirGL capset
bool ParseCaps(const uint8_t* data, uint32_t size, VirglCaps* caps) {
    caps->size = size;
    if (size < kVirglCapsV1Size) return false;
    caps->max_version = Le32(data + 0);
    caps->glsl_level = Le32(data + 264);
    caps->max_render_targets = Le32(data + 280);
    caps->max_samples = Le32(data + 284);
    if (caps->max_version == 0) return false;
    const uint32_t word = virgl_hw::FORMAT_R32G32B32A32_FLOAT / 32 * 4, bit = 1u << virgl_hw::FORMAT_R32G32B32A32_FLOAT % 32;
    caps->float_textures = (Le32(data + kVirglCapsSampler + word) & bit) && (Le32(data + kVirglCapsRender + word) & bit);
    if (caps->capset_id == capset::VIRGL2) {
        if (size >= kVirglCapsV2Texture2d + 4) caps->max_texture_2d_size = Le32(data + kVirglCapsV2Texture2d);
        if (size >= kVirglCapsV2Bits + 4) caps->bits = Le32(data + kVirglCapsV2Bits);
        if (size >= kVirglCapsV2Bits2 + 4) caps->bits_v2 = Le32(data + kVirglCapsV2Bits2);
        if (size >= kVirglCapsV2Renderer + sizeof caps->renderer) {
            uint32_t i = 0;
            for (; i + 1 < sizeof caps->renderer; ++i) {
                const char c = (char)data[kVirglCapsV2Renderer + i];
                if (!c) break;
                caps->renderer[i] = (c >= 0x20 && c < 0x7F) ? c : '?';
            }
            caps->renderer[i] = 0;
        }
    }
    return true;
}

} // namespace

const char* Virgl3dName(Virgl3d r) {
    switch (r) {
        case Virgl3d::NotTried: return "not tried";
        case Virgl3d::NoVirglFeature: return "the device does not offer VIRGL (2D only)";
        case Virgl3d::NoCapsets: return "VIRGL offered but no capability set";
        case Virgl3d::NoVirglCapset: return "no VirGL capability set";
        case Virgl3d::CapsetRefused: return "the capability set was refused";
        case Virgl3d::CapsetTooLarge: return "the capability set is too large";
        case Virgl3d::BadCaps: return "the VirGL capability set is malformed";
        case Virgl3d::ContextRefused: return "CTX_CREATE was refused";
        case Virgl3d::SubmitRefused: return "SUBMIT_3D was refused";
        case Virgl3d::DestroyRefused: return "CTX_DESTROY was refused";
        case Virgl3d::QueueFailed: return "the device stopped answering";
        case Virgl3d::Ready: return "ready";
    }
    return "?";
}

const char* HostRendererName(HostRenderer h) {
    switch (h) {
        case HostRenderer::Unknown: return "not reported";
        case HostRenderer::Software: return "software on the host CPU";
        case HostRenderer::Reported: return "reported by the host, not proven";
    }
    return "?";
}

HostRenderer ClassifyRenderer(const char* r) {
    if (!r || !*r) return HostRenderer::Unknown;
    if (Contains(r, "llvmpipe") || Contains(r, "softpipe") || Contains(r, "swrast") ||
        Contains(r, "software rasterizer")) return HostRenderer::Software;
    return HostRenderer::Reported;
}

uint32_t CreateContext(CommandPort& port, uint32_t ctx_id, const char* name) {
    CtxCreate c;
    Zero(&c, sizeof c);
    c.hdr.type = cmd::CTX_CREATE;
    c.hdr.ctx_id = ctx_id;
    uint32_t n = 0;
    if (name) for (; name[n] && n + 1 < sizeof c.debug_name; ++n) c.debug_name[n] = name[n];
    c.nlen = n;
    CtrlHeader r;
    Zero(&r, sizeof r);
    return port.Command(&c, sizeof c, &r, sizeof r, nullptr);
}

uint32_t DestroyContext(CommandPort& port, uint32_t ctx_id) {
    CtxDestroy c;
    Zero(&c, sizeof c);
    c.hdr.type = cmd::CTX_DESTROY;
    c.hdr.ctx_id = ctx_id;
    CtrlHeader r;
    Zero(&r, sizeof r);
    return port.Command(&c, sizeof c, &r, sizeof r, nullptr);
}

bool Probe(CommandPort& port, bool virgl_accepted, uint32_t num_capsets, uint32_t ctx_id,
           uint8_t* scratch, uint32_t scratch_len, VirglReport* out) {
    Zero(out, sizeof *out);
    if (!virgl_accepted) return Fail(out, Virgl3d::NoVirglFeature, 0, 0);
    if (num_capsets == 0) return Fail(out, Virgl3d::NoCapsets, 0, 0);

    // 1. What the device offers
    const uint32_t n = num_capsets < kMaxCapsets ? num_capsets : kMaxCapsets;
    for (uint32_t i = 0; i < n; ++i) {
        GetCapsetInfo q;
        Zero(&q, sizeof q);
        q.hdr.type = cmd::GET_CAPSET_INFO;
        q.capset_index = i;
        RespCapsetInfo a;
        Zero(&a, sizeof a);
        const uint32_t t = port.Command(&q, sizeof q, &a, sizeof a, nullptr);
        if (t != resp::OK_CAPSET_INFO) return Fail(out, Virgl3d::CapsetRefused, cmd::GET_CAPSET_INFO, t);
        out->capsets[i].id = a.capset_id;
        out->capsets[i].max_version = a.capset_max_version;
        out->capsets[i].max_size = a.capset_max_size;
        out->capset_count = i + 1;
    }

    // 2. VIRGL2 when there is one (it says more, e.g. the host renderer), else VIRGL
    const CapsetInfo* pick = nullptr;
    for (uint32_t i = 0; i < out->capset_count; ++i) {
        const CapsetInfo& c = out->capsets[i];
        if (c.max_version == 0) continue;
        if (c.id == capset::VIRGL2) { pick = &c; break; }
        if (c.id == capset::VIRGL && !pick) pick = &c;
    }
    if (!pick) return Fail(out, Virgl3d::NoVirglCapset, 0, 0);
    out->caps.capset_id = pick->id;
    out->caps.capset_version = pick->max_version;

    // 3. Its contents
    if (!scratch || scratch_len < sizeof(CtrlHeader) ||
        pick->max_size > scratch_len - sizeof(CtrlHeader)) {
        return Fail(out, Virgl3d::CapsetTooLarge, 0, 0);
    }
    GetCapset g;
    Zero(&g, sizeof g);
    g.hdr.type = cmd::GET_CAPSET;
    g.capset_id = pick->id;
    g.capset_version = pick->max_version;
    const uint32_t want = (uint32_t)sizeof(CtrlHeader) + pick->max_size;
    Zero(scratch, want);
    uint32_t written = 0;
    const uint32_t t = port.Command(&g, sizeof g, scratch, want, &written);
    if (t != resp::OK_CAPSET) return Fail(out, Virgl3d::CapsetRefused, cmd::GET_CAPSET, t);
    if (written > want) written = want;
    const uint32_t size = written > sizeof(CtrlHeader) ? written - (uint32_t)sizeof(CtrlHeader) : 0;
    if (!ParseCaps(scratch + sizeof(CtrlHeader), size, &out->caps)) return Fail(out, Virgl3d::BadCaps, 0, 0);
    out->host = ClassifyRenderer(out->caps.renderer);

    // 4. A context: created, given an empty command buffer, destroyed
    uint32_t r = CreateContext(port, ctx_id, "kos-probe");
    if (r != resp::OK_NODATA) return Fail(out, Virgl3d::ContextRefused, cmd::CTX_CREATE, r);

    CmdSubmit s;
    Zero(&s, sizeof s);
    s.hdr.type = cmd::SUBMIT_3D;
    s.hdr.ctx_id = ctx_id;
    CtrlHeader sr;
    Zero(&sr, sizeof sr);
    r = port.Command(&s, sizeof s, &sr, sizeof sr, nullptr);
    if (r != resp::OK_NODATA) {
        if (r != 0) DestroyContext(port, ctx_id);   // do not leave it behind
        return Fail(out, Virgl3d::SubmitRefused, cmd::SUBMIT_3D, r);
    }

    r = DestroyContext(port, ctx_id);
    if (r != resp::OK_NODATA) return Fail(out, Virgl3d::DestroyRefused, cmd::CTX_DESTROY, r);

    out->result = Virgl3d::Ready;
    return true;
}

}}}} // namespace kos::drivers::gpu::virtio_gpu
