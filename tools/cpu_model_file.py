#!/usr/bin/env python3
"""KOs model files, format 2 (#274, kernel/docs/cpu_model_file.md).

An implementation independent of the C++ one (cpu_model_file.cpp): it
writes and checks the files and runs their inference in double precision.
cpu_model_ref.py builds the reference vectors with it.

usage:
  cpu_model_file.py convert MODEL.json OUT    a 6-8-5 model of #81 (cpu_model.json) to format 2
  cpu_model_file.py random OUT WIDTH...       test weights of any shape (hidden widths), never for deciding
  cpu_model_file.py info FILE                 check a file and show its shape
  cpu_model_file.py selftest                  the refusals, on files made here (telemetry_tests)
"""
import json
import math
import struct
import sys
import zlib
from pathlib import Path

MAGIC = b"KOSM"
FORMAT_VERSION = 2
FEATURE_VERSION = 2
HEADER_BYTES = 64
INPUTS, OUTPUTS = 6, 5
MAX_LAYERS = 8          # weight layers
MAX_WIDTH = 1024        # units in a hidden layer
MAX_PARAMS = 1 << 20
F32, RELU, MEAN_SCALE = 1, 1, 1
CRC_OFFSET = 52


class FormatError(ValueError):
    """The file is refused; `status` is the name the C++ loader gives"""
    def __init__(self, status, text):
        super().__init__(f"{status}: {text}")
        self.status = status


def f32(x):
    return struct.unpack("<f", struct.pack("<f", x))[0]


def param_count(widths):
    return sum(widths[l] * widths[l + 1] + widths[l + 1] for l in range(len(widths) - 1))


def header(widths, model_version=0, trained=False, payload=b"", checksum=None):
    """The 64 bytes; with checksum None, the CRC-32 of header and payload"""
    layers = len(widths) - 1
    params = param_count(widths)
    w = list(widths) + [0] * (MAX_LAYERS + 1 - len(widths))
    h = bytearray(MAGIC)
    h += struct.pack("<HHII", FORMAT_VERSION, HEADER_BYTES, FEATURE_VERSION, model_version)
    h += bytes((1 if trained else 0, F32, RELU, MEAN_SCALE, layers, 0, 0, 0))
    h += struct.pack("<9H", *w) + b"\0\0"
    h += struct.pack("<III", params, 4 * (2 * INPUTS + params), 0) + bytes(8)
    assert len(h) == HEADER_BYTES
    if checksum is None:
        checksum = zlib.crc32(bytes(h) + payload)
    h[CRC_OFFSET:CRC_OFFSET + 4] = struct.pack("<I", checksum)
    return bytes(h)


def pack(layers, mean, scale, model_version=0, trained=False):
    """`layers`: a list of (W, b), W as rows by output unit. Returns the file."""
    widths = [len(layers[0][0][0])] + [len(b) for _, b in layers]
    flat = list(mean) + list(scale)
    for l, (w, b) in enumerate(layers):
        assert len(w) == len(b) and all(len(row) == widths[l] for row in w), f"layer {l}: inconsistent shape"
        flat += [v for row in w for v in row] + list(b)
    payload = struct.pack(f"<{len(flat)}f", *flat)
    return header(widths, model_version, trained, payload) + payload


