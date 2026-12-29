/* SPDX-License-Identifier: GPL-3.0-or-later */

#include <lsfg/lsfg4.hpp>

#include "lsfg4_shaders.hpp"

#include <algorithm>
#include <utility>

namespace lsfg::v4 {
namespace {

using Images = std::vector<std::uint32_t>;

constexpr std::array<Interface, 32> table{{
    {base_shader, true, false, true, 1, 1},
    {reduce_shader, false, false, true, 1, 1},
    {403, false, true, true, 4, 2},
    {404, true, true, true, 13, 1},
    {405, false, true, true, 9, 3},
    {406, false, true, false, 3, 4},
    {407, false, true, false, 4, 4},
    {408, false, true, false, 4, 4},
    {409, false, true, false, 4, 4},
    {410, false, true, true, 5, 1},
    {411, false, true, true, 9, 4},
    {412, false, true, false, 4, 4},
    {413, false, true, false, 4, 4},
    {414, false, true, false, 4, 4},
    {415, false, true, true, 5, 1},
    {416, false, true, false, 1, 2},
    {417, false, true, false, 2, 2},
    {418, false, true, false, 4, 2},
    {419, false, true, false, 2, 4},
    {420, false, true, false, 6, 4},
    {421, false, true, false, 4, 4},
    {422, false, true, true, 10, 2},
    {423, false, true, false, 2, 2},
    {424, false, true, false, 2, 2},
    {425, false, true, false, 2, 2},
    {426, false, true, true, 4, 2},
    {427, false, true, false, 4, 2},
    {428, false, true, false, 3, 2},
    {429, false, true, false, 2, 2},
    {430, false, true, false, 2, 2},
    {431, false, true, false, 2, 2},
    {432, false, false, true, 4, 4},
}};

// The finest levels, which get the second estimate of the motion.
constexpr std::uint32_t refined_levels = 3;

Images operator+(Images left, const Images& right) {
    left.insert(left.end(), right.begin(), right.end());
    return left;
}

Images part(const Images& images, const std::size_t first, const std::size_t count) {
    return {images.begin() + static_cast<std::ptrdiff_t>(first), images.begin() + static_cast<std::ptrdiff_t>(first + count)};
}

class Builder {
public:
    explicit Builder(Network& network) : network_(&network) {}

    std::uint32_t image(const Role role, const std::uint32_t halvings, const Format format) {
        network_->images.push_back({.role = role, .format = format, .halvings = static_cast<std::uint8_t>(halvings)});
        return static_cast<std::uint32_t>(network_->images.size() - 1);
    }
    std::uint32_t image(const std::uint32_t halvings, const Format format = Format::rgba8) {
        return image(Role::internal, halvings, format);
    }
    Images images(const std::uint32_t count, const std::uint32_t halvings, const Format format = Format::rgba8) {
        Images made;
        for (std::uint32_t index = 0; index < count; ++index) {
            made.push_back(image(halvings, format));
        }
        return made;
    }

