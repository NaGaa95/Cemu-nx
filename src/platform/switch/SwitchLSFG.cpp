// SPDX-License-Identifier: GPL-3.0-or-later

#include "platform/switch/SwitchLSFG.h"
#include "platform/switch/SwitchLSFGScheduler.h"
#include "platform/switch/SwitchPlatform.h"
#include "platform/switch/lsfg/lsfg_bridge.h"

#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanAPI.h"
#include "Cemu/Logging/CemuLogging.h"

#include <algorithm>
#include <chrono>
#include <utility>
#include <vector>

namespace
{
bool s_deviceFeatureEnabled = false;
bool s_deviceFp16Enabled = false;
VkInstance s_instance = VK_NULL_HANDLE;
VkPhysicalDevice s_physicalDevice = VK_NULL_HANDLE;
VkDevice s_device = VK_NULL_HANDLE;
VkQueue s_queue = VK_NULL_HANDLE;
uint32_t s_queueFamily = VK_QUEUE_FAMILY_IGNORED;
PFN_vkGetInstanceProcAddr s_getInstanceProcAddr = nullptr;

VkSwapchainKHR s_swapchain = VK_NULL_HANDLE;
VkExtent2D s_extent{};
std::vector<VkImage> s_swapchainImages;
bool s_swapchainCompatible = false;
LsfgNxRuntime* s_runtime = nullptr;
bool s_initAttempted = false;
uint32_t s_runtimeCapacity = 0;
float s_runtimeFlowScale = 0.0f;
bool s_runtimePerformance = true;
bool s_runtimeLsfg4 = false;
bool s_runtimeFp16 = false;

bool s_generatedLast = false;
SwitchLSFGScheduler s_scheduler;

void DestroyRuntime()
{
	if (!s_runtime)
		return;
	lsfg_nx_destroy(s_runtime);
	s_runtime = nullptr;
	s_runtimeCapacity = 0;
}

void ResetSwapchain()
{
	DestroyRuntime();
	s_swapchain = VK_NULL_HANDLE;
	s_extent = {};
	s_swapchainImages.clear();
	s_swapchainCompatible = false;
	s_initAttempted = false;
	s_generatedLast = false;
	s_scheduler.Reset();
	SwitchLSFG_SetAvailable(false);
	SwitchLSFG_SetHighRatePassthrough(false);
	SwitchLSFG_SetLastGeneratedCount(0);
}

double MonotonicSec()
{
	const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
	return static_cast<double>(ns) * 1e-9;
}

uint32_t CurrentDisplayRefreshHz()
{
	return static_cast<uint32_t>(std::max(60, SwitchPlatform_DisplayRefreshRate()));
}

bool TryCreateRuntime(VkQueue queue, const SwitchLSFGConfig& config, uint32_t capacity)
{
#if defined(__SWITCH2__)
	const bool allowFp16 = config.useFp16 && s_deviceFp16Enabled;
#else
	const bool allowFp16 = false;
#endif
	if (s_runtime &&
		(s_runtimeCapacity != capacity || s_runtimeFlowScale != config.flowScale ||
			s_runtimePerformance != config.performanceMode || s_runtimeLsfg4 != config.lsfg4 || s_runtimeFp16 != allowFp16))
	{
		DestroyRuntime();
		s_initAttempted = false;
	}
	if (s_runtime)
		return true;
	if (s_initAttempted || !s_swapchainCompatible || queue != s_queue ||
		!s_instance || !s_physicalDevice || !s_device || !s_getInstanceProcAddr ||
		s_swapchainImages.size() < 3)
		return false;

	s_initAttempted = true;
	const LsfgNxCreateInfo info{
		.instance = s_instance,
		.physical_device = s_physicalDevice,
		.device = s_device,
		.queue = s_queue,
		.queue_family_index = s_queueFamily,
		.get_instance_proc_addr = s_getInstanceProcAddr,
		.swapchain = s_swapchain,
		.extent = s_extent,
		.swapchain_images = s_swapchainImages.data(),
		.swapchain_image_count = static_cast<uint32_t>(s_swapchainImages.size()),
		.shader_dll_path = SwitchLSFG_DllPath(),
		.pipeline_cache_path = nullptr,
		.flow_scale = config.flowScale,
		.performance_mode = config.performanceMode,
		.max_generated_frames = capacity,
		.allow_fp16 = allowFp16,
		.allow_lsfg4 = config.lsfg4,
	};
	s_runtime = lsfg_nx_create(&info);
	if (s_runtime)
	{
		s_runtimeCapacity = capacity;
		s_runtimeFlowScale = config.flowScale;
		s_runtimePerformance = config.performanceMode;
		s_runtimeLsfg4 = config.lsfg4;
		s_runtimeFp16 = allowFp16;
		cemuLog_log(LogType::Force, "LSFG: lsfg-vk ready at {}x{} (cap {}x, flow {}, {}, {})",
			s_extent.width, s_extent.height, capacity + 1u, config.flowScale,
			config.performanceMode ? "performance" : "quality", allowFp16 ? "fp16" : "fp32");
	}
	else
	{
		cemuLog_log(LogType::Force, "LSFG: lsfg-vk could not start (check Lossless.dll or device support)");
	}
	return s_runtime != nullptr;
}
} // namespace

