// Simulated HDA controller and codecs shared by the host tests.

#ifndef KOS_TESTS_HDA_FAKE_HDA_HPP
#define KOS_TESTS_HDA_FAKE_HDA_HPP

#include <drivers/audio/hda/hda_codec.hpp>
#include <drivers/audio/hda/hda_path.hpp>
#include <drivers/audio/hda/hda_stream.hpp>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <map>
#include <deque>
#include <tuple>
#include <memory>

using namespace kos::drivers::audio::hda;
using kos::common::uint8_t;
using kos::common::uint16_t;
using kos::common::uint32_t;
#include <cstdint>      // the tests use std::uint64_t (kos::common::uint64_t differs on 64-bit hosts)
using kos::common::int16_t;

static int g_failed = 0;
// Variadic so that braces with commas ({a, b}) can appear in the condition
#define EXPECT(...) do { if (!(__VA_ARGS__)) { std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

// ---------------------------------------------------------------- codec model

struct FakeNode {
    std::map<uint32_t, uint32_t> params;   // GET_PARAMETER id -> value
    uint32_t config = 0, pin_ctl = 0, conn_select = 0, power = 0;
    std::vector<uint32_t> conn_entries;    // raw entries (range bit included)
    bool long_form = false;
    // State changed by SET verbs
    uint32_t format = 0, stream = 0, eapd = 0;
    std::map<std::tuple<bool, uint32_t, bool>, uint32_t> amps;   // (output, index, left) -> gain|mute
};

// Verbs a codec accepts without storing (as QEMU does for some)
enum FakeIgnore : uint32_t { kIgnoreNone = 0, kIgnoreFormat = 1, kIgnoreAmps = 2, kIgnoreSelect = 4, kIgnorePinCtl = 8 };

struct FakeCodec {
    std::map<uint32_t, FakeNode> nodes;
    uint32_t ignore = kIgnoreNone;
    uint32_t power_delay = 0;          // GET_POWER_STATE polls before the actual state follows
    uint32_t power_polls = 0;
    std::vector<uint32_t> log;         // every command received

    // Bits 19:16 hold a 4-bit verb, or the top nibble (7 or F) of a 12-bit one
    static bool IsVerb4(uint32_t cmd) {
        const uint32_t v = (cmd >> 16) & 0xF;
        return v == verb::SET_CONVERTER_FORMAT || v == verb::SET_AMP_GAIN_MUTE ||
               v == verb::GET_CONVERTER_FORMAT || v == verb::GET_AMP_GAIN_MUTE;
    }
    static bool IsSet(uint32_t cmd) {
        if (IsVerb4(cmd)) { const uint32_t v = (cmd >> 16) & 0xF; return v == verb::SET_CONVERTER_FORMAT || v == verb::SET_AMP_GAIN_MUTE; }
        return ((cmd >> 8) & 0xF00) == 0x700;
    }

