// SPDX-License-Identifier: GPL-3.0-or-later

#if defined(__SWITCH__)

#include "Cafe/HW/Latte/Renderer/Vulkan/VKMakoPost.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanRenderer.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/VKRMemoryManager.h"
#include "Cafe/HW/Latte/Renderer/RendererOuputShader.h"
#include "Cafe/HW/Latte/Renderer/MakoShaders.h"
#include "Cafe/HW/Latte/Renderer/MakoSmaaTables.h"

#include <glslang/Public/ShaderLang.h>
#include <glslang/SPIRV/GlslangToSpv.h>

#include <algorithm>
#include <cstring>
#include <string>

namespace
{
	struct ScalePushConstants
	{
		sint32 srcOffset[2];
		sint32 srcSize[2];
		sint32 dstSize[2];
		float sharpness;
		float pad0;
	};
	static_assert(sizeof(ScalePushConstants) == 32);

	consteval TBuiltInResource GetMakoBuiltInResource()
	{
		TBuiltInResource r = {};
		r.maxLights = 32;
		r.maxClipPlanes = 6;
		r.maxTextureUnits = 32;
		r.maxTextureCoords = 32;
		r.maxVertexAttribs = 64;
		r.maxVertexUniformComponents = 4096;
		r.maxVaryingFloats = 64;
		r.maxVertexTextureImageUnits = 32;
		r.maxCombinedTextureImageUnits = 80;
		r.maxTextureImageUnits = 32;
		r.maxFragmentUniformComponents = 4096;
		r.maxDrawBuffers = 32;
		r.maxVertexUniformVectors = 128;
		r.maxVaryingVectors = 8;
		r.maxFragmentUniformVectors = 16;
		r.maxVertexOutputVectors = 16;
		r.maxFragmentInputVectors = 15;
		r.minProgramTexelOffset = -8;
		r.maxProgramTexelOffset = 7;
		r.maxClipDistances = 8;
		r.maxComputeWorkGroupCountX = 65535;
		r.maxComputeWorkGroupCountY = 65535;
		r.maxComputeWorkGroupCountZ = 65535;
		r.maxComputeWorkGroupSizeX = 1024;
		r.maxComputeWorkGroupSizeY = 1024;
		r.maxComputeWorkGroupSizeZ = 64;
		r.maxComputeUniformComponents = 1024;
		r.maxComputeTextureImageUnits = 16;
		r.maxComputeImageUniforms = 8;
		r.maxComputeAtomicCounters = 8;
		r.maxComputeAtomicCounterBuffers = 1;
		r.maxVaryingComponents = 60;
		r.maxVertexOutputComponents = 64;
		r.maxGeometryInputComponents = 64;
		r.maxGeometryOutputComponents = 128;
		r.maxFragmentInputComponents = 128;
		r.maxImageUnits = 8;
		r.maxCombinedImageUnitsAndFragmentOutputs = 8;
		r.maxCombinedShaderOutputResources = 8;
		r.maxImageSamples = 0;
		r.maxVertexImageUniforms = 0;
		r.maxTessControlImageUniforms = 0;
		r.maxTessEvaluationImageUniforms = 0;
		r.maxGeometryImageUniforms = 0;
		r.maxFragmentImageUniforms = 8;
		r.maxCombinedImageUniforms = 8;
		r.maxGeometryTextureImageUnits = 16;
		r.maxGeometryOutputVertices = 256;
		r.maxGeometryTotalOutputComponents = 1024;
		r.maxGeometryUniformComponents = 1024;
		r.maxGeometryVaryingComponents = 64;
		r.maxTessControlInputComponents = 128;
		r.maxTessControlOutputComponents = 128;
		r.maxTessControlTextureImageUnits = 16;
		r.maxTessControlUniformComponents = 1024;
		r.maxTessControlTotalOutputComponents = 4096;
		r.maxTessEvaluationInputComponents = 128;
		r.maxTessEvaluationOutputComponents = 128;
		r.maxTessEvaluationTextureImageUnits = 16;
		r.maxTessEvaluationUniformComponents = 1024;
		r.maxTessPatchComponents = 120;
		r.maxPatchVertices = 32;
		r.maxTessGenLevel = 64;
		r.maxViewports = 16;
		r.maxVertexAtomicCounters = 0;
		r.maxTessControlAtomicCounters = 0;
		r.maxTessEvaluationAtomicCounters = 0;
		r.maxGeometryAtomicCounters = 0;
		r.maxFragmentAtomicCounters = 8;
		r.maxCombinedAtomicCounters = 8;
		r.maxAtomicCounterBindings = 1;
		r.maxVertexAtomicCounterBuffers = 0;
		r.maxTessControlAtomicCounterBuffers = 0;
		r.maxTessEvaluationAtomicCounterBuffers = 0;
		r.maxGeometryAtomicCounterBuffers = 0;
		r.maxFragmentAtomicCounterBuffers = 1;
		r.maxCombinedAtomicCounterBuffers = 1;
		r.maxAtomicCounterBufferSize = 16384;
		r.maxTransformFeedbackBuffers = 4;
		r.maxTransformFeedbackInterleavedComponents = 64;
		r.maxCullDistances = 8;
		r.maxCombinedClipAndCullDistances = 8;
		r.maxSamples = 4;
		r.maxMeshOutputVerticesNV = 256;
		r.maxMeshOutputPrimitivesNV = 512;
		r.maxMeshWorkGroupSizeX_NV = 32;
		r.maxMeshWorkGroupSizeY_NV = 1;
		r.maxMeshWorkGroupSizeZ_NV = 1;
		r.maxTaskWorkGroupSizeX_NV = 32;
		r.maxTaskWorkGroupSizeY_NV = 1;
		r.maxTaskWorkGroupSizeZ_NV = 1;
		r.maxMeshViewCountNV = 4;
		r.limits = {};
		r.limits.nonInductiveForLoops = true;
		r.limits.whileLoops = true;
		r.limits.doWhileLoops = true;
		r.limits.generalUniformIndexing = true;
		r.limits.generalAttributeMatrixVectorIndexing = true;
		r.limits.generalVaryingIndexing = true;
		r.limits.generalSamplerIndexing = true;
		r.limits.generalVariableIndexing = true;
		r.limits.generalConstantMatrixVectorIndexing = true;
		return r;
	}

