/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "lsfg4.hpp"
#include "../helpers/utils.hpp"
#include "lsfg-vk-common/helpers/errors.hpp"
#include "lsfg-vk-common/helpers/pointers.hpp"

#include <lsfg/lsfg4.hpp>

#include <algorithm>
#include <cstdint>
#include <functional>

using namespace lsfgvk;
using namespace lsfgvk::backend;

namespace {
    VkFormat formatOf(lsfg::v4::Format format) {
        switch (format) {
            case lsfg::v4::Format::rg16f: return VK_FORMAT_R16G16_SFLOAT;
            case lsfg::v4::Format::r16f: return VK_FORMAT_R16_SFLOAT;
            case lsfg::v4::Format::r8: return VK_FORMAT_R8_UNORM;
            default: return VK_FORMAT_R8G8B8A8_UNORM;
        }
    }

    vk::Barrier barrier(VkImage image, VkAccessFlags source, VkAccessFlags destination) {
        return {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = source,
            .dstAccessMask = destination,
            .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange = {
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .levelCount = 1,
                .layerCount = 1
            }
        };
    }

    lsfg::v4::Constants constantsOf(float flow, bool hdr, float timestamp) {
        return {
            .hdr_support = hdr ? 1U : 0U,
            .resolution_inverse_scale = flow,
            .timestamp = timestamp
        };
    }
}