    uint32_t Answer(uint32_t cmd) {
        log.push_back(cmd);
        const uint32_t nid = (cmd >> 20) & 0xFF;
        auto it = nodes.find(nid);
        if (it == nodes.end()) return 0;
        FakeNode& n = it->second;
        if (IsVerb4(cmd)) {
            const uint32_t v = (cmd >> 16) & 0xF, pl = cmd & 0xFFFF;
            switch (v) {
                case verb::SET_CONVERTER_FORMAT: if (!(ignore & kIgnoreFormat)) n.format = pl; return 0;
                case verb::GET_CONVERTER_FORMAT: return n.format;
                case verb::SET_AMP_GAIN_MUTE: {
                    if (ignore & kIgnoreAmps) return 0;
                    const uint32_t idx = (pl >> 8) & 0xF, val = pl & 0xFF;
                    for (int out = 0; out < 2; ++out) {
                        if (!(pl & (out ? AMP_SET_OUTPUT : AMP_SET_INPUT))) continue;
                        if (pl & AMP_SET_LEFT) n.amps[{out != 0, idx, true}] = val;
                        if (pl & AMP_SET_RIGHT) n.amps[{out != 0, idx, false}] = val;
                    }
                    return 0;
                }
                case verb::GET_AMP_GAIN_MUTE: {
                    auto a = n.amps.find({(pl & AMP_GET_OUTPUT) != 0, pl & 0xF, (pl & AMP_GET_LEFT) != 0});
                    return a == n.amps.end() ? AMP_MUTE : a->second;   // power-on default: muted
                }
            }
            return 0;
        }
        const uint32_t v = (cmd >> 8) & 0xFFF, pl = cmd & 0xFF;
        switch (v) {
            case verb::GET_PARAMETER: {
                if (pl == param::CONN_LIST_LEN && !n.conn_entries.empty())
                    return (uint32_t)n.conn_entries.size() | (n.long_form ? 0x80u : 0u);
                auto p = n.params.find(pl);
                return p == n.params.end() ? 0 : p->second;
            }
            case verb::GET_CONN_LIST: {
                const uint32_t per = n.long_form ? 2 : 4, bits = n.long_form ? 16 : 8;
                const uint32_t first = pl - pl % per;
                uint32_t r = 0;
                for (uint32_t i = 0; i < per && first + i < n.conn_entries.size(); ++i)
                    r |= n.conn_entries[first + i] << (i * bits);
                return r;
            }
            case verb::GET_CONN_SELECT:      return n.conn_select;
            case verb::SET_CONN_SELECT:      if (!(ignore & kIgnoreSelect)) n.conn_select = pl; return 0;
            case verb::GET_POWER_STATE: {
                if (power_polls < power_delay) { ++power_polls; return (n.power & 0xF) | 0x30; }   // still D3
                return (n.power & 0xF) | (n.power & 0xF) << 4;
            }
            case verb::SET_POWER_STATE:      n.power = pl & 0xF; power_polls = 0; return 0;
            case verb::GET_PIN_CONTROL:      return n.pin_ctl;
            case verb::SET_PIN_CONTROL:      if (!(ignore & kIgnorePinCtl)) n.pin_ctl = pl; return 0;
            case verb::GET_CONFIG_DEFAULT:   return n.config;
            case verb::GET_CONVERTER_STREAM: return n.stream;
            case verb::SET_CONVERTER_STREAM: n.stream = pl; return 0;
            case verb::GET_EAPD_BTL:         return n.eapd;
            case verb::SET_EAPD_BTL:         n.eapd = pl; return 0;
        }
        return 0;
    }
};

// The codec QEMU's hda-duplex presents (hw/audio/hda-codec.c), as the kernel
// read it in QEMU.
inline FakeCodec QemuDuplex() {
    FakeCodec c;
    c.ignore = kIgnorePinCtl;          // QEMU refuses to change pin control
    const uint32_t pcm = 0x000201FC;   // as seen: 16..96 kHz, 16 bit
    c.nodes[0].params = {{param::VENDOR_ID, 0x1AF40022}, {param::REVISION_ID, 0x00100101}, {param::NODE_COUNT, 0x00010001}};
    c.nodes[1].params = {{param::FG_TYPE, 0x01}, {param::NODE_COUNT, 0x00020004}, {param::PCM, pcm},
                         {param::STREAM_FORMATS, 1}, {param::AMP_IN_CAP, 0}, {param::AMP_OUT_CAP, 0}};
    c.nodes[2].params = {{param::WIDGET_CAP, 0x0000001D}, {param::PCM, pcm}, {param::STREAM_FORMATS, 1},
                         {param::AMP_OUT_CAP, 0x80004A4A}};
    c.nodes[3].params = {{param::WIDGET_CAP, 0x00400101}, {param::PIN_CAP, 0x10}};
    c.nodes[3].config = 0x00004010; c.nodes[3].pin_ctl = 0x40; c.nodes[3].conn_entries = {0x02};
    c.nodes[4].params = {{param::WIDGET_CAP, 0x0010011B}, {param::PCM, pcm}, {param::STREAM_FORMATS, 1},
                         {param::AMP_IN_CAP, 0x80004A4A}};
    c.nodes[4].conn_entries = {0x05};
    c.nodes[5].params = {{param::WIDGET_CAP, 0x00400001}, {param::PIN_CAP, 0x20}};
    c.nodes[5].config = 0x00805020; c.nodes[5].pin_ctl = 0x20;
    return c;
}

