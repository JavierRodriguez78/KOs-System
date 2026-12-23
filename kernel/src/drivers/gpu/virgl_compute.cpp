// Matrix products with VirGL (#273). See include/drivers/gpu/virgl_compute.hpp
// and kernel/docs/gpu_compute.md.

#include <drivers/gpu/virgl_compute.hpp>
#include <drivers/gpu/virtio_gpu_proto.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

namespace {

enum : uint32_t { kBlend = 1, kRaster, kDsa, kVs, kFs, kFsLinear, kElements, kSampler, kViewW = 16, kViewV = 32, kSurface = 48 };
constexpr uint32_t kTokens = 600;

const char kVertexShader[] =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL OUT[0], POSITION\n"
    "  0: MOV OUT[0], IN[0]\n"
    "  1: END\n";

// Pixel x holds rows 4x to 4x+3. Texture 0: the weights, four columns of a
// row in each texel. Texture 1: the input, four values in each texel.
// CONST[0].x: texels in a row
#define KOS_ROW(N, A, B, C, D, ROW, OUT) \
    "  " #A ": UADD TEMP[3].y, TEMP[1].xxxx, IMM[0]." ROW "\n" \
    "  " #B ": TXF TEMP[5], TEMP[3], SAMP[0], 2D\n" \
    "  " #C ": DP4 TEMP[5].x, TEMP[5], TEMP[4]\n" \
    "  " #D ": ADD TEMP[0]." OUT ", TEMP[0], TEMP[5].xxxx\n"
#define KOS_PRODUCT \
    "FRAG\n" \
    "DCL IN[0], POSITION, LINEAR\n" \
    "DCL OUT[0], COLOR\n" \
    "DCL SAMP[0]\n" \
    "DCL SAMP[1]\n" \
    "DCL SVIEW[0], 2D, FLOAT\n" \
    "DCL SVIEW[1], 2D, FLOAT\n" \
    "DCL CONST[0]\n" \
    "DCL TEMP[0..5]\n" \
    "IMM[0] UINT32 {0, 1, 2, 3}\n" \
    "IMM[1] FLT32 {0.0, 0.0, 0.0, 0.0}\n" \
    "  0: MOV TEMP[0], IMM[1]\n" \
    "  1: F2I TEMP[1].x, IN[0].xxxx\n" \
    "  2: SHL TEMP[1].x, TEMP[1].xxxx, IMM[0].zzzz\n" \
    "  3: MOV TEMP[2], IMM[0].xxxx\n" \
    "  4: BGNLOOP\n" \
    "  5: USGE TEMP[3].x, TEMP[2].xxxx, CONST[0].xxxx\n" \
    "  6: UIF TEMP[3].xxxx\n" \
    "  7: BRK\n" \
    "  8: ENDIF\n" \
    "  9: TXF TEMP[4], TEMP[2], SAMP[1], 2D\n" \
    "  10: MOV TEMP[3], TEMP[2]\n" \
    KOS_ROW(0, 11, 12, 13, 14, "xxxx", "x") \
    KOS_ROW(1, 15, 16, 17, 18, "yyyy", "y") \
    KOS_ROW(2, 19, 20, 21, 22, "zzzz", "z") \
    KOS_ROW(3, 23, 24, 25, 26, "wwww", "w") \
    "  27: UADD TEMP[2].x, TEMP[2].xxxx, IMM[0].yyyy\n" \
    "  28: ENDLOOP\n"
// With the max (hidden layers), or without (#277: the scores, the normalization)
const char kFragmentShader[] = KOS_PRODUCT
    "  29: MAX OUT[0], TEMP[0], IMM[1]\n"
    "  30: END\n";
const char kLinearShader[] = KOS_PRODUCT
    "  29: MOV OUT[0], TEMP[0]\n"
    "  30: END\n";
#undef KOS_PRODUCT
#undef KOS_ROW

uint32_t Sum(uint32_t h, const float* v, uint32_t count) {
    const uint32_t* w = (const uint32_t*)v;
    for (uint32_t i = 0; i < count; ++i) h = (h ^ w[i]) * 16777619u;
    return h;
}
constexpr uint32_t kSumStart = 2166136261u;

} // namespace