	constexpr TBuiltInResource kMakoResources = GetMakoBuiltInResource();

	void TransitionImage(VkCommandBuffer cmd, VkImage image, VkImageLayout oldLayout, VkImageLayout newLayout,
		VkPipelineStageFlags srcStage, VkAccessFlags srcAccess,
		VkPipelineStageFlags dstStage, VkAccessFlags dstAccess)
	{
		VkImageMemoryBarrier barrier{};
		barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		barrier.srcAccessMask = srcAccess;
		barrier.dstAccessMask = dstAccess;
		barrier.oldLayout = oldLayout;
		barrier.newLayout = newLayout;
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.image = image;
		barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		barrier.subresourceRange.baseMipLevel = 0;
		barrier.subresourceRange.levelCount = 1;
		barrier.subresourceRange.baseArrayLayer = 0;
		barrier.subresourceRange.layerCount = 1;
		vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
	}
} // namespace

VKMakoPost::VKMakoPost(VulkanRenderer& renderer)
	: m_renderer(renderer), m_device(renderer.GetLogicalDevice())
{
}

VKMakoPost::~VKMakoPost()
{
	if (m_device == VK_NULL_HANDLE)
		return;

	RetireImage(m_areaTex, 0);
	RetireImage(m_searchTex, 0);
	RetireImage(m_edges, 0);
	RetireImage(m_weights, 0);
	RetireImage(m_smaaOut, 0);
	RetireImage(m_scaleOut, 0);
	ReapRetired(true);

	DestroyPass(m_scalePass);
	DestroyPass(m_smaaEdgesPass);
	DestroyPass(m_smaaWeightsPass);
	DestroyPass(m_smaaBlendPass);

	if (m_samplerLinear != VK_NULL_HANDLE)
		vkDestroySampler(m_device, m_samplerLinear, nullptr);
	if (m_samplerNearest != VK_NULL_HANDLE)
		vkDestroySampler(m_device, m_samplerNearest, nullptr);
	if (m_descriptorPool != VK_NULL_HANDLE)
		vkDestroyDescriptorPool(m_device, m_descriptorPool, nullptr);
}