// The text the kernel logged for hda-duplex in QEMU
static const std::vector<std::string> kQemuDuplexText = {
    "codec 0: vendor 0x1af4 device 0x0022 rev 0x00100101, 1 function group(s), 4 widgets, 31 commands",
    "  group 0x01 audio, nodes 0x02+4 rates 16000,22050,32000,44100,48000,88200,96000 bits 16",
    "    0x02 audio-out stereo rates 16000,22050,32000,44100,48000,88200,96000 bits 16 out-amp 75 steps mute",
    "    0x03 pin stereo line-out/jack [out] cfg 0x00004010 ctl 0x40 <- 0x02",
    "    0x04 audio-in stereo rates 16000,22050,32000,44100,48000,88200,96000 bits 16 in-amp 75 steps mute <- 0x05",
    "    0x05 pin stereo line-in/jack [in] cfg 0x00805020 ctl 0x20",
};

// ---------------------------------------------------------------- controller model

struct Pending { uint32_t due; uint32_t resp; uint32_t ex; };

// DMA pages in host memory with made-up physical addresses. Freed pages are
// poisoned and remembered, so reads of freed memory by the simulated DMA
// engine are caught.
class FakeDma final : public DmaAllocator {
public:
    struct Page { std::unique_ptr<uint8_t[]> mem; bool freed = false; };
    std::map<uint32_t, Page> pages;     // phys -> page
    uint32_t next_phys = 0x01000000;
    uint32_t allocs = 0, frees = 0;
    uint32_t fail_after = 0xFFFFFFFFu;   // allocations that succeed before failing
    bool Alloc(DmaPage* p) override {
        if (allocs >= fail_after) return false;
        ++allocs;
        Page pg;
        pg.mem.reset(new uint8_t[kPageBytes]);
        std::memset(pg.mem.get(), 0xA5, kPageBytes);   // not zero: Open must clear it
        p->cpu = pg.mem.get();
        p->phys = next_phys;
        pages[next_phys] = std::move(pg);
        next_phys += kPageBytes;
        return true;
    }
    void Free(const DmaPage& p) override {
        auto it = pages.find(p.phys);
        if (it == pages.end() || it->second.freed) { ++bad_frees; return; }
        it->second.freed = true;
        std::memset(it->second.mem.get(), 0x5A, kPageBytes);
        ++frees;
    }
    uint32_t bad_frees = 0;
    uint32_t Live() const { uint32_t n = 0; for (auto& kv : pages) if (!kv.second.freed) ++n; return n; }
    // Controller side: read at a physical address; counts reads of freed pages
    bool Read(uint32_t phys, void* out, uint32_t n, uint32_t* violations) {
        auto it = pages.upper_bound(phys);
        if (it == pages.begin()) { ++*violations; return false; }
        --it;
        if (phys + n > it->first + kPageBytes) { ++*violations; return false; }
        if (it->second.freed) ++*violations;
        std::memcpy(out, it->second.mem.get() + (phys - it->first), n);
        return true;
    }
};

class FakeLock final : public StreamLock {
public:
    uint32_t depth = 0, max_depth = 0, locks = 0;
    uint32_t Lock() override { ++locks; if (++depth > max_depth) max_depth = depth; return 0; }
    void Unlock(uint32_t) override { --depth; }
};

class FakeController final : public RegisterIo {
public:
    // Behaviour
    bool qemu_mode = true;            // CORBRP reset self-clears; stall after RINTCNT unless RINTFL cleared
    bool rst_stuck = false;           // CORBRP reset bit never clears
    bool run_stuck_off = false;       // CORB RUN never reads back as 1
    bool immediate_supported = true;
    uint8_t ring_caps = RINGSIZE_CAP_2 | RINGSIZE_CAP_16 | RINGSIZE_CAP_256;
    uint32_t latency_us = 0;          // codec response latency
    std::map<uint32_t, FakeCodec> codecs;
    std::map<uint32_t, uint32_t> late;   // command index -> extra delay (us)
    std::map<uint32_t, bool> drop;       // command index -> no response
    uint32_t answer_limit = 0xFFFFFFFFu; // responses after which codecs fall silent
    bool unsolicited_before_each = false;
    bool foreign_before_each = false;    // a response from codec 7 before each real one

    // Stream DMA engine (one output descriptor)
    FakeDma* dma_pages = nullptr;        // where BDL and buffers are read from
    uint32_t stream_sd = 0;              // descriptor offset emulated (0: none)
    bool run_ignores_clear = false;      // RUN cannot be cleared, a stream reset stops it
    bool run_stuck_hard = false;         // nothing stops it
    bool srst_stuck = false;             // stream reset never completes
    uint32_t dese_after_frames = 0;      // raise a descriptor error after this many frames
    uint32_t fifoe_after_frames = 0;
    uint16_t fifo_bytes = 256;           // SD_FIFOS: the engine fetches this far ahead of LPIB
    std::vector<int16_t> played;         // every sample the engine sent to the codec
    uint32_t dma_violations = 0;         // reads outside live DMA pages
    uint32_t frames_consumed = 0;