Gpu3dResult LayerProduct::Open(Gpu3d& gpu, uint32_t side, uint32_t layers) {
    if (layers == 0 || layers > kMaxLayers) return Gpu3dResult::BadArgs;
    uint32_t widths[kMaxLayers + 1];
    for (uint32_t k = 0; k <= layers; ++k) widths[k] = side;
    return Open(gpu, widths, layers, 0);
}

Gpu3dResult LayerProduct::Open(Gpu3d& gpu, const uint32_t* widths, uint32_t layers, uint32_t linear) {
    if (ctx_ || !widths || layers == 0 || layers > kMaxLayers || (linear >> layers) != 0) return Gpu3dResult::BadArgs;
    for (uint32_t k = 0; k <= layers; ++k)
        if (widths[k] < 4 || widths[k] % 4 || widths[k] > kMaxSide) return Gpu3dResult::BadArgs;
    Gpu3dResult r = gpu.OpenContext("kos-compute", &ctx_);
    if (r != Gpu3dResult::Ok) { ctx_ = 0; return r; }
    layers_ = layers;
    linear_ = linear;
    traffic_ = Traffic{};
    for (uint32_t k = 0; k <= layers; ++k) width_[k] = widths[k];
    // One stage for every layer, as large as the largest piece: made when
    // weights are loaded or checked (HoldStage)
    stage_bytes_ = 0;
    for (uint32_t k = 0; k < layers; ++k)
        if (PieceRows(k) * width_[k] * 4 > stage_bytes_) stage_bytes_ = PieceRows(k) * width_[k] * 4;
    for (uint32_t k = 0; k <= layers && r == Gpu3dResult::Ok; ++k)
        r = gpu.CreateResource(ctx_, ResourceKind::Float, width_[k] / 4, 1, &v_[k]);
    if (r == Gpu3dResult::Ok) r = gpu.CreateResource(ctx_, ResourceKind::Vertex, 48, 1, &corners_);
    if (r == Gpu3dResult::Ok) {
        in_ = (float*)gpu.Data(ctx_, v_[0]);
        out_ = (const float*)gpu.Data(ctx_, v_[layers]);
        // A triangle that covers the whole target
        const int32_t xy[6] = { -1, -1, 3, -1, -1, 3 };
        uint32_t* c = (uint32_t*)gpu.Data(ctx_, corners_);
        for (uint32_t i = 0; i < 3; ++i) {
            *c++ = F32(xy[i * 2]);
            *c++ = F32(xy[i * 2 + 1]);
            *c++ = 0;
            *c++ = F32(1);
        }
        r = gpu.Upload(ctx_, corners_);
    }
    if (r == Gpu3dResult::Ok) {
        CommandStream s(buf_, Gpu3d::kMaxSubmitDwords);
        s.CreateBlend(kBlend);
        s.Bind(virgl_cmd::OBJ_BLEND, kBlend);
        s.CreateRasterizer(kRaster);
        s.Bind(virgl_cmd::OBJ_RASTERIZER, kRaster);
        s.CreateDsa(kDsa);
        s.Bind(virgl_cmd::OBJ_DSA, kDsa);
        s.CreateShader(kVs, virgl_cmd::SHADER_VERTEX, kVertexShader);
        s.BindShader(kVs, virgl_cmd::SHADER_VERTEX);
        s.CreateShader(kFs, virgl_cmd::SHADER_FRAGMENT, kFragmentShader, kTokens);
        s.BindShader(kFs, virgl_cmd::SHADER_FRAGMENT);
        const CommandStream::VertexElement position = { 0, virgl_hw::FORMAT_R32G32B32A32_FLOAT };
        s.CreateVertexElements(kElements, &position, 1);
        s.Bind(virgl_cmd::OBJ_VERTEX_ELEMENTS, kElements);
        s.SetVertexBuffer(corners_, 16, 0);
        s.CreateSampler(kSampler);
        s.BindSamplers(kSampler, 2);
        for (uint32_t k = 0; k < layers; ++k) {
            s.CreateFloatView(kViewV + k, v_[k]);
            s.CreateSurface(kSurface + k, v_[k + 1], virgl_hw::FORMAT_R32G32B32A32_FLOAT);
        }
        r = s.Overflowed() ? Gpu3dResult::BadArgs : gpu.Submit(ctx_, s.Data(), s.Count());
    }
    if (r == Gpu3dResult::Ok && linear_) {
        // A command buffer of its own: two shaders do not fit in one with the rest
        CommandStream s(buf_, Gpu3d::kMaxSubmitDwords);
        s.CreateShader(kFsLinear, virgl_cmd::SHADER_FRAGMENT, kLinearShader, kTokens);
        r = s.Overflowed() ? Gpu3dResult::BadArgs : gpu.Submit(ctx_, s.Data(), s.Count());
    }
    if (r != Gpu3dResult::Ok) Close(gpu);
    return r;
}