def parse(data):
    """Checks a whole file as the loader does; returns a dict or raises FormatError"""
    if len(data) < HEADER_BYTES:
        raise FormatError("truncated", f"{len(data)} bytes, the header alone is {HEADER_BYTES}")
    h = data[:HEADER_BYTES]
    if h[:4] != MAGIC:
        raise FormatError("bad-magic", repr(h[:4]))
    fmt, hbytes, features, model_version = struct.unpack_from("<HHII", h, 4)
    if fmt != FORMAT_VERSION or hbytes != HEADER_BYTES or features != FEATURE_VERSION:
        raise FormatError("bad-version", f"format {fmt}, header {hbytes}, features {features}")
    if any(h[21:24]) or any(h[42:44]) or any(h[56:64]):
        raise FormatError("bad-version", "reserved bytes set")
    trained, dtype, act, norm, layers = h[16:21]
    if trained > 1 or dtype != F32 or act != RELU or norm != MEAN_SCALE:
        raise FormatError("bad-type", f"trained {trained}, type {dtype}, activation {act}, normalization {norm}")
    if not 1 <= layers <= MAX_LAYERS:
        raise FormatError("bad-shape", f"{layers} layers")
    w = struct.unpack_from("<9H", h, 24)
    widths = list(w[:layers + 1])
    if any(w[layers + 1:]) or not all(1 <= x <= MAX_WIDTH for x in widths) \
            or widths[0] != INPUTS or widths[-1] != OUTPUTS:
        raise FormatError("bad-shape", f"widths {list(w)}")
    params = param_count(widths)
    if params > MAX_PARAMS:
        raise FormatError("too-large", f"{params} parameters")
    p, payload_bytes, checksum = struct.unpack_from("<III", h, 44)
    if p != params or payload_bytes != 4 * (2 * INPUTS + params):
        raise FormatError("bad-size", f"header says {p} parameters, {payload_bytes} bytes")
    if len(data) < HEADER_BYTES + payload_bytes:
        raise FormatError("truncated", f"{len(data)} bytes of {HEADER_BYTES + payload_bytes}")
    if len(data) > HEADER_BYTES + payload_bytes:
        raise FormatError("bad-size", f"{len(data)} bytes, expected {HEADER_BYTES + payload_bytes}")
    values = struct.unpack_from(f"<{payload_bytes // 4}f", data, HEADER_BYTES)
    if not all(math.isfinite(v) for v in values):
        raise FormatError("not-finite", "a NaN or an infinity")
    mean, scale = values[:INPUTS], values[INPUTS:2 * INPUTS]
    if not all(s > 0 for s in scale):
        raise FormatError("bad-normalization", f"scale {scale}")
    zeroed = h[:CRC_OFFSET] + bytes(4) + h[CRC_OFFSET + 4:]
    if zlib.crc32(zeroed + data[HEADER_BYTES:]) != checksum:
        raise FormatError("bad-checksum", f"{checksum:08x}")
    layer_list, at = [], 2 * INPUTS
    for l in range(layers):
        n_in, n_out = widths[l], widths[l + 1]
        W = [list(values[at + j * n_in: at + (j + 1) * n_in]) for j in range(n_out)]
        at += n_in * n_out
        b = list(values[at:at + n_out])
        at += n_out
        layer_list.append((W, b))
    return {"widths": widths, "params": params, "model_version": model_version, "trained": bool(trained),
            "mean": mean, "scale": scale, "layers": layer_list}


def infer(model, x):
    """Scores in double precision: (x - mean) / scale, ReLU on every hidden layer"""
    v = [(f32(x[i]) - model["mean"][i]) / model["scale"][i] for i in range(INPUTS)]
    for l, (W, b) in enumerate(model["layers"]):
        v = [b[j] + sum(W[j][i] * v[i] for i in range(len(v))) for j in range(len(b))]
        if l + 1 < len(model["layers"]):
            v = [max(0.0, a) for a in v]
    return v


def random_layers(widths, seed, spread=0.8):
    """Deterministic test weights, scaled by fan-in so deep nets stay in range"""
    s = seed

    def nxt():
        nonlocal s
        s = (s * 1664525 + 1013904223) & 0xFFFFFFFF
        return s / 2**32
    layers = []
    for l in range(len(widths) - 1):
        k = spread * math.sqrt(6.0 / widths[l])
        W = [[f32(-k + 2 * k * nxt()) for _ in range(widths[l])] for _ in range(widths[l + 1])]
        b = [f32(-0.1 + 0.2 * nxt()) for _ in range(widths[l + 1])]
        layers.append((W, b))
    return layers


def describe(m):
    return (f"{'-'.join(map(str, m['widths']))}, {m['params']} parameters, "
            f"{HEADER_BYTES + 4 * (2 * INPUTS + m['params'])} bytes, model {m['model_version']}, "
            f"{'trained' if m['trained'] else 'test weights'}")