    // Observations
    uint32_t now = 1000;
    uint32_t commands = 0;            // commands taken from the CORB or ICOI
    uint32_t stalls = 0;
    alignas(128) uint8_t dma[kDmaBytes];
    static constexpr uint32_t kDmaPhys = 0x00200000;

    FakeController() { std::memset(regs_, 0, sizeof regs_); std::memset(dma, 0xEE, sizeof dma);
                       regs_[CORBSIZE] = ring_caps; regs_[RIRBSIZE] = ring_caps; }
    void ApplyCaps() { regs_[CORBSIZE] = ring_caps; regs_[RIRBSIZE] = ring_caps; }
    DmaBuffer Buffer() { return DmaBuffer{dma, kDmaPhys, 0}; }

    uint8_t Read8(uint32_t o) override { Tick(); return regs_[o]; }
    uint16_t Read16(uint32_t o) override {
        Tick();
        if (stream_sd && o == stream_sd + SD_FIFOS) return fifo_bytes;
        return Get16(o);
    }
    uint32_t Read32(uint32_t o) override {
        Tick();
        if (o == INTSTS) return IntSts();
        return Get16(o) | (uint32_t)Get16(o + 2) << 16;
    }
    void Write8(uint32_t o, uint8_t v) override {
        Tick();
        if (stream_sd && o == stream_sd + SD_CTL) { WriteSdCtl(v); return; }
        if (stream_sd && o == stream_sd + SD_STS) { regs_[o] = (uint8_t)(regs_[o] & ~v); return; }
        if (o == RIRBSTS) {
            const uint8_t old = regs_[o];
            regs_[o] = (uint8_t)(old & ~v);
            if ((old & RIRBSTS_RINTFL) && !(regs_[o] & RIRBSTS_RINTFL)) { rirb_count_ = 0; RunCorb(); }
            return;
        }
        if (o == CORBSTS) { regs_[o] = (uint8_t)(regs_[o] & ~v); return; }
        if (o == CORBSIZE || o == RIRBSIZE) { regs_[o] = (uint8_t)((regs_[o] & 0xF0) | (v & 0x3)); return; }
        if (o == CORBCTL && run_stuck_off) v &= (uint8_t)~CORBCTL_RUN;
        regs_[o] = v;
        if (o == CORBCTL || o == RIRBCTL) RunCorb();
    }
    void Write16(uint32_t o, uint16_t v) override {
        Tick();
        if (o == CORBRP) {
            if (v & CORBRP_RST) { corb_rp_ = 0; Put16(o, qemu_mode ? 0 : CORBRP_RST); }
            else if (!rst_stuck) Put16(o, (uint16_t)corb_rp_);
            return;
        }
        if (o == RIRBWP) { if (v & RIRBWP_RST) { rirb_wp_ = 0; Put16(RIRBWP, 0); } return; }
        if (o == ICIS) {
            uint16_t s = Get16(ICIS);
            if (v & ICIS_IRV) s &= (uint16_t)~ICIS_IRV;
            if ((v & ICIS_ICB) && immediate_supported) {
                const uint32_t cmd = Get16(ICOI) | (uint32_t)Get16(ICOI + 2) << 16;
                uint32_t r, ex;
                if (Respond(cmd, &r, &ex)) { Put16(ICII, (uint16_t)r); Put16(ICII + 2, (uint16_t)(r >> 16)); s |= ICIS_IRV; }
                else s |= ICIS_ICB;                         // busy forever: codec silent
            }
            Put16(ICIS, s);
            return;
        }
        Put16(o, v);
        if (o == CORBWP) RunCorb();
    }
    void Write32(uint32_t o, uint32_t v) override { Tick(); Put16(o, (uint16_t)v); Put16(o + 2, (uint16_t)(v >> 16)); }
    uint32_t NowUs() override { Tick(); return now; }