void LayerProduct::Close(Gpu3d& gpu) {
    // What is with the device runs before the context goes, in order
    for (uint32_t i = 0; i < flying_; ++i) gpu.Forget(&flight_[i]);
    flying_ = 0;
    running_ = false;
    if (ctx_) gpu.CloseContext(ctx_);
    ctx_ = layers_ = linear_ = corners_ = stage_ = stage_bytes_ = loaded_ = 0;
    for (uint32_t& w : w_) w = 0;
    for (uint32_t& w : width_) w = 0;
    stage_data_ = nullptr;
    in_ = nullptr;
    out_ = nullptr;
}

Gpu3dResult LayerProduct::CreateStep(Gpu3d& gpu, void* a) {
    const Piece& p = *(const Piece*)a;
    LayerProduct& m = *p.self;
    return gpu.CreateResource(m.ctx_, ResourceKind::Weights, m.width_[p.layer] / 4, m.width_[p.layer + 1], &m.w_[p.layer]);
}
Gpu3dResult LayerProduct::StageStep(Gpu3d& gpu, void* a) {
    const Piece& p = *(const Piece*)a;
    return gpu.Stage(p.self->ctx_, p.self->w_[p.layer], p.self->stage_);
}
Gpu3dResult LayerProduct::SendStep(Gpu3d& gpu, void* a) {
    const Piece& p = *(const Piece*)a;
    const Region g = { 0, p.row, p.self->width_[p.layer] / 4, p.rows };
    return gpu.Upload(p.self->ctx_, p.self->w_[p.layer], &g);
}
Gpu3dResult LayerProduct::FetchStep(Gpu3d& gpu, void* a) {
    const Piece& p = *(const Piece*)a;
    const Region g = { 0, p.row, p.self->width_[p.layer] / 4, p.rows };
    return gpu.Download(p.self->ctx_, p.self->w_[p.layer], &g);
}
Gpu3dResult LayerProduct::UnstageStep(Gpu3d& gpu, void* a) {
    const Piece& p = *(const Piece*)a;
    return gpu.Unstage(p.self->ctx_, p.self->w_[p.layer]);
}
Gpu3dResult LayerProduct::ViewStep(Gpu3d& gpu, void* a) {
    const Piece& p = *(const Piece*)a;
    CommandStream s(p.self->buf_, Gpu3d::kMaxSubmitDwords);
    s.CreateFloatView(kViewW + p.layer, p.self->w_[p.layer]);
    return gpu.Submit(p.self->ctx_, s.Data(), s.Count());
}
Gpu3dResult LayerProduct::DropStep(Gpu3d& gpu, void* a) {
    const Piece& p = *(const Piece*)a;
    uint32_t& w = p.self->w_[p.layer];
    const Gpu3dResult r = w ? gpu.DestroyResource(p.self->ctx_, w) : Gpu3dResult::Ok;
    w = 0;
    return r;
}

