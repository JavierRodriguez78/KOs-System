#ifndef KOS_TESTS_FAKE_VIRGL_HPP
#define KOS_TESTS_FAKE_VIRGL_HPP

// A simulated virtio-gpu and guest memory for the host tests of VirGL
// resources (#47) and drawing (#48).
//
// The simulated device keeps contexts and resources as virglrenderer does:
// each resource has its parameters, its guest backing (read through the
// physical addresses it was given) and its own storage on the "host". It
// checks every command (sizes, ids, a transfer outside the resource or of a
// resource not attached to the context, fences that do not increase) and
// counts what is malformed. It can refuse a chosen command, or stop
// answering at it as a timed-out queue does; after that it answers nothing
// and holds nothing.
//
// The simulated memory hands out page-aligned blocks with made-up physical
// addresses, contiguous or scattered, and tracks what is still allocated.

#include <drivers/gpu/virgl_resources.hpp>
#include <drivers/gpu/virtio_gpu_proto.hpp>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <deque>
#include <vector>
#include <cstdint>

using namespace kos::drivers::gpu::virtio_gpu;
using kos::common::uint8_t;
using kos::common::uint32_t;
using u64 = kos::common::uint64_t;

static int g_failed = 0, g_checks = 0;
#define EXPECT(...) do { ++g_checks; if (!(__VA_ARGS__)) { std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

// ---------------------------------------------------------------- memory

struct FakeMemory final : DmaMemory {
    struct Block { uint8_t* p; uint32_t bytes; u64 phys; };
    std::vector<Block> live;
    u64 next_phys = 0x01000000;
    bool scattered = false;        // pages of a block are not adjacent
    bool fail_alloc = false;
    bool fail_phys = false;
    int allocs = 0, frees = 0, bad_frees = 0;

    void* Alloc(uint32_t bytes) override {
        if (fail_alloc || bytes == 0 || bytes % 4096) return nullptr;
        uint8_t* p = (uint8_t*)std::aligned_alloc(4096, bytes);
        std::memset(p, 0xEE, bytes);          // not zeroed: Gpu3d must clear it
        live.push_back({ p, bytes, next_phys });
        next_phys += (u64)bytes * (scattered ? 2 : 1) + 0x10000;
        ++allocs;
        return p;
    }
    void Free(void* p, uint32_t bytes) override {
        for (size_t i = 0; i < live.size(); ++i) {
            if (live[i].p != p) continue;
            if (live[i].bytes != bytes) ++bad_frees;
            std::free(p);
            live.erase(live.begin() + (long)i);
            ++frees;
            return;
        }
        ++bad_frees;
    }
    u64 PagePhys(const void* p) override {
        if (fail_phys) return 0;
        for (const Block& b : live) {
            if (p < b.p || p >= b.p + b.bytes) continue;
            const u64 page = (u64)((const uint8_t*)p - b.p) / 4096;
            return b.phys + page * 4096 * (scattered ? 2 : 1);
        }
        return 0;
    }
    // The host address of guest physical `phys` for `len` bytes, or nullptr
    uint8_t* Resolve(u64 phys, uint32_t len) const {
        for (const Block& b : live) {
            const uint32_t pages = b.bytes / 4096;
            for (uint32_t k = 0; k < pages; ++k) {
                const u64 start = b.phys + (u64)k * 4096 * (scattered ? 2 : 1);
                if (phys < start || phys >= start + 4096) continue;
                const u64 off = phys - start;
                if (off + len > 4096 && scattered) return nullptr;
                if (k * 4096ull + off + len > b.bytes) return nullptr;
                return b.p + k * 4096 + off;
            }
        }
        return nullptr;
    }
    uint32_t LiveBytes() const {
        uint32_t n = 0;
        for (const Block& b : live) n += b.bytes;
        return n;
    }
    ~FakeMemory() { for (Block& b : live) std::free(b.p); }
};

// ---------------------------------------------------------------- device

