/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "shader_registry.hpp"
#include "nvk_beta1_shaders.hpp"
#include "nvk_mipmap_shaders.hpp"
#include "lsfg-vk-common/helpers/errors.hpp"
#include "lsfg-vk-common/vulkan/shader.hpp"
#include "lsfg-vk-common/vulkan/vulkan.hpp"

#include <lsfg/dxbc.hpp>
#include <lsfg/lsfg4.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

using namespace lsfgvk;
using namespace lsfgvk::backend;

namespace {
    template <size_t N>
    std::vector<uint8_t> shaderBytes(const uint32_t (&words)[N]) {
        const auto* begin = reinterpret_cast<const uint8_t*>(words);
        return {begin, begin + sizeof(words)};
    }

    /// check for the shaders as SPIR-V, which Lossless Scaling had before 3.3
    bool hasSpirv(const std::unordered_map<uint32_t, std::vector<uint8_t>>& resources) {
        const auto it = resources.find(303);
        return it != resources.end() && !lsfg::dxbc::is_dxbc(it->second);
    }
    /// translate a Direct3D 11 shader
    std::vector<uint8_t> translateShader(uint32_t resource,
            const std::unordered_map<uint32_t, std::vector<uint8_t>>& resources) {
        std::vector<uint32_t> words;
        const auto it = resources.find(resource);
        if (it == resources.end())
            throw ls::error("unable to find shader with id: " + std::to_string(resource));
        if (!lsfg::dxbc::translate(it->second, words))
            throw ls::error("unable to translate shader with id: " + std::to_string(resource));

        const auto* begin = reinterpret_cast<const uint8_t*>(words.data());
        return {begin, begin + (words.size() * sizeof(uint32_t))};
    }
    /// get the source code for a shader
    std::vector<uint8_t> getShaderSource(uint32_t id, bool fp16, bool perf,
            const std::unordered_map<uint32_t, std::vector<uint8_t>>& resources) {
        const size_t BASE_OFFSET = 49;
        const size_t OFFSET_PERF = 23;
        const size_t OFFSET_FP32 = 49;

        const uint32_t source = id + (perf ? OFFSET_PERF : 0);
        if (!hasSpirv(resources))
            return translateShader(source, resources);

        auto it = resources.find(BASE_OFFSET + source +
            (fp16 ? 0 : OFFSET_FP32));
        if (it == resources.end())
            throw ls::error("unable to find shader with id: " + std::to_string(id));

        return it->second;
    }
    /// patch the generate shader
    void patchGenerateShader(std::vector<uint8_t>& data, bool hdr) {
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunknown-warning-option"
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage-in-container"
#endif
        auto* _ptr = data.data();
        const std::span<uint32_t> words(
            reinterpret_cast<uint32_t*>(_ptr),
            data.size() / sizeof(uint32_t)
        );
#ifdef __clang__
#pragma clang diagnostic pop
#endif

        const uint16_t SpvOpCapability = 17;
        const uint16_t SpvOpTypeImage = 25;
        const uint32_t SpvCapabilityStorageImageWriteWithoutFormat = 56;
        const uint32_t SpvCapabilityShader = 1;
        const uint32_t SpvImageFormatRgba16f = 2;
        const uint32_t SpvImageFormatRgba8 = 4;

        for (size_t i = 5; i < words.size();) {
            const uint32_t& word = words[i]; // NOLINT ([]-usage)
            const uint16_t wc = (word >> 16);
            const uint16_t op = word & 0xFFFF;

            // remove write without format capability
            if (op == SpvOpCapability && wc >= 2) {
                uint32_t& cap = words[i + 1]; // NOLINT ([]-usage)
                if (cap == SpvCapabilityStorageImageWriteWithoutFormat)
                    cap = SpvCapabilityShader;
            }

            // patch format in image instructions
            if (op == SpvOpTypeImage && wc >= 9) {
                const uint32_t sampled = words[i + 7]; // NOLINT ([]-usage)
                if (sampled == 2)
                    words[i + 8] = // NOLINT ([]-usage)
                        hdr ? SpvImageFormatRgba16f : SpvImageFormatRgba8;
            }

            i += wc ? wc : 1;
        }
    }
}