Gpu3dResult LayerProduct::MakeStageStep(Gpu3d& gpu, void* a) {
    LayerProduct& m = *(LayerProduct*)a;
    const Gpu3dResult r = gpu.CreateResource(m.ctx_, ResourceKind::Vertex, m.stage_bytes_, 1, &m.stage_);
    if (r == Gpu3dResult::Ok) m.stage_data_ = (float*)gpu.Data(m.ctx_, m.stage_);
    else m.stage_ = 0;
    return r;
}
Gpu3dResult LayerProduct::FreeStageStep(Gpu3d& gpu, void* a) {
    LayerProduct& m = *(LayerProduct*)a;
    const Gpu3dResult r = m.stage_ ? gpu.DestroyResource(m.ctx_, m.stage_) : Gpu3dResult::Ok;
    m.stage_ = 0;
    m.stage_data_ = nullptr;
    return r;
}
Gpu3dResult LayerProduct::HoldStage(Run run) {
    return stage_ ? Gpu3dResult::Ok : run(MakeStageStep, this);
}
void LayerProduct::FreeStage(Run run) {
    if (ctx_ && stage_) run(FreeStageStep, this);
}

// The stage is lent: reads the layer back and compares its sum
Gpu3dResult LayerProduct::Compare(Run run, Piece& p) {
    uint32_t sum = kSumStart;
    const uint32_t rows = width_[p.layer + 1], cols = width_[p.layer], piece = PieceRows(p.layer);
    for (p.row = 0; p.row < rows; p.row += p.rows) {
        p.rows = rows - p.row < piece ? rows - p.row : piece;
        // Not what was sent last, in case the device writes nothing
        for (uint32_t i = 0; i < p.rows * cols; ++i) ((uint32_t*)stage_data_)[i] = 0xFFFFFFFFu;
        const Gpu3dResult r = run(FetchStep, &p);
        if (r != Gpu3dResult::Ok) return r;
        sum = Sum(sum, stage_data_, p.rows * cols);
    }
    return sum == sum_[p.layer] ? Gpu3dResult::Ok : Gpu3dResult::Mismatch;
}

Gpu3dResult LayerProduct::LoadWeights(Run run, uint32_t layer, Source source, void* ctx, uint32_t allowance) {
    if (!ctx_) return Gpu3dResult::BadContext;
    if (layer >= layers_ || (loaded_ >> layer & 1)) return Gpu3dResult::BadArgs;
    if (LayerBytes(layer) > allowance) return Gpu3dResult::NoMemory;
    Piece p = { this, layer, 0, 0 };
    Gpu3dResult r = HoldStage(run);
    if (r != Gpu3dResult::Ok) return r;
    r = run(CreateStep, &p);
    if (r != Gpu3dResult::Ok) return r;
    r = run(StageStep, &p);
    uint32_t sum = kSumStart;
    const uint32_t rows = width_[layer + 1], cols = width_[layer], piece = PieceRows(layer);
    for (p.row = 0; p.row < rows && r == Gpu3dResult::Ok; p.row += p.rows) {
        p.rows = rows - p.row < piece ? rows - p.row : piece;
        source(ctx, layer, p.row, p.rows, stage_data_);
        sum = Sum(sum, stage_data_, p.rows * cols);
        r = run(SendStep, &p);
    }
    sum_[layer] = sum;
    if (r == Gpu3dResult::Ok) r = Compare(run, p);
    if (r == Gpu3dResult::Ok) r = run(UnstageStep, &p);
    if (r == Gpu3dResult::Ok) r = run(ViewStep, &p);
    if (r == Gpu3dResult::Ok) loaded_ |= 1u << layer;
    else run(DropStep, &p);
    return r;
}

