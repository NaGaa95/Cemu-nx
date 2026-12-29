/* SPDX-License-Identifier: GPL-3.0-or-later */

#pragma once

#include "../extraction/shader_registry.hpp"
#include "../helpers/managed_shader.hpp"
#include "chain.hpp"
#include "lsfg-vk-common/helpers/pointers.hpp"
#include "lsfg-vk-common/vulkan/buffer.hpp"
#include "lsfg-vk-common/vulkan/command_buffer.hpp"
#include "lsfg-vk-common/vulkan/descriptor_pool.hpp"
#include "lsfg-vk-common/vulkan/descriptor_set.hpp"
#include "lsfg-vk-common/vulkan/image.hpp"
#include "lsfg-vk-common/vulkan/sampler.hpp"
#include "lsfg-vk-common/vulkan/vulkan.hpp"

#include <array>
#include <cstddef>
#include <deque>
#include <optional>
#include <utility>
#include <vector>

#include <vulkan/vulkan_core.h>

namespace lsfgvk::backend {
    /// LSFG 4, as lsfg/lsfg4.hpp describes it
    class Lsfg4 final : public Chain {
    public:
        /// create the images and passes
        /// @param vk the vulkan instance
        /// @param shaders the shaders of LSFG 4
        /// @param sourceImages pair of source images
        /// @param destImages the generated images
        /// @param extent size of the source images
        /// @param hdr whether the images are HDR
        /// @param flow inverted flow scale value
        /// @param perf whether performance mode is enabled
        /// @param images every image that has to be brought into the general layout
        Lsfg4(const vk::Vulkan& vk, const Lsfg4Shaders& shaders,
            const std::pair<vk::Image, vk::Image>& sourceImages,
            const std::vector<vk::Image>& destImages,
            VkExtent2D extent, bool hdr, float flow, bool perf,
            std::vector<VkImage>& images);

        /// clear the images, once they are in the general layout
        void clear(const vk::CommandBuffer& cmd) const;

        void recordShared(const vk::CommandBuffer& cmd, size_t idx) override;
        void recordGenerated(const vk::CommandBuffer& cmd, size_t idx, size_t image) override;
        void setTimestamp(const vk::CommandBuffer& cmd, size_t image, float timestamp) override;
    private:
        struct Dispatch {
            const vk::Shader* shader{};
            const vk::DescriptorSet* set{};
            VkExtent2D groups{};
        };
        /// passes that can run at the same time, after the barriers
        struct Wave {
            std::vector<vk::Barrier> barriers;
            std::vector<Dispatch> dispatches;
        };

        const vk::Vulkan* vk;
        ls::owned_ptr<VkDeviceMemory> memory;
        std::vector<vk::Image> images;
        std::optional<vk::DescriptorPool> pool;
        std::optional<vk::Buffer> constants;
        std::vector<vk::Buffer> timestamps;
        std::vector<float> currentTimestamps;
        std::optional<vk::Sampler> border, clamp;
        std::deque<vk::DescriptorSet> sets;
        std::array<std::vector<Wave>, 2> waves;
        std::vector<std::array<ManagedShader, 2>> generate;
        VkExtent2D generateGroups{};
        float flow{};
        bool hdr{};
    };
}
