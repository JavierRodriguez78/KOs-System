#!/usr/bin/env python3
"""Fragment against compute shaders for matrix products with VirGL (#273,
kernel/docs/gpu_compute.md), without KOs: it talks to libvirglrenderer, the
library QEMU uses, through ctypes. y = max(0, W x), layer after layer, each
result checked against Python. Needs libvirglrenderer 1.x.

usage: GALLIUM_DRIVER=llvmpipe python3 virgl_compute_paths.py
       GALLIUM_DRIVER=d3d12 LD_LIBRARY_PATH=/usr/lib/wsl/lib python3 virgl_compute_paths.py   (WSL, the GPU)
"""
import array, ctypes as C, random, statistics, struct, time
L = C.CDLL("libvirglrenderer.so.1")
class CB(C.Structure): _fields_ = [("version", C.c_int), ("fence", C.c_void_p), ("a", C.c_void_p), ("b", C.c_void_p), ("c", C.c_void_p), ("d", C.c_void_p)] + [(f"z{i}", C.c_void_p) for i in range(8)]
class Iov(C.Structure): _fields_ = [("base", C.c_void_p), ("len", C.c_size_t)]
U = C.c_uint32
class Args(C.Structure): _fields_ = [(n, U) for n in "handle target format bind width height depth array_size last_level nr_samples flags".split()]
class Box(C.Structure): _fields_ = [(n, U) for n in "xyzwhd"]
FN = C.CFUNCTYPE(None, C.c_void_p, U)
fence = FN(lambda a, b: None)
cb = CB(version=1, fence=C.cast(fence, C.c_void_p)); cookie = C.c_int(1)
r = L.virgl_renderer_init(C.byref(cookie), 1 | 8, C.byref(cb)); assert r == 0, f"init {r}"
v, s = U(), U(); L.virgl_renderer_get_cap_set(2, C.byref(v), C.byref(s)); caps = (C.c_uint8 * s.value)()
L.virgl_renderer_fill_caps(2, v.value, caps); caps = bytes(caps); u = lambda o: struct.unpack_from("<I", caps, o)[0]
bits = u(392)
print("renderer", caps[696:760].split(b"\0")[0].decode(), "| glsl", u(264), "tex", u(484), "bits %#x" % bits)
print("  fp32x4: sampler", u(4) >> 31, "render", u(68) >> 31, "| compute", bits >> 7 & 1, "barrier", bits >> 6 & 1, "invocations", u(452), "grid", u(460), "block", u(472), "ssbo in compute", u(432))
assert L.virgl_renderer_context_create(1, 5, b"proto") == 0
nid = 0; keep = {}
def res(target, fmt, bind, w, h, size):
    global nid; nid += 1
    a = Args(nid, target, fmt, bind, w, h, 1, 1, 0, 0, 0)
    assert L.virgl_renderer_resource_create(C.byref(a), None, 0) == 0
    L.virgl_renderer_ctx_attach_resource(1, nid); b = (C.c_uint8 * size)(); keep[nid] = (b, w, h, target, size); return nid
def xfer(f, i, *order):
    b, w, h, t, size = keep[i]; iov = Iov(C.addressof(b), size); box = Box(0, 0, 0, w, h, 1); st = 0 if t == 0 else w * 16
    if f == "w": r = L.virgl_renderer_transfer_write_iov(i, 1, 0, st, 0, C.byref(box), C.c_uint64(0), C.byref(iov), 1)
    else: r = L.virgl_renderer_transfer_read_iov(i, 1, 0, st, 0, C.byref(box), C.c_uint64(0), C.byref(iov), 1)
    assert r == 0, f"transfer {f} {r}"
def put(i, floats): m = array.array("f", floats).tobytes(); C.memmove(keep[i][0], m, len(m)); xfer("w", i)
F = lambda x: struct.unpack("<I", struct.pack("<f", x))[0]
class St:
    def __init__(s): s.d = []
    def c(s, cmd, obj, *p): s.d += [cmd | obj << 8 | len(p) << 16, *p]; return s
    def shader(s, h, stage, text):
        b = text.encode() + b"\0"; n = len(b); b += b"\0" * (-n % 4)
        s.c(1, 4, h, stage, n, 600, 0, *struct.unpack(f"<{len(b)//4}I", b)); return s.c(31, 0, h, stage)
    def go(s): a = (U * len(s.d))(*s.d); r = L.virgl_renderer_submit_cmd(a, 1, len(s.d)); assert r == 0, f"submit {r}"