Gpu3dResult LayerProduct::CheckWeights(Run run, uint32_t layer) {
    if (!ctx_) return Gpu3dResult::BadContext;
    if (layer >= layers_ || !(loaded_ >> layer & 1)) return Gpu3dResult::BadArgs;
    Piece p = { this, layer, 0, 0 };
    const bool had = stage_ != 0;
    Gpu3dResult r = HoldStage(run);
    if (r != Gpu3dResult::Ok) return r;
    r = run(StageStep, &p);
    if (r == Gpu3dResult::Ok) {
        r = Compare(run, p);
        const Gpu3dResult back = run(UnstageStep, &p);
        if (r == Gpu3dResult::Ok) r = back;
    }
    if (!had) FreeStage(run);
    return r;
}

void LayerProduct::Draw(CommandStream& s, uint32_t k, uint32_t x, uint32_t n) const {
    const uint32_t views[2] = { kViewW + k, kViewV + k };
    const uint32_t texels[4] = { width_[k] / 4, 0, 0, 0 };
    s.BindShader((linear_ >> k & 1) ? kFsLinear : kFs, virgl_cmd::SHADER_FRAGMENT);
    s.SetConstants(virgl_cmd::SHADER_FRAGMENT, texels, 4);
    s.SetViewport(n, 1, 0, false, x);
    s.SetFramebuffer(kSurface + k, 0);
    s.SetSamplerViews(views, 2);
    s.DrawTriangles(0, 3);
}

Gpu3dResult LayerProduct::Start(Gpu3d& gpu) {
    if (!ctx_) return Gpu3dResult::BadContext;
    if (loaded_ != (1u << layers_) - 1) return Gpu3dResult::BadArgs;
    if (running_ || Collect(gpu) == Gpu3dResult::Pending) return Gpu3dResult::Busy;
    const Gpu3dResult r = gpu.Upload(ctx_, v_[0]);
    if (r != Gpu3dResult::Ok) return r;
    ++traffic_.uploads;
    ++traffic_.inferences;
    CommandStream s(buf_, Gpu3d::kMaxSubmitDwords);
    for (uint32_t k = 0; k < layers_; ++k) Draw(s, k, 0, width_[k + 1] / 4);
    return s.Overflowed() ? Gpu3dResult::BadArgs : gpu.Submit(ctx_, s.Data(), s.Count());
}

Gpu3dResult LayerProduct::Read(Gpu3d& gpu) {
    const Gpu3dResult r = gpu.Download(ctx_, v_[layers_]);
    if (r == Gpu3dResult::Ok) {
        ++traffic_.downloads;
        traffic_.download_bytes += width_[layers_] * 4;
    }
    return r;
}

// Takes what the device has finished. Ok: it has nothing left
Gpu3dResult LayerProduct::Collect(Gpu3d& gpu) {
    Gpu3dResult worst = Gpu3dResult::Ok;
    while (flying_) {
        const Gpu3dResult r = gpu.Check(&flight_[0]);
        if (r == Gpu3dResult::Pending) return worst == Gpu3dResult::Ok ? r : worst;
        --flying_;
        for (uint32_t i = 0; i < flying_; ++i) flight_[i] = flight_[i + 1];
        if (r != Gpu3dResult::Ok && worst == Gpu3dResult::Ok) worst = r;
    }
    return worst;
}

// The input, then parts of the layers, then the read
Gpu3dResult LayerProduct::PostNext(Gpu3d& gpu, Gpu3d::Ticket* t) {
    if (!sent_input_) {
        const Gpu3dResult r = gpu.PostUpload(ctx_, v_[0], t);
        if (r == Gpu3dResult::Ok) { sent_input_ = true; ++traffic_.uploads; }
        return r;
    }
    if (next_layer_ == layers_) {
        const Gpu3dResult r = gpu.PostDownload(ctx_, v_[layers_], t);
        if (r == Gpu3dResult::Ok) {
            ++next_layer_;
            ++traffic_.downloads;
            traffic_.download_bytes += width_[layers_] * 4;
        }
        return r;
    }
    // As much as fits in a part: several small layers, or a piece of one,
    // and at least a pixel
    CommandStream s(buf_, Gpu3d::kMaxSubmitDwords);
    uint32_t layer = next_layer_, x = next_x_, room = kPartWeights;     // in weights
    bool drew = false;
    while (layer < layers_) {
        const uint32_t width = width_[layer + 1] / 4, cost = 4 * width_[layer];     // a pixel's weights
        uint32_t n = room / cost;
        if (n > width - x) n = width - x;
        if (!n) {
            if (drew) break;
            n = 1;
        }
        Draw(s, layer, x, n);
        drew = true;
        room = n * cost < room ? room - n * cost : 0;
        x += n;
        if (x == width) { x = 0; ++layer; }
    }
    if (s.Overflowed()) return Gpu3dResult::BadArgs;
    const Gpu3dResult r = gpu.PostSubmit(ctx_, s.Data(), s.Count(), t);
    if (r == Gpu3dResult::Ok) { next_layer_ = layer; next_x_ = x; }
    return r;
}

