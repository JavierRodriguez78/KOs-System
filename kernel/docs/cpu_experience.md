# The adaptive service's experiences on disk (#474)

The first piece of the series that lets the CPU model learn inside KOs from
its real use (#473). The adaptive service ([cpu_adaptive.md](cpu_adaptive.md),
#82) takes one step per telemetry sample. Until now each step lived only in a
trace of 64 records in memory, lost at every reboot. Now each step with a
complete sample is also kept on disk, with **what happened afterwards**, so
that the training of #476 has something real to learn from.

Nothing here changes what the service decides or the quota: it only records.

## What a record holds

One record per step with a complete sample (`sample=ok`), 64 bytes:

- **the model's six inputs**, unscaled, in the sample's units
  ([cpu_model.md](cpu_model.md#the-network)): CPU use, ready tasks, CPUs,
  frame time, free and total RAM, background CPU and the quota in force;
- **the proposals**: the rule's and the model's change (−10 … +10 points, or
  none), and who was in charge of the quota (nobody, the rule, the model);
- **the outcome** over **5 windows, after leaving out the next one**: how
  many were complete, how many had a frame time, the mean frame time, the
  background work done (the sum of `background_units`) and the quota at the
  end.

Both numbers were decided before measuring, as the pilot judges a change
(#83): a change made at a step runs for only part of the next window, so the
pilot skips it (`skip_`), then averages 5 (`kMeasureWindows`). The collection
of #81 also leaves out the first window at each quota. The service checks
that the store and the pilot stay equal when KOs is compiled. A window that is
not the next one,
or not complete, ends the steps still waiting: they are written with fewer
windows and the `partial` flag. So does a stop of the service.

**Only counts and times**, as in the telemetry
([cpu_telemetry.md](cpu_telemetry.md)): never which key was pressed, where the
mouse was or what was typed. Not even the number of input events or their
latency go in; a host test checks that changing them leaves the record's bytes
the same.

## On disk

```
/var/lib/cpuadapt/exp00.bin … exp15.bin
```

- **16 segments of 2,048 records** (128 KiB each, **2 MiB in all**): about
  9 hours of use at one record a second. FAT32 in KOs can only append to a
  file or replace it, so the "circular file" is a ring of segments: records are
  appended to the current one; when it is full, the next one is replaced. The
  oldest records are the ones lost, and the store never grows past 2 MiB.
- **Each record carries its number**, one more each time across boots, and the
  number of the boot. When it opens, the store reads the last records of each
  segment and goes on after the highest number, as the next boot.
- **A CRC-32 per record** (as `zlib.crc32`) and a magic, a format and a feature
  version. A damaged record is left out without leaving out the others.
- **A cut halfway through a write** leaves a segment whose size is not a whole
  number of records. What was whole stays; the store starts the next segment.

### The record's bytes

Little-endian. Bytes 60–63 are the CRC-32 of bytes 0–59.

| Offset | Size | Field | |
|---|---|---|---|
| 0 | 2 | magic | `KX` (0x584B) |
| 2 | 1 | format | 1 |
| 3 | 1 | feature version | 2, as the model ([cpu_model.md](cpu_model.md)) |
| 4 | 4 | number | the store's, from 1, across boots |
| 8 | 4 | boot | the store's, one more each time it opens |
| 12 | 4 | seq | the telemetry sample's (restarts at boot) |
| 16 | 1 | cpus | |
| 17 | 1 | charge | 0 nobody, 1 the rule, 2 the model |
| 18 | 1 | rule | change in points, signed; −128: no proposal |
| 19 | 1 | model | the same |
| 20 | 2 | cpu_permille | 0xFFFF: none |
| 22 | 2 | background_permille | 0xFFFF: none |
| 24 | 2 | quota_permille | signed; −1: none |
| 26 | 2 | ready_tasks | at most 65,534 |
| 28 | 4 | frame_us | 0xFFFFFFFF: no program drawing |
| 32 | 4 | ram_free_kib | |
| 36 | 4 | ram_total_kib | |
| 40 | 4 | background_units | in its own window |
| 44 | 2 | frames | at most 65,534 |
| 46 | 1 | windows | of the outcome, 0 to 5 (the skipped one not counted) |
| 47 | 1 | frame_windows | of them, with a frame time |
| 48 | 4 | mean_frame_us | over those; 0xFFFFFFFF: none |
| 52 | 4 | background_units_sum | over the outcome's windows |
| 56 | 2 | quota_end_permille | signed; −1: none |
| 58 | 1 | flags | 1: partial; 2: the quota changed at this step as a try of the pilot's own (#475) |
| 59 | 1 | reserved | 0 |
| 60 | 4 | CRC-32 | |

A reader refuses a record with a reserved byte, a flag or a value it does not
know.

## The threads

- The service's thread hands each step over after it is taken, **outside its
  2 ms budget**: the step's cost is measured before.
- **A thread of its own, `cpu-experience`**, at normal priority on any CPU,
  writes the records in **batches of 32** (2 KiB), or what there is after a
  minute. At low priority a busy desktop kept it off the CPUs for over a
  minute and 11% of the records were dropped ([cpu_soak.md](cpu_soak.md), #480).
  The disk never takes the service's time, and FAT32 gets a 16 KiB stack.
- **Memory**: up to 64 records waiting in memory, plus the 6 steps waiting for
  their outcome, checked when KOs is compiled (8 KiB at most, outside the
  writer's stack). With no room, records are dropped and counted.
- A power cut loses what was still in memory: at most a batch and a minute.

## Without a disk

KOs and the service work the same without the store:

- before the disk is mounted, the writer waits;
- without a place for `/var/lib/cpuadapt` (a file in its way, a disk that
  refuses), the store says `store=no-dir` and keeps trying, and the records
  stay in memory until there is room;
- a failed write drops that batch, counts it and goes on.

## Seeing it

`cpuadapt` ends its status with the store's:

```text
store=ok store_boot=2 store_written=96 store_pending=7 store_waiting=5 store_dropped=0
store_errors=0 store_segment=0 store_fill=171 store_write_us=… store_max_write_us=…
```

| Field | |
|---|---|
| `store` | `off` (no writer thread), `closed` (no disk yet), `ok`, `no-dir`, `write-failed` |
| `store_boot` | this boot's number in the store |
| `store_written` | records written since boot |
| `store_pending` | in memory, not written yet |
| `store_waiting` | steps waiting for their outcome |
| `store_dropped`, `store_errors` | records lost, and failed writes |
| `store_segment`, `store_fill` | the segment in use and its records |
| `store_write_us`, `store_max_write_us` | the last and the longest write |

From the host, with a copy of the directory or the disk image itself
(read with mtools, without mounting it):

```sh
python3 tools/cpu_experience.py read disk.img [--csv records.csv] [--json]
```

## Measured

`cpu-experience-test`, 2026-12-24, QEMU (TCG) with 2 vCPU on an Intel Core
i7-9700F, an idle desktop (no program drawing, so no frame times):

| Boot | Records on disk | Invalid | Longest write of a batch | Mean step cost |
|---|---|---|---|---|
| 1 | 32 (1–32) | 0 | 39.7 ms | 82 µs |
| 2 | 64 (1–64) | 0 | 41.0 ms | 73 µs |
| 3, after damaging the newest record | 95 (1–95) | 1 | 47.6 ms | 76 µs |

- A batch of 32 records takes about 40–48 ms to write under TCG, on the
  low-priority thread, once every 32 s or so: about 1.3 ms of the writer's time
  per record, none of the service's.
- Every record had its 5 windows: none was partial.
- With `/var/lib/cpuadapt` taken by a file, the store said `no-dir` and the
  service went on (17 to 40 steps in 20 s).

## Tests

- `telemetry_tests` (host): the record's bytes and every damaged byte, the
  horizon with gaps, incomplete samples and stops, the ring with a resume, a
  cut halfway through a write, a failed write, no directory and a full turn;
  the same golden record in C++ and in `tools/cpu_experience.py selftest`.
- `cpu-experience-test` (QEMU, `tools/cpu_experience_test.py`): four boots on
  a disk kept between them, each ended by killing QEMU. The store writes by
  itself, numbered 1..N without a gap; the next boot goes on with N+1; a
  damaged record is left out; and with `/var/lib/cpuadapt` taken by a file the
  service goes on without the store.
