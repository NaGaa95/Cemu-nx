// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#if defined(__SWITCH__)

#include "Common/precompiled.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanAPI.h"
#include "platform/switch/SwitchLSFG.h"

#include <array>
#include <vector>

class VulkanRenderer;

// Open MAKO SMAA 1x (HIGH) + Spatial Scaler compute post-processor for Vulkan on Switch.
// Completely independent of LSFG and Lossless.dll.
class VKMakoPost
{
  public:
	explicit VKMakoPost(VulkanRenderer& renderer);
	~VKMakoPost();

	VKMakoPost(const VKMakoPost&) = delete;
	VKMakoPost& operator=(const VKMakoPost&) = delete;

	// Runs enabled MAKO passes (SMAA first at src size, then Spatial Scaler if src < dst).
	// Returns a VkDescriptorSet compatible with swapchainDsLayout ready to bind for the
	// backbuffer blit, or VK_NULL_HANDLE if no pass ran (or on compilation/allocation failure).
	// When outScaled is true, the returned image is already at (dstW, dstH) and sampled nearest.
	VkDescriptorSet Process(VkCommandBuffer cmd, uint64 cmdBufferId,
		VkImageView srcView, VkImageLayout srcLayout,
		uint32 srcW, uint32 srcH, uint32 dstW, uint32 dstH,
		bool useLinearFilter, const SwitchMakoPostConfig& cfg,
		VkDescriptorSetLayout swapchainDsLayout, VkBuffer uniformVarBuffer,
		bool& outScaled);

  private:
	static constexpr uint32 kRingSlots = 32; // >= 2x VulkanRenderer::kCommandBufferPoolSize (16) for composite mode

	struct TargetImage
	{
		VkImage image = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		VkImageView view = VK_NULL_HANDLE;
		uint32 width = 0;
		uint32 height = 0;
		VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
	};

	struct RetiredImage
	{
		VkImage image = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		VkImageView view = VK_NULL_HANDLE;
		uint64 cmdBufferId = 0;
	};

	struct RetiredBuffer
	{
		VkBuffer buffer = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		uint64 cmdBufferId = 0;
	};

	struct ComputePass
	{
		VkDescriptorSetLayout dsLayout = VK_NULL_HANDLE;
		VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
		VkPipeline pipeline = VK_NULL_HANDLE;
		std::array<VkDescriptorSet, kRingSlots> sets{};
		bool valid = false;
	};

	void ReapRetired(bool forceAll);
	void RetireImage(TargetImage& img, uint64 cmdBufferId);
	void DestroyPass(ComputePass& pass);

	bool EnsureCommonResources(VkDescriptorSetLayout swapchainDsLayout);
	bool EnsureScalePass();
	bool EnsureSmaaPasses();
	bool EnsureSmaaLuts(VkCommandBuffer cmd, uint64 cmdBufferId);
	bool EnsureTarget(TargetImage& target, uint32 width, uint32 height, uint64 cmdBufferId);
	bool CreateImage2D(uint32 width, uint32 height, VkImageUsageFlags usage, TargetImage& out);
	bool UploadLut(VkCommandBuffer cmd, uint64 cmdBufferId, uint32 width, uint32 height,
		const uint8* rgba, TargetImage& out);
	bool CompileComputePass(const char* source, const char* label,
		uint32 samplerCount, uint32 storageCount, uint32 pushConstantBytes, ComputePass& out);

	VulkanRenderer& m_renderer;
	VkDevice m_device = VK_NULL_HANDLE;

	VkDescriptorPool m_descriptorPool = VK_NULL_HANDLE;
	VkSampler m_samplerLinear = VK_NULL_HANDLE;
	VkSampler m_samplerNearest = VK_NULL_HANDLE;
	std::array<VkDescriptorSet, kRingSlots> m_blitSets{};

	ComputePass m_scalePass;
	ComputePass m_smaaEdgesPass;
	ComputePass m_smaaWeightsPass;
	ComputePass m_smaaBlendPass;

	bool m_commonFailed = false;
	bool m_scaleAttempted = false;
	bool m_smaaAttempted = false;
	bool m_smaaLutsFailed = false;

	TargetImage m_areaTex;
	TargetImage m_searchTex;
	TargetImage m_edges;
	TargetImage m_weights;
	TargetImage m_smaaOut;
	TargetImage m_scaleOut;

	std::vector<RetiredImage> m_retiredImages;
	std::vector<RetiredBuffer> m_retiredBuffers;
	uint32 m_ringCursor = 0;
};

#endif // __SWITCH__
