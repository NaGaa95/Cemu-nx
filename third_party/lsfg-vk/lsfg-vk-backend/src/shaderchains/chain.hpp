/* SPDX-License-Identifier: GPL-3.0-or-later */

#pragma once

#include "lsfg-vk-common/vulkan/command_buffer.hpp"

#include <cstddef>

namespace lsfgvk::backend {
    /// a frame generation model on its images
    class Chain {
    public:
        Chain() = default;
        virtual ~Chain() = default;
        Chain(const Chain&) = delete;
        Chain& operator=(const Chain&) = delete;

        /// record what a new source image needs once
        /// @param cmd command buffer
        /// @param idx frame index: the parity tells which source image is the new one
        virtual void recordShared(const vk::CommandBuffer& cmd, size_t idx) = 0;
        /// record what a generated image needs
        /// @param cmd command buffer
        /// @param idx frame index
        /// @param image index of the destination image
        virtual void recordGenerated(const vk::CommandBuffer& cmd, size_t idx, size_t image) = 0;
        /// change where between the source images a generated image is
        /// @param cmd command buffer
        /// @param image index of the destination image
        /// @param timestamp from 0 (previous image) to 1 (new image)
        virtual void setTimestamp(const vk::CommandBuffer& cmd, size_t image, float timestamp) = 0;
    };
}
