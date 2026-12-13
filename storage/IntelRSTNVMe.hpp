// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOLocks.h>
#include "NvmeProtocol.hpp"

class IntelRSTNVMe : public IOBlockStorageDevice {
    OSDeclareDefaultStructors(IntelRSTNVMe)
    struct Buffer {
        IOBufferMemoryDescriptor *memory;
        uint8_t *bytes;
        uint64_t physical;
        uint32_t length;
        bool prepared;
    };
    struct Queue {
        Buffer sq, cq;
        uint16_t id, depth, tail, head, cid;
        bool phase;
    };
    IOPCIDevice *pci_ = nullptr;
    IOMemoryMap *mapping_ = nullptr;
    volatile uint8_t *registers_ = nullptr;
    IOLock *lock_ = nullptr;
    Queue admin_ {}, io_ {};
    Buffer data_ {}, prp_ {};
    rstnvme::Namespace namespace_ {};
    uint32_t nsid_ = 0, stride_ = 0, maxTransfer_ = rstnvme::TransferBytes, readyTimeout_ = 0;
    uint16_t depth_ = 0;
    uint64_t window_ = 0;
    bool controllerTouched_ = false, dmaStopped_ = true, ready_ = false, failed_ = false;
    bool writesAllowed_ = false, mediaReported_ = false, powerInitialized_ = false;
    char model_[41] {}, serial_[21] {}, revision_[9] {};
    uint32_t readCommands_ = 0, writeCommands_ = 0;
    bool allocate(Buffer &buffer, uint32_t bytes);
    void releaseBuffer(Buffer &buffer);
    void resetQueue(Queue &queue, uint16_t id);
    uint32_t read32(uint32_t offset) const;
    void write32(uint32_t offset, uint32_t value);
    void write64(uint32_t offset, uint64_t value);
    bool waitReady(bool ready);
    bool disableController();
    bool initializeController();
    IOReturn submit(Queue &queue, rstnvme::Command &command, uint32_t *result = nullptr);
    bool identify();
    bool verifyGpt();
    IOReturn transfer(bool write, uint64_t block, uint32_t count, bool fua = false);
    IOReturn flush();
    void fail(const char *stage);
    void quiesce();
public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    void systemWillShutdown(IOOptionBits specifier) override;
    IOReturn setPowerState(unsigned long ordinal, IOService *device) override;
    IOReturn doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 nblks,
                              IOStorageAttributes *attributes, IOStorageCompletion *completion) override;
    IOReturn doSynchronize(UInt64 block, UInt64 nblks, IOStorageSynchronizeOptions options) override;
    IOReturn doEjectMedia() override { return kIOReturnUnsupported; }
    IOReturn doFormatMedia(UInt64) override { return kIOReturnUnsupported; }
    UInt32 doGetFormatCapacities(UInt64 *, UInt32) const override { return 0; }
    char *getVendorString() override { return const_cast<char *>("SK hynix"); }
    char *getProductString() override { return model_; }
    char *getRevisionString() override { return revision_; }
    char *getAdditionalDeviceInfoString() override { return serial_; }
    IOReturn reportBlockSize(UInt64 *value) override;
    IOReturn reportMaxValidBlock(UInt64 *value) override;
    IOReturn reportMediaState(bool *present, bool *changed) override;
    IOReturn reportEjectability(bool *value) override;
    IOReturn reportRemovability(bool *value) override;
    IOReturn reportWriteProtection(bool *value) override;
};
