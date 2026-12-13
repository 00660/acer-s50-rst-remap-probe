# IntelRSTRemapProbe

Experimental macOS x86_64 **read-only hardware probe**, version 0.1.0.
This is **not a functional NVMe/RST storage driver** and does not expose a disk.
It cannot enable partitioning, formatting or installing macOS on the internal SSD.

## Scope

- Match Intel PCI 8086:282a; additionally verify Acer subsystem 1025:1345 at runtime.
- Use a separate IOMatchCategory; do not open or take exclusive ownership of the controller.
- Map the existing BAR5 read-only. Leave PCI command, NVMe queues, DMA, interrupts,
  controller resets, firmware and partition tables unchanged.
- Publish raw VSCAP, remap bitmap, three DCC slots and NVMe CAP/VS/CC/CSTS in IORegistry.
- Require the 512-KiB BAR size and exact NVMe class used by the upstream AHCI detector.
- Only successful register inspection is reported; never report block-device availability.

## Build and tests

GitHub Actions uses the explicitly Intel `macos-15-intel` runner, a pinned
Acidanthera MacKernelSDK revision and the macOS 14 deployment target.
`bash scripts/build.sh` runs the actual C++ decoder with address/undefined-behavior
sanitizers, Python source-level checks, compiles the kext and checks its Mach-O metadata.
Simulation and compilation are not hardware validation.
The runner's kextlibs cannot validate target-kernel dependencies when it has no
loose system kext libraries. This limitation is recorded; real Sonoma injection
and IORegistry attachment still require a test boot.

## EFI experiment

The probe may be injected with OpenCore Kernel/Add without disabling SIP.
Do not replace the working EFI with a generic sample or change boot arguments.
Keep the original config for recovery. A probe result in IORegistry is not evidence
that the internal SSD is available to Disk Utility.
Run `bash /path/to/Collect-RST.command` from macOS to collect a report on the USB.

## Storage-driver work still required

Actual disk support needs a verified PCI bridge/resource model for the remapped NVMe,
correct DMA requester/IOMMU handling, shared IRQ delivery compatible with macOS,
namespace enumeration, safe shutdown and recovery from timeout/reset.
Those are not implemented by this probe. Enabling writes on an unvalidated storage
implementation is not part of this version.

## Primary references

- Linux v6.12 `include/linux/ahci-remap.h` and `drivers/ata/ahci.c:ahci_remap_check`.
- Apple IOPCIFamily `IOPCIDevice.h`, read-only resource mapping API.
- Acidanthera MacKernelSDK revision `3f750085caa17ec3a7880f11c11bf4f48cd6a164`.
- `bprochazka-bit/intel-nvme-remap` for comparison only; its virtual PCI bus is not
  directly transplanted into this macOS probe.

License: GPL-2.0-only. SDK and OS interfaces retain their own licenses.
