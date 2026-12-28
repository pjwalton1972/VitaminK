// SPDX-License-Identifier: GPL-3.0-or-later
// File formats: zip (a .vpk is one), PARAM.SFO, and SELF/ELF.
#pragma once
#include "common.h"
#include <map>
#include <memory>

Bytes read_file(const std::string& path);
Bytes inflate_bytes(const u8* in, size_t in_size, size_t out_size, bool raw);

class Zip {
public:
    struct Entry { u32 method, csize, usize, header; };
    explicit Zip(Bytes data);
    bool has(const std::string& n) const { return entries_.count(n) != 0; }
    Bytes read(const std::string& n) const;
    const std::map<std::string, Entry>& entries() const { return entries_; }
private:
    Bytes d_;
    std::map<std::string, Entry> entries_;
};

std::map<std::string, std::string> parse_sfo(const Bytes& d); // integers come back as decimal

struct ElfSegment { u32 type, vaddr, memsz, flags, align; Bytes data; };
struct Elf {
    static constexpr u16 EXEC = 0xFE00, RELEXEC = 0xFE04;
    static constexpr u32 LOAD = 1, SCE_RELA = 0x60000000;
    u16 type; u32 entry;
    std::vector<ElfSegment> segments;
};
Elf parse_executable(const Bytes& d); // SELF (not encrypted) or plain ELF
