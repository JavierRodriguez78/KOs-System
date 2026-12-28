# TU116 offscreen scene reference (#310)

**Host-side reference and comparison only. Native TU116 rendering is not
implemented or demonstrated.** The dependency #309 still needs live GSP,
DMA isolation and an actual completed hardware operation. No NVIDIA
shader compiler or firmware has been selected, downloaded or executed.

The host regression uses the existing libgfx3d software renderer and
`kos/gfx_scene_reference.h`, the shared scene used by the VirGL checks
and gpuscene. It renders a fixed flat triangle, the shared indexed cube,
intersecting triangle, tilted repeating texture floor and modulated
wall, then a different angle and the original angle in a fresh context.
All targets are 200x150, XRGB8888 internal pixels converted to RGB24
top-to-bottom tightly packed rows. No host GPU context is created.

## Fixed image comparison contract

Create an empty CPU reference directory and run the host executable
`native_scene_reference REFERENCE_DIR` built by `ring3-gpu-bin-test`.
The four outputs are canonical P6 (header `P6\n200 150\n255\n`, then
90,000 RGB bytes), with no trailer:

- triangle.ppm: identity transforms, no cull, depth cleared, red-orange
  triangle at z=0.5 with x/y vertices (-0.75,-0.75), (0.75,-0.75),
  (0,0.75), background 0x101828.
- scene.ppm: the shared scene at angle 5000.
- scene-alternate.ppm: same scene, angle 5000 + one quarter turn.
- scene-recreated.ppm: original angle after destroying and recreating the
  context. The CPU reference must match scene.ppm exactly.

The future authorized hardware harness must capture the same four frames
from actual offscreen device-owned render targets after positive fence
completion and coherent readback, not from a CPU-rendered or displayed
reference; conversion must preserve the format. Verify the origin and
version of all shaders/toolchain and the exact device and firmware.
A stale image or missing context recreation must not be accepted.

Compare independently collected images:

```sh
python3 -B tools/native_scene_compare.py REFERENCE_DIR CANDIDATE_DIR
```

Per frame and in both directions use the existing VirGL comparison
tolerance: RGB channels within 3 levels; at most 300 pixels matching
within a one-pixel neighbourhood, and at most 6 unmatched pixels.
No resizing, colour conversion, threshold override or image alignment.
CPU references must contain foreground, distinct first/alternate frames
and deterministic recreated scene. SHA-256 values bind the compared
bytes; they do not prove that the GPU rendered them. Return 0 for
pixel match, 1 for mismatch, 2 for missing/unusable input. JSON always
states `native_gpu_verified: false`.

The regression invokes the real CPU renderer, compares its own output
as a control, accepts a bounded channel delta, and rejects stale/wrong
frames, blank or inverted pixels, swapped channels, malformed/missing
and symbolic-link frames, and nondeterministic reference recreation.

## Remaining physical gates

- Confirm #307/#308/#301/#309 in native boot on the approved disposable
  TU116 bench, with an independent recovery console.
- Document and review the exact fixed shader toolchain and licenses;
  do not reuse host Linux modules or treat VirGL as native NVIDIA.
- Bind frame captures to the exact board, shader version, live channel,
  distinct context lifetimes, submitted and completed fences, coherent
  readback and memory/resource cleanup. Obtain elapsed time and bounded
  recovery evidence; reject CPU fallback in forced hardware mode.
- Record native results against the reference thresholds without
  relaxing them after inspecting output. A matching image alone cannot
  prove hardware provenance, so #310 stays open.

CPU and VirGL rendering paths, Ring 3 ABI and default selection are unchanged.

## Local evidence (28 December 2026)

Base main 84198d0. The host generator produced 8,400 foreground pixels
in the triangle and 19,794 in each scene frame (30,000 total).
The original and recreated scene files were byte-identical; the alternate
angle was distinguishable. Self-comparison matched 30,000/30,000 pixels
in each frame with no moved or unmatched pixels. All 15 comparison cases
passed, including the six/seven unmatched pixel boundary.
These are CPU and synthetic comparison results only.
