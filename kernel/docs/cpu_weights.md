# Learned weights on disk (#477)

The [training inside KOs](cpu_learn.md) (#476) makes candidates. Each one is
kept on disk as a [model file of format 2](cpu_model_file.md) (`KOSM`, #274),
and at boot the adaptive service ([cpu_adaptive.md](cpu_adaptive.md)) gets the
learned weights in place of the test weights.

The weights only propose, as any model does: the rule stays in charge until
the [shadow evaluation](cpu_shadow.md) (#478) shows that the model beats it.

## Files

In `/var/lib/cpuadapt/`, beside the experiences ([cpu_experience.md](cpu_experience.md)):

| File | What it holds |
|---|---|
| `learned.mdl` | the newest candidate: 516 bytes, the 6-8-5 model with its normalisation, model version and CRC-32 |
| `previous.mdl` | the candidate before it, to go back to |
| `learned.tmp` | a candidate being written; it exists only during a replacement |

Model versions grow across boots: a run's candidate is one more than any weights
the service has had. `tools/cpu_weights.py read DISK.img` shows both files,
with their versions and CRCs.

## Replacing them

A power cut leaves the old weights or the new ones, never a mix. The steps:

1. `learned.tmp` is written whole and read back; a write the disk did not keep
   stops the replacement here.
2. `previous.mdl` is removed.
3. `learned.mdl` is renamed to `previous.mdl`.
4. `learned.tmp` is renamed to `learned.mdl`.

If `learned.mdl` is not valid at step 2, it is removed instead, and the
previous weights stay as they are: damaged weights never push out good ones.

At boot, before loading, the cut is undone or finished:

- no `learned.mdl` and a valid `learned.tmp` (a cut after step 3): it is
  renamed to `learned.mdl`, and `recovered=1` shows it;
- otherwise a `learned.tmp` left over is removed (a cut before step 3).

## At boot

The trainer's thread (`cpu-learn`) offers the service, in this order:

1. `learned.mdl`;
2. if it cannot be used, `previous.mdl`;
3. if neither, nothing: the service keeps the test weights.

A file is refused when it is missing, truncated, longer than it says, has a
bad checksum, another feature version, another shape, or a NaN or infinite
value: every check of a model file, and the 6-8-5 shape. Each case is in the
log and in the state:

```
CPU model weights (boot): learned, version 3, crc 8c1f02aa (learned file: ok)
CPU model weights (boot): previous, version 2, crc 41d0e7b3 (learned file: bad-checksum)
CPU model weights (boot): the test weights (learned file: no-model, previous: no-model)
```

## Going back

`cpuadapt model previous` saves the previous file's own bytes as the learned
weights, by the same four steps, so the weights now learned become the
previous: going back twice comes back. The weights return exactly, with
their CRC. With no valid previous weights, nothing changes and the log says
so.

## State

`cpuadapt` shows the weights in two places:

- `weights=` in the service's part: `test`, `learned` (the model it has), or
  `none`, `bad`, `file` as before;
- at the end of the line, which weights the trainer offered and why:

```
weights_from=learned weights_version=2 weights_crc=41d0e7b3 learned_file=ok previous_file=no-model
recovered=0 saves=1 save_errors=0 rollbacks=0 rollback_errors=0
```

`previous_file` is checked only when the learned file is refused
(`no-model` otherwise). The model's own version also shows in the GUI tile's
model line, as before.

## Tests

- **Host** (`telemetry_tests`, [test_cpu_weights.cpp](../tests/telemetry/test_cpu_weights.cpp)):
  - a power cut at each step of a save and of going back, then a boot: always
    valid weights, the old or the new, and no `learned.tmp` left;
  - damaged, truncated, longer, other feature version, NaN and other magic
    refused, and the next file used;
  - going back restores the bytes exactly (CRC), and twice comes back;
  - `tools/cpu_weights.py check`: the file the kernel writes is the one
    `tools/cpu_model_file.py` reads and packs, byte for byte.
- **QEMU** (`cpu-weights-test`, [cpu_weights_test.py](../../tools/cpu_weights_test.py)):
  five boots on one disk with made-up experiences.
  1. With no learned weights, the service has the test weights; a training run saves version 1.
  2. Version 1 is loaded at boot with the same CRC; a second run saves version 2, and going back brings version 1 back with its CRC.
  3. With a damaged `learned.mdl`, the previous weights are loaded.
  4. After a cut following step 3, the replacement is finished at boot.
  5. With both files damaged, the service keeps the test weights.
