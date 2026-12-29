# PCI inventory of GPU, network and audio devices (#331)

Part of the hardware inventory (tracker #327). The kernel keeps one entry
per PCI function, from the boot PCI scan, and drivers add what they know.

## What is read

The existing boot scan (`PeripheralComponentIntercontroller::SelectDrivers`)
already reads vendor, device, class, subclass, programming interface and
revision. For ordinary functions (header type 0) the inventory also reads the
**subsystem** register (0x2C); bridges have no subsystem there, so it is not
read for them. No BAR, command register or device register is read for the
inventory. PCI IDs identify a model, never a unit: they are not serial
numbers.

## What drivers add

Drivers report the function they bound (`kos::hwinfo::BindPciDriver`):

| Driver | State |
|---|---|
| e1000 | active once the rings run, failed if initialization or DMA recovery fails; link up/down from its own link events |
| hda | failed until the controller leaves reset, then active |
| virtio-gpu | active when the control queue is ready, failed when it gives up |
| vmsvga | active once SVGA mode is set (after the boot log line, see below) |
| rtl8139, rtl8169, rtl8822be | "recognised, not operated": scaffold drivers that only detect the chip |

Everything else is "no driver". The standard VGA, for example, is shown as
"no driver" although the screen works: the picture comes from the boot
framebuffer GRUB set up, not from a kernel driver.

## Names

A small table names common vendors and the devices KOs meets (QEMU,
VirtualBox, VMware, the drivers above, the GTX 1660 Ti target). When there
is no name, the numeric IDs are shown: `AMD [1022:2000]`, or
`unnamed device [1011:0019]`. The IDs are always shown.

## Virtual devices

Only on evidence, never "physical":

| Origin | Evidence |
|---|---|
| virtual (paravirtual device) | a device that only exists in virtual machines: virtio (1AF4:1000–107F), QEMU (1234, 1B36), VMware (15AD), VirtualBox (80EE), Hyper-V video |
| virtual (emulated, hypervisor subsystem) | a real chip's ID with a QEMU (1AF4), VMware or VirtualBox subsystem vendor |
| origin not known | anything else. QEMU's PCnet and Tulip, for instance, carry no QEMU subsystem |

## One entry per function

Entries are keyed by bus, slot and function. Adding a known function again
refreshes it and keeps its driver binding; a binding for a function the scan
did not see is refused. At most 96 functions are kept (`truncated` beyond).

## Boot log

Right after the drivers activate, one line per display, network and audio
function:

```
PCI 00:03.0 network: Intel 82540EM Gigabit Ethernet [8086:100e] rev 03, subsystem 1af4:1100, Ethernet controller; driver e1000, active, link up; virtual (emulated, hypervisor subsystem)
PCI 00:0a.0 network: unnamed device [1011:0019] rev 00, subsystem 103c:104f, Ethernet controller; no driver; origin not known
```

It is a boot snapshot: later bindings (vmsvga) and link changes update the
inventory (`kos::hwinfo::PciInventory()`), which Ring 3 will read through
the versioned inventory of #333.

## Tests

- Host: `cmake --build build --target pci_inventory_tests`
  (`kernel/tests/hwinfo/test_pci_inventory.cpp`, ASan/UBSan, also in CI):
  categories, names and numeric fallback, virtual-device evidence, bridges,
  one entry per function, bindings, links and capacity.
- QEMU: `cmake --build build --target hwinfo-pci-test`
  (`tools/hwinfo_pci_test.py ISO`), 1 and 4 vCPUs: e1000 (link up),
  rtl8139 (scaffold), intel-hda, virtio-gpu, standard VGA, virtio-net,
  AC'97, PCnet and Tulip, each exactly once with the expected line.
