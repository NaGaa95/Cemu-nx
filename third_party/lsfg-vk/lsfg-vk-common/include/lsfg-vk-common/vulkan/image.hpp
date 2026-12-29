/* SPDX-License-Identifier: GPL-3.0-or-later */

#pragma once

#include "../helpers/pointers.hpp"
#include "vulkan.hpp"

#include <optional>
#include <vector>

#include <vulkan/vulkan_core.h>

namespace vk {
    /// vulkan image
    class Image {
    public:
        /// create an image
        /// @param vk the vulkan instance
        /// @param extent extent of the image in pixels
        /// @param format vulkan format of the image
        /// @param usage usage flags
        /// @param importFd optional file descriptor for shared memory
        /// @param exportFd optional pointer to an integer where the file descriptor will be stored
        /// @throws ls::vulkan_error on failure
        Image(const vk::Vulkan& vk,
            VkExtent2D extent,
            VkFormat format = VK_FORMAT_R8G8B8A8_UNORM,
            VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            std::optional<int> importFd = std::nullopt,
            std::optional<int*> exportFd = std::nullopt,
            const std::vector<uint32_t>& queueFamilyIndices = {});

        /// get the image handle
        /// @return the image handle
        [[nodiscard]] const auto& handle() const { return this->image.get(); }
        /// get the image view handle
        /// @return the image view handle
        [[nodiscard]] const auto& imageview() const { return this->view.get(); }

        /// get the extent of the image
        /// @return the extent of the image
        [[nodiscard]] VkExtent2D getExtent() const { return this->extent; }

        /// what an image of a pool is like
        struct Desc {
            VkExtent2D extent;
            VkFormat format;
        };
        /// create many images that share one memory allocation
        /// @param vk the vulkan instance
        /// @param descs the images
        /// @param usage the usage flags of all images
        /// @param memory receives the allocation, which has to outlive the images
        /// @return the images, in the order of their descriptions
        /// @throws ls::vulkan_error on failure
        static std::vector<Image> createPool(const vk::Vulkan& vk,
            const std::vector<Desc>& descs, VkImageUsageFlags usage,
            ls::owned_ptr<VkDeviceMemory>& memory);
    private:
        Image() = default;

        ls::owned_ptr<VkImage> image;
        ls::owned_ptr<VkDeviceMemory> memory;
        ls::owned_ptr<VkImageView> view;

        VkExtent2D extent{};
    };
}