    uint16_t Reg16(uint32_t o) const { return Get16(o); }
    uint8_t Reg8(uint32_t o) const { return regs_[o]; }
    uint32_t Reg32(uint32_t o) const { return Get16(o) | (uint32_t)Get16(o + 2) << 16; }
    void RaiseOverrun() { regs_[RIRBSTS] |= RIRBSTS_RIRBOIS; }
    // Unsolicited response arriving out of the blue
    void PushUnsolicited(uint32_t cad) { queue_.push_back({now, 0xABCD0000u, cad | RESPEX_UNSOL}); }

private:
    uint8_t regs_[kMmioSize];
    uint32_t corb_rp_ = 0, rirb_wp_ = 0, rirb_count_ = 0;
    std::deque<Pending> queue_;   // responses on their way to the RIRB
    uint32_t answered_ = 0;

    uint16_t Get16(uint32_t o) const { return (uint16_t)(regs_[o] | regs_[o + 1] << 8); }
    void Put16(uint32_t o, uint16_t v) { regs_[o] = (uint8_t)v; regs_[o + 1] = (uint8_t)(v >> 8); }
    uint32_t Entries(uint32_t reg) const { const uint32_t s = regs_[reg] & 3; return s == 2 ? 256 : s == 1 ? 16 : 2; }
    uint8_t* At(uint32_t base_reg, uint32_t off) {
        const uint32_t phys = Reg32(base_reg) & ~0x7Fu;
        return dma + (phys - kDmaPhys) + off;
    }

    // Codec answer to cmd, false when the codec stays silent
    bool Respond(uint32_t cmd, uint32_t* r, uint32_t* ex) {
        const uint32_t index = commands++;
        const uint32_t cad = cmd >> 28;
        auto it = codecs.find(cad);
        if (it == codecs.end() || drop.count(index) || answered_ >= answer_limit) return false;
        ++answered_;
        *r = it->second.Answer(cmd);
        *ex = cad;
        return true;
    }

    void RunCorb() {
        if (!(regs_[CORBCTL] & CORBCTL_RUN) || !(regs_[RIRBCTL] & RIRBCTL_DMAEN)) return;
        const uint32_t n = Entries(CORBSIZE);
        while (corb_rp_ != (Get16(CORBWP) & 0xFFu) % n) {
            corb_rp_ = (corb_rp_ + 1) % n;
            Put16(CORBRP, (uint16_t)corb_rp_);
            uint32_t cmd; std::memcpy(&cmd, At(CORBLBASE, corb_rp_ * 4), 4);
            const uint32_t index = commands;
            uint32_t r, ex;
            if (!Respond(cmd, &r, &ex)) continue;
            uint32_t due = now + latency_us;
            auto l = late.find(index);
            if (l != late.end()) due += l->second;
            if (unsolicited_before_each) queue_.push_back({due, 0x12340000u, (cmd >> 28) | RESPEX_UNSOL});
            if (foreign_before_each) queue_.push_back({due, 0xDEADBEEFu, 7});
            queue_.push_back({due, r, ex});
        }
        Deliver();
    }

    void Deliver() {
        if (!(regs_[RIRBCTL] & RIRBCTL_DMAEN)) return;
        const uint32_t n = Entries(RIRBSIZE);
        while (!queue_.empty() && (int32_t)(now - queue_.front().due) >= 0) {
            const uint32_t limit = Get16(RINTCNT) ? Get16(RINTCNT) : 256;
            if (qemu_mode && rirb_count_ >= limit) { ++stalls; return; }   // as QEMU: wait for RINTFL to clear
            const Pending p = queue_.front(); queue_.pop_front();
            rirb_wp_ = (rirb_wp_ + 1) % n;
            std::memcpy(At(RIRBLBASE, rirb_wp_ * 8), &p.resp, 4);
            std::memcpy(At(RIRBLBASE, rirb_wp_ * 8 + 4), &p.ex, 4);
            Put16(RIRBWP, (uint16_t)rirb_wp_);
            if (++rirb_count_ >= limit && (regs_[RIRBCTL] & RIRBCTL_RINTCTL)) regs_[RIRBSTS] |= RIRBSTS_RINTFL;
        }
    }

    void Tick() { ++now; Deliver(); StreamStep(); }

    // ---- stream engine
    uint32_t bdl_index_ = 0, entry_off_ = 0, frame_acc_ = 0;   // fetch pointer
    std::vector<int16_t> fifo_;          // fetched, not yet played (LPIB counts played)
    bool srst_pending_clear_ = false;