def selftest():
    mean, scale = [50.0, 1.0, 100.0, 50.0, 30.0, 50.0], [30.0, 1.5, 100.0, 30.0, 30.0, 30.0]
    good = pack(random_layers((6, 16, 12, 5), 274), mean, scale)
    assert parse(good)["params"] == 381

    def refused(data, status):
        try:
            parse(bytes(data))
        except FormatError as e:
            assert e.status == status, f"{e}, expected {status}"
            return
        raise AssertionError(f"accepted, expected {status}")

    def changed(at, value, seal=True):
        d = bytearray(good)
        d[at] = value
        if seal:
            d[CRC_OFFSET:CRC_OFFSET + 4] = bytes(4)
            d[CRC_OFFSET:CRC_OFFSET + 4] = struct.pack("<I", zlib.crc32(bytes(d)))
        return d
    for cut in (0, 63, 64, len(good) // 2, len(good) - 1):
        refused(good[:cut], "truncated")
    refused(good + b"\0", "bad-size")
    for at, value, status in ((0, ord("X"), "bad-magic"), (4, 3, "bad-version"), (8, 1, "bad-version"),
                              (22, 1, "bad-version"), (16, 2, "bad-type"), (17, 2, "bad-type"),
                              (20, 0, "bad-shape"), (20, 9, "bad-shape"), (24, 7, "bad-shape"),
                              (26, 0, "bad-shape"), (32, 1, "bad-shape"), (44, 0x7E, "bad-size")):
        refused(changed(at, value), status)
    refused(changed(HEADER_BYTES + 5, good[HEADER_BYTES + 5] ^ 1, seal=False), "bad-checksum")
    for value, status in ((float("nan"), "not-finite"), (float("inf"), "not-finite"), (0.0, "bad-normalization")):
        d = bytearray(good)
        struct.pack_into("<f", d, HEADER_BYTES + 4 * 8, value)
        d[CRC_OFFSET:CRC_OFFSET + 4] = bytes(4)
        d[CRC_OFFSET:CRC_OFFSET + 4] = struct.pack("<I", zlib.crc32(bytes(d)))
        refused(d, status)
    big = header((6, 1024, 1024, 5))
    refused(big, "too-large")
    print("model file reference: selftest passed")
    return 0


def main(argv):
    if argv == ["selftest"]:
        return selftest()
    if len(argv) >= 3 and argv[0] == "convert":
        j = json.loads(Path(argv[1]).read_text())
        if j.get("format_version") != 1 or j.get("feature_version") != FEATURE_VERSION or len(j["weights"]) != 101:
            print("convert: expected a 6-8-5 model of format 1, features 2 (cpu_model.json)", file=sys.stderr)
            return 1
        v = [f32(x) for x in j["weights"]]
        w1 = [v[h * 6:(h + 1) * 6] for h in range(8)]
        b1 = v[48:56]
        w2 = [v[56 + o * 8:56 + (o + 1) * 8] for o in range(5)]
        b2 = v[96:101]
        data = pack([(w1, b1), (w2, b2)], j["mean"], j["scale"], j["model_version"], trained=True)
        Path(argv[2]).write_bytes(data)
        print(f"wrote {argv[2]}: {describe(parse(data))}")
        return 0
    if len(argv) >= 2 and argv[0] == "random":
        widths = [INPUTS] + [int(x) for x in argv[2:]] + [OUTPUTS]
        data = pack(random_layers(widths, 274), [50.0, 1.0, 100.0, 50.0, 30.0, 50.0],
                    [30.0, 1.5, 100.0, 30.0, 30.0, 30.0])
        Path(argv[1]).write_bytes(data)
        print(f"wrote {argv[1]}: {describe(parse(data))}")
        return 0
    if len(argv) == 2 and argv[0] == "info":
        try:
            print(describe(parse(Path(argv[1]).read_bytes())))
        except FormatError as e:
            print(f"refused: {e}", file=sys.stderr)
            return 1
        return 0
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