struct FakeGpu final : CommandPort {
    struct Res {
        uint32_t target, format, bind, width, height, flags;
        std::vector<MemEntry> backing;
        std::vector<uint8_t> host;     // the device's own copy
        std::set<uint32_t> in;         // contexts it is attached to
        bool hollow = false;           // created without memory: holds nothing
    };
    FakeMemory* mem = nullptr;
    std::set<uint32_t> contexts;
    std::map<uint32_t, size_t> born;        // when each was created: ids are used again
    std::map<uint32_t, Res> res;
    std::vector<uint32_t> log;
    std::map<uint32_t, int> reads, writes;  // transfers from and to the device, by resource (#277)
    uint32_t refuse = 0, refuse_skip = 0;   // refuse `refuse` after letting refuse_skip of them through
    uint32_t refuse_with = resp::ERR_UNSPEC;
    uint32_t hang = 0, hang_skip = 0;       // the same, for silence
    bool dead = false;
    bool no_fence_echo = false;
    bool corrupt_download = false;
    u64 last_fence = 0;
    // The device's memory for textures. Over it a creation is still answered
    // OK, as QEMU does: transfers then move nothing
    u64 capacity = ~0ull;
    int protocol_errors = 0;
    uint32_t max_entries = 0;               // the largest ATTACH_BACKING seen
    uint32_t last_entries = 0;
    TransferHost3d last_transfer = {};
    // Bytes of buffers drawn since the last fence: the host writes buffers
    // without waiting for the GPU (GL_MAP_UNSYNCHRONIZED_BIT)
    struct Busy { uint32_t res, from, to; };
    std::vector<Busy> busy;
    int overwritten = 0;                    // uploads over them
    // What the display shows: the scanout's resource, and its pixels as of
    // the last RESOURCE_FLUSH of each part
    uint32_t scanout = 0;
    std::vector<uint32_t> screen;
    Rect last_flush = {};
    // The renderer: what a SUBMIT_3D with commands does (none: nothing)
    std::function<void(uint32_t ctx, const uint32_t* dwords, uint32_t count)> on_submit;

    static uint32_t Bpp(const Res& r) { return r.target == virgl_hw::TARGET_BUFFER ? 1 : r.format == virgl_hw::FORMAT_R32G32B32A32_FLOAT ? 16 : 4; }

    // Walk the backing: call f(host pointer, resource offset of that byte run)
    bool Copy(Res& r, u64 offset, uint8_t* host, uint32_t len, bool to_host) {
        u64 pos = 0;
        for (const MemEntry& e : r.backing) {
            if (offset < pos + e.length && len) {
                const u64 in = offset - pos;
                uint32_t n = (uint32_t)(e.length - in);
                if (n > len) n = len;
                uint8_t* g = mem->Resolve(e.addr + in, n);
                if (!g) {
                    // A scattered range: page by page
                    for (uint32_t k = 0; k < n; ++k) {
                        uint8_t* b = mem->Resolve(e.addr + in + k, 1);
                        if (!b) return false;
                        if (to_host) host[k] = *b; else *b = host[k];
                    }
                } else if (to_host) std::memcpy(host, g, n);
                else std::memcpy(g, host, n);
                host += n;
                offset += n;
                len -= n;
            }
            pos += e.length;
        }
        return len == 0;
    }

    // Posted commands run in order: when one is polled, or before a command
    // that waits. `hold`: their answers do not come back, and they only run
    // before one that waits, as behind a busy GPU
    struct Posted { uint32_t ticket; std::vector<uint8_t> cmd; bool ran, forgotten; uint32_t type; CtrlHeader answer; };
    std::deque<Posted> posted;
    uint32_t next_ticket = 1, max_posted = 0, places = 4;
    int early_reads = 0;                // posted behind work that is not finished
    bool hold = false;
    void RunPosted(size_t n) {
        for (size_t i = 0; i < n && i < posted.size(); ++i) {
            Posted& p = posted[i];
            if (p.ran) continue;
            p.ran = true;
            p.type = Run(p.cmd.data(), (uint32_t)p.cmd.size(), &p.answer, sizeof p.answer, nullptr);
        }
    }
    uint32_t Post(const void* cmd, uint32_t len) override {
        if (dead) return kNoDevice;
        for (size_t i = 0; i < posted.size() && !hold;) {
            if (!posted[i].forgotten) { ++i; continue; }
            RunPosted(i + 1);
            posted.erase(posted.begin() + (long)i);
        }
        if (posted.size() >= places) return kNoRoom;
        early_reads += ((const CtrlHeader*)cmd)->type == kos::drivers::gpu::virtio_gpu::cmd::TRANSFER_FROM_HOST_3D && !posted.empty();
        const uint8_t* b = (const uint8_t*)cmd;
        posted.push_back({ next_ticket++, std::vector<uint8_t>(b, b + len), false, false, 0, {} });
        if (posted.size() > max_posted) max_posted = (uint32_t)posted.size();
        return posted.back().ticket;
    }
    uint32_t Poll(uint32_t ticket, void* resp, uint32_t len) override {
        if (dead) return 0;
        for (size_t i = 0; i < posted.size(); ++i) {
            if (posted[i].ticket != ticket || posted[i].forgotten) continue;
            if (hold) return kPending;
            RunPosted(i + 1);
            const Posted p = posted[i];
            posted.erase(posted.begin() + (long)i);
            std::memcpy(resp, &p.answer, len);
            return p.type;
        }
        ++protocol_errors;                  // asked twice, or never posted
        return 0;
    }
    void Forget(uint32_t ticket) override {
        for (Posted& p : posted) if (p.ticket == ticket) p.forgotten = true;
    }
    uint32_t Command(const void* cmd, uint32_t cmd_len, void* resp, uint32_t resp_len,
                     uint32_t* written) override {
        RunPosted(posted.size());
        return Run(cmd, cmd_len, resp, resp_len, written);
    }