Gpu3dResult LayerProduct::Begin(Gpu3d& gpu, uint32_t now_us, uint32_t limit_us) {
    if (!ctx_) return Gpu3dResult::BadContext;
    if (loaded_ != (1u << layers_) - 1) return Gpu3dResult::BadArgs;
    if (running_) return Gpu3dResult::Busy;
    // Failures of work given up before are nobody's, but for a lost device
    const Gpu3dResult left = Collect(gpu);
    if (left == Gpu3dResult::Lost) return left;
    if (flying_) return Gpu3dResult::Busy;
    running_ = true;
    ++traffic_.inferences;
    sent_input_ = false;
    next_layer_ = next_x_ = 0;
    began_us_ = now_us;
    limit_us_ = limit_us;
    const Gpu3dResult r = Step(gpu, now_us);
    return r == Gpu3dResult::Pending ? Gpu3dResult::Ok : r;
}

Gpu3dResult LayerProduct::Step(Gpu3d& gpu, uint32_t now_us) {
    if (!running_) return Gpu3dResult::BadArgs;
    Gpu3dResult r = Collect(gpu);
    if (r == Gpu3dResult::Ok || r == Gpu3dResult::Pending) {
        if (now_us - began_us_ >= limit_us_) r = Gpu3dResult::Late;
        else if (!flying_ && next_layer_ > layers_) r = Gpu3dResult::Ok;
        else {
            r = Gpu3dResult::Pending;
            while (flying_ < kInFlight && next_layer_ <= layers_ && r == Gpu3dResult::Pending) {
                // QEMU stops for a read until the GPU has the data, and KOs
                // with it at the next register it touches: not before then
                if (next_layer_ == layers_ && flying_) break;
                const Gpu3dResult p = PostNext(gpu, &flight_[flying_]);
                if (p == Gpu3dResult::Ok) ++flying_;
                else if (p == Gpu3dResult::TooMany) break;          // later
                else r = p;
            }
        }
    }
    if (r != Gpu3dResult::Pending) running_ = false;
    return r;
}

const float* LayerProductCpu(const float* const* weights, uint32_t side, uint32_t layers, const float* in, float* work) {
    const float* x = in;
    for (uint32_t k = 0; k < layers; ++k) {
        float* y = work + (k % 2) * side;
        const float* w = weights[k];
        for (uint32_t row = 0; row < side; ++row, w += side) {
            float sum = 0;
            for (uint32_t i = 0; i < side; ++i) sum += w[i] * x[i];
            y[row] = sum > 0 ? sum : 0;
        }
        x = y;
    }
    return x;
}

const float* LayerProductCpu(LayerProduct::Source source, void* ctx, uint32_t side, uint32_t layers, const float* in, float* work) {
    const float* x = in;
    float* w = work + 2 * side;
    for (uint32_t k = 0; k < layers; ++k) {
        float* y = work + (k % 2) * side;
        for (uint32_t row = 0; row < side; ++row) {
            source(ctx, k, row, 1, w);
            float sum = 0;
            for (uint32_t i = 0; i < side; ++i) sum += w[i] * x[i];
            y[row] = sum > 0 ? sum : 0;
        }
        x = y;
    }
    return x;
}

}}}} // namespace kos::drivers::gpu::virtio_gpu
