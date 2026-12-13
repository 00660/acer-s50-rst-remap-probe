# IntelRSTNVMe

Experimental IOBlockStorageDevice driver for Acer 8086:282a / 1025:1345.
It is separate from IntelRSTRemapProbe and implements real NVMe namespace reads,
writes, FUA and flush through polling submission/completion queues.

The initial scope is one HFM512GDJTNG-8310A namespace of 512110190592 bytes,
with 512-4096 byte logical blocks, no metadata/protection information and no
active IOMapper. The existing EFI already disables IOMapper. Active IOMMU
requester aliases and shared interrupt routing are not guessed.

The driver resets only the remapped NVMe controller, not the AHCI controller.
It uses pinned, page-aligned contiguous buffers below 4 GiB. Identity, namespace,
repeated block reads, both GPT headers and both partition-array CRCs must pass
before the block service is published. It does not automatically repartition,
format, sanitize, update firmware, discard blocks or write verification data.
Storage writes are issued only for actual macOS write requests and require
RSTAllowWrites=true. A timed-out command is not blindly retried. Failed controller
shutdown keeps potentially active DMA buffers pinned instead of freeing them.

Build with scripts/build-storage.sh on the Intel GitHub macOS runner.
Protocol tests and compilation are not real hardware validation. The installed
Sonoma kernel dependencies, real block-device publication, write integrity,
performance, sleep/wake and installation still require physical verification.

Primary sources: Linux v6.12 include/linux/nvme.h, include/linux/ahci-remap.h,
drivers/ata/ahci.c and the pinned MacKernelSDK IOPCIFamily/IOStorageFamily headers.
