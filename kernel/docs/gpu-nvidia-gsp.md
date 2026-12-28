# TU116 GSP firmware preflight (#308)

Status: **offline preparation only; native boot blocked**. #307's read-only
physical identification, #300's native MMIO authority and #301's live DMA
isolation have not passed physical acceptance. The GTX 1660 Ti
(10de:2182, 103c:8556, PCI revision A1) is still only a candidate.
Nothing here starts GSP, changes the PCI command register, touches MMIO,
maps memory, alters firmware or modifies the framebuffer.

## Versioned reference, not a shipping selection

Use 570.144 as a single reference for engineering and provenance review,
not as an assertion of current security support or KOs compatibility.
The [Linux v6.18 TU116 driver](https://github.com/torvalds/linux/blob/7d0a66e4bb9081d75c82ec4957c50034cb0ea449/drivers/gpu/drm/nouveau/nvkm/subdev/gsp/tu116.c)
explicitly pairs that GSP version with the r570 RM interface for Turing
(and describes a different r535 interface for 535.113.01). Do not mix
these versions or assume Linux's preferred path also works on KOs.
The companion [TU102 implementation](https://github.com/torvalds/linux/blob/7d0a66e4bb9081d75c82ec4957c50034cb0ea449/drivers/gpu/drm/nouveau/nvkm/subdev/gsp/tu102.c)
shows that the GSP image is not the only required component; the
signed boot chain, platform state and versioned host protocol also matter.
TU116 selects its own signature section and its own load/unload booters.

[NVIDIA OpenRM 570.144](https://github.com/NVIDIA/open-gpu-kernel-modules/tree/8ec351aeb96a93a4bb69ccc12a542bf8a8df2b6f)
lists PCI 2182, but builds its host modules for x86_64/aarch64, not i386.
The [vendor GSP documentation](https://download.nvidia.com/XFree86/Linux-x86_64/570.144/README/gsp.html)
describes the architecture-specific image. These are upstream references,
not Linux modules to link or execute in KOs.

[Linux-firmware WHENCE at revision 6569e83](https://gitlab.com/kernel-firmware/linux-firmware/-/blob/6569e83cfaab540272bc7ae4a28957a00e9f8d1a/WHENCE)
identifies the original GSP-RM image from the 570.144 vendor release,
shares GSP and the bootloader from TU102, and lists separate TU116 booters.
The GitLab repository-files HEAD metadata at that exact revision reports
the following canonical object sizes and SHA-256 values; they are
recorded in [the host preflight catalog](../../tools/nvidia_gsp_preflight.py).
They have **not** been independently calculated from downloaded firmware.
No firmware or license text was copied into this repository.

| Canonical path under supplied directory | Bytes |
| --- | ---: |
| nvidia/tu102/gsp/gsp-570.144.bin | 28542040 |
| nvidia/tu102/gsp/bootloader-570.144.bin | 4196 |
| nvidia/tu102/gsp/gen_bootloader-570.144.bin | 816 |
| nvidia/tu116/gsp/booter_load-570.144.bin | 59016 |
| nvidia/tu116/gsp/booter_unload-570.144.bin | 39048 |
| LICENSES/LICENCE.nvidia | 6212 |

This is a fixed provenance subset, **not an exhaustive boot bundle**.
No digest match proves vendor signature acceptance, safe initialization,
or a compatible RPC implementation. Platform-specific authentication
and all auxiliary firmware requirements still need to be established
against the exact selected driver and physical board. No automatic
fallback to a different firmware version is proposed.

The [firmware license at that revision](https://gitlab.com/kernel-firmware/linux-firmware/-/blob/6569e83cfaab540272bc7ae4a28957a00e9f8d1a/LICENSES/LICENCE.nvidia)
conditions redistribution on an OSI-approved OS license, unchanged
binaries, and accompanying terms; it restricts reverse engineering,
translation and execution to NVIDIA hardware. KOs' README declares
BSD-3-Clause, but this tree has no top-level LICENSE file. The maintainer
must clarify the project's distribution terms, review compatibility
and explicitly authorize any acquisition/distribution before bundling.
A third-party module's license does not license its firmware.
This issue does not select or download licensed firmware.

## Host-only check

On the usual Linux/WSL development host, point the script at a dedicated,
stable, independently and lawfully acquired firmware directory, with
regular files at the exact canonical paths above:

```sh
python3 -B tools/nvidia_gsp_preflight.py /path/to/firmware-reference
python3 -B tools/tests/nvidia_gsp_preflight_test.py
```

The check opens only the fixed paths, refuses symbolic links and special
files, checks exact sizes and hashes in bounded chunks, and reports
missing, unsafe, altered or nonmatching files. There is no network
client, download step, interpretation of executable contents, installation,
copy to ISO/FAT32, kernel caller or Ring 3 API. Use a directory under
your control; this is a development check, not a sandbox for mutable
untrusted filesystems. It never grants permission to boot.
An exit code of zero only indicates every listed object's bytes match
the recorded reference. The report always explicitly identifies signature
validation, boot bundle completeness and boot authorization as false.

The synthetic unit tests do not model or execute NVIDIA firmware. They
cover a matching multi-chunk fixture, same-length corruption, truncation,
append, missing file, symlink file/directory, nonregular file, invalid
root, fixed catalog and denial through the real CLI with absent firmware.

## Gate for any later implementation

* Establish the physical #307 result with an independently recoverable
  console and one validated i386-addressable mapping. A Windows PCI ID
  is not runtime ownership or proof of the silicon revision.
* Establish actual #301 isolation, addressable pinned buffers and
  positively proven quiescence. Resist exposing raw firmware/RPC buffers
  or MMIO to Ring 3. No production PCI bus mastering until authority is
  independently proven.
* Establish complete signed artifacts, separate license approval,
  maintained/security-reviewed version and host ABI compatibility.
  Review the protocol independently of the 64-bit Linux modules;
  validate widths, bounds, alignment, ownership and rollback on KOs.
* On an authorized disposable physical bench only, validate a
  minimal boot with bounded time, accepted signature, version and liveness
  evidence; failure must leave the CPU renderer usable. Do not start
  display, clocks, rendering queues or user work in #308. Never release
  memory to the CPU when device access cannot be proven stopped.
* If the only display would be lost and no independent recovery
  console is available, or any of the preceding conditions is missing,
  stop. Do not claim GSP alive because a simulator or digest test passed.

#308 remains open. [#309 channel/transfer preparation](gpu-nvidia-channel.md)
and #310 rendering are dependent on real GSP and isolated DMA acceptance.
CPU and VirGL stay unchanged.

## Local evidence (28 December 2026)

Based on main 34dbb05, all six catalog metadata pairs were compared against
the pinned upstream GitLab revision again and matched (no firmware bytes
downloaded). The 11 synthetic preflight regressions passed standalone and
inside the existing GPU binary target. The normal ISO and FAT32 seed built;
the TU116 probe, PCI, DMA and queue simulators, serial-parser regressions,
GPU report and compute command tests passed. All six QEMU TCG scenarios
(text, foreign-access denial and graphical CPU fallback at 1 and 4 vCPU)
passed. GPU resources returned to baseline in both graphics scenarios.
No physical hardware, firmware signatures, GSP boot or RPC response were
tested; the issue's native acceptance remains blocked.
