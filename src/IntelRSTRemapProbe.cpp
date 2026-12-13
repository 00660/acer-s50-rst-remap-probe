// SPDX-License-Identifier: GPL-2.0-only
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOMemoryDescriptor.h>
#include "RemapRegisters.hpp"

class IntelRSTRemapProbe : public IOService {
    OSDeclareDefaultStructors(IntelRSTRemapProbe)
public:
    bool start(IOService *provider) override;
};
OSDefineMetaClassAndStructors(IntelRSTRemapProbe, IOService)
struct ReadContext {
    volatile const uint8_t *bytes;
    uint64_t length;
};
static bool readRegister(void *opaque, uint64_t offset, uint32_t *value) {
    const ReadContext *context = static_cast<ReadContext *>(opaque);
    if (!context || !value || (offset & 3) ||
        !rst::inRange(context->length, offset, sizeof(*value))) return false;
    *value = *reinterpret_cast<volatile const uint32_t *>(context->bytes + offset);
    return true;
}
bool IntelRSTRemapProbe::start(IOService *provider) {
    IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci || pci->configRead32(0) != 0x282a8086 ||
        pci->configRead32(0x2c) != 0x13451025) return false;
    if (!IOService::start(provider)) return false;
    setProperty("ProbeVersion", "0.1.0");
    setProperty("ReadOnlyProbe", kOSBooleanTrue);
    setProperty("ExposesBlockDevice", kOSBooleanFalse);
    setProperty("PCIIdentifier", pci->configRead32(0), 32);
    setProperty("SubsystemIdentifier", pci->configRead32(0x2c), 32);
    const uint16_t command = pci->configRead16(kIOPCIConfigCommand);
    setProperty("PCICommand", command, 16);
    if (!(command & 2)) {
        setProperty("ProbeResult", "memory-decode-disabled-no-write-attempted");
        IOLog("IntelRSTRemapProbe: PCI memory decoding disabled; left unchanged\n");
        registerService();
        return true;
    }
    IODeviceMemory *memory = pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress5);
    if (!memory) {
        setProperty("ProbeResult", "bar5-resource-unavailable");
        IOLog("IntelRSTRemapProbe: BAR5 resource unavailable\n");
        registerService();
        return true;
    }
    setProperty("BAR5PhysicalAddress", memory->getPhysicalAddress(), 64);
    setProperty("BAR5Length", memory->getLength(), 64);
    if (memory->getLength() < rst::MinBarBytes) {
        setProperty("ProbeResult", "bar-too-small");
        IOLog("IntelRSTRemapProbe: BAR5 too small (%llu)\n",
              static_cast<unsigned long long>(memory->getLength()));
        registerService();
        return true;
    }
    // Distinct matching category; no open(), DMA, IRQ registration or writes.
    IOMemoryMap *mapping = pci->mapDeviceMemoryWithRegister(
        kIOPCIConfigBaseAddress5, kIOMapInhibitCache | kIOMapReadOnly);
    if (!mapping || !mapping->getVirtualAddress()) {
        if (mapping) mapping->release();
        setProperty("ProbeResult", "bar5-readonly-mapping-failed");
        IOLog("IntelRSTRemapProbe: BAR5 read-only mapping failed\n");
        registerService();
        return true;
    }
    ReadContext context{
        reinterpret_cast<volatile const uint8_t *>(mapping->getVirtualAddress()),
        mapping->getLength()
    };
    const rst::Snapshot snapshot = rst::inspect(context.length, readRegister, &context);
    mapping->release();
    setProperty("ProbeResult", rst::statusName(snapshot.status));
    setProperty("VendorCapability", snapshot.vendorCapability, 32);
    setProperty("RemapCapability", snapshot.remapCapability, 64);
    setProperty("DetectedNvmeWindows", snapshot.detectedCount, 32);
    IOLog("IntelRSTRemapProbe: result=%s BAR5=0x%llx length=%llu VSCAP=0x%x bitmap=0x%llx windows=%u\n",
          rst::statusName(snapshot.status),
          static_cast<unsigned long long>(memory->getPhysicalAddress()),
          static_cast<unsigned long long>(memory->getLength()), snapshot.vendorCapability,
          static_cast<unsigned long long>(snapshot.remapCapability), snapshot.detectedCount);
    for (uint32_t index = 0; index < rst::SlotCount; ++index) {
        const rst::Slot &slot = snapshot.slots[index];
        OSDictionary *properties = OSDictionary::withCapacity(8);
        if (!properties) continue;
        OSString *state = OSString::withCString(rst::slotStatusName(slot.status));
        if (state) { properties->setObject("Result", state); state->release(); }
        const char *names[] = {"DeviceClass", "WindowOffset", "NVMeCAP", "NVMeVS", "NVMeCC", "NVMeCSTS"};
        const uint64_t values[] = {slot.deviceClass, slot.windowOffset, slot.capability,
                                  slot.version, slot.configuration, slot.controllerStatus};
        for (unsigned n = 0; n < 6; ++n) {
            OSNumber *value = OSNumber::withNumber(values[n], 64);
            if (value) { properties->setObject(names[n], value); value->release(); }
        }
        char name[16];
        snprintf(name, sizeof(name), "RemapSlot%u", index);
        setProperty(name, properties);
        properties->release();
        if (snapshot.remapCapability & (1U << index)) {
            IOLog("IntelRSTRemapProbe: slot=%u result=%s DCC=0x%x CAP=0x%llx VS=0x%x CC=0x%x CSTS=0x%x\n",
                  index, rst::slotStatusName(slot.status), slot.deviceClass,
                  static_cast<unsigned long long>(slot.capability), slot.version,
                  slot.configuration, slot.controllerStatus);
        }
    }
    registerService();
    return true;
}