void VKMakoPost::ReapRetired(bool forceAll)
{
	if (!m_retiredImages.empty())
	{
		size_t write = 0;
		for (size_t i = 0; i < m_retiredImages.size(); ++i)
		{
			auto& r = m_retiredImages[i];
			if (forceAll || m_renderer.HasCommandBufferFinished(r.cmdBufferId))
			{
				if (r.view != VK_NULL_HANDLE)
					vkDestroyImageView(m_device, r.view, nullptr);
				if (r.image != VK_NULL_HANDLE)
					vkDestroyImage(m_device, r.image, nullptr);
				if (r.memory != VK_NULL_HANDLE)
					vkFreeMemory(m_device, r.memory, nullptr);
			}
			else
			{
				if (write != i)
					m_retiredImages[write] = r;
				++write;
			}
		}
		m_retiredImages.resize(write);
	}

	if (!m_retiredBuffers.empty())
	{
		VKRMemoryManager* memMgr = m_renderer.GetMemoryManager();
		size_t write = 0;
		for (size_t i = 0; i < m_retiredBuffers.size(); ++i)
		{
			auto& r = m_retiredBuffers[i];
			if (forceAll || m_renderer.HasCommandBufferFinished(r.cmdBufferId))
			{
				if (memMgr)
					memMgr->DeleteBuffer(r.buffer, r.memory);
			}
			else
			{
				if (write != i)
					m_retiredBuffers[write] = r;
				++write;
			}
		}
		m_retiredBuffers.resize(write);
	}
}

void VKMakoPost::RetireImage(TargetImage& img, uint64 cmdBufferId)
{
	if (img.image != VK_NULL_HANDLE || img.view != VK_NULL_HANDLE || img.memory != VK_NULL_HANDLE)
		m_retiredImages.push_back({img.image, img.memory, img.view, cmdBufferId});
	img = {};
}

void VKMakoPost::DestroyPass(ComputePass& pass)
{
	if (pass.pipeline != VK_NULL_HANDLE)
		vkDestroyPipeline(m_device, pass.pipeline, nullptr);
	if (pass.pipelineLayout != VK_NULL_HANDLE)
		vkDestroyPipelineLayout(m_device, pass.pipelineLayout, nullptr);
	if (pass.dsLayout != VK_NULL_HANDLE)
		vkDestroyDescriptorSetLayout(m_device, pass.dsLayout, nullptr);
	pass = {};
}

bool VKMakoPost::EnsureCommonResources(VkDescriptorSetLayout swapchainDsLayout)
{
	if (m_descriptorPool != VK_NULL_HANDLE && m_samplerLinear != VK_NULL_HANDLE && m_samplerNearest != VK_NULL_HANDLE)
		return true;
	if (m_commonFailed || m_device == VK_NULL_HANDLE || swapchainDsLayout == VK_NULL_HANDLE)
		return false;
	if (!vkCreateComputePipelines || !vkCmdDispatch)
	{
		m_commonFailed = true;
		return false;
	}

	const VkDescriptorPoolSize poolSizes[3] = {
		{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kRingSlots * 8u},
		{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kRingSlots * 4u},
		{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, kRingSlots * 1u},
	};
	VkDescriptorPoolCreateInfo poolInfo{};
	poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	poolInfo.maxSets = kRingSlots * 5u;
	poolInfo.poolSizeCount = 3;
	poolInfo.pPoolSizes = poolSizes;
	if (vkCreateDescriptorPool(m_device, &poolInfo, nullptr, &m_descriptorPool) != VK_SUCCESS)
	{
		m_commonFailed = true;
		return false;
	}

	auto makeSampler = [this](VkFilter filter, VkSampler& out) -> bool {
		VkSamplerCreateInfo info{};
		info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
		info.magFilter = filter;
		info.minFilter = filter;
		info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
		info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		info.maxAnisotropy = 1.0f;
		info.maxLod = VK_LOD_CLAMP_NONE;
		return vkCreateSampler(m_device, &info, nullptr, &out) == VK_SUCCESS;
	};

	if (!makeSampler(VK_FILTER_LINEAR, m_samplerLinear) || !makeSampler(VK_FILTER_NEAREST, m_samplerNearest))
	{
		m_commonFailed = true;
		return false;
	}

	std::array<VkDescriptorSetLayout, kRingSlots> layouts;
	layouts.fill(swapchainDsLayout);
	VkDescriptorSetAllocateInfo allocInfo{};
	allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocInfo.descriptorPool = m_descriptorPool;
	allocInfo.descriptorSetCount = kRingSlots;
	allocInfo.pSetLayouts = layouts.data();
	if (vkAllocateDescriptorSets(m_device, &allocInfo, m_blitSets.data()) != VK_SUCCESS)
	{
		m_blitSets.fill(VK_NULL_HANDLE);
		m_commonFailed = true;
		return false;
	}

	return true;
}

