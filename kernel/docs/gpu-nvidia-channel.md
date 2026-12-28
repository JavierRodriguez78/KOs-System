# TU116 channel and transfer preparation (#309)

**Host simulation only. Native acceptance remains blocked by #308 and #302.**
The existing DMA broker (#301) and typed queue (#302) are composed in a
host-only laboratory (`tests/virtio/test_native_channel.cpp`). The simulator
has separate CPU/device byte arrays and uses opaque broker handles, an
owner lifetime, a retained permit and a monotonically increasing fence.
There is no kernel caller, new syscall, command packet, MMIO access, GSP RPC,
firmware download, IOMMU configuration or PCI bus mastering.

The laboratory is deliberately limited to one retained batch of one
copy/clear operation. It is not a production authority or an extension of
the GPU ABI. Actual NVIDIA channels require a verified firmware protocol,
live requester isolation, address translation, device-side access rights,
coherency and positively established quiescence. Kernel-owned channel
creation and teardown must be tested on a dedicated recoverable bench.
An uncertain submit/abort/reset may never release pinned memory.
This work does not change CPU/VirGL selection or expose raw commands to
Ring 3.

## Regression evidence

Run with the other native GPU host checks in `ring3-gpu-bin-test`:

- Copy 64 bytes with distinct offsets; validate every byte of destination
  and foreign buffer, including padding. Clear the same range; check
  exact result and unchanged guards. Reject foreign handles, wrong access
  rights, out-of-logical-range requests and stale handles.
- Observe pending fence before completion; synchronize destination to the
  host before reporting successful completion. Verify that releasing the
  retained destination cannot reuse its memory during an uncertain timeout.
- Abort grace expiration and device loss quarantine outstanding mappings.
  Pending reset retains the charge; positive simulated stop releases the
  permit. Owner exit denies new work and defers disposal until safe.
  Verify zero total charge and exactly one unpin per allocation.

The tests exercise the common contracts, not actual TU116 behavior. Host
bytes, fences and recovery are synthetic. Physical completion, exact
GPU-produced bytes, channel isolation, reset and recovery at boot must
still be demonstrated on the candidate. Keep #309 open until then.

The next [#310 scene comparison preparation](gpu-nvidia-scene.md) uses
CPU reference images only; it does not unblock native rendering.
