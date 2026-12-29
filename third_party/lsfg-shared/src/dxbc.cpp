/* SPDX-License-Identifier: GPL-3.0-or-later */

#include <lsfg/dxbc.hpp>

#include <dxbc_modinfo.h>
#include <dxbc_module.h>
#include <dxbc_reader.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <unordered_map>

namespace lsfg::dxbc {
namespace {

constexpr std::size_t header_words = 5;

enum : std::uint32_t {
    op_memory_model = 14,
    op_capability = 17,
    op_type_image = 25,
    op_type_sampler = 26,
    op_type_pointer = 32,
    op_variable = 59,
    op_load = 61,
    op_store = 62,
    op_decorate = 71,
    op_control_barrier = 224,
};

struct Resource {
    std::uint32_t variable{};
    std::uint32_t binding{};
    std::uint32_t base{};
};

// The first binding of the kind of resource that a type is: a uniform block unless it is a sampler or an image.
std::uint32_t binding_base(const std::unordered_map<std::uint32_t, std::uint32_t>& bases, const std::uint32_t type) {
    const auto found = bases.find(type);
    return found == bases.end() ? 0U : found->second;
}

// The translator targets the Vulkan memory model, a device feature nobody turns on for this. None of these shaders needs
// it, so what belongs to it goes: the operands of loads and stores, and the flags of barriers.
bool finish(const std::vector<std::uint32_t>& in, std::vector<std::uint32_t>& out) {
    constexpr std::uint32_t capability_vulkan_memory_model = 5345, memory_model_glsl450 = 1, decoration_binding = 33;
    constexpr std::uint32_t semantics_available = 0x2000, semantics_visible = 0x4000;

    std::unordered_map<std::uint32_t, std::uint32_t> bases, pointers, variables, constants;
    std::vector<Resource> resources;
    std::vector<std::uint32_t> semantics;
    const auto each = [&in](auto&& visit) {
        for (std::size_t offset = header_words; offset < in.size();) {
            const std::uint32_t count = in[offset] >> 16U;
            if (count == 0 || offset + count > in.size()) {
                return false;
            }
            visit(in[offset] & 0xFFFFU, in.data() + offset, count);
            offset += count;
        }
        return true;
    };

    const bool read = in.size() > header_words && each([&](const std::uint32_t op, const std::uint32_t* const word, const std::uint32_t count) {
        if (op == op_type_sampler) {
            bases[word[1]] = 16;
        } else if (op == op_type_image && count >= 9) {
            bases[word[1]] = word[7] == 2 ? 48 : 32;
        } else if (op == op_type_pointer && count >= 4) {
            pointers[word[1]] = word[3];
        } else if (op == op_variable && count >= 4) {
            variables[word[2]] = pointers[word[1]];
        } else if (op == op_decorate && count >= 4 && word[2] == decoration_binding) {
            resources.push_back({.variable = word[1], .binding = word[3]});
        } else if (op == op_control_barrier && count >= 4) {
            semantics.push_back(word[3]);
        }
    });
    if (!read) {
        return false;
    }

    for (Resource& resource : resources) {
        resource.base = binding_base(bases, variables[resource.variable]);
    }
    std::ranges::sort(resources, [](const Resource& left, const Resource& right) {
        return left.base != right.base ? left.base < right.base : left.binding < right.binding;
    });
    std::unordered_map<std::uint32_t, std::uint32_t> bindings;
    std::uint32_t base = 0, next = 0;
    for (const Resource& resource : resources) {
        next = resource.base == base ? next : resource.base;
        base = resource.base;
        if (next >= base + 16U) {
            return false;
        }
        bindings[resource.variable] = next++;
    }

    out.assign(in.begin(), in.begin() + header_words);
    out.reserve(in.size());
    return each([&](const std::uint32_t op, const std::uint32_t* const word, std::uint32_t count) {
        constexpr std::uint32_t op_constant = 43;
        if (op == op_capability && word[1] == capability_vulkan_memory_model) {
            return;
        }
        const std::uint32_t plain = op == op_load ? 4U : op == op_store ? 3U : count;
        count = std::min(count, plain);
        const std::size_t start = out.size();
        out.insert(out.end(), word, word + count);
        out[start] = (count << 16U) | op;
        if (op == op_memory_model) {
            out[start + 2] = memory_model_glsl450;
        } else if (op == op_decorate && count >= 4 && word[2] == decoration_binding) {
            out[start + 3] = bindings[word[1]];
        } else if (op == op_constant && count == 4 && std::ranges::find(semantics, word[2]) != semantics.end()) {
            out[start + 3] &= ~(semantics_available | semantics_visible);
        }
    });
}

}

bool is_dxbc(const std::span<const std::uint8_t> code) noexcept {
    return code.size() > 32 && std::memcmp(code.data(), "DXBC", 4) == 0;
}

bool translate(const std::span<const std::uint8_t> code, std::vector<std::uint32_t>& spirv) noexcept {
    spirv.clear();
    if (!is_dxbc(code)) {
        return false;
    }
    try {
        dxvk::DxbcReader reader(reinterpret_cast<const char*>(code.data()), code.size());
        dxvk::DxbcModule module(reader);
        const dxvk::DxbcModuleInfo info{};
        dxvk::SpirvCodeBuffer translated = module.compile(info, "CS");
        std::vector<std::uint32_t> words(translated.dwords());
        std::memcpy(words.data(), translated.data(), translated.size());
        if (finish(words, spirv)) {
            return true;
        }
    } catch (...) {
    }
    spirv.clear();
    return false;
}

}
