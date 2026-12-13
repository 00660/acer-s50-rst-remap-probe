// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace rstnvme {
constexpr uint32_t PageBytes = 4096;
constexpr uint32_t TransferBytes = 65536;
constexpr uint16_t QueueDepth = 32;
constexpr uint32_t ControllerConfig = (6U << 16) | (4U << 20) | 1U;
enum class Opcode : uint8_t { Flush = 0, Write = 1, Read = 2 };
struct Command { uint32_t words[16]; };
struct Completion { uint32_t words[4]; };
static_assert(sizeof(Command) == 64, "NVMe SQ entry size");
static_assert(sizeof(Completion) == 16, "NVMe CQ entry size");
enum class CompletionResult { Pending, InvalidIdentity, CommandError, Success };
inline CompletionResult checkCompletion(uint32_t second, uint32_t last,
                                        uint16_t qid, uint16_t cid, uint16_t depth, bool phase) {
    if (bool((last >> 16) & 1) != phase) return CompletionResult::Pending;
    if (uint16_t(last) != cid || uint16_t(second >> 16) != qid || uint16_t(second) >= depth)
        return CompletionResult::InvalidIdentity;
    return (last & 0xfffe0000U) ? CompletionResult::CommandError : CompletionResult::Success;
}
inline void advanceCompletion(uint16_t &head, bool &phase, uint16_t depth) {
    head = uint16_t((head + 1) % depth);
    if (!head) phase = !phase;
}
inline uint16_t load16(const uint8_t *p) { return uint16_t(uint32_t(p[0]) | uint32_t(p[1]) << 8); }
inline uint32_t load32(const uint8_t *p) { return uint32_t(load16(p)) | uint32_t(load16(p + 2)) << 16; }
inline uint64_t load64(const uint8_t *p) { return uint64_t(load32(p)) | uint64_t(load32(p + 4)) << 32; }
inline void set64(Command &cmd, unsigned index, uint64_t value) {
    cmd.words[index] = uint32_t(value);
    cmd.words[index + 1] = uint32_t(value >> 32);
}
inline uint32_t crcUpdate(uint32_t crc, const uint8_t *data, size_t length) {
    for (size_t n = 0; n < length; ++n) {
        crc ^= data[n];
        for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1)));
    }
    return crc;
}
inline uint32_t crc32(const uint8_t *data, size_t length) { return ~crcUpdate(UINT32_MAX, data, length); }
inline bool prepareData(Command &cmd, uint64_t address, uint32_t bytes,
                        uint64_t listAddress, uint64_t *list) {
    if (!bytes || bytes > TransferBytes || !address || (address & (PageBytes - 1)) ||
        address > UINT64_MAX - bytes) return false;
    set64(cmd, 6, address);
    if (bytes <= PageBytes) return true;
    if (bytes <= PageBytes * 2) { set64(cmd, 8, address + PageBytes); return true; }
    if (!list || !listAddress || (listAddress & (PageBytes - 1))) return false;
    const uint32_t pages = (bytes + PageBytes - 1) / PageBytes;
    for (uint32_t page = 1; page < pages; ++page) list[page - 1] = address + uint64_t(page) * PageBytes;
    set64(cmd, 8, listAddress);
    return true;
}
inline bool validRange(uint64_t start, uint64_t count, uint64_t blocks) {
    return count && start < blocks && count <= blocks - start;
}
inline bool makeReadWrite(Command &cmd, Opcode opcode, uint32_t nsid,
                          uint64_t start, uint32_t count, uint32_t blockBytes,
                          uint64_t blocks, uint64_t dataAddress,
                          uint64_t listAddress, uint64_t *list, bool forceUnitAccess) {
    if ((opcode != Opcode::Read && opcode != Opcode::Write) || !nsid ||
        blockBytes < 512 || blockBytes > PageBytes || (blockBytes & (blockBytes - 1)) ||
        !validRange(start, count, blocks) || count > TransferBytes / blockBytes) return false;
    cmd = {};
    cmd.words[0] = uint32_t(opcode);
    cmd.words[1] = nsid;
    set64(cmd, 10, start);
    cmd.words[12] = (count - 1) | (forceUnitAccess ? (1U << 30) : 0);
    return prepareData(cmd, dataAddress, count * blockBytes, listAddress, list);
}
struct Namespace {
    uint64_t blocks;
    uint32_t blockBytes;
    bool writeProtected;
};
inline bool parseNamespace(const uint8_t *identify, Namespace &ns) {
    ns = {};
    const uint64_t size = load64(identify);
    const uint64_t capacity = load64(identify + 8);
    const unsigned format = identify[26] & 15;
    if (!size || !capacity || capacity > size || format > identify[25] ||
        (identify[26] & 0xe0) || (identify[29] & 7)) return false;
    const uint8_t *lbaf = identify + 128 + format * 4;
    const unsigned shift = lbaf[2];
    if (load16(lbaf) || shift < 9 || shift > 12 || size > (UINT64_MAX >> shift)) return false;
    ns.blocks = size;
    ns.blockBytes = 1U << shift;
    ns.writeProtected = (identify[99] & 1) != 0;
    return true;
}
inline void copyText(char *output, size_t capacity, const uint8_t *input, size_t length) {
    if (!capacity) return;
    const size_t count = length < capacity - 1 ? length : capacity - 1;
    size_t n = 0;
    for (; n < count; ++n) output[n] = input[n] >= 32 && input[n] <= 126 ? char(input[n]) : '?';
    while (n && output[n - 1] == ' ') --n;
    output[n] = 0;
}
struct GptHeader {
    uint64_t alternate;
    uint64_t arrayLba;
    uint32_t arrayBytes;
    uint32_t arrayCrc;
    uint8_t guid[16];
};
inline bool parseGpt(const uint8_t *data, uint32_t blockBytes, uint64_t lba,
                     uint64_t blocks, GptHeader &header) {
    const uint8_t magic[] = {'E','F','I',' ','P','A','R','T'};
    for (unsigned n = 0; n < sizeof(magic); ++n) if (data[n] != magic[n]) return false;
    const uint32_t size = load32(data + 12);
    if (blockBytes < 512 || blockBytes > PageBytes || size < 92 || size > blockBytes ||
        load32(data + 8) != 0x10000 || load32(data + 20) || load64(data + 24) != lba) return false;
    uint32_t crc = UINT32_MAX;
    const uint8_t zero[4] = {};
    crc = crcUpdate(crc, data, 16);
    crc = crcUpdate(crc, zero, 4);
    crc = crcUpdate(crc, data + 20, size - 20);
    if (~crc != load32(data + 16)) return false;
    const uint64_t alt = load64(data + 32), first = load64(data + 40), last = load64(data + 48);
    const uint64_t entries = load64(data + 72);
    const uint32_t count = load32(data + 80), entryBytes = load32(data + 84);
    if (!blocks || alt >= blocks || alt == lba || first < 2 || first > last || last >= blocks - 1 ||
        !count || entryBytes < 128 || (entryBytes & 127) || uint64_t(count) * entryBytes > 1024 * 1024) return false;
    const uint32_t arrayBytes = count * entryBytes;
    const uint64_t arrayBlocks = (uint64_t(arrayBytes) + blockBytes - 1) / blockBytes;
    if (entries < 2 || !validRange(entries, arrayBlocks, blocks) ||
        (entries <= lba && lba < entries + arrayBlocks) ||
        (entries <= alt && alt < entries + arrayBlocks) ||
        !(entries + arrayBlocks <= first || entries > last)) return false;
    header.alternate = alt;
    header.arrayLba = entries;
    header.arrayBytes = arrayBytes;
    header.arrayCrc = load32(data + 88);
    for (unsigned n = 0; n < 16; ++n) header.guid[n] = data[56 + n];
    return true;
}
} // namespace rstnvme
