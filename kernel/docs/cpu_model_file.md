# Model files of variable size (#274)

Part of the series that runs KOs's models on the GPU (#272). The built-in
model ([cpu_model.md](cpu_model.md), #79) is a fixed 6 → 8 → 5 perceptron:
its sizes are constants in `cpu_model.hpp`, and its 404 bytes of weights
have no header. Larger models need a file that says what it holds, so that
the loader can check it before trusting it. This is that file: **format 2**.

The 6 inputs (feature version 2) and the 5 actions do not change. Only the
hidden layers do: how many there are and how wide.

The code:

- [`cpu_model_file.hpp`](../include/process/cpu_model_file.hpp) and
  `kernel/src/process/cpu_model_file.cpp`: the header, loading in parts,
  and the reference inference on the CPU. Plain C++, with no allocation
  and no kernel calls, so the host tests build the same files.
- [`tools/cpu_model_file.py`](../../tools/cpu_model_file.py): an
  independent implementation in Python. It writes, checks and runs the
  files, and it converts a model.

## The file

A 64-byte header, then the payload. Everything is little-endian.

| Offset | Size | Field | Value |
|---|---|---|---|
| 0 | 4 | magic | `KOSM` |
| 4 | 2 | format version | 2 (format 1 is the bare 404 bytes) |
| 6 | 2 | header bytes | 64 |
| 8 | 4 | feature version | 2: the inputs, units and order of [cpu_model.md](cpu_model.md#the-network) |
| 12 | 4 | model version | which training run made the weights |
| 16 | 1 | trained | 0 for test weights, 1 for trained ones |
| 17 | 1 | data type | 1: FP32 |
| 18 | 1 | activation | 1: ReLU on every hidden layer, none on the scores |
| 19 | 1 | normalization | 1: `(x − mean) / scale`, with scale > 0 |
| 20 | 1 | weight layers | 1 to 8: the hidden layers plus one |
| 21 | 3 | reserved | 0 |
| 24 | 18 | widths | 9 × u16: `widths[0]` = 6 … `widths[layers]` = 5, the rest 0 |
| 42 | 2 | reserved | 0 |
| 44 | 4 | parameters | weights and biases, Σ (in × out + out) |
| 48 | 4 | payload bytes | 4 × (12 + parameters) |
| 52 | 4 | checksum | CRC-32 (IEEE, as `zlib.crc32`) of the header, with this field as 0, followed by the payload |
| 56 | 8 | reserved | 0 |

The payload holds FP32 values in this order:

1. the 6 means, then the 6 scales;
2. for each layer, its weights by output unit (`W[out][in]`), then its
   biases.

For the built-in 6 → 8 → 5 model, the weights are the same 404 bytes in the
same order (`w1`, `b1`, `w2`, `b2`), after the normalization. The whole
file takes 516 bytes.

A reader that finds a reserved byte that is not zero refuses the file. A
later version may use that byte, and this reader would not know what it
means.

## Limits

| Limit | Value | Why |
|---|---|---|
| Weight layers | 1 to 8 (up to 7 hidden layers) | `kMaxLayers` |
| Hidden layer width | 1 to 1,024 units | `kMaxWidth` |
| Parameters | at most 1,048,576 (2²⁰) | `kMaxParams`: 4 MiB of FP32 |
| Inputs and outputs | exactly 6 and 5 | feature version 2 and the five actions |

Memory comes from the caller, never from the loader:

- **Storage**: `StorageFloats()` = 12 + parameters FP32 values. At the
  limit, that is 4 MiB plus 48 bytes.
- **Scratch** for an inference: `ScratchFloats()` = 2 × the widest layer.
  At most 8 KiB.

Since #422, `cpumodel file` uses private Ring 3 memory and an owned read-only
file handle. The memory is reclaimed when the process exits, faults or is
cancelled. The same 1,013,005-parameter file (6 → 1000 → 1000 → 5,
3.9 MiB) was validated in QEMU with 512 MiB and 1/4 vCPU. No active service
weights or quota are changed.

The loader cannot overflow a sum. With 1,024 units at most, one layer has
at most 1,024 × 1,024 + 1,024 values. The running total is compared with
the limit after each layer, so it never wraps.

## Loading

The loader reads the file through a `Source`, a function that reads up to
`len` bytes from an offset. `MemorySource` reads from bytes already in
memory. The shell reads the disk with `Filesystem::ReadAt`. The steps:

1. `ReadHeader` reads the 64 bytes and checks the header. It also checks
   that the file is exactly as long as the header says.
2. The caller sizes its memory from the header (`StorageFloats`,
   `ScratchFloats`).
3. `LoadNet` reads the payload in parts of 512 bytes, straight into the
   storage. It checks every value as it reads it, and the checksum at the
   end.

The file is never in memory twice. A 6 → 128 → 128 → 5 net loads in 144
reads.

Loading refuses each of these faults. A refused load leaves **no model**,
even if a model was loaded into the same storage before. `Net::valid` is
set only when the whole file has passed.

| Status | Cause |
|---|---|
| `Truncated` | The file ends before its header or its payload does |
| `BadSize` | The file is longer than the header says, or the header's parameter or byte count does not match the shape |
| `ReadError` | The disk could not be read |
| `BadMagic` | Not `KOSM` (for example, the bare 404 bytes of format 1) |
| `BadVersion` | Another format version, header size or feature version, or a reserved byte set |
| `BadType` | An unknown data type, activation or normalization, or `trained` not 0 or 1 |
| `BadShape` | 0 or more than 8 layers, a width of 0 or above 1,024, inputs other than 6 or outputs other than 5, or a width set past the last layer |
| `TooLarge` | More than 2²⁰ parameters |
| `NotFinite` | A NaN or an infinity anywhere in the payload |
| `BadNormalization` | A scale of zero or below |
| `BadChecksum` | The CRC-32 does not match |
| `NoMemory` | The storage given is too small, or there is none |

## Inference

`InferNet` is the reference inference on the CPU, for any shape within the
limits:

1. it normalises the 6 inputs;
2. each layer computes `b + W · x`, in the same order as the built-in
   model;
3. ReLU applies to the hidden layers only.

The rules for a decision are those of `Infer` (`Choose`, shared). There is
no proposal for non-finite inputs or overflowing scores, and the same
order settles ties. With too little scratch, it returns `NoMemory` and no
proposal.

The adaptive service uses the built-in 6 → 8 → 5 model unless it is given a
file with `cpuadapt model file PATH`: then it runs the file on the GPU or the
CPU, as it chooses ([GPU or CPU](cpu_adaptive.md#gpu-or-cpu), #278). These
files run on the virtual GPU with the same results
([models on the GPU](gpu_compute.md#models-on-the-gpu), #277). Larger models
will be trained in #279.

## Tools

```sh
# The trained 6-8-5 of #81 (tools/cpu_model_v1.json) as a model file
python3 tools/cpu_model_file.py convert tools/cpu_model_v1.json m685.mdl
# Test weights of any shape (the hidden widths): never for deciding
python3 tools/cpu_model_file.py random big.mdl 256 256
# Check a file as KOs would, and show its shape
python3 tools/cpu_model_file.py info big.mdl
```

`tools/cpu_model_train.py --out DIR` now also writes `cpu_model.mdl`.

## Tests

The reference vectors come from [`tools/cpu_model_ref.py`](../../tools/cpu_model_ref.py),
in `cpu_model_testdata.hpp`:

- `kFile685`: the 6 → 8 → 5 test weights converted to format 2. They must
  give the scores of the 32 reference vectors, and the same scores as the
  built-in model, within 1e-6.
- `kFileDeep`: a 6 → 16 → 12 → 5 net (381 parameters) with 16 vectors of
  its own, each with a clear winner. The Python reference computes it in
  double precision.

[`cpu_model_file_check.cpp`](../src/process/cpu_model_file_check.cpp) runs
on the host and in KOs. Beyond the vectors, it checks:

- the CRC-32 against the standard value;
- a 6 → 128 → 128 → 5 net built on the fly and read in parts, and a read
  that fails halfway;
- the largest shapes: 6 → 1000 → 1000 → 5 is accepted, 6 → 1024 → 1024 → 5
  is `TooLarge`, and 8 layers load;
- each refusal in the table above. A header field is changed and the file
  resealed, so the checksum is not what refuses it. The file is truncated
  at eight points. NaN, infinities and bad scales appear at both ends of
  the payload, and a single flipped bit must fail the checksum;
- that each refused load leaves no model;
- non-finite inputs, overflowing scores and too little scratch.

`cpu_model_file.py selftest` checks the same refusals in the Python
reader.

How to run them:

- **On the host**: `cmake --build build --target telemetry_tests`. This
  runs the self-check under ASan and UBSan, `cpu_model_ref.py --check` and
  the Python selftest.
- **In KOs**: `cpumodel test` prints a `cpumodel: files …` line before its
  usual one. `cpumodel file /PATH` loads a file from the disk.
- **In QEMU**: `cmake --build build --target cpu-model-file-test`
  ([`tools/cpu_model_file_test.py`](../../tools/cpu_model_file_test.py))
  puts eight files on a copy of the disk and runs both commands. Four
  files are valid: the trained 6-8-5 converted, 6-16-12-5, 6-256-256-5 and
  6-1000-1000-5. Four are damaged: truncated, checksum, NaN, and the bare
  404 bytes. KOs must give each one the status the Python reference gives.

Results: on the host, 488 checks, 48/48 actions, a largest score error of
4.8e-7. In KOs under QEMU (2 vCPU):

```text
cpumodel: files checks=488 failed=0 first_line=0 vectors=48 actions=48 max_err_e9=953 large_params=18053 reads=144 PASS
cpumodel: test checks=283 failed=0 first_line=0 vectors=32 actions=32 max_err_e9=953 PASS
m685.mdl        516 bytes, reference ok              KOs: status=ok shape=6-8-5 params=101 bytes=516 model=1 trained=1 input=sample result=ok change_pp=10
deep.mdl       1636 bytes, reference ok              KOs: status=ok shape=6-16-12-5 params=381 bytes=1636 model=0 trained=0 input=sample result=ok change_pp=-10
big.mdl      275588 bytes, reference ok              KOs: status=ok shape=6-256-256-5 params=68869 bytes=275588 model=0 trained=0 input=sample result=ok change_pp=-5
huge.mdl    4052132 bytes, reference ok              KOs: status=ok shape=6-1000-1000-5 params=1013005 bytes=4052132 model=0 trained=0 input=sample result=ok change_pp=-5
trunc.mdl      1629 bytes, reference truncated       KOs: status=truncated bytes=1629
crc.mdl        1636 bytes, reference bad-checksum    KOs: status=bad-checksum bytes=1636
nan.mdl        1636 bytes, reference not-finite      KOs: status=not-finite bytes=1636
old.mdl         404 bytes, reference bad-magic       KOs: status=bad-magic bytes=404
model files in KOs: PASS (2 vCPU)
```

`change_pp` is only shown. Test weights never decide, and `cpumodel file`
changes nothing.