bool VKMakoPost::CompileComputePass(const char* source, const char* label,
	uint32 samplerCount, uint32 storageCount, uint32 pushConstantBytes, ComputePass& out)
{
	glslang::TShader shader(EShLangCompute);
	shader.setStrings(&source, 1);
	shader.setEnvInput(glslang::EShSourceGlsl, EShLangCompute, glslang::EShClientVulkan, 100);
	shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_1);
	shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_3);
	const EShMessages messages = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);
	if (!shader.parse(&kMakoResources, 460, false, messages))
	{
		cemuLog_log(LogType::Force, "Vulkan MAKO: failed to parse {}: {}", label, shader.getInfoLog());
		return false;
	}

	glslang::TProgram program;
	program.addShader(&shader);
	if (!program.link(messages))
	{
		cemuLog_log(LogType::Force, "Vulkan MAKO: failed to link {}: {}", label, program.getInfoLog());
		return false;
	}

	std::vector<uint32_t> spirv;
	glslang::SpvOptions spvOptions{};
	spvOptions.disableOptimizer = true;
	glslang::GlslangToSpv(*program.getIntermediate(EShLangCompute), spirv, &spvOptions);
	if (spirv.empty())
	{
		cemuLog_log(LogType::Force, "Vulkan MAKO: empty SPIR-V for {}", label);
		return false;
	}

	std::vector<VkDescriptorSetLayoutBinding> bindings;
	bindings.reserve(samplerCount + storageCount);
	uint32 bindingIdx = 0;
	for (uint32 i = 0; i < samplerCount; ++i)
	{
		VkDescriptorSetLayoutBinding b{};
		b.binding = bindingIdx++;
		b.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		b.descriptorCount = 1;
		b.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		bindings.push_back(b);
	}
	for (uint32 i = 0; i < storageCount; ++i)
	{
		VkDescriptorSetLayoutBinding b{};
		b.binding = bindingIdx++;
		b.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		b.descriptorCount = 1;
		b.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		bindings.push_back(b);
	}

	VkDescriptorSetLayoutCreateInfo dslInfo{};
	dslInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	dslInfo.bindingCount = static_cast<uint32>(bindings.size());
	dslInfo.pBindings = bindings.data();
	if (vkCreateDescriptorSetLayout(m_device, &dslInfo, nullptr, &out.dsLayout) != VK_SUCCESS)
	{
		DestroyPass(out);
		return false;
	}

	VkPushConstantRange pcRange{};
	pcRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	pcRange.offset = 0;
	pcRange.size = pushConstantBytes;

	VkPipelineLayoutCreateInfo plInfo{};
	plInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	plInfo.setLayoutCount = 1;
	plInfo.pSetLayouts = &out.dsLayout;
	if (pushConstantBytes > 0)
	{
		plInfo.pushConstantRangeCount = 1;
		plInfo.pPushConstantRanges = &pcRange;
	}
	if (vkCreatePipelineLayout(m_device, &plInfo, nullptr, &out.pipelineLayout) != VK_SUCCESS)
	{
		DestroyPass(out);
		return false;
	}

	VkShaderModuleCreateInfo smInfo{};
	smInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	smInfo.codeSize = spirv.size() * sizeof(uint32_t);
	smInfo.pCode = spirv.data();
	VkShaderModule module = VK_NULL_HANDLE;
	if (vkCreateShaderModule(m_device, &smInfo, nullptr, &module) != VK_SUCCESS)
	{
		DestroyPass(out);
		return false;
	}

	VkComputePipelineCreateInfo cpInfo{};
	cpInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	cpInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	cpInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	cpInfo.stage.module = module;
	cpInfo.stage.pName = "main";
	cpInfo.layout = out.pipelineLayout;
	const VkResult res = vkCreateComputePipelines(m_device, VK_NULL_HANDLE, 1, &cpInfo, nullptr, &out.pipeline);
	vkDestroyShaderModule(m_device, module, nullptr);
	if (res != VK_SUCCESS)
	{
		cemuLog_log(LogType::Force, "Vulkan MAKO: vkCreateComputePipelines failed for {} ({})", label, static_cast<sint32>(res));
		DestroyPass(out);
		return false;
	}

	std::array<VkDescriptorSetLayout, kRingSlots> layouts;
	layouts.fill(out.dsLayout);
	VkDescriptorSetAllocateInfo allocInfo{};
	allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocInfo.descriptorPool = m_descriptorPool;
	allocInfo.descriptorSetCount = kRingSlots;
	allocInfo.pSetLayouts = layouts.data();
	if (vkAllocateDescriptorSets(m_device, &allocInfo, out.sets.data()) != VK_SUCCESS)
	{
		DestroyPass(out);
		return false;
	}

	out.valid = true;
	return true;
}