VS = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n  0: MOV OUT[0], IN[0]\n  1: END\n"
def num(lines): return "".join(f"  {i}: {l}\n" for i, l in enumerate(lines))
ROW = lambda k: [f"UADD TEMP[3].y, TEMP[1].xxxx, IMM[0].{'xyzw'[k]*4}", "TXF TEMP[5], TEMP[3], SAMP[0], 2D", "DP4 TEMP[5].x, TEMP[5], TEMP[4]", f"ADD TEMP[0].{'xyzw'[k]}, TEMP[0], TEMP[5].xxxx"]
FS = ("FRAG\nDCL IN[0], POSITION, LINEAR\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SAMP[1]\nDCL SVIEW[0], 2D, FLOAT\nDCL SVIEW[1], 2D, FLOAT\nDCL CONST[0]\nDCL TEMP[0..5]\n"
  "IMM[0] UINT32 {0, 1, 2, 3}\nIMM[1] FLT32 {0.0, 0.0, 0.0, 0.0}\n" + num([
  "MOV TEMP[0], IMM[1]", "F2I TEMP[1].x, IN[0].xxxx", "SHL TEMP[1].x, TEMP[1].xxxx, IMM[0].zzzz", "MOV TEMP[2], IMM[0].xxxx", "BGNLOOP",
  "USGE TEMP[3].x, TEMP[2].xxxx, CONST[0].xxxx", "UIF TEMP[3].xxxx", "BRK", "ENDIF", "TXF TEMP[4], TEMP[2], SAMP[1], 2D", "MOV TEMP[3], TEMP[2]",
  *ROW(0), *ROW(1), *ROW(2), *ROW(3), "UADD TEMP[2].x, TEMP[2].xxxx, IMM[0].yyyy", "ENDLOOP", "MAX OUT[0], TEMP[0], IMM[1]", "END"]))
CS = ("COMP\nPROPERTY CS_FIXED_BLOCK_WIDTH 8\nPROPERTY CS_FIXED_BLOCK_HEIGHT 1\nPROPERTY CS_FIXED_BLOCK_DEPTH 1\nDCL SV[0], THREAD_ID\nDCL SV[1], BLOCK_ID\nDCL BUFFER[0]\nDCL BUFFER[1]\nDCL BUFFER[2]\nDCL CONST[0]\nDCL TEMP[0..5]\n"
  "IMM[0] UINT32 {0, 1, 8, 16}\nIMM[1] FLT32 {0.0, 0.0, 0.0, 0.0}\nIMM[2] UINT32 {4, 0, 0, 0}\n" + num([
  "MOV TEMP[0], IMM[1]", "UMAD TEMP[1].x, SV[1].xxxx, IMM[0].zzzz, SV[0].xxxx", "UMUL TEMP[1].y, TEMP[1].xxxx, CONST[0].yyyy", "MOV TEMP[2], IMM[0].xxxx", "BGNLOOP",
  "USGE TEMP[3].x, TEMP[2].xxxx, CONST[0].xxxx", "UIF TEMP[3].xxxx", "BRK", "ENDIF", "UMUL TEMP[3].x, TEMP[2].xxxx, IMM[0].wwww", "LOAD TEMP[4], BUFFER[1], TEMP[3].xxxx",
  "UADD TEMP[3].x, TEMP[3].xxxx, TEMP[1].yyyy", "LOAD TEMP[5], BUFFER[0], TEMP[3].xxxx", "DP4 TEMP[5].x, TEMP[5], TEMP[4]", "ADD TEMP[0].x, TEMP[0].xxxx, TEMP[5].xxxx",
  "UADD TEMP[2].x, TEMP[2].xxxx, IMM[0].yyyy", "ENDLOOP", "MAX TEMP[0].x, TEMP[0].xxxx, IMM[1].xxxx", "UMUL TEMP[1].x, TEMP[1].xxxx, IMM[2].xxxx", "STORE BUFFER[2].x, TEMP[1].xxxx, TEMP[0].xxxx", "END"]))
def check(got, want):
    top = max(abs(x) for x in want); return max(abs(a - b) for a, b in zip(got, want)) / top if top else 9
