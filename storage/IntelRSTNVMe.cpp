// SPDX-License-Identifier: GPL-2.0-only
#include "IntelRSTNVMe.hpp"
#include "../src/RemapRegisters.hpp"
#include <IOKit/IOLib.h>
#include <IOKit/IOMapper.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <kern/clock.h>

OSDefineMetaClassAndStructors(IntelRSTNVMe, IOBlockStorageDevice)
using namespace rstnvme;
static uint64_t nowNs() {
    uint64_t absolute = 0, nanoseconds = 0;
    clock_get_uptime(&absolute);
    absolutetime_to_nanoseconds(absolute, &nanoseconds);
    return nanoseconds;
}
struct RegisterContext { volatile const uint8_t *base; uint64_t length; };
static bool inspectRead(void *opaque, uint64_t offset, uint32_t *value) {
    const RegisterContext *ctx = static_cast<RegisterContext *>(opaque);
    if ((offset & 3) || !rst::inRange(ctx->length, offset, 4)) return false;
    *value = *reinterpret_cast<volatile const uint32_t *>(ctx->base + offset);
    return true;
}
bool IntelRSTNVMe::allocate(Buffer &buffer, uint32_t bytes) {
    buffer.memory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMemoryMapperNone,
        bytes, 0x00000000fffff000ULL);
    if (!buffer.memory) return false;
    if (buffer.memory->prepare(kIODirectionInOut) != kIOReturnSuccess) return false;
    buffer.prepared = true;
    IOByteCount segmentLength = 0;
    buffer.physical = buffer.memory->getPhysicalSegment(0, &segmentLength);
    buffer.bytes = static_cast<uint8_t *>(buffer.memory->getBytesNoCopy());
    buffer.length = bytes;
    if (!buffer.bytes || !buffer.physical || (buffer.physical & (PageBytes - 1)) ||
        segmentLength < bytes || buffer.physical > UINT32_MAX - bytes) return false;
    bzero(buffer.bytes, bytes);
    return true;
}
void IntelRSTNVMe::releaseBuffer(Buffer &buffer) {
    if (!buffer.memory) return;
    // Never unpin memory while a timed-out controller could still DMA into it.
    if (!dmaStopped_) {
        IOLog("IntelRSTNVMe: DMA not stopped; preserving pinned buffer at 0x%llx\n", buffer.physical);
        buffer = {};
        return;
    }
    if (buffer.prepared) buffer.memory->complete(kIODirectionInOut);
    buffer.memory->release();
    buffer = {};
}
void IntelRSTNVMe::resetQueue(Queue &queue, uint16_t id) {
    bzero(queue.sq.bytes, queue.sq.length);
    bzero(queue.cq.bytes, queue.cq.length);
    queue.id = id; queue.depth = depth_; queue.tail = 0; queue.head = 0; queue.cid = 0; queue.phase = true;
}
uint32_t IntelRSTNVMe::read32(uint32_t offset) const {
    return *reinterpret_cast<volatile const uint32_t *>(registers_ + window_ + offset);
}
void IntelRSTNVMe::write32(uint32_t offset, uint32_t value) {
    __sync_synchronize();
    *reinterpret_cast<volatile uint32_t *>(registers_ + window_ + offset) = value;
    __sync_synchronize();
}
void IntelRSTNVMe::write64(uint32_t offset, uint64_t value) {
    write32(offset, uint32_t(value));
    write32(offset + 4, uint32_t(value >> 32));
}
bool IntelRSTNVMe::waitReady(bool expected) {
    const uint64_t deadline = nowNs() + uint64_t(readyTimeout_) * 1000000;
    do {
        const uint32_t status = read32(0x1c);
        if (status == UINT32_MAX || (expected && (status & 2))) return false;
        if (bool(status & 1) == expected) return true;
        IOSleep(1);
    } while (nowNs() < deadline);
    return false;
}
bool IntelRSTNVMe::disableController() {
    if (!registers_ || !controllerTouched_) return dmaStopped_;
    write32(0xc, UINT32_MAX);
    write32(0x14, read32(0x14) & ~uint32_t(1));
    dmaStopped_ = waitReady(false);
    return dmaStopped_;
}
void IntelRSTNVMe::fail(const char *stage) {
    failed_ = true; ready_ = false;
    setProperty("StorageResult", stage);
    IOLog("IntelRSTNVMe: FAILED stage=%s CSTS=0x%x\n", stage, registers_ ? read32(0x1c) : UINT32_MAX);
    if (controllerTouched_) disableController();
}
IOReturn IntelRSTNVMe::submit(Queue &queue, Command &command, uint32_t *result) {
    if (failed_ || dmaStopped_) return kIOReturnNotReady;
    const uint16_t cid = ++queue.cid;
    command.words[0] = (command.words[0] & 0xffff) | (uint32_t(cid) << 16);
    memcpy(queue.sq.bytes + size_t(queue.tail) * sizeof(command), &command, sizeof(command));
    queue.tail = uint16_t((queue.tail + 1) % queue.depth);
    write32(0x1000 + uint32_t(queue.id) * 2 * stride_, queue.tail);
    const uint64_t start = nowNs(), deadline = start + 10000000000ULL;
    volatile const uint32_t *entry = reinterpret_cast<volatile const uint32_t *>(
        queue.cq.bytes + size_t(queue.head) * sizeof(Completion));
    do {
        const uint32_t last = entry[3];
        if (bool((last >> 16) & 1) == queue.phase) {
            __sync_synchronize();
            const uint32_t second = entry[2], value = entry[0];
            const CompletionResult check = checkCompletion(second, last, queue.id, cid, queue.depth, queue.phase);
            if (check == CompletionResult::InvalidIdentity) {
                fail("completion-identity-mismatch");
                return kIOReturnIOError;
            }
            advanceCompletion(queue.head, queue.phase, queue.depth);
            write32(0x1000 + (uint32_t(queue.id) * 2 + 1) * stride_, queue.head);
            const uint16_t status = uint16_t(last >> 16);
            if (check == CompletionResult::CommandError) {
                IOLog("IntelRSTNVMe: command failed qid=%u opcode=0x%x cid=%u status=0x%x\n",
                      queue.id, command.words[0] & 0xff, cid, status);
                return kIOReturnIOError;
            }
            if (result) *result = value;
            return kIOReturnSuccess;
        }
        const uint32_t status = read32(0x1c);
        if (status == UINT32_MAX || (status & 3) != 1) {
            fail("controller-not-ready-during-command"); return kIOReturnIOError;
        }
        if (nowNs() - start < 1000000) IODelay(20); else IOSleep(1);
    } while (nowNs() < deadline);
    IOLog("IntelRSTNVMe: command timeout qid=%u opcode=0x%x cid=%u\n", queue.id, command.words[0] & 0xff, cid);
    fail("command-timeout-no-retry");
    return kIOReturnTimeout;
}
bool IntelRSTNVMe::initializeController() {
    controllerTouched_ = true;
    if (!disableController()) { fail("controller-disable-timeout"); return false; }
    resetQueue(admin_, 0); resetQueue(io_, 1);
    write32(0x24, (uint32_t(depth_ - 1) << 16) | (depth_ - 1));
    write64(0x28, admin_.sq.physical); write64(0x30, admin_.cq.physical);
    dmaStopped_ = false;
    write32(0x14, ControllerConfig);
    if (!waitReady(true)) { fail("controller-enable-timeout"); return false; }
    IOLog("IntelRSTNVMe: admin queue ready ASQ=0x%llx ACQ=0x%llx depth=%u\n",
          admin_.sq.physical, admin_.cq.physical, depth_);
    return true;
}
bool IntelRSTNVMe::identify() {
    Command command {};
    bzero(data_.bytes, data_.length);
    command.words[0] = 6; command.words[10] = 1; set64(command, 6, data_.physical);
    if (submit(admin_, command) != kIOReturnSuccess) { fail("identify-controller"); return false; }
    copyText(model_, sizeof(model_), data_.bytes + 24, 40);
    copyText(serial_, sizeof(serial_), data_.bytes + 4, 20);
    copyText(revision_, sizeof(revision_), data_.bytes + 64, 8);
    if (strcmp(model_, "HFM512GDJTNG-8310A") || !load32(data_.bytes + 516)) {
        fail("unexpected-controller-model"); return false;
    }
    const uint8_t mdts = data_.bytes[77];
    maxTransfer_ = mdts && mdts < 4 ? (PageBytes << mdts) : TransferBytes;
    IOLog("IntelRSTNVMe: Identify Controller model=%s firmware=%s MDTS=%u max-transfer=%u\n",
          model_, revision_, mdts, maxTransfer_);
    command = {}; command.words[0] = 6; command.words[10] = 2; set64(command, 6, data_.physical);
    bzero(data_.bytes, data_.length);
    if (submit(admin_, command) != kIOReturnSuccess) { fail("identify-active-namespace-list"); return false; }
    const uint32_t nsid = load32(data_.bytes);
    if (!nsid || nsid == UINT32_MAX || load32(data_.bytes + 4)) { fail("expected-single-active-namespace"); return false; }
    command = {}; command.words[0] = 6; command.words[1] = nsid; set64(command, 6, data_.physical);
    bzero(data_.bytes, data_.length);
    if (submit(admin_, command) != kIOReturnSuccess) { fail("identify-namespace"); return false; }
    Namespace ns {};
    if (!parseNamespace(data_.bytes, ns) || ns.blocks * ns.blockBytes != 512110190592ULL ||
        (nsid_ && (nsid_ != nsid || namespace_.blocks != ns.blocks || namespace_.blockBytes != ns.blockBytes))) {
        fail("unsupported-or-changed-namespace"); return false;
    }
    nsid_ = nsid; namespace_ = ns;
    command = {}; command.words[0] = 9; command.words[10] = 7;
    if (submit(admin_, command) != kIOReturnSuccess) { fail("set-io-queue-count"); return false; }
    command = {}; command.words[0] = 5; set64(command, 6, io_.cq.physical);
    command.words[10] = (uint32_t(depth_ - 1) << 16) | 1; command.words[11] = 1;
    if (submit(admin_, command) != kIOReturnSuccess) { fail("create-io-completion-queue"); return false; }
    command = {}; command.words[0] = 1; set64(command, 6, io_.sq.physical);
    command.words[10] = (uint32_t(depth_ - 1) << 16) | 1; command.words[11] = (1U << 16) | 1;
    if (submit(admin_, command) != kIOReturnSuccess) { fail("create-io-submission-queue"); return false; }
    setProperty("NamespaceID", nsid_, 32);
    setProperty("NamespaceBlocks", namespace_.blocks, 64);
    setProperty("NamespaceBlockBytes", namespace_.blockBytes, 32);
    setProperty("Model", model_); setProperty("Serial Number", serial_);
    IOLog("IntelRSTNVMe: namespace=%u blocks=%llu block-bytes=%u capacity=%llu\n",
          nsid_, namespace_.blocks, namespace_.blockBytes, namespace_.blocks * namespace_.blockBytes);
    return true;
}
IOReturn IntelRSTNVMe::transfer(bool write, uint64_t block, uint32_t count, bool fua) {
    Command command {};
    const uint64_t bytes = uint64_t(count) * namespace_.blockBytes;
    if (bytes > maxTransfer_ || !makeReadWrite(command, write ? Opcode::Write : Opcode::Read,
        nsid_, block, count, namespace_.blockBytes, namespace_.blocks,
        data_.physical, prp_.physical, reinterpret_cast<uint64_t *>(prp_.bytes), fua)) return kIOReturnBadArgument;
    if (write && (!writesAllowed_ || namespace_.writeProtected)) return kIOReturnNotWritable;
    if (!write) bzero(data_.bytes, size_t(bytes));
    const IOReturn result = submit(io_, command);
    if (result == kIOReturnSuccess) { if (write) ++writeCommands_; else ++readCommands_; }
    return result;
}
bool IntelRSTNVMe::verifyGpt() {
    const uint32_t bytes = namespace_.blockBytes;
    if (transfer(false, 0, 1) != kIOReturnSuccess || data_.bytes[510] != 0x55 || data_.bytes[511] != 0xaa) {
        fail("read-protective-mbr"); return false;
    }
    bool protective = false;
    for (unsigned n = 0; n < 4; ++n) if (data_.bytes[446 + n * 16 + 4] == 0xee) protective = true;
    const uint32_t mbrCrc = crc32(data_.bytes, bytes);
    if (!protective || transfer(false, 0, 1) != kIOReturnSuccess || crc32(data_.bytes, bytes) != mbrCrc) {
        fail("mbr-read-consistency"); return false;
    }
    GptHeader primary {}, backup {};
    if (transfer(false, 1, 1) != kIOReturnSuccess || !parseGpt(data_.bytes, bytes, 1, namespace_.blocks, primary) ||
        primary.alternate != namespace_.blocks - 1) { fail("primary-gpt-header"); return false; }
    const uint32_t headerCrc = crc32(data_.bytes, bytes);
    if (transfer(false, 1, 1) != kIOReturnSuccess || crc32(data_.bytes, bytes) != headerCrc) {
        fail("gpt-read-consistency"); return false;
    }
    if (transfer(false, primary.alternate, 1) != kIOReturnSuccess ||
        !parseGpt(data_.bytes, bytes, primary.alternate, namespace_.blocks, backup) || backup.alternate != 1 ||
        memcmp(primary.guid, backup.guid, sizeof(primary.guid)) || primary.arrayCrc != backup.arrayCrc ||
        primary.arrayBytes != backup.arrayBytes) { fail("backup-gpt-header"); return false; }
    const GptHeader headers[] = {primary, backup};
    for (unsigned index = 0; index < 2; ++index) {
        const GptHeader &header = headers[index];
        uint32_t offset = 0, crc = UINT32_MAX;
        while (offset < header.arrayBytes) {
            const uint32_t remaining = header.arrayBytes - offset;
            const uint32_t chunk = remaining < maxTransfer_ ? remaining : maxTransfer_;
            const uint32_t count = (chunk + bytes - 1) / bytes;
            if (transfer(false, header.arrayLba + offset / bytes, count) != kIOReturnSuccess) {
                fail("read-gpt-partition-array"); return false;
            }
            crc = crcUpdate(crc, data_.bytes, chunk); offset += chunk;
        }
        if (~crc != header.arrayCrc) { fail("gpt-partition-array-crc"); return false; }
    }
    setProperty("GPTReadVerified", kOSBooleanTrue);
    setProperty("ProtectiveMBRCRC32", mbrCrc, 32);
    setProperty("GPTPartitionArrayCRC32", primary.arrayCrc, 32);
    IOLog("IntelRSTNVMe: real disk reads verified MBR-CRC=0x%x GPT-array-CRC=0x%x read-commands=%u\n",
          mbrCrc, primary.arrayCrc, readCommands_);
    return true;
}
bool IntelRSTNVMe::start(IOService *provider) {
    IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci || pci->configRead32(0) != 0x282a8086 || pci->configRead32(0x2c) != 0x13451025) return false;
    if (!IOBlockStorageDevice::start(provider)) return false;
    lock_ = IOLockAlloc();
    if (!lock_ || !pci->open(this)) return false;
    pci_ = pci;
    setProperty("StorageVersion", "0.1.0");
    setProperty("StorageResult", "initializing");
    setProperty(kIOBlockStorageDeviceTypeKey, kIOBlockStorageDeviceTypeGeneric);
    writesAllowed_ = getProperty("RSTAllowWrites") == kOSBooleanTrue;
    // Remapped devices need verified requester aliases under an active IOMMU.
    // The current EFI already uses DisableIoMapper; do not invent an alias.
    if (IOMapper::gSystem != nullptr || !(pci_->configRead16(kIOPCIConfigCommand) & 2)) {
        IOLog("IntelRSTNVMe: unsupported active IOMapper or disabled memory decode\n");
        stop(provider); return false;
    }
    IODeviceMemory *memory = pci_->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress5);
    if (!memory || memory->getLength() < rst::MinBarBytes) { stop(provider); return false; }
    mapping_ = pci_->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress5, kIOMapInhibitCache);
    if (!mapping_ || !mapping_->getVirtualAddress()) { stop(provider); return false; }
    registers_ = reinterpret_cast<volatile uint8_t *>(mapping_->getVirtualAddress());
    RegisterContext context {registers_, mapping_->getLength()};
    const rst::Snapshot snapshot = rst::inspect(context.length, inspectRead, &context);
    if (snapshot.status != rst::Status::Detected || snapshot.detectedCount != 1) { stop(provider); return false; }
    unsigned slot = 0;
    for (; slot < rst::SlotCount; ++slot) if (snapshot.slots[slot].status == rst::SlotStatus::Detected) break;
    const uint64_t cap = snapshot.slots[slot].capability;
    window_ = snapshot.slots[slot].windowOffset;
    stride_ = 4U << ((cap >> 32) & 15);
    const uint32_t maximumDepth = uint32_t(cap & 0xffff) + 1;
    depth_ = uint16_t(maximumDepth < QueueDepth ? maximumDepth : QueueDepth);
    const uint32_t timeout = uint32_t((cap >> 24) & 255) * 500;
    readyTimeout_ = timeout ? timeout : 500;
    if (!(cap & (1ULL << 37)) || ((cap >> 48) & 15) || depth_ < 2 ||
        !rst::inRange(context.length, window_, rst::WindowBytes) || 0x1000 + 3 * stride_ + 4 > rst::WindowBytes) {
        stop(provider); return false;
    }
    if (!allocate(admin_.sq, PageBytes) || !allocate(admin_.cq, PageBytes) ||
        !allocate(io_.sq, PageBytes) || !allocate(io_.cq, PageBytes) ||
        !allocate(data_, TransferBytes) || !allocate(prp_, PageBytes)) { stop(provider); return false; }
    pci_->setBusMasterEnable(true);
    IOLog("IntelRSTNVMe: starting block storage slot=%u BAR5=0x%llx window=0x%llx mapper=none writes=%u\n",
          slot, memory->getPhysicalAddress(), window_, writesAllowed_);
    if (!initializeController() || !identify() || !verifyGpt()) { stop(provider); return false; }
    ready_ = true;
    setProperty("IOMaximumByteCountRead", maxTransfer_, 64);
    setProperty("IOMaximumByteCountWrite", maxTransfer_, 64);
    setProperty("Medium Type", "Solid State");
    OSDictionary *features = OSDictionary::withCapacity(2);
    if (features) {
        features->setObject(kIOStorageFeatureForceUnitAccess, kOSBooleanTrue);
        features->setObject(kIOStorageFeatureBarrier, kOSBooleanTrue);
        setProperty(kIOStorageFeaturesKey, features); features->release();
    }
    PMinit(); powerInitialized_ = true; provider->joinPMtree(this);
    IOPMPowerState states[2] {};
    states[0].version = 1; states[1].version = 1;
    states[1].capabilityFlags = kIOPMPowerOn | kIOPMDeviceUsable;
    states[1].outputPowerCharacter = kIOPMPowerOn; states[1].inputPowerRequirement = kIOPMPowerOn;
    registerPowerDriver(this, states, 2); changePowerStateTo(1);
    setProperty("StorageResult", "namespace-verified-block-device-published");
    IOLog("IntelRSTNVMe: publishing IOBlockStorageDevice model=%s namespace=%u capacity=%llu writable=%u\n",
          model_, nsid_, namespace_.blocks * namespace_.blockBytes, writesAllowed_ && !namespace_.writeProtected);
    registerService();
    return true;
}
IOReturn IntelRSTNVMe::flush() {
    if (!ready_ || failed_) return kIOReturnNotReady;
    Command command {}; command.words[0] = uint32_t(Opcode::Flush); command.words[1] = nsid_;
    return submit(io_, command);
}
void IntelRSTNVMe::quiesce() {
    if (ready_ && !failed_ && writesAllowed_ && flush() != kIOReturnSuccess) IOLog("IntelRSTNVMe: flush failed during quiesce\n");
    ready_ = false;
    if (controllerTouched_ && !disableController()) IOLog("IntelRSTNVMe: controller could not stop DMA\n");
}
void IntelRSTNVMe::systemWillShutdown(IOOptionBits specifier) {
    if (lock_) { IOLockLock(lock_); quiesce(); IOLockUnlock(lock_); }
    IOBlockStorageDevice::systemWillShutdown(specifier);
}
IOReturn IntelRSTNVMe::setPowerState(unsigned long ordinal, IOService *) {
    if (!lock_) return IOPMAckImplied;
    IOLockLock(lock_);
    if (!ordinal) quiesce();
    else if (!ready_ && !failed_) {
        if (initializeController() && identify() && verifyGpt()) ready_ = true;
    }
    IOLockUnlock(lock_);
    if (ordinal) messageClients(kIOMessageMediaStateHasChanged);
    return IOPMAckImplied;
}
void IntelRSTNVMe::stop(IOService *provider) {
    if (powerInitialized_) { PMstop(); powerInitialized_ = false; }
    if (lock_) { IOLockLock(lock_); quiesce(); IOLockUnlock(lock_); }
    releaseBuffer(admin_.sq); releaseBuffer(admin_.cq); releaseBuffer(io_.sq); releaseBuffer(io_.cq);
    releaseBuffer(data_); releaseBuffer(prp_);
    if (mapping_) { mapping_->release(); mapping_ = nullptr; registers_ = nullptr; }
    if (pci_) { pci_->close(this); pci_ = nullptr; }
    IOBlockStorageDevice::stop(provider);
}
void IntelRSTNVMe::free() {
    if (lock_) { IOLockFree(lock_); lock_ = nullptr; }
    IOBlockStorageDevice::free();
}
IOReturn IntelRSTNVMe::doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 nblks,
                                      IOStorageAttributes *attributes, IOStorageCompletion *completion) {
    if (!buffer || !completion || !completion->action || !namespace_.blockBytes ||
        !validRange(block, nblks, namespace_.blocks) || nblks > UINT64_MAX / namespace_.blockBytes ||
        buffer->getLength() < nblks * namespace_.blockBytes) return kIOReturnBadArgument;
    const IODirection direction = buffer->getDirection();
    if (direction != kIODirectionIn && direction != kIODirectionOut) return kIOReturnBadArgument;
    const bool write = direction == kIODirectionOut;
    const bool fua = attributes && (attributes->options & kIOStorageOptionForceUnitAccess);
    UInt64 completed = 0;
    IOReturn result = kIOReturnSuccess;
    IOLockLock(lock_);
    if (!ready_ || failed_) result = kIOReturnNotReady;
    else if (write && (!writesAllowed_ || namespace_.writeProtected)) result = kIOReturnNotWritable;
    while (result == kIOReturnSuccess && completed < nblks) {
        const UInt64 remaining = nblks - completed;
        const uint32_t maximum = maxTransfer_ / namespace_.blockBytes;
        const uint32_t count = uint32_t(remaining < maximum ? remaining : maximum);
        const uint32_t bytes = count * namespace_.blockBytes;
        const UInt64 offset = completed * namespace_.blockBytes;
        if (write && buffer->readBytes(offset, data_.bytes, bytes) != bytes) { result = kIOReturnUnderrun; break; }
        result = transfer(write, block + completed, count, fua);
        if (result != kIOReturnSuccess) break;
        if (!write && buffer->writeBytes(offset, data_.bytes, bytes) != bytes) { result = kIOReturnUnderrun; break; }
        completed += count;
    }
    IOLockUnlock(lock_);
    completion->action(completion->target, completion->parameter, result, completed * namespace_.blockBytes);
    return kIOReturnSuccess;
}
IOReturn IntelRSTNVMe::doSynchronize(UInt64 block, UInt64 nblks, IOStorageSynchronizeOptions options) {
    if ((options & kIOStorageSynchronizeOptionReserved) || (nblks && !validRange(block, nblks, namespace_.blocks))) return kIOReturnBadArgument;
    IOLockLock(lock_); const IOReturn result = flush(); IOLockUnlock(lock_); return result;
}
IOReturn IntelRSTNVMe::reportBlockSize(UInt64 *value) {
    if (!value) return kIOReturnBadArgument; *value = namespace_.blockBytes; return kIOReturnSuccess;
}
IOReturn IntelRSTNVMe::reportMaxValidBlock(UInt64 *value) {
    if (!value || !namespace_.blocks) return kIOReturnBadArgument; *value = namespace_.blocks - 1; return kIOReturnSuccess;
}
IOReturn IntelRSTNVMe::reportMediaState(bool *present, bool *changed) {
    if (!present) return kIOReturnBadArgument;
    IOLockLock(lock_); *present = ready_ && !failed_;
    if (changed) *changed = mediaReported_ != *present;
    mediaReported_ = *present; IOLockUnlock(lock_); return kIOReturnSuccess;
}
IOReturn IntelRSTNVMe::reportEjectability(bool *value) {
    if (!value) return kIOReturnBadArgument; *value = false; return kIOReturnSuccess;
}
IOReturn IntelRSTNVMe::reportRemovability(bool *value) {
    if (!value) return kIOReturnBadArgument; *value = false; return kIOReturnSuccess;
}
IOReturn IntelRSTNVMe::reportWriteProtection(bool *value) {
    if (!value) return kIOReturnBadArgument; *value = !writesAllowed_ || namespace_.writeProtected; return kIOReturnSuccess;
}