bool SwitchLSFG_PrepareDeviceFeatures(VkPhysicalDevice physicalDevice, void*& featureChain,
	VkPhysicalDeviceTimelineSemaphoreFeatures& timelineFeature,
	VkPhysicalDeviceShaderFloat16Int8Features& fp16Feature)
{
	s_deviceFeatureEnabled = false;
	s_deviceFp16Enabled = false;
	if (!SwitchLSFG_IsPrepared())
		return false;

	VkPhysicalDeviceProperties properties{};
	vkGetPhysicalDeviceProperties(physicalDevice, &properties);
	if (properties.apiVersion < VK_API_VERSION_1_2)
		return false;

	VkPhysicalDeviceTimelineSemaphoreFeatures supportedTimeline{
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES,
	};
	VkPhysicalDeviceShaderFloat16Int8Features supportedFp16{
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES,
	};
	supportedTimeline.pNext = &supportedFp16;
	VkPhysicalDeviceFeatures2 features{
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
		.pNext = &supportedTimeline,
	};
	vkGetPhysicalDeviceFeatures2(physicalDevice, &features);
	if (!supportedTimeline.timelineSemaphore)
		return false;

	timelineFeature = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES,
		.pNext = featureChain,
		.timelineSemaphore = VK_TRUE,
	};
	featureChain = &timelineFeature;
	s_deviceFeatureEnabled = true;

#if defined(__SWITCH2__)
	if (SwitchLSFG_WantsFp16() && supportedFp16.shaderFloat16)
	{
		fp16Feature = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES,
			.pNext = featureChain,
			.shaderFloat16 = VK_TRUE,
		};
		featureChain = &fp16Feature;
		s_deviceFp16Enabled = true;
	}
#else
	(void)fp16Feature;
#endif
	return true;
}

void SwitchLSFG_SetDevice(VkInstance instance, VkPhysicalDevice physicalDevice, VkDevice device,
	VkQueue queue, uint32_t queueFamily, PFN_vkGetInstanceProcAddr getInstanceProcAddr)
{
	s_instance = instance;
	s_physicalDevice = physicalDevice;
	s_device = device;
	s_queue = queue;
	s_queueFamily = queueFamily;
	s_getInstanceProcAddr = getInstanceProcAddr;
	if (!s_deviceFeatureEnabled)
		SwitchLSFG_SetAvailable(false);
}

void SwitchLSFG_ResetDevice()
{
	ResetSwapchain();
	s_instance = VK_NULL_HANDLE;
	s_physicalDevice = VK_NULL_HANDLE;
	s_device = VK_NULL_HANDLE;
	s_queue = VK_NULL_HANDLE;
	s_queueFamily = VK_QUEUE_FAMILY_IGNORED;
	s_getInstanceProcAddr = nullptr;
	s_deviceFeatureEnabled = false;
	s_deviceFp16Enabled = false;
	SwitchLSFG_SetHighRateSource(false);
}

bool SwitchLSFG_AdjustSwapchainCreateInfo(bool mainWindow, VkSwapchainCreateInfoKHR& createInfo,
	const VkSurfaceCapabilitiesKHR& capabilities)
{
	if (!mainWindow || !SwitchLSFG_IsPrepared() || !s_deviceFeatureEnabled || !SwitchLSFG_IsInstalled())
		return false;

	constexpr VkImageUsageFlags transferUsage =
		VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	if ((capabilities.supportedUsageFlags & transferUsage) != transferUsage)
		return false;

	VkFormatProperties swapchainProperties{};
	VkFormatProperties rgbaProperties{};
	vkGetPhysicalDeviceFormatProperties(s_physicalDevice, createInfo.imageFormat, &swapchainProperties);
	vkGetPhysicalDeviceFormatProperties(s_physicalDevice, VK_FORMAT_R8G8B8A8_UNORM, &rgbaProperties);
	constexpr VkFormatFeatureFlags copyFeatures =
		VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
	if ((swapchainProperties.optimalTilingFeatures & copyFeatures) != copyFeatures ||
		(rgbaProperties.optimalTilingFeatures & copyFeatures) != copyFeatures)
		return false;

	createInfo.imageUsage |= transferUsage;
	uint32_t desiredImages = createInfo.minImageCount + 2;
	if (capabilities.maxImageCount)
		desiredImages = std::min(desiredImages, capabilities.maxImageCount);
	createInfo.minImageCount = std::max(createInfo.minImageCount, desiredImages);
	createInfo.presentMode = VK_PRESENT_MODE_FIFO_KHR;
	return true;
}