obj = 10
def run(path, n, ws, x, want):
    global obj; t0 = time.perf_counter()
    if path == "frag":
        W = [res(2, 31, 8, n // 4, n, n * n * 4) for _ in ws]; V = [res(2, 31, 10, n // 4, 1, n * 4) for _ in range(len(ws) + 1)]
    else:
        W = [res(0, 64, 1 << 14, n * n * 4, 1, n * n * 4) for _ in ws]; V = [res(0, 64, 1 << 14, n * 4, 1, n * 4) for _ in range(len(ws) + 1)]
    for w, i in zip(ws, W): put(i, w)
    up = time.perf_counter() - t0; s = St()
    if path == "frag":
        for k, i in enumerate(W + V):
            s.c(1, 6, obj + k, i, 31 | 2 << 24, 0, 0, 0 | 1 << 3 | 2 << 6 | 3 << 9)
        for k, i in enumerate(V): s.c(1, 8, obj + 50 + k, i, 31, 0, 0)
        s.c(4, 0, 0, F(n / 8), F(.5), F(.5), F(n / 8), F(.5), F(.5)).c(12, 0, 1, 0, n // 4, 0, 0, 0).c(31, 0, 6, 1)
        for k in range(len(ws)):
            s.c(5, 0, 1, 0, obj + 50 + k + 1).c(10, 0, 1, 0, obj + k, obj + len(ws) + k).c(8, 0, 0, 3, 4, 0, 1, 0, 0, 0, 0, 0, 2, 0)
        obj += 100
    else:
        s.c(31, 0, 7, 5).c(12, 0, 5, 0, n // 4, n * 4, 0, 0)
        for k in range(len(ws)):
            s.c(34, 0, 5, 0, 0, n * n * 4, W[k], 0, n * 4, V[k], 0, n * 4, V[k + 1]).c(37, 0, 8, 1, 1, n // 8, 1, 1, 0, 0).c(36, 0, 2)
    ts = []
    for rep in range(8):
        t = time.perf_counter(); put(V[0], x); s.go(); xfer("r", V[-1]); ts.append((time.perf_counter() - t) * 1000)
        if rep == 0 and path == "frag":            # objects exist now: only the draws again
            k = 0; out = []
            while k < len(s.d):
                m = (s.d[k] >> 16) + 1
                if s.d[k] & 255 != 1: out += s.d[k:k + m]
                k += m
            s.d = out
    got = struct.unpack(f"<{n}f", bytes(keep[V[-1]][0])); e = check(got, want)
    print(f"  {path:4} {n:5} x{len(ws)} {n*n*len(ws):8} params: upload {up*1000:7.1f} ms, first {ts[0]:7.1f}, then {statistics.median(ts[1:]):7.2f} ms, error {e:.1e} {'ok' if e < 1e-4 else 'WRONG'}", flush=True)
    for i in W + V: L.virgl_renderer_ctx_detach_resource(1, i); L.virgl_renderer_resource_unref(i); keep.pop(i)
vb = res(0, 64, 16, 48, 1, 48); put(vb, [-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1])
s = St().c(1, 1, 1, 0, 0, 0xF << 27, *[0] * 7).c(2, 1, 1).c(1, 2, 2, 2 | 1 << 29, F(1), 0, 0, F(1), 0, 0, 0).c(2, 2, 2).c(1, 3, 3, 0, 0, 0, 0).c(2, 3, 3)
s.shader(4, 0, VS).shader(6, 1, FS).c(1, 5, 5, 0, 0, 0, 31).c(2, 5, 5).c(6, 0, 16, 0, vb)
s.c(1, 7, 8, 2 << 11, *[0] * 7).c(18, 0, 1, 0, 8, 8)
s.go()
paths = ["frag"]
if bits >> 7 & 1: St().shader(7, 5, CS).go(); paths.append("comp")
rnd = random.Random(1); base = array.array("f", [rnd.uniform(-1, 1) for _ in range(1 << 20)])
for n, l in ((8, 2), (32, 2), (128, 2), (256, 2), (512, 2), (1024, 2), (1024, 6)):
    k = (6 / n) ** .5; w = array.array("f", [b * k for b in base[:n * n]]); ws = [w] * l
    x = [rnd.uniform(0, 1) for _ in range(n)]; y = list(array.array("f", x))
    for m in ws: y = [max(0.0, sum(map(float.__mul__, m[i * n:i * n + n], y))) for i in range(n)]
    for p in paths: run(p, n, ws, x, y)