ShaderRegistry backend::buildShaderRegistry(const vk::Vulkan& vk, bool fp16,
        const std::unordered_map<uint32_t, std::vector<uint8_t>>& resources) {
    const std::vector<uint8_t> mipmaps_data = shaderBytes(
        embedded::kNvkMipmapLumaSpv);
    const std::vector<uint8_t> mipmap_downsample_data = shaderBytes(
        embedded::kNvkMipmapDownsampleSpv);
    const std::vector<uint8_t> beta1_finalize_performance_data = shaderBytes(
        embedded::kNvkBeta1FinalizePerformanceSpv);
    const std::vector<uint8_t> beta1_finalize_quality_data = shaderBytes(
        embedded::kNvkBeta1FinalizeQualitySpv);

    // patch the generate shader
    std::vector<uint8_t> generate_data = getShaderSource(256, fp16, false, resources);
    std::vector<uint8_t> generate_data_hdr = generate_data;
    patchGenerateShader(generate_data, false);
    patchGenerateShader(generate_data_hdr, true);

    // load all other shaders
#define SHADER(id, p1, p2, p3, p4) \
    vk::Shader(vk, getShaderSource(id, fp16, PERF, resources), \
        p1, p2, p3, p4)

    return {
#define PERF false
        .mipmaps = vk::Shader(vk, mipmaps_data, 1, 1, 1, 1),
        .mipmap_downsample = vk::Shader(
            vk, mipmap_downsample_data, 1, 1, 0, 1),
        .generate = vk::Shader(vk, generate_data, 5, 1, 1, 2),
        .generate_hdr = vk::Shader(vk, generate_data_hdr, 5, 1, 1, 2),
        .quality = {
            .alpha = {
                SHADER(267, 1, 2, 0, 1),
                SHADER(268, 2, 2, 0, 1),
                SHADER(269, 2, 4, 0, 1),
                SHADER(270, 4, 4, 0, 1)
            },
            .beta = {
                SHADER(275, 12, 2, 0, 1),
                SHADER(276, 2, 2, 0, 1),
                SHADER(277, 2, 2, 0, 1),
                SHADER(278, 2, 2, 0, 1),
                vk::Shader(vk, beta1_finalize_quality_data, 2, 1, 1, 1)
            },
            .gamma = {
                SHADER(257, 9, 3, 1, 2),
                SHADER(259, 3, 4, 0, 1),
                SHADER(260, 4, 4, 0, 1),
                SHADER(261, 4, 4, 0, 1),
                SHADER(262, 6, 1, 1, 2)
            },
            .delta = {
                SHADER(257, 9, 3, 1, 2),
                SHADER(263, 3, 4, 0, 1),
                SHADER(264, 4, 4, 0, 1),
                SHADER(265, 4, 4, 0, 1),
                SHADER(266, 6, 1, 1, 2),
                SHADER(258, 10, 2, 1, 2),
                SHADER(271, 2, 2, 0, 1),
                SHADER(272, 2, 2, 0, 1),
                SHADER(273, 2, 2, 0, 1),
                SHADER(274, 3, 1, 1, 2)
            }
        },
#undef PERF
#define PERF true
        .performance = {
            .alpha = {
                SHADER(267, 1, 1, 0, 1),
                SHADER(268, 1, 1, 0, 1),
                SHADER(269, 1, 2, 0, 1),
                SHADER(270, 2, 2, 0, 1)
            },
            .beta = {
                SHADER(275, 6, 2, 0, 1),
                SHADER(276, 2, 2, 0, 1),
                SHADER(277, 2, 2, 0, 1),
                SHADER(278, 2, 2, 0, 1),
                vk::Shader(vk, beta1_finalize_performance_data, 2, 1, 1, 1)
            },
            .gamma = {
                SHADER(257, 5, 3, 1, 2),
                SHADER(259, 3, 2, 0, 1),
                SHADER(260, 2, 2, 0, 1),
                SHADER(261, 2, 2, 0, 1),
                SHADER(262, 4, 1, 1, 2)
            },
            .delta = {
                SHADER(257, 5, 3, 1, 2),
                SHADER(263, 3, 2, 0, 1),
                SHADER(264, 2, 2, 0, 1),
                SHADER(265, 2, 2, 0, 1),
                SHADER(266, 4, 1, 1, 2),
                SHADER(258, 6, 1, 1, 2),
                SHADER(271, 1, 1, 0, 1),
                SHADER(272, 1, 1, 0, 1),
                SHADER(273, 1, 1, 0, 1),
                SHADER(274, 2, 1, 1, 2)
            }
        },
#undef PERF
        .is_fp16 = fp16 && hasSpirv(resources)
    };

#undef SHADER
}

bool backend::hasLsfg4(const std::unordered_map<uint32_t, std::vector<uint8_t>>& resources) {
    for (uint32_t id = lsfg::v4::first_resource; id <= lsfg::v4::last_resource; ++id) {
        const auto it = resources.find(id);
        if (it == resources.end() || !lsfg::dxbc::is_dxbc(it->second))
            return false;
    }
    return true;
}

Lsfg4Shaders backend::buildLsfg4Shaders(const vk::Vulkan& vk,
        const std::unordered_map<uint32_t, std::vector<uint8_t>>& resources) {
    Lsfg4Shaders shaders;
    for (const auto& interface : lsfg::v4::interfaces()) {
        const auto own = std::as_bytes(lsfg::v4::embedded(interface.shader));
        const auto* begin = reinterpret_cast<const uint8_t*>(own.data());
        shaders.passes.emplace(interface.shader, vk::Shader(vk,
            own.empty() ? translateShader(interface.shader, resources)
                : std::vector<uint8_t>(begin, begin + own.size()),
            interface.sampled, interface.storage, interface.constants ? 1 : 0,
            (interface.border ? 1 : 0) + (interface.clamp ? 1 : 0)));
    }
    return shaders;
}
