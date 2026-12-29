/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <cstdint>
#include <span>
#include <vector>

// Lossless Scaling 3.3 no longer has its LSFG 3.1 shaders as SPIR-V, and LSFG 4 never was. Their Direct3D 11 bytecode is
// translated on the console instead, from the user's own Lossless.dll.
namespace lsfg::dxbc {

[[nodiscard]] bool is_dxbc(std::span<const std::uint8_t> code) noexcept;

// A compute shader to SPIR-V, with the bindings of the SPIR-V that Lossless Scaling had: constant buffers from 0, samplers
// from 16, sampled images from 32 and storage images from 48. False if it can't be translated. Never throws.
[[nodiscard]] bool translate(std::span<const std::uint8_t> code, std::vector<std::uint32_t>& spirv) noexcept;

}
