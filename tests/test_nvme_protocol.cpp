// SPDX-License-Identifier: GPL-2.0-only
#include "../storage/NvmeProtocol.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <array>
using namespace rstnvme;
static unsigned checks;
static void check(bool condition, const char *name) {
    ++checks;
    if (!condition) { std::fprintf(stderr, "FAILED: %s\n", name); std::exit(1); }
}
static void store32(uint8_t *p, uint32_t value) { for (unsigned n = 0; n < 4; ++n) p[n] = uint8_t(value >> (n * 8)); }
static void store64(uint8_t *p, uint64_t value) { store32(p, uint32_t(value)); store32(p + 4, uint32_t(value >> 32)); }
static void seal(uint8_t *p) { store32(p + 16, 0); store32(p + 16, crc32(p, load32(p + 12))); }
int main() {
    check(crc32(reinterpret_cast<const uint8_t *>("123456789"), 9) == 0xcbf43926, "standard CRC32");
    Command command {};
    std::array<uint64_t, 512> list {};
    check(prepareData(command, 0x100000, 4096, 0x200000, list.data()) && command.words[8] == 0, "one page PRP1");
    command = {};
    check(prepareData(command, 0x100000, 8192, 0x200000, list.data()) && command.words[8] == 0x101000, "two page PRP2");
    for (uint32_t bytes = 512; bytes <= TransferBytes; bytes += 512) {
        command = {};
        check(prepareData(command, 0x100000, bytes, 0x200000, list.data()), "bounded data command");
        if (bytes > 8192) {
            check(command.words[8] == 0x200000, "PRP list address");
            const uint32_t pages = (bytes + 4095) / 4096;
            for (uint32_t n = 0; n < pages - 1; ++n) check(list[n] == 0x101000 + uint64_t(n) * 4096, "PRP data page");
        }
    }
    check(!prepareData(command, 0x100001, 4096, 0x200000, list.data()), "unaligned PRP rejected");
    check(!prepareData(command, 0x100000, 0, 0x200000, list.data()), "zero transfer rejected");
    check(!prepareData(command, 0x100000, TransferBytes + 1, 0x200000, list.data()), "oversize transfer rejected");
    check(!prepareData(command, 0x100000, 16384, 0x200001, list.data()), "unaligned list rejected");
    check(!prepareData(command, UINT64_MAX - 4095, 8192, 0x200000, list.data()), "physical address overflow rejected");
    check(makeReadWrite(command, Opcode::Read, 1, 0x123456789ULL, 8, 512, 0x1000000000ULL,
                        0x100000, 0x200000, list.data(), false), "64-bit read LBA");
    check(command.words[0] == 2 && command.words[10] == 0x23456789 && command.words[11] == 1 && command.words[12] == 7, "read command encoding");
    check(makeReadWrite(command, Opcode::Write, 1, 1, 128, 512, 1000, 0x100000, 0x200000, list.data(), true), "64KiB write");
    check(command.words[0] == 1 && command.words[12] == ((1U << 30) | 127), "write FUA encoding");
    check(!makeReadWrite(command, Opcode::Write, 1, 999, 2, 512, 1000, 0x100000, 0x200000, list.data(), false), "past-end write rejected");
    check(!validRange(UINT64_MAX - 1, 4, UINT64_MAX), "LBA overflow rejected");
    check(!validRange(1, 0, 100), "zero block count rejected");
    check(validRange(99, 1, 100), "last block accepted");
    check(checkCompletion(1U << 16, (1U << 16) | 7, 1, 7, 32, true) == CompletionResult::Success, "completion success");
    check(checkCompletion(1U << 16, 7, 1, 7, 32, true) == CompletionResult::Pending, "old phase ignored");
    check(checkCompletion(1U << 16, (1U << 16) | 8, 1, 7, 32, true) == CompletionResult::InvalidIdentity, "wrong CID rejected");
    check(checkCompletion(2U << 16, (1U << 16) | 7, 1, 7, 32, true) == CompletionResult::InvalidIdentity, "wrong SQID rejected");
    check(checkCompletion((1U << 16) | 32, (1U << 16) | 7, 1, 7, 32, true) == CompletionResult::InvalidIdentity, "bad SQ head rejected");
    check(checkCompletion(1U << 16, (3U << 16) | 7, 1, 7, 32, true) == CompletionResult::CommandError, "NVMe status not success");
    uint16_t head = 0; bool phase = true;
    for (unsigned n = 1; n <= 65536; ++n) {
        advanceCompletion(head, phase, 32);
        check(head == n % 32 && phase == !(n / 32 & 1), "CQ wrap and phase");
    }
    std::array<uint8_t, 4096> id {};
    store64(id.data(), 100000); store64(id.data() + 8, 100000); id[130] = 9;
    Namespace ns {};
    check(parseNamespace(id.data(), ns) && ns.blocks == 100000 && ns.blockBytes == 512, "512-byte namespace");
    id[130] = 12;
    check(parseNamespace(id.data(), ns) && ns.blockBytes == 4096, "4KiB namespace");
    id[130] = 13; check(!parseNamespace(id.data(), ns), "unsupported block size"); id[130] = 9;
    id[128] = 8; check(!parseNamespace(id.data(), ns), "metadata namespace rejected"); id[128] = 0;
    id[29] = 1; check(!parseNamespace(id.data(), ns), "protection information rejected"); id[29] = 0;
    id[99] = 1; check(parseNamespace(id.data(), ns) && ns.writeProtected, "namespace write protection");
    store64(id.data(), UINT64_MAX); check(!parseNamespace(id.data(), ns), "namespace capacity overflow");
    char text[41] {};
    copyText(text, sizeof(text), reinterpret_cast<const uint8_t *>("HFM512GDJTNG-8310A                       "), 40);
    check(std::strcmp(text, "HFM512GDJTNG-8310A") == 0, "identify model trimmed");
    std::array<uint8_t, 512> gpt {};
    std::memcpy(gpt.data(), "EFI PART", 8); store32(gpt.data() + 8, 0x10000); store32(gpt.data() + 12, 92);
    store64(gpt.data() + 24, 1); store64(gpt.data() + 32, 4095);
    store64(gpt.data() + 40, 34); store64(gpt.data() + 48, 4062);
    store64(gpt.data() + 72, 2); store32(gpt.data() + 80, 128); store32(gpt.data() + 84, 128); seal(gpt.data());
    GptHeader header {};
    check(parseGpt(gpt.data(), 512, 1, 4096, header) && header.arrayBytes == 16384, "valid primary GPT");
    gpt[16] ^= 1; check(!parseGpt(gpt.data(), 512, 1, 4096, header), "GPT CRC mismatch rejected"); seal(gpt.data());
    store64(gpt.data() + 72, 4090); seal(gpt.data()); check(!parseGpt(gpt.data(), 512, 1, 4096, header), "out-of-range GPT array");
    store64(gpt.data() + 72, 40); seal(gpt.data()); check(!parseGpt(gpt.data(), 512, 1, 4096, header), "GPT array inside user data rejected");
    store64(gpt.data() + 72, 2); store32(gpt.data() + 80, UINT32_MAX); seal(gpt.data());
    check(!parseGpt(gpt.data(), 512, 1, 4096, header), "GPT array integer overflow rejected");
    store32(gpt.data() + 80, 128); store64(gpt.data() + 24, 4095); store64(gpt.data() + 32, 1);
    store64(gpt.data() + 72, 4063); seal(gpt.data());
    check(parseGpt(gpt.data(), 512, 4095, 4096, header) && header.alternate == 1, "valid backup GPT");
    std::printf("NVMe protocol checks passed: %u\n", checks);
}