bool VKMakoPost::EnsureScalePass()
{
	if (m_scalePass.valid)
		return true;
	if (m_scaleAttempted)
		return false;
	m_scaleAttempted = true;
	return CompileComputePass(MakoShaders::kVulkanScaleComp, "mako_scale", 1, 1, sizeof(ScalePushConstants), m_scalePass);
}

bool VKMakoPost::EnsureSmaaPasses()
{
	if (m_smaaEdgesPass.valid && m_smaaWeightsPass.valid && m_smaaBlendPass.valid)
		return true;
	if (m_smaaAttempted)
		return false;
	m_smaaAttempted = true;

	auto buildSrc = [](const char* def) -> std::string {
		std::string s = "#version 460 core\n#define ";
		s += def;
		s += " 1\n";
		s += MakoShaders::kVulkanSmaaCompBody;
		return s;
	};

	const std::string edgesSrc = buildSrc("MAKO_SMAA_EDGES");
	const std::string weightsSrc = buildSrc("MAKO_SMAA_WEIGHTS");
	const std::string blendSrc = buildSrc("MAKO_SMAA_BLEND");

	if (!CompileComputePass(edgesSrc.c_str(), "mako_smaa_edges", 1, 1, 0, m_smaaEdgesPass) ||
		!CompileComputePass(weightsSrc.c_str(), "mako_smaa_weights", 3, 1, 0, m_smaaWeightsPass) ||
		!CompileComputePass(blendSrc.c_str(), "mako_smaa_blend", 2, 1, 0, m_smaaBlendPass))
	{
		DestroyPass(m_smaaEdgesPass);
		DestroyPass(m_smaaWeightsPass);
		DestroyPass(m_smaaBlendPass);
		return false;
	}
	return true;
}

bool VKMakoPost::CreateImage2D(uint32 width, uint32 height, VkImageUsageFlags usage, TargetImage& out)
{
	VKRMemoryManager* memMgr = m_renderer.GetMemoryManager();
	if (!memMgr)
		return false;

	VkImageCreateInfo imgInfo{};
	imgInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	imgInfo.imageType = VK_IMAGE_TYPE_2D;
	imgInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
	imgInfo.extent = {width, height, 1};
	imgInfo.mipLevels = 1;
	imgInfo.arrayLayers = 1;
	imgInfo.samples = VK_SAMPLE_COUNT_1_BIT;
	imgInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
	imgInfo.usage = usage;
	imgInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	imgInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (vkCreateImage(m_device, &imgInfo, nullptr, &out.image) != VK_SUCCESS)
		return false;

	VkMemoryRequirements req{};
	vkGetImageMemoryRequirements(m_device, out.image, &req);
	uint32 memType = 0;
	if (!memMgr->FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, memType) &&
		!memMgr->FindMemoryType(req.memoryTypeBits, 0, memType))
	{
		vkDestroyImage(m_device, out.image, nullptr);
		out = {};
		return false;
	}

	VkMemoryAllocateInfo allocInfo{};
	allocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocInfo.allocationSize = req.size;
	allocInfo.memoryTypeIndex = memType;
	if (vkAllocateMemory(m_device, &allocInfo, nullptr, &out.memory) != VK_SUCCESS ||
		vkBindImageMemory(m_device, out.image, out.memory, 0) != VK_SUCCESS)
	{
		if (out.memory != VK_NULL_HANDLE)
			vkFreeMemory(m_device, out.memory, nullptr);
		vkDestroyImage(m_device, out.image, nullptr);
		out = {};
		return false;
	}

	VkImageViewCreateInfo viewInfo{};
	viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	viewInfo.image = out.image;
	viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
	viewInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
	viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	viewInfo.subresourceRange.levelCount = 1;
	viewInfo.subresourceRange.layerCount = 1;
	if (vkCreateImageView(m_device, &viewInfo, nullptr, &out.view) != VK_SUCCESS)
	{
		vkFreeMemory(m_device, out.memory, nullptr);
		vkDestroyImage(m_device, out.image, nullptr);
		out = {};
		return false;
	}

	out.width = width;
	out.height = height;
	out.layout = VK_IMAGE_LAYOUT_UNDEFINED;
	return true;
}