    uint32_t StreamIndex() const { return (stream_sd - SD_BASE) / SD_STRIDE; }
    uint32_t IntSts() const {
        uint32_t v = 0;
        if (stream_sd && (regs_[stream_sd + SD_STS] & (SDSTS_BCIS | SDSTS_FIFOE | SDSTS_DESE))) v |= 1u << StreamIndex();
        return v;
    }
    void WriteSdCtl(uint8_t v) {
        uint8_t& ctl = regs_[stream_sd + SD_CTL];
        const bool running = ctl & SDCTL_RUN;
        if (v & SDCTL_SRST) {
            // Stream reset: everything but the reset bit goes back to 0 ...
            if (!run_stuck_hard) {
                ctl = SDCTL_SRST;
                regs_[stream_sd + SD_STS] = 0;
                PutLpib(0);
                bdl_index_ = entry_off_ = frame_acc_ = 0;
                fifo_.clear();
            } else ctl = (uint8_t)(SDCTL_SRST | SDCTL_RUN);
            return;
        }
        uint8_t nv = v;
        if (running && !(v & SDCTL_RUN) && (run_ignores_clear || run_stuck_hard)) nv |= SDCTL_RUN;
        if (!running && (v & SDCTL_RUN)) {
            bdl_index_ = 0; entry_off_ = 0; frame_acc_ = 0;
            fifo_.clear();
            ctl = nv;
            for (uint32_t i = 0; i < fifo_bytes / 4u; ++i) Fetch();     // fill the FIFO at start
            return;
        }
        if (srst_stuck && (ctl & SDCTL_SRST)) nv |= SDCTL_SRST;
        ctl = nv;
    }
    void PutLpib(uint32_t v) { Put16(stream_sd + SD_LPIB, (uint16_t)v); Put16(stream_sd + SD_LPIB + 2, (uint16_t)(v >> 16)); }
    uint32_t Reg32At(uint32_t o) const { return Get16(o) | (uint32_t)Get16(o + 2) << 16; }

    void StreamStep() {
        if (!stream_sd || !dma_pages || !(regs_[stream_sd + SD_CTL] & SDCTL_RUN)) return;
        frame_acc_ += 48;                       // 48 kHz: 0.048 frames per microsecond
        while (frame_acc_ >= 1000) { frame_acc_ -= 1000; ConsumeFrame(); }
    }
    // DMA: read the next frame at the fetch pointer into the FIFO
    void Fetch() {
        const uint32_t bdl = Reg32At(stream_sd + SD_BDPL);
        uint32_t entry[4];
        if (!dma_pages->Read(bdl + bdl_index_ * 16, entry, 16, &dma_violations)) return;
        int16_t lr[2] = {0, 0};
        dma_pages->Read(entry[0] + entry_off_, lr, 4, &dma_violations);
        fifo_.push_back(lr[0]); fifo_.push_back(lr[1]);
        entry_off_ += 4;
        if (entry_off_ >= entry[2]) {
            entry_off_ = 0;
            if ((entry[3] & BDL_IOC) && (regs_[stream_sd + SD_CTL] & SDCTL_IOCE)) regs_[stream_sd + SD_STS] |= SDSTS_BCIS;
            bdl_index_ = bdl_index_ >= Get16(stream_sd + SD_LVI) ? 0 : bdl_index_ + 1;
        }
    }
    // Link: play the oldest fetched frame, LPIB advances, fetch one more
    void ConsumeFrame() {
        if (fifo_.size() < 2) Fetch();
        if (fifo_.size() < 2) return;
        played.push_back(fifo_[0]); played.push_back(fifo_[1]);
        fifo_.erase(fifo_.begin(), fifo_.begin() + 2);
        ++frames_consumed;
        uint32_t lpib = Reg32At(stream_sd + SD_LPIB) + 4;
        const uint32_t cbl = Reg32At(stream_sd + SD_CBL);
        if (cbl && lpib >= cbl) lpib = 0;
        PutLpib(lpib);
        Fetch();
        if (dese_after_frames && frames_consumed == dese_after_frames) {
            regs_[stream_sd + SD_STS] |= SDSTS_DESE;
            regs_[stream_sd + SD_CTL] &= (uint8_t)~SDCTL_RUN;   // the engine halts
        }
        if (fifoe_after_frames && frames_consumed == fifoe_after_frames) regs_[stream_sd + SD_STS] |= SDSTS_FIFOE;
    }

public:
    // Let time pass; deliver the stream interrupt to `handler` when asserted
    template <typename Handler>
    void Run(uint32_t us, Handler handler, bool deliver_irqs = true) {
        for (uint32_t t = 0; t < us; ++t) {
            Tick();
            if (deliver_irqs && (IntSts() & Reg32At(INTCTL)) && (Reg32At(INTCTL) & INTCTL_GIE)) handler();
        }
    }
private:
};