    uint32_t Run(const void* cmd, uint32_t cmd_len, void* resp, uint32_t resp_len, uint32_t* written) {
        if (written) *written = 0;
        if (dead) return 0;
        const CtrlHeader* h = (const CtrlHeader*)cmd;
        log.push_back(h->type);
        if (h->type == hang && hang_skip-- == 0) {
            dead = true;
            contexts.clear();                // the reset drops everything
            res.clear();
            return 0;
        }
        std::memset(resp, 0, resp_len);
        CtrlHeader* r = (CtrlHeader*)resp;
        auto answer = [&](uint32_t type) {
            r->type = type;
            if ((h->flags & FLAG_FENCE) && type == resp::OK_NODATA && !no_fence_echo) {
                r->flags = FLAG_FENCE;
                r->fence_id = h->fence_id;
                r->ctx_id = h->ctx_id;
            }
            if (written) *written = sizeof(CtrlHeader);
            return type;
        };
        if (h->flags & FLAG_FENCE) {
            if (h->fence_id <= last_fence) ++protocol_errors;
            last_fence = h->fence_id;
            busy.clear();
        }
        if (h->type == refuse && refuse_skip-- == 0) return answer(refuse_with);
        switch (h->type) {
            case cmd::CTX_CREATE:
                if (cmd_len != sizeof(CtxCreate) || h->ctx_id == 0 || contexts.count(h->ctx_id)) break;
                contexts.insert(h->ctx_id);
                born[h->ctx_id] = log.size();
                return answer(resp::OK_NODATA);
            case cmd::CTX_DESTROY:
                if (!contexts.count(h->ctx_id)) break;
                contexts.erase(h->ctx_id);
                for (auto& kv : res) kv.second.in.erase(h->ctx_id);
                return answer(resp::OK_NODATA);
            case cmd::RESOURCE_CREATE_3D: {
                const ResourceCreate3d* c = (const ResourceCreate3d*)cmd;
                if (cmd_len != sizeof *c || c->resource_id == 0 || res.count(c->resource_id)) break;
                const bool buffer = c->target == virgl_hw::TARGET_BUFFER;
                if (buffer ? (c->format != virgl_hw::FORMAT_R8_UNORM || c->height != 1)
                           : (c->target != virgl_hw::TARGET_TEXTURE_2D ||
                              (c->format != virgl_hw::FORMAT_B8G8R8A8_UNORM &&
                               c->format != virgl_hw::FORMAT_R32G32B32A32_FLOAT &&
                               c->format != virgl_hw::FORMAT_S8_UINT_Z24_UNORM))) break;
                if (c->depth != 1 || c->array_size != 1 || c->last_level || c->nr_samples || !c->bind) break;
                Res n;
                n.target = c->target; n.format = c->format; n.bind = c->bind;
                n.width = c->width; n.height = c->height; n.flags = c->flags;
                u64 held = 0;
                for (const auto& kv : res) held += kv.second.hollow ? 0 : kv.second.host.size();
                n.hollow = !buffer && held + (u64)c->width * c->height * Bpp(n) > capacity;
                n.host.assign((size_t)c->width * c->height * Bpp(n), 0);
                res[c->resource_id] = n;
                for (Busy& b : busy) if (b.res == c->resource_id) b.to = b.from;    // another's, freed
                return answer(resp::OK_NODATA);
            }
            case cmd::RESOURCE_ATTACH_BACKING: {
                const ResourceAttachBacking* a = (const ResourceAttachBacking*)cmd;
                if (cmd_len < sizeof *a || cmd_len != sizeof *a + a->nr_entries * sizeof(MemEntry)) break;
                auto it = res.find(a->resource_id);
                if (it == res.end()) return answer(resp::ERR_INVALID_RESOURCE_ID);
                if (!it->second.backing.empty() || a->nr_entries == 0) break;
                const MemEntry* e = (const MemEntry*)(a + 1);
                u64 total = 0;
                for (uint32_t i = 0; i < a->nr_entries; ++i) {
                    if (!mem->Resolve(e[i].addr, 1) || !mem->Resolve(e[i].addr + e[i].length - 1, 1)) {
                        ++protocol_errors;
                        return answer(resp::ERR_INVALID_PARAMETER);
                    }
                    total += e[i].length;
                }
                // Less than the whole: only a loan (Gpu3d::Stage), to a texture already in use
                if (total < it->second.host.size() && it->second.in.empty()) break;
                it->second.backing.assign(e, e + a->nr_entries);
                last_entries = a->nr_entries;
                if (a->nr_entries > max_entries) max_entries = a->nr_entries;
                return answer(resp::OK_NODATA);
            }
            case cmd::RESOURCE_DETACH_BACKING: {
                const ResourceUnref* u = (const ResourceUnref*)cmd;
                auto it = res.find(u->resource_id);
                if (cmd_len != sizeof *u || it == res.end()) return answer(resp::ERR_INVALID_RESOURCE_ID);
                if (it->second.backing.empty()) break;
                it->second.backing.clear();
                return answer(resp::OK_NODATA);
            }
            case cmd::CTX_ATTACH_RESOURCE:
            case cmd::CTX_DETACH_RESOURCE: {
                const CtxResource* a = (const CtxResource*)cmd;
                if (cmd_len != sizeof *a) break;
                if (!contexts.count(h->ctx_id)) return answer(resp::ERR_INVALID_CONTEXT_ID);
                auto it = res.find(a->resource_id);
                if (it == res.end()) return answer(resp::ERR_INVALID_RESOURCE_ID);
                if (h->type == cmd::CTX_ATTACH_RESOURCE) it->second.in.insert(h->ctx_id);
                else if (!it->second.in.erase(h->ctx_id)) break;
                return answer(resp::OK_NODATA);
            }
            case cmd::SET_SCANOUT: {
                const SetScanout* s = (const SetScanout*)cmd;
                if (cmd_len != sizeof *s || s->scanout_id) return answer(resp::ERR_INVALID_SCANOUT_ID);
                auto it = res.find(s->resource_id);
                if (it == res.end()) return answer(resp::ERR_INVALID_RESOURCE_ID);
                if (!(it->second.flags & virgl_hw::RESOURCE_Y_0_TOP) || s->r.x || s->r.y ||
                    s->r.width != it->second.width || s->r.height != it->second.height) break;
                scanout = s->resource_id;
                screen.assign((size_t)s->r.width * s->r.height, 0xDEADBEEF);
                return answer(resp::OK_NODATA);
            }
            case cmd::RESOURCE_FLUSH: {
                const ResourceFlush* f = (const ResourceFlush*)cmd;
                auto it = res.find(f->resource_id);
                if (cmd_len != sizeof *f || it == res.end()) return answer(resp::ERR_INVALID_RESOURCE_ID);
                const Res& rs = it->second;
                if (!f->r.width || !f->r.height || f->r.x + f->r.width > rs.width || f->r.y + f->r.height > rs.height) break;
                last_flush = f->r;
                if (f->resource_id == scanout)
                    for (uint32_t y = f->r.y; y < f->r.y + f->r.height; ++y)
                        std::memcpy(&screen[y * rs.width + f->r.x], &rs.host[((size_t)y * rs.width + f->r.x) * 4], f->r.width * 4);
                return answer(resp::OK_NODATA);
            }
            case cmd::RESOURCE_UNREF: {
                if (((const ResourceUnref*)cmd)->resource_id == scanout) scanout = 0;
                const ResourceUnref* u = (const ResourceUnref*)cmd;
                if (cmd_len != sizeof *u || !res.erase(u->resource_id)) return answer(resp::ERR_INVALID_RESOURCE_ID);
                return answer(resp::OK_NODATA);
            }
            case cmd::TRANSFER_TO_HOST_3D:
            case cmd::TRANSFER_FROM_HOST_3D: {
                const TransferHost3d* t = (const TransferHost3d*)cmd;
                last_transfer = *t;
                if (cmd_len != sizeof *t) break;
                auto it = res.find(t->resource_id);
                if (it == res.end()) return answer(resp::ERR_INVALID_RESOURCE_ID);
                Res& rs = it->second;
                // virglrenderer: a transfer in a context needs the resource attached to it
                if (!contexts.count(h->ctx_id) || !rs.in.count(h->ctx_id) || rs.backing.empty()) {
                    ++protocol_errors;
                    break;
                }
                const Box& b = t->box;
                if (!b.w || !b.h || b.d != 1 || b.z || b.x + b.w > rs.width || b.y + b.h > rs.height) {
                    ++protocol_errors;
                    break;
                }
                const uint32_t bpp = Bpp(rs);
                const bool buffer = rs.target == virgl_hw::TARGET_BUFFER;
                if (buffer ? (t->stride != 0 || t->offset != b.x) : (t->stride != rs.width * bpp)) {
                    ++protocol_errors;
                    break;
                }
                const bool up = h->type == cmd::TRANSFER_TO_HOST_3D;
                ++(up ? writes : reads)[t->resource_id];
                if (rs.hollow) return answer(resp::OK_NODATA);
                if (up && buffer)
                    for (const Busy& u : busy) overwritten += u.res == t->resource_id && b.x < u.to && u.from < b.x + b.w;
                for (uint32_t y = 0; y < b.h; ++y) {
                    const u64 goff = t->offset + (u64)y * t->stride;
                    uint8_t* hostrow = &rs.host[((size_t)(b.y + y) * rs.width + b.x) * bpp];
                    if (!Copy(rs, goff, hostrow, b.w * bpp, up)) { ++protocol_errors; break; }
                }
                if (!up && corrupt_download) {
                    std::vector<uint8_t> one(1, 0x5A);
                    Copy(rs, t->offset, one.data(), 1, false);
                }
                return answer(resp::OK_NODATA);
            }
            case cmd::SUBMIT_3D:
                if (cmd_len < sizeof(CmdSubmit)) break;
                if (!contexts.count(h->ctx_id)) return answer(resp::ERR_INVALID_CONTEXT_ID);
                {
                    const CmdSubmit* s = (const CmdSubmit*)cmd;
                    if (s->size % 4 || cmd_len != sizeof *s + s->size) break;
                    // As QEMU: OK whatever the renderer made of the commands
                    if (on_submit && s->size) on_submit(h->ctx_id, (const uint32_t*)(s + 1), s->size / 4);
                }
                return answer(resp::OK_NODATA);
        }
        ++protocol_errors;
        return answer(resp::ERR_UNSPEC);
    }

    size_t count(uint32_t type) const {
        size_t k = 0;
        for (uint32_t t : log) k += t == type;
        return k;
    }
};

struct Rig {
    FakeMemory mem;
    FakeGpu gpu;
    Gpu3d g3d;
    explicit Rig(uint32_t max_texture = 16384) {
        gpu.mem = &mem;
        g3d.Init(&gpu, &mem, max_texture);
    }
    uint32_t Open() {
        uint32_t c = 0;
        EXPECT(g3d.OpenContext("t", &c) == Gpu3dResult::Ok && c != 0);
        return c;
    }
    // Nothing alive anywhere
    bool Clean() const {
        return gpu.res.empty() && gpu.contexts.empty() && mem.live.empty() &&
               g3d.GetStats().resources == 0 && g3d.GetStats().bytes == 0 && g3d.GetStats().device_bytes == 0 && g3d.GetStats().contexts == 0;
    }
};

#endif
