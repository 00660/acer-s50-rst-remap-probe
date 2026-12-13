// SPDX-License-Identifier: GPL-2.0-only
#include "../src/RemapRegisters.hpp"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <vector>

struct Fixture {
    std::map<uint64_t, uint32_t> registers;
    std::vector<uint64_t> reads;
    uint64_t failAt = UINT64_MAX;
    static bool read(void *opaque, uint64_t offset, uint32_t *value) {
        auto &self = *static_cast<Fixture *>(opaque);
        self.reads.push_back(offset);
        if (offset == self.failAt) return false;
        const auto found = self.registers.find(offset);
        *value = found == self.registers.end() ? 0 : found->second;
        return true;
    }
    Fixture() { registers[rst::VendorCapability] = 1; }
    void nvme(uint32_t index) {
        registers[rst::RemapCapability] |= 1U << index;
        registers[rst::DeviceClassBase + index * rst::DeviceClassStride] = rst::NvmeClass;
        const uint64_t base = rst::WindowBytes + index * rst::WindowBytes;
        registers[base] = 1023;
        registers[base + 4] = 0x20;
        registers[base + 8] = 0x10400;
        registers[base + 0x14] = 0x460001;
        registers[base + 0x1c] = 1;
    }
    rst::Snapshot inspect(uint64_t bytes = rst::MinBarBytes) {
        return rst::inspect(bytes, read, this);
    }
};
static unsigned checks = 0;
static void check(bool valid, const char *name) {
    if (!valid) { std::fprintf(stderr, "FAIL: %s\n", name); std::exit(1); }
    ++checks;
}
int main() {
    {
        Fixture f;
        check(f.inspect(rst::MinBarBytes - 1).status == rst::Status::BarTooSmall, "short BAR");
        check(f.reads.empty(), "short BAR never read");
    }
    {
        Fixture f;
        f.registers[rst::VendorCapability] = 0;
        check(f.inspect().status == rst::Status::RemappingOff, "NRMBE off");
        check(f.reads.size() == 1, "off: no window reads");
        f.registers[rst::VendorCapability] = UINT32_MAX;
        check(f.inspect().status == rst::Status::InvalidRegister, "VSCAP all ones");
    }
    {
        Fixture f;
        check(f.inspect().status == rst::Status::NoPopulatedSlot, "empty bitmap");
        f.registers[rst::RemapCapability] = 8;
        check(f.inspect().status == rst::Status::NoPopulatedSlot, "unsupported bitmap bits");
        f.registers[rst::RemapCapability] = UINT32_MAX;
        f.registers[rst::RemapCapability + 4] = UINT32_MAX;
        check(f.inspect().status == rst::Status::InvalidRegister, "bitmap all ones");
    }
    {
        Fixture f;
        f.failAt = rst::VendorCapability;
        check(f.inspect().status == rst::Status::ReadFailed, "VSCAP read failure");
        f.failAt = rst::RemapCapability + 4;
        check(f.inspect().status == rst::Status::ReadFailed, "bitmap high read failure");
    }
    for (uint32_t index = 0; index < rst::SlotCount; ++index) {
        Fixture f;
        f.nvme(index);
        const auto snapshot = f.inspect();
        check(snapshot.status == rst::Status::Detected && snapshot.detectedCount == 1, "each slot detected");
        check(snapshot.slots[index].windowOffset == 0x4000ULL * (index + 1), "slot address");
        check(snapshot.slots[index].capability == 0x20000003ffULL, "CAP little endian");
        for (uint64_t offset : f.reads)
            check(rst::inRange(rst::MinBarBytes, offset, 4), "read stays within BAR");
    }
    {
        Fixture f;
        for (uint32_t index = 0; index < rst::SlotCount; ++index) f.nvme(index);
        check(f.inspect().detectedCount == 3, "three slots");
        f.registers[rst::DeviceClassBase] = 0x010601;
        check(f.inspect().detectedCount == 2, "skip SATA class");
        f.registers[rst::DeviceClassBase] = UINT32_MAX;
        check(f.inspect().slots[0].status == rst::SlotStatus::WrongClass, "DCC all ones");
        f.registers[rst::DeviceClassBase] = rst::NvmeClass | 0x80000000;
        check(f.inspect().slots[0].status == rst::SlotStatus::WrongClass, "DCC wrong type");
    }
    {
        Fixture f;
        f.nvme(0);
        f.failAt = rst::WindowBytes + 8;
        check(f.inspect().slots[0].status == rst::SlotStatus::ReadFailed, "NVMe read failure");
        f.failAt = UINT64_MAX;
        f.registers[rst::WindowBytes + 8] = UINT32_MAX;
        check(f.inspect().slots[0].status == rst::SlotStatus::InvalidNvmeRegisters, "VS all ones");
        f.registers[rst::WindowBytes + 8] = 0;
        check(f.inspect().detectedCount == 0, "VS zero");
        f.registers[rst::WindowBytes + 8] = 0x10400;
        f.registers[rst::WindowBytes] = UINT32_MAX;
        f.registers[rst::WindowBytes + 4] = UINT32_MAX;
        check(f.inspect().detectedCount == 0, "CAP all ones");
        f.registers[rst::WindowBytes] = 0;
        f.registers[rst::WindowBytes + 4] = 0;
        check(f.inspect().detectedCount == 0, "CAP zero");
    }
    check(rst::inRange(64, 60, 4), "range exact end");
    check(!rst::inRange(64, 61, 4), "range crosses end");
    check(!rst::inRange(64, UINT64_MAX, 4), "range overflow");
    check(!rst::inRange(UINT64_MAX, UINT64_MAX - 1, 4), "length overflow");
    check(rst::inspect(rst::MinBarBytes, nullptr, nullptr).status == rst::Status::ReadFailed, "null callback");
    std::printf("PASS: %u checks on simulated registers (not hardware validation)\n", checks);
}