inline std::vector<std::string> Describe(const Codec& c) {
    std::vector<std::string> out;
    DescribeCodec(c, [](void* ctx, const char* line) { static_cast<std::vector<std::string>*>(ctx)->push_back(line); }, &out);
    return out;
}

inline bool SameText(const std::vector<std::string>& got, const std::vector<std::string>& want) {
    if (got == want) return true;
    std::printf("  text differs:\n");
    for (size_t i = 0; i < got.size() || i < want.size(); ++i) {
        const std::string g = i < got.size() ? got[i] : "<none>", w = i < want.size() ? want[i] : "<none>";
        if (g != w) std::printf("    got  %s\n    want %s\n", g.c_str(), w.c_str());
    }
    return false;
}

inline Codec g_codec;   // large: keep off the stack

// A richer codec: mixers and selectors, ranges, a long-form list, overrides,
// a power widget, a digital pin and a modem group.
inline FakeCodec RichCodec() {
    FakeCodec c;
    c.nodes[0].params = {{param::VENDOR_ID, 0x10EC0662}, {param::REVISION_ID, 0x00100300}, {param::NODE_COUNT, 0x00010002}};
    c.nodes[1].params = {{param::FG_TYPE, 0x01}, {param::NODE_COUNT, 0x00100008}, {param::PCM, 0x000E0560},
                         {param::STREAM_FORMATS, FORMATS_PCM},
                         {param::AMP_OUT_CAP, 0x80051F17}};
    c.nodes[2].params = {{param::FG_TYPE, 0x02}, {param::NODE_COUNT, 0x00300002}};   // modem: not walked
    auto W = [&](uint32_t nid, uint32_t type, uint32_t extra) -> FakeNode& {
        FakeNode& n = c.nodes[nid]; n.params[param::WIDGET_CAP] = type << 20 | extra; return n;
    };
    W(0x10, kAudioOut, WCAP_STEREO | WCAP_OUT_AMP);                         // amp from the group
    W(0x11, kAudioOut, WCAP_STEREO | WCAP_FORMAT_OVRD | WCAP_DIGITAL).params[param::PCM] = 0x00020040;
    FakeNode& mix = W(0x12, kMixer, WCAP_STEREO | WCAP_IN_AMP | WCAP_AMP_OVRD | WCAP_CONN_LIST);
    mix.params[param::AMP_IN_CAP] = 0x80000000;
    mix.conn_entries = {0x10, 0x80 | 0x14, 0x18};                          // 0x10, range 0x11..0x14, 0x18
    FakeNode& sel = W(0x13, kSelector, WCAP_CONN_LIST);
    sel.conn_entries = {0x10, 0x11, 0x12}; sel.conn_select = 2;
    FakeNode& hp = W(0x14, kPin, WCAP_STEREO | WCAP_CONN_LIST | WCAP_UNSOL);
    hp.params[param::PIN_CAP] = PINCAP_OUTPUT | PINCAP_HP_DRIVE | PINCAP_PRESENCE | PINCAP_EAPD;
    hp.config = 0x0221401F; hp.pin_ctl = 0xC0; hp.conn_entries = {0x12, 0x13}; hp.long_form = true; hp.conn_select = 1;
    FakeNode& pw = W(0x15, kPower, WCAP_POWER_CTRL);
    pw.power = 0x33;
    FakeNode& sp = W(0x16, kPin, WCAP_DIGITAL | WCAP_CONN_LIST);
    sp.params[param::PIN_CAP] = PINCAP_OUTPUT; sp.config = 0x99430130; sp.conn_entries = {0x11};
    FakeNode& wide = W(0x17, kMixer, WCAP_CONN_LIST);
    for (uint32_t i = 0; i < 20; ++i) wide.conn_entries.push_back(0x40 + i);   // more than kept
    return c;
}

#endif