bool VKMakoPost::UploadLut(VkCommandBuffer cmd, uint64 cmdBufferId, uint32 width, uint32 height,
	const uint8* rgba, TargetImage& out)
{
	VKRMemoryManager* memMgr = m_renderer.GetMemoryManager();
	if (!memMgr)
		return false;

	TargetImage img{};
	if (!CreateImage2D(width, height, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, img))
		return false;

	const VkDeviceSize byteSize = static_cast<VkDeviceSize>(width) * height * 4u;
	VkBuffer stagingBuf = VK_NULL_HANDLE;
	VkDeviceMemory stagingMem = VK_NULL_HANDLE;
	if (!memMgr->CreateBuffer(byteSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
			stagingBuf, stagingMem))
	{
		RetireImage(img, cmdBufferId);
		return false;
	}

	void* mapped = nullptr;
	if (vkMapMemory(m_device, stagingMem, 0, byteSize, 0, &mapped) != VK_SUCCESS || !mapped)
	{
		memMgr->DeleteBuffer(stagingBuf, stagingMem);
		RetireImage(img, cmdBufferId);
		return false;
	}
	std::memcpy(mapped, rgba, static_cast<size_t>(byteSize));
	vkUnmapMemory(m_device, stagingMem);

	TransitionImage(cmd, img.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
		VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);

	VkBufferImageCopy region{};
	region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	region.imageSubresource.layerCount = 1;
	region.imageExtent = {width, height, 1};
	vkCmdCopyBufferToImage(cmd, stagingBuf, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

	TransitionImage(cmd, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);

	img.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	m_retiredBuffers.push_back({stagingBuf, stagingMem, cmdBufferId});
	out = img;
	return true;
}

bool VKMakoPost::EnsureSmaaLuts(VkCommandBuffer cmd, uint64 cmdBufferId)
{
	if (m_areaTex.image != VK_NULL_HANDLE && m_searchTex.image != VK_NULL_HANDLE)
		return true;
	if (m_smaaLutsFailed)
		return false;

	using namespace mako::layer::embedded;
	std::vector<uint8> areaRgba(static_cast<size_t>(smaaAreaTableWidth) * smaaAreaTableHeight * 4u);
	for (size_t i = 0; i < static_cast<size_t>(smaaAreaTableWidth) * smaaAreaTableHeight; ++i)
	{
		areaRgba[i * 4u + 0u] = smaaAreaTable[i * 2u + 0u];
		areaRgba[i * 4u + 1u] = smaaAreaTable[i * 2u + 1u];
		areaRgba[i * 4u + 2u] = 0u;
		areaRgba[i * 4u + 3u] = 255u;
	}

	std::vector<uint8> searchRgba(static_cast<size_t>(smaaSearchTableWidth) * smaaSearchTableHeight * 4u);
	for (size_t i = 0; i < static_cast<size_t>(smaaSearchTableWidth) * smaaSearchTableHeight; ++i)
	{
		searchRgba[i * 4u + 0u] = smaaSearchTable[i];
		searchRgba[i * 4u + 1u] = 0u;
		searchRgba[i * 4u + 2u] = 0u;
		searchRgba[i * 4u + 3u] = 255u;
	}

	if (!UploadLut(cmd, cmdBufferId, smaaAreaTableWidth, smaaAreaTableHeight, areaRgba.data(), m_areaTex) ||
		!UploadLut(cmd, cmdBufferId, smaaSearchTableWidth, smaaSearchTableHeight, searchRgba.data(), m_searchTex))
	{
		RetireImage(m_areaTex, cmdBufferId);
		RetireImage(m_searchTex, cmdBufferId);
		m_smaaLutsFailed = true;
		return false;
	}
	return true;
}

bool VKMakoPost::EnsureTarget(TargetImage& target, uint32 width, uint32 height, uint64 cmdBufferId)
{
	if (target.image != VK_NULL_HANDLE && target.width == width && target.height == height)
		return true;
	RetireImage(target, cmdBufferId);
	return CreateImage2D(width, height, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, target);
}

VkDescriptorSet VKMakoPost::Process(VkCommandBuffer cmd, uint64 cmdBufferId,
	VkImageView srcView, VkImageLayout srcLayout,
	uint32 srcW, uint32 srcH, uint32 dstW, uint32 dstH,
	bool useLinearFilter, const SwitchMakoPostConfig& cfg,
	VkDescriptorSetLayout swapchainDsLayout, VkBuffer uniformVarBuffer,
	bool& outScaled)
{
	outScaled = false;
	ReapRetired(false);

	if (!cfg.smaaEnabled && !cfg.scalerEnabled)
		return VK_NULL_HANDLE;
	if (cmd == VK_NULL_HANDLE || srcView == VK_NULL_HANDLE || uniformVarBuffer == VK_NULL_HANDLE)
		return VK_NULL_HANDLE;
	if (srcW == 0 || srcH == 0 || dstW == 0 || dstH == 0 || srcW > 4096 || srcH > 4096 || dstW > 4096 || dstH > 4096)
		return VK_NULL_HANDLE;

	const bool wantSmaa = cfg.smaaEnabled;
	const bool wantScale = cfg.scalerEnabled && (srcW < dstW || srcH < dstH);
	if (!wantSmaa && !wantScale)
		return VK_NULL_HANDLE;

	if (!EnsureCommonResources(swapchainDsLayout))
		return VK_NULL_HANDLE;

	const bool runSmaa = wantSmaa && EnsureSmaaPasses() && EnsureSmaaLuts(cmd, cmdBufferId) &&
		EnsureTarget(m_edges, srcW, srcH, cmdBufferId) &&
		EnsureTarget(m_weights, srcW, srcH, cmdBufferId) &&
		EnsureTarget(m_smaaOut, srcW, srcH, cmdBufferId);
	const bool runScale = wantScale && EnsureScalePass() && EnsureTarget(m_scaleOut, dstW, dstH, cmdBufferId);
	if (!runSmaa && !runScale)
		return VK_NULL_HANDLE;

	// Make prior color-attachment / transfer writes visible to compute reads of srcView.
	VkMemoryBarrier srcBarrier{};
	srcBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	srcBarrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
	srcBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	vkCmdPipelineBarrier(cmd,
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		0, 1, &srcBarrier, 0, nullptr, 0, nullptr);

	const uint32 slot = m_ringCursor;
	m_ringCursor = (m_ringCursor + 1u) % kRingSlots;

	auto prepWrite = [cmd](TargetImage& img) {
		const bool undef = img.layout == VK_IMAGE_LAYOUT_UNDEFINED;
		const VkAccessFlags srcAccess = undef ? 0u
			: (img.layout == VK_IMAGE_LAYOUT_GENERAL ? (VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT) : VK_ACCESS_SHADER_READ_BIT);
		TransitionImage(cmd, img.image, img.layout, VK_IMAGE_LAYOUT_GENERAL,
			undef ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : (VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT),
			srcAccess,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
		img.layout = VK_IMAGE_LAYOUT_GENERAL;
	};
	auto prepRead = [cmd](TargetImage& img, VkPipelineStageFlags dstStage) {
		TransitionImage(cmd, img.image, img.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
			dstStage, VK_ACCESS_SHADER_READ_BIT);
		img.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	};

	VkImageView currentView = srcView;
	VkImageLayout currentLayout = srcLayout;
	TargetImage* finalTarget = nullptr;

	if (runSmaa)
	{
		const uint32 gx = (srcW + 7u) / 8u;
		const uint32 gy = (srcH + 7u) / 8u;

		// Pass 1: Edge detection
		{
			prepWrite(m_edges);
			const VkDescriptorImageInfo infos[2] = {
				{m_samplerNearest, currentView, currentLayout},
				{VK_NULL_HANDLE, m_edges.view, VK_IMAGE_LAYOUT_GENERAL},
			};
			VkWriteDescriptorSet writes[2]{};
			writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			writes[0].dstSet = m_smaaEdgesPass.sets[slot];
			writes[0].dstBinding = 0;
			writes[0].descriptorCount = 1;
			writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			writes[0].pImageInfo = &infos[0];
			writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			writes[1].dstSet = m_smaaEdgesPass.sets[slot];
			writes[1].dstBinding = 1;
			writes[1].descriptorCount = 1;
			writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			writes[1].pImageInfo = &infos[1];
			vkUpdateDescriptorSets(m_device, 2, writes, 0, nullptr);

			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_smaaEdgesPass.pipeline);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_smaaEdgesPass.pipelineLayout, 0, 1,
				&m_smaaEdgesPass.sets[slot], 0, nullptr);
			vkCmdDispatch(cmd, gx, gy, 1);
			prepRead(m_edges, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
		}

		// Pass 2: Blending weights
		{
			prepWrite(m_weights);
			const VkDescriptorImageInfo infos[4] = {
				{m_samplerLinear, m_edges.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
				{m_samplerLinear, m_areaTex.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
				{m_samplerNearest, m_searchTex.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
				{VK_NULL_HANDLE, m_weights.view, VK_IMAGE_LAYOUT_GENERAL},
			};
			VkWriteDescriptorSet writes[4]{};
			for (uint32 i = 0; i < 4; ++i)
			{
				writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
				writes[i].dstSet = m_smaaWeightsPass.sets[slot];
				writes[i].dstBinding = i;
				writes[i].descriptorCount = 1;
				writes[i].descriptorType = (i < 3) ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
				writes[i].pImageInfo = &infos[i];
			}
			vkUpdateDescriptorSets(m_device, 4, writes, 0, nullptr);

			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_smaaWeightsPass.pipeline);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_smaaWeightsPass.pipelineLayout, 0, 1,
				&m_smaaWeightsPass.sets[slot], 0, nullptr);
			vkCmdDispatch(cmd, gx, gy, 1);
			prepRead(m_weights, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
		}

		// Pass 3: Neighborhood blending
		{
			prepWrite(m_smaaOut);
			const VkDescriptorImageInfo infos[3] = {
				{m_samplerLinear, currentView, currentLayout},
				{m_samplerLinear, m_weights.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
				{VK_NULL_HANDLE, m_smaaOut.view, VK_IMAGE_LAYOUT_GENERAL},
			};
			VkWriteDescriptorSet writes[3]{};
			for (uint32 i = 0; i < 3; ++i)
			{
				writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
				writes[i].dstSet = m_smaaBlendPass.sets[slot];
				writes[i].dstBinding = i;
				writes[i].descriptorCount = 1;
				writes[i].descriptorType = (i < 2) ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
				writes[i].pImageInfo = &infos[i];
			}
			vkUpdateDescriptorSets(m_device, 3, writes, 0, nullptr);

			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_smaaBlendPass.pipeline);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_smaaBlendPass.pipelineLayout, 0, 1,
				&m_smaaBlendPass.sets[slot], 0, nullptr);
			vkCmdDispatch(cmd, gx, gy, 1);
			prepRead(m_smaaOut, runScale ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
		}

		currentView = m_smaaOut.view;
		currentLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		finalTarget = &m_smaaOut;
	}

	if (runScale)
	{
		prepWrite(m_scaleOut);
		const VkDescriptorImageInfo infos[2] = {
			{m_samplerLinear, currentView, currentLayout},
			{VK_NULL_HANDLE, m_scaleOut.view, VK_IMAGE_LAYOUT_GENERAL},
		};
		VkWriteDescriptorSet writes[2]{};
		writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[0].dstSet = m_scalePass.sets[slot];
		writes[0].dstBinding = 0;
		writes[0].descriptorCount = 1;
		writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[0].pImageInfo = &infos[0];
		writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[1].dstSet = m_scalePass.sets[slot];
		writes[1].dstBinding = 1;
		writes[1].descriptorCount = 1;
		writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		writes[1].pImageInfo = &infos[1];
		vkUpdateDescriptorSets(m_device, 2, writes, 0, nullptr);

		const ScalePushConstants pc{
			{0, 0},
			{static_cast<sint32>(srcW), static_cast<sint32>(srcH)},
			{static_cast<sint32>(dstW), static_cast<sint32>(dstH)},
			std::clamp(static_cast<float>(cfg.scalerSharpness) / 100.0f, 0.0f, 1.0f),
			0.0f,
		};
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_scalePass.pipeline);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_scalePass.pipelineLayout, 0, 1,
			&m_scalePass.sets[slot], 0, nullptr);
		vkCmdPushConstants(cmd, m_scalePass.pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
		vkCmdDispatch(cmd, (dstW + 7u) / 8u, (dstH + 7u) / 8u, 1);
		prepRead(m_scaleOut, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

		finalTarget = &m_scaleOut;
		outScaled = true;
	}

	if (!finalTarget)
		return VK_NULL_HANDLE;

	const VkDescriptorSet blitSet = m_blitSets[slot];
	VkDescriptorImageInfo blitImage{};
	blitImage.sampler = (!outScaled && useLinearFilter) ? m_samplerLinear : m_samplerNearest;
	blitImage.imageView = finalTarget->view;
	blitImage.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	VkDescriptorBufferInfo blitUniform{};
	blitUniform.buffer = uniformVarBuffer;
	blitUniform.offset = 0;
	blitUniform.range = sizeof(RendererOutputShader::OutputUniformVariables);

	VkWriteDescriptorSet blitWrites[2]{};
	blitWrites[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	blitWrites[0].dstSet = blitSet;
	blitWrites[0].dstBinding = 0;
	blitWrites[0].descriptorCount = 1;
	blitWrites[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	blitWrites[0].pImageInfo = &blitImage;
	blitWrites[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	blitWrites[1].dstSet = blitSet;
	blitWrites[1].dstBinding = 1;
	blitWrites[1].descriptorCount = 1;
	blitWrites[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	blitWrites[1].pBufferInfo = &blitUniform;
	vkUpdateDescriptorSets(m_device, 2, blitWrites, 0, nullptr);

	return blitSet;
}

#endif // __SWITCH__
