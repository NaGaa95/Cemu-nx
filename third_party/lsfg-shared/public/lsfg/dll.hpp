/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>

namespace lsfg {

// Whether the Lossless.dll at path has shaders in half precision. Those are SPIR-V ones, resources 303 and up, which
// Lossless Scaling 3.3 and later no longer have: every shader is in full precision there, whatever is asked for.
[[nodiscard]] inline bool dll_has_half_precision(const char* path) {
    const std::unique_ptr<std::FILE, int (*)(std::FILE*)> file(std::fopen(path, "rb"), &std::fclose);
    std::array<std::uint8_t, 4096> head{};
    if (!file || std::fread(head.data(), 1, head.size(), file.get()) != head.size())
        return false;

    const auto head32 = [&head](std::size_t at) {
        std::uint32_t value = 0;
        if (at <= head.size() - sizeof(value))
            std::memcpy(&value, head.data() + at, sizeof(value));
        return value;
    };
    const auto read = [&file](std::uint32_t at, void* out, std::size_t size) {
        return std::fseek(file.get(), static_cast<long>(at), SEEK_SET) == 0 && std::fread(out, 1, size, file.get()) == size;
    };

    const std::size_t pe = head32(0x3c), optional = pe + 24, sections = optional + (head32(pe + 20) & 0xffff);
    // Where an address of the loaded DLL is in the file.
    const auto offset = [&](std::uint32_t address) -> std::uint32_t {
        for (std::size_t i = 0; i < (head32(pe + 6) & 0xffff); ++i) {
            const std::size_t section = sections + 40 * i;
            const std::uint32_t start = head32(section + 12);
            if (address >= start && address - start < head32(section + 16))
                return address - start + head32(section + 20);
        }
        return 0;
    };
    const std::uint32_t root = offset(head32(optional + ((head32(optional) & 0xffff) == 0x20b ? 128 : 112)));
    if (!root)
        return false;

    // What the entry with this number leads to in a resource directory, or the first entry for 0.
    const auto find = [&](std::uint32_t directory, std::uint32_t number) -> std::uint32_t {
        std::uint16_t counts[2];
        if (!read(root + directory + 12, counts, sizeof(counts)))
            return 0;
        for (unsigned left = counts[0] + counts[1]; left > 0; --left) {
            std::uint32_t entry[2];
            if (std::fread(entry, 1, sizeof(entry), file.get()) != sizeof(entry))
                return 0;
            if (!number || entry[0] == number)
                return entry[1] & 0x7fffffff;
        }
        return 0;
    };
    const std::uint32_t data = find(0, 10);
    const std::uint32_t shader = data ? find(data, 303) : 0;
    const std::uint32_t language = shader ? find(shader, 0) : 0;
    std::uint32_t address = 0, magic = 0;
    return language && read(root + language, &address, sizeof(address)) && read(offset(address), &magic, sizeof(magic)) &&
           magic == 0x07230203;
}

}