    // It covers its first output.
    void pass(const std::uint32_t shader, const std::uint8_t shift_x, const std::uint8_t shift_y, Bindings even, Bindings odd) {
        const std::uint32_t grid = even.storage.front();
        network_->passes.push_back({.shader = shader, .grid = grid, .shift_x = shift_x, .shift_y = shift_y, .bindings = {std::move(even), std::move(odd)}});
    }
    void pass(const std::uint32_t shader, const std::uint8_t shift_x, const std::uint8_t shift_y, const Images& sampled, const Images& storage) {
        pass(shader, shift_x, shift_y, Bindings{sampled, storage}, Bindings{sampled, storage});
    }

private:
    Network* network_;
};

}

std::span<const Interface> interfaces() noexcept {
    return table;
}

const Interface* interface_of(const std::uint32_t shader) noexcept {
    const auto found = std::ranges::find(table, shader, &Interface::shader);
    return found == table.end() ? nullptr : &*found;
}

std::span<const std::uint32_t> embedded(const std::uint32_t shader) noexcept {
    if (shader == base_shader) {
        return spirv::kLsfg4BaseSpv;
    }
    if (shader == reduce_shader) {
        return spirv::kLsfg4ReduceSpv;
    }
    return {};
}

std::uint32_t levels(const std::uint32_t width, const std::uint32_t height, const bool performance) noexcept {
    const std::uint64_t shorter = std::min(width, height);
    std::uint32_t count = max_levels;
    while (count > 1 && ((shorter + (1ULL << (count + 1U)) - 1U) >> (count + 1U)) < 2) {
        --count;
    }
    return performance && count > 2 ? count - 1U : count;
}

Network build(const std::uint32_t requested) {
    const std::uint32_t levels = std::clamp(requested, 1U, max_levels);
    Network network;
    Builder add(network);

    network.images.push_back({.role = Role::frame});
    network.images.push_back({.role = Role::frame});
    const std::uint32_t zero = add.image(Role::zero, 2, Format::rgba8);
    const std::array<std::uint32_t, 2> sinks{add.image(Role::sink, 2, Format::rgba8), add.image(Role::sink, 2, Format::rgba8)};

    // The pyramid.
    Images pyramid;
    for (std::uint32_t level = 0; level < levels; ++level) {
        pyramid.push_back(add.image(level));
        if (level == 0) {
            add.pass(base_shader, 3, 3, Bindings{{Network::frames[0]}, {pyramid[0]}}, Bindings{{Network::frames[1]}, {pyramid[0]}});
        } else {
            add.pass(reduce_shader, 3, 3, {pyramid[level - 1U]}, {pyramid[level]});
        }
    }

    // The features of the two pictures. Those half way through the finest level also tell the interface apart.
    std::array<std::vector<Images>, 2> features;
    std::array<Images, 2> finest;
    for (std::uint32_t parity = 0; parity < 2; ++parity) {
        for (std::uint32_t level = 0; level < levels; ++level) {
            features[parity].push_back(add.images(4, level + 2U));
        }
        finest[parity] = add.images(2, 1);
    }
    for (std::uint32_t level = levels; level-- > 0;) {
        const Images half = add.images(4, level + 1U), quarter = add.images(8, level + 2U);
        const Images shared = level == 0 ? Images{} : add.images(2, level + 1U);
        const std::array<Images, 2> middle{level == 0 ? finest[0] : shared, level == 0 ? finest[1] : shared};
        const Images first = part(quarter, 0, 4), second = part(quarter, 4, 4);
        add.pass(416, 3, 3, {pyramid[level]}, part(half, 0, 2));
        add.pass(417, 3, 3, part(half, 0, 2), part(half, 2, 2));
        add.pass(418, 3, 3, {half, middle[0]}, {half, middle[1]});
        add.pass(419, 3, 3, {middle[0], first}, {middle[1], first});
        add.pass(420, 3, 3, {middle[0] + first, second}, {middle[1] + first, second});
        add.pass(421, 3, 3, {second, features[0][level]}, {second, features[1][level]});
    }

    // The interface: what did not move although the picture did.
    const std::uint32_t interface_mask = add.image(1, Format::r8), interface_state = add.image(1, Format::r16f);
    {
        const Images half = add.images(2, 1), first = add.images(2, 2), second = add.images(2, 2);
        add.pass(427, 3, 3, {finest[1] + finest[0], half}, {finest[0] + finest[1], half});
        add.pass(428, 3, 3, half + Images{interface_state}, second);
        add.pass(429, 3, 3, second, first);
        add.pass(430, 3, 3, first, second);
        add.pass(431, 3, 3, second, {interface_mask, interface_state});
    }

    // The motion, from the coarsest level to the finest. Each direction has its own images: from the previous picture to the
    // current one, and back.
    struct Direction {
        std::uint32_t coarse{}, refined{}, occlusion0{}, occlusion1{};
    };
    std::array<Direction, 2> motion;
    motion.fill({zero, zero, zero, zero});
    for (std::uint32_t level = levels; level-- > 0;) {
        for (std::uint32_t way = 0; way < 2; ++way) {
            Direction& last = motion[way];
            // By parity: the picture it starts from, then the other one.
            const std::array<Images, 2> both{features[way == 0 ? 1 : 0][level] + features[way == 0 ? 0 : 1][level],
                features[way == 0 ? 0 : 1][level] + features[way == 0 ? 1 : 0][level]};

            const auto network_of = [&](const std::uint32_t shader, const std::uint32_t inputs, const std::uint32_t coarser) {
                const Images wide = add.images(4, level + 2U), narrow = add.images(8, level + 3U);
                const Images first = part(narrow, 0, 4), second = part(narrow, 4, 4), start = part(wide, 0, inputs);
                const std::uint32_t result = add.image(level + 2U, Format::rg16f);
                add.pass(shader, 3, 2, {both[0] + Images{coarser}, start}, {both[1] + Images{coarser}, start});
                add.pass(shader + 1U, 3, 2, start, first);
                add.pass(shader + 2U, 3, 2, first, second);
                add.pass(shader + 3U, 3, 2, second, first);
                Images deep = first;
                if (shader == 405) {
                    add.pass(409, 3, 2, first, second);
                    deep = second;
                }
                add.pass(432, 3, 2, deep, wide);
                add.pass(shader == 405 ? 410 : 415, 3, 2, wide + Images{coarser}, {result});
                return result;
            };
            const std::uint32_t coarse = network_of(405, 3, last.coarse);
            const std::uint32_t refined = level < refined_levels ? network_of(411, 4, last.refined) : zero;

            const Images wide = add.images(2, level + 2U), narrow = add.images(4, level + 3U);
            const Images first = part(narrow, 0, 2), second = part(narrow, 2, 2);
            const Images result = add.images(2, level + 2U, Format::r16f);
            add.pass(422, 3, 2, {both[0] + Images{coarse, refined}, wide}, {both[1] + Images{coarse, refined}, wide});
            add.pass(423, 3, 2, wide, first);
            add.pass(424, 3, 2, first, second);
            add.pass(425, 3, 2, second, first);
            add.pass(432, 3, 2, first + Images{zero, zero}, wide + Images{sinks[way], sinks[way]});
            add.pass(426, 3, 2, wide + Images{last.occlusion0, last.occlusion1}, result);
            last = {coarse, refined, result[0], result[1]};
        }
    }

    const Images disocclusion = add.images(2, 2, Format::r16f);
    const auto& [forward, backward] = motion;
    add.pass(403, 4, 4, {forward.refined, backward.refined, forward.occlusion1, backward.occlusion1}, disocclusion);
    network.generate = {forward.coarse, backward.coarse, forward.refined, backward.refined, forward.occlusion0, backward.occlusion0,
        forward.occlusion1, backward.occlusion1, disocclusion[0], disocclusion[1], interface_mask};
    return network;
}

}