void SwitchLSFG_AttachSwapchain(bool mainWindow, VkSwapchainKHR swapchain, VkExtent2D extent,
	const VkImage* images, uint32_t imageCount, bool compatible)
{
	if (!mainWindow)
		return;
	ResetSwapchain();
	s_swapchain = swapchain;
	s_extent = extent;
	s_swapchainCompatible = compatible && imageCount >= 3;
	if (images && imageCount)
		s_swapchainImages.assign(images, images + imageCount);
	SwitchLSFG_SetAvailable(s_swapchainCompatible);
}

void SwitchLSFG_DetachSwapchain(VkSwapchainKHR swapchain)
{
	if (swapchain && swapchain == s_swapchain)
		ResetSwapchain();
}

bool SwitchLSFG_Present(VkQueue queue, const VkPresentInfoKHR& presentInfo, VkResult& result,
	bool hasGameFrame)
{
	SwitchLSFG_SetLastGeneratedCount(0);
	const bool resetSession = SwitchLSFG_TakeSessionReset();
	if (resetSession)
	{
		DestroyRuntime();
		s_initAttempted = false;
		s_scheduler.Reset();
		s_generatedLast = false;
	}

	const bool generatedLast = std::exchange(s_generatedLast, false);
	if (!s_swapchainCompatible || presentInfo.swapchainCount != 1 || !presentInfo.pSwapchains ||
		presentInfo.pSwapchains[0] != s_swapchain)
		return false;

	const SwitchLSFGConfig config = SwitchLSFG_GetConfig();
	const bool enabled = SwitchLSFG_IsEnabled();
	const bool active = enabled && !SwitchLSFG_IsFastForward();
	const uint32_t speedState = SwitchLSFG_GetSpeedControlState();

	const SwitchLSFGSchedulerConfig schedCfg{
		.mode = config.mode,
		.multiplier = config.multiplier,
		.targetFps = config.targetFps,
		.displayRefreshHz = CurrentDisplayRefreshHz(),
	};
	s_scheduler.Configure(schedCfg);

	const double nowSec = MonotonicSec();
	const SwitchLSFGFramePlan plan = s_scheduler.Evaluate(
		nowSec, active, hasGameFrame, speedState, resetSession);

#if defined(__SWITCH2__)
	// Against 60 Hz whatever the display runs at, kept while frame generation is on so a swapchain
	// resize triggered by switching docked output to 120 Hz does not drop back to 60 Hz mid-session.
	if (!enabled)
		SwitchLSFG_SetHighRateSource(false);
	else if (active && plan.smoothedSourceFps >= 44.0f)
		SwitchLSFG_SetHighRateSource(true);
#endif

	if (!active)
	{
		if (!enabled)
		{
			DestroyRuntime();
			s_initAttempted = false;
		}
		SwitchLSFG_SetHighRatePassthrough(false);
		return false;
	}

	if (plan.highRatePassthrough && !plan.updateHistory)
	{
		SwitchLSFG_SetHighRatePassthrough(true);
		return false;
	}

	if (!plan.updateHistory)
	{
		if (!hasGameFrame)
			s_generatedLast = generatedLast;
		SwitchLSFG_SetHighRatePassthrough(false);
		return false;
	}

	SwitchLSFG_SetHighRatePassthrough(plan.highRatePassthrough);
	const uint32_t capacity = SwitchLSFGScheduler::RequiredGeneratedCapacity(schedCfg);
	const bool freshRuntime = !s_runtime;
	if (!TryCreateRuntime(queue, config, capacity))
	{
		SwitchLSFG_SetAvailable(false);
		return false;
	}
	if (!freshRuntime && (!generatedLast || plan.resetHistory))
		lsfg_nx_reset_history(s_runtime);

	uint32_t generatedPresented = 0;
	if (lsfg_nx_present(s_runtime, queue, &presentInfo,
			plan.count > 0u ? plan.timestamps.data() : nullptr, plan.count,
			&generatedPresented, &result))
	{
		if (result == VK_ERROR_INITIALIZATION_FAILED)
		{
			cemuLog_log(LogType::Force, "LSFG: frame generation failed, turned off");
			DestroyRuntime();
			SwitchLSFG_SetAvailable(false);
			SwitchLSFG_SetLastGeneratedCount(0);
			result = VK_ERROR_OUT_OF_DATE_KHR;
			return true;
		}
		SwitchLSFG_SetLastGeneratedCount(generatedPresented);
		s_generatedLast = true;
		return true;
	}

	SwitchLSFG_SetLastGeneratedCount(0);
	SwitchLSFG_SetAvailable(false);
	return false;
}
