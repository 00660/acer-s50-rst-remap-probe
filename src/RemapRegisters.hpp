// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdint.h>

namespace rst {
constexpr uint64_t MinBarBytes = 512 * 1024;
constexpr uint32_t VendorCapability = 0xa4;
constexpr uint32_t RemapCapability = 0x800;
constexpr uint32_t DeviceClassBase = 0x880;
constexpr uint32_t DeviceClassStride = 0x80;
constexpr uint32_t WindowBytes = 0x4000;
constexpr uint32_t SlotCount = 3;
constexpr uint32_t NvmeClass = 0x010802;
enum class Status {
    BarTooSmall, ReadFailed, InvalidRegister, RemappingOff,
    NoPopulatedSlot, NoUsableNvme, Detected
};
enum class SlotStatus {
    Empty, ReadFailed, WrongClass, WindowOutOfBounds,
    InvalidNvmeRegisters, Detected
};
using Read32 = bool (*)(void *, uint64_t, uint32_t *);
struct Slot {
    SlotStatus status;
    uint32_t deviceClass;
    uint64_t windowOffset;
    uint64_t capability;
    uint32_t version;
    uint32_t configuration;
    uint32_t controllerStatus;
};
struct Snapshot {
    Status status;
    uint32_t vendorCapability;
    uint64_t remapCapability;
    uint32_t detectedCount;
    Slot slots[SlotCount];
};
inline bool inRange(uint64_t length, uint64_t offset, uint64_t count) {
    return offset <= length && count <= length - offset;
}
inline bool read64(Read32 read, void *context, uint64_t offset, uint64_t *value) {
    uint32_t low = 0, high = 0;
    if (!read(context, offset, &low) || !read(context, offset + 4, &high)) return false;
    *value = static_cast<uint64_t>(high) << 32 | low;
    return true;
}
inline Snapshot inspect(uint64_t length, Read32 read, void *context) {
    Snapshot result{};
    result.status = Status::BarTooSmall;
    if (length < MinBarBytes) return result;
    result.status = Status::ReadFailed;
    if (!read || !read(context, VendorCapability, &result.vendorCapability)) return result;
    if (result.vendorCapability == UINT32_MAX) {
        result.status = Status::InvalidRegister;
        return result;
    }
    if (!(result.vendorCapability & 1)) {
        result.status = Status::RemappingOff;
        return result;
    }
    if (!read64(read, context, RemapCapability, &result.remapCapability)) return result;
    if (result.remapCapability == UINT64_MAX) {
        result.status = Status::InvalidRegister;
        return result;
    }
    if (!(result.remapCapability & 7)) {
        result.status = Status::NoPopulatedSlot;
        return result;
    }
    for (uint32_t index = 0; index < SlotCount; ++index) {
        Slot &slot = result.slots[index];
        if (!(result.remapCapability & (1U << index))) continue;
        slot.status = SlotStatus::ReadFailed;
        if (!read(context, DeviceClassBase + index * DeviceClassStride, &slot.deviceClass)) continue;
        // Exact class comparison follows the upstream Linux AHCI detector.
        if (slot.deviceClass != NvmeClass) {
            slot.status = SlotStatus::WrongClass;
            continue;
        }
        slot.windowOffset = WindowBytes + index * WindowBytes;
        if (!inRange(length, slot.windowOffset, WindowBytes)) {
            slot.status = SlotStatus::WindowOutOfBounds;
            continue;
        }
        const uint64_t offset = slot.windowOffset;
        if (!read64(read, context, offset, &slot.capability) ||
            !read(context, offset + 8, &slot.version) ||
            !read(context, offset + 0x14, &slot.configuration) ||
            !read(context, offset + 0x1c, &slot.controllerStatus)) continue;
        // Record CC/CSTS without changing controller enable or queue state.
        if (!slot.capability || slot.capability == UINT64_MAX ||
            slot.version < 0x10000 || slot.version == UINT32_MAX ||
            slot.configuration == UINT32_MAX || slot.controllerStatus == UINT32_MAX) {
            slot.status = SlotStatus::InvalidNvmeRegisters;
            continue;
        }
        slot.status = SlotStatus::Detected;
        ++result.detectedCount;
    }
    result.status = result.detectedCount ? Status::Detected : Status::NoUsableNvme;
    return result;
}
inline const char *statusName(Status status) {
    switch (status) {
    case Status::BarTooSmall: return "bar-too-small";
    case Status::ReadFailed: return "register-read-failed";
    case Status::InvalidRegister: return "register-all-ones";
    case Status::RemappingOff: return "remapping-disabled";
    case Status::NoPopulatedSlot: return "no-populated-slot";
    case Status::NoUsableNvme: return "no-usable-nvme-window";
    case Status::Detected: return "nvme-register-window-detected";
    }
    return "unknown";
}
inline const char *slotStatusName(SlotStatus status) {
    switch (status) {
    case SlotStatus::Empty: return "empty";
    case SlotStatus::ReadFailed: return "read-failed";
    case SlotStatus::WrongClass: return "not-standard-nvme-class";
    case SlotStatus::WindowOutOfBounds: return "window-out-of-bounds";
    case SlotStatus::InvalidNvmeRegisters: return "invalid-nvme-registers";
    case SlotStatus::Detected: return "registers-detected-not-a-disk";
    }
    return "unknown";
}
} // namespace rst