Lsfg4::Lsfg4(const vk::Vulkan& vk, const Lsfg4Shaders& shaders,
        const std::pair<vk::Image, vk::Image>& sourceImages,
        const std::vector<vk::Image>& destImages,
        VkExtent2D extent, bool hdr, float flow, bool perf,
        std::vector<VkImage>& handles) : vk(&vk), flow(flow), hdr(hdr) {
    const VkExtent2D flowExtent{
        .width = std::max(1U, static_cast<uint32_t>(static_cast<float>(extent.width) / flow)),
        .height = std::max(1U, static_cast<uint32_t>(static_cast<float>(extent.height) / flow))
    };
    const auto network = lsfg::v4::build(
        lsfg::v4::levels(flowExtent.width, flowExtent.height, perf));

    // create the images
    std::vector<vk::Image::Desc> descs;
    for (const auto& image : network.images)
        if (image.role != lsfg::v4::Role::frame)
            descs.push_back({
                backend::add_shift_extent(flowExtent, (1U << image.halvings) - 1U, image.halvings),
                formatOf(image.format)
            });
    this->images = vk::Image::createPool(vk, descs,
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        this->memory);

    std::vector<const vk::Image*> byIndex{&sourceImages.first, &sourceImages.second};
    for (const auto& image : this->images) {
        byIndex.push_back(&image);
        handles.push_back(image.handle());
    }

    this->border.emplace(vk, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_COMPARE_OP_NEVER, false);
    this->clamp.emplace(vk, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_COMPARE_OP_NEVER, false);
    this->constants.emplace(vk, constantsOf(flow, hdr, 0.0F));
    for (size_t i = 0; i < destImages.size(); ++i) {
        this->currentTimestamps.push_back(
            static_cast<float>(i + 1) / static_cast<float>(destImages.size() + 1));
        this->timestamps.emplace_back(vk, constantsOf(flow, hdr, this->currentTimestamps.back()),
            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    }

    // count what the descriptor sets need
    const auto same = [](const lsfg::v4::Pass& pass) {
        return pass.bindings[0].sampled == pass.bindings[1].sampled &&
            pass.bindings[0].storage == pass.bindings[1].storage;
    };
    vk::Limits limits{};
    const auto count = [&limits](uint32_t shader, uint32_t sets) {
        const auto* interface = lsfg::v4::interface_of(shader);
        limits.sets += sets;
        limits.uniform_buffers += interface->constants ? sets : 0;
        limits.samplers += ((interface->border ? 1 : 0) + (interface->clamp ? 1 : 0)) * sets;
        limits.sampled_images += interface->sampled * sets;
        limits.storage_images += interface->storage * sets;
    };
    for (const auto& pass : network.passes)
        count(pass.shader, same(pass) ? 1 : 2);
    count(lsfg::v4::generate_shader, static_cast<uint32_t>(destImages.size()) * 2);
    this->pool.emplace(vk, limits);

    // create the descriptor sets
    std::vector<std::array<Dispatch, 2>> dispatches;
    dispatches.reserve(network.passes.size());
    for (const auto& pass : network.passes) {
        const auto* interface = lsfg::v4::interface_of(pass.shader);
        const VkExtent2D grid = byIndex.at(pass.grid)->getExtent();
        std::array<Dispatch, 2>& dispatch = dispatches.emplace_back();
        for (size_t parity = 0; parity < 2; ++parity) {
            if (parity && same(pass)) {
                dispatch[1] = dispatch[0];
                break;
            }
            const auto& bindings = pass.bindings.at(parity);
            if (bindings.sampled.size() != interface->sampled || bindings.storage.size() != interface->storage)
                throw ls::error("LSFG 4: a pass does not fit its shader");

            std::vector<ls::R<const vk::Image>> sampled, storage;
            for (const uint32_t image : bindings.sampled)
                sampled.push_back(std::cref(*byIndex.at(image)));
            for (const uint32_t image : bindings.storage)
                storage.push_back(std::cref(*byIndex.at(image)));
            std::vector<ls::R<const vk::Sampler>> samplers;
            if (interface->border) samplers.push_back(std::cref(*this->border));
            if (interface->clamp) samplers.push_back(std::cref(*this->clamp));
            std::vector<ls::R<const vk::Buffer>> buffers;
            if (interface->constants) buffers.push_back(std::cref(*this->constants));

            const auto& shader = shaders.passes.at(pass.shader);
            dispatch.at(parity) = {
                .shader = &shader,
                .set = &this->sets.emplace_back(vk, *this->pool, shader, sampled, storage, samplers, buffers),
                .groups = {
                    .width = (grid.width + (1U << pass.shift_x) - 1U) >> pass.shift_x,
                    .height = (grid.height + (1U << pass.shift_y) - 1U) >> pass.shift_y
                }
            };
        }
    }

    // Order the passes in waves: each as early as what it reads allows. At the start everything counts as written, by the
    // picture before.
    for (size_t parity = 0; parity < 2; ++parity) {
        std::vector<int> written(network.images.size(), -1), read(network.images.size(), -1);
        std::vector<size_t> waveOf;
        const auto tracked = [&network](uint32_t image) {
            return network.images.at(image).role != lsfg::v4::Role::zero &&
                network.images.at(image).role != lsfg::v4::Role::sink;
        };
        size_t waveCount = 0;
        for (const auto& pass : network.passes) {
            const auto& bindings = pass.bindings.at(parity);
            int wave = 0;
            for (const uint32_t image : bindings.sampled)
                if (tracked(image)) wave = std::max(wave, written.at(image) + 1);
            for (const uint32_t image : bindings.storage)
                if (tracked(image)) wave = std::max({wave, written.at(image) + 1, read.at(image) + 1});
            for (const uint32_t image : bindings.sampled)
                read.at(image) = std::max(read.at(image), wave);
            for (const uint32_t image : bindings.storage)
                written.at(image) = wave;
            waveOf.push_back(static_cast<size_t>(wave));
            waveCount = std::max(waveCount, static_cast<size_t>(wave) + 1);
        }

        auto& result = this->waves.at(parity);
        result.resize(waveCount);
        std::vector<VkAccessFlags> pending(network.images.size(),
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        for (size_t wave = 0; wave < waveCount; ++wave) {
            std::vector<VkAccessFlags> wanted(network.images.size(), 0);
            for (size_t i = 0; i < waveOf.size(); ++i) {
                if (waveOf.at(i) != wave) continue;
                for (const uint32_t image : network.passes.at(i).bindings.at(parity).sampled)
                    if (tracked(image)) wanted.at(image) |= VK_ACCESS_SHADER_READ_BIT;
                for (const uint32_t image : network.passes.at(i).bindings.at(parity).storage)
                    if (tracked(image)) wanted.at(image) |= VK_ACCESS_SHADER_WRITE_BIT;
                result.at(wave).dispatches.push_back(dispatches.at(i).at(parity));
            }
            for (size_t image = 0; image < wanted.size(); ++image) {
                if (!wanted.at(image)) continue;
                const bool writes = wanted.at(image) & VK_ACCESS_SHADER_WRITE_BIT;
                if ((pending.at(image) & VK_ACCESS_SHADER_WRITE_BIT) || (writes && pending.at(image))) {
                    result.at(wave).barriers.push_back(barrier(byIndex.at(image)->handle(), pending.at(image), wanted.at(image)));
                    pending.at(image) = 0;
                }
                pending.at(image) |= wanted.at(image);
            }
            std::ranges::stable_sort(result.at(wave).dispatches, std::less{}, &Dispatch::shader);
        }
    }

    // the generating pass, for each image and with either source image as the new one
    this->generateGroups = backend::add_shift_extent(extent, 15, 4);
    const auto& shader = shaders.passes.at(lsfg::v4::generate_shader);
    for (size_t i = 0; i < destImages.size(); ++i) {
        const auto build = [&](const vk::Image& previous, const vk::Image& current) {
            ManagedShaderBuilder builder;
            (void)builder.sampled(previous).sampled(current);
            for (const uint32_t image : network.generate)
                (void)builder.sampled(*byIndex.at(image));
            return builder.storage(destImages.at(i))
                .sampler(*this->border)
                .sampler(*this->clamp)
                .buffer(this->timestamps.at(i))
                .build(vk, *this->pool, shader);
        };
        this->generate.push_back({
            build(sourceImages.second, sourceImages.first),
            build(sourceImages.first, sourceImages.second)
        });
    }
}

void Lsfg4::clear(const vk::CommandBuffer& cmd) const {
    std::vector<vk::Barrier> cleared;
    for (const auto& image : this->images) {
        cmd.clearColorImage(*this->vk, image, VkClearColorValue{});
        cleared.push_back(barrier(image.handle(), VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT));
    }
    cmd.insertBarriers(*this->vk, cleared);
}

void Lsfg4::recordShared(const vk::CommandBuffer& cmd, size_t idx) {
    VkPipeline pipeline = VK_NULL_HANDLE;
    for (const Wave& wave : this->waves.at(idx % 2)) {
        cmd.insertComputeBarriers(*this->vk, wave.barriers);
        for (const Dispatch& dispatch : wave.dispatches)
            cmd.dispatchNoBarrier(*this->vk, *dispatch.shader, *dispatch.set,
                dispatch.groups.width, dispatch.groups.height, 1, pipeline);
    }
}

void Lsfg4::recordGenerated(const vk::CommandBuffer& cmd, size_t idx, size_t image) {
    this->generate.at(image).at(idx % 2).dispatch(*this->vk, cmd, this->generateGroups);
}

void Lsfg4::setTimestamp(const vk::CommandBuffer& cmd, size_t image, float timestamp) {
    if (this->currentTimestamps.at(image) == timestamp) return;
    const auto data = constantsOf(this->flow, this->hdr, timestamp);
    cmd.updateBuffer(*this->vk, this->timestamps.at(image), &data, sizeof(data));
    this->currentTimestamps.at(image) = timestamp;
}
