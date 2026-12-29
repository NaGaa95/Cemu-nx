/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

// How LSFG 4 (Lossless Scaling 3.3 and later) puts its shaders together: which images each pass reads and writes, in what
// order and at what size. A renderer creates the images and runs the passes. The shaders are the user's own.
//
// For a shown picture: a pyramid of the picture, features of every level (kept for one more picture), what of the picture
// is an interface that stays in place, and from the coarsest level to the finest three estimates of the motion, each in both
// directions. Every generated picture then takes only one more pass, which bends the two shown pictures towards each other.
namespace lsfg::v4 {

// The shaders' numbers in Lossless.dll. The two of its prepass are replaced by two of our own.
inline constexpr std::uint32_t first_resource = 403, last_resource = 432;
inline constexpr std::uint32_t generate_shader = 404;
inline constexpr std::uint32_t base_shader = 1, reduce_shader = 2;

// What a shader declares. Its samplers come in this order.
struct Interface {
    std::uint32_t shader{};
    bool constants{};
    bool border{};  // linear, transparent black outside
    bool clamp{};   // linear, the edge outside
    std::uint8_t sampled{};
    std::uint8_t storage{};
};

[[nodiscard]] std::span<const Interface> interfaces() noexcept;
[[nodiscard]] const Interface* interface_of(std::uint32_t shader) noexcept;
// The SPIR-V of our own shaders, or nothing for those of the DLL.
[[nodiscard]] std::span<const std::uint32_t> embedded(std::uint32_t shader) noexcept;

struct alignas(16) Constants {
    std::array<std::uint32_t, 2> input_offset{};
    std::uint32_t advanced_color_kind{};
    std::uint32_t hdr_support{};
    float resolution_inverse_scale{1.0F};
    float timestamp{};
    std::array<std::uint32_t, 2> padding_{};
};
static_assert(sizeof(Constants) == 32);

enum class Format : std::uint8_t { rgba8, rg16f, r16f, r8 };

enum class Role : std::uint8_t {
    frame,     // the two shown pictures, at full size
    internal,  // cleared once, then written by the passes
    zero,      // stays cleared: what a slot without an image reads
    sink,      // what a slot without an image writes to
};

struct Image {
    Role role{};
    Format format{};
    std::uint8_t halvings{};  // of the size the motion is looked for at, each rounded up
};

struct Bindings {
    std::vector<std::uint32_t> sampled, storage;
};

struct Pass {
    std::uint32_t shader{};
    std::uint32_t grid{};  // the image it covers, in groups of 1 << shift pixels
    std::uint8_t shift_x{}, shift_y{};
    std::array<Bindings, 2> bindings;  // for when frames[0] and when frames[1] is the current picture
};

struct Network {
    static constexpr std::array<std::uint32_t, 2> frames{0, 1};
    std::vector<Image> images;
    std::vector<Pass> passes;
    // The generating pass reads the previous picture, the current one and these.
    std::vector<std::uint32_t> generate;
};

// The levels for a size of the motion: down to the last one with two pixels on its short side. Performance drops that one.
[[nodiscard]] std::uint32_t levels(std::uint32_t width, std::uint32_t height, bool performance) noexcept;
inline constexpr std::uint32_t max_levels = 10;

// Independent passes have scratch images of their own, so a renderer can run them at the same time.
[[nodiscard]] Network build(std::uint32_t levels);

}
