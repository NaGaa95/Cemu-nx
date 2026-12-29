// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "platform/switch/SwitchLSFGScheduler.h"

#include <cstdint>
#include <vulkan/vulkan_core.h>

struct SwitchLSFGConfig
{
	bool prepared = false;
	SwitchLSFGMode mode = SwitchLSFGMode::Adaptive;
	uint32_t multiplier = 2; // 2..4 (Fixed mode multiplier)
	uint32_t targetFps = 0;  // 0 = auto display refresh, or 50/60/90/120
#if defined(__SWITCH2__)
	float flowScale = 0.5f;
#else
	float flowScale = 0.25f;
#endif
	bool performanceMode = true;
	bool lsfg4 = false; // LSFG 4 if Lossless.dll has it, else LSFG 3.1
	bool useFp16 = false; // Switch 2 (__SWITCH2__) only; forced false on Switch 1
	bool highRefresh120Hz = false; // Switch 2 docked 120 Hz trigger
};

// Open MAKO post-processing settings (completely independent of LSFG / Lossless.dll).
struct SwitchMakoPostConfig
{
	bool scalerEnabled = false;
	uint32_t scalerSharpness = 50; // 0..100
	bool smaaEnabled = false;
};

// Lossless.dll: sdmc:/config/lsfg/, the folder homebrew share, first, then Cemu's own.
const char* SwitchLSFG_DllPath();
bool SwitchLSFG_IsInstalled();
// Whether it has shaders in half precision: Lossless Scaling 3.3 and later do not.
bool SwitchLSFG_HasFp16();

void SwitchLSFG_Configure(const SwitchLSFGConfig& config, bool deko3d);
SwitchLSFGConfig SwitchLSFG_GetConfig();

// Runtime-changeable LSFG settings (called from the in-game quick menu).
void SwitchLSFG_SetMode(SwitchLSFGMode mode);
void SwitchLSFG_SetMultiplier(uint32_t multiplier);
void SwitchLSFG_SetTargetFps(uint32_t targetFps);
void SwitchLSFG_SetFlowScale(float flowScale);
void SwitchLSFG_SetPerformanceMode(bool performanceMode);
void SwitchLSFG_SetLsfg4(bool lsfg4);
void SwitchLSFG_SetHighRefresh120Hz(bool enabled);

// Open MAKO Spatial Scaler & SMAA 1x (always live, independent of Lossless.dll).
void SwitchLSFG_ConfigureMakoPost(const SwitchMakoPostConfig& config);
SwitchMakoPostConfig SwitchLSFG_GetMakoPostConfig();

// Fast-forward state tracking for the scheduler (pauses generation while fast-forwarding).
void SwitchLSFG_SetFastForward(bool enabled);
bool SwitchLSFG_IsFastForward();
uint32_t SwitchLSFG_GetSpeedControlState();

// Per-frame signaling between LatteRenderTarget and the renderer/SaltyNX.
void SwitchLSFG_SetNextFrameIsNew(bool isNew);
bool SwitchLSFG_TakeNextFrameIsNew();
void SwitchLSFG_SetLastGeneratedCount(uint32_t count);
uint32_t SwitchLSFG_TakeLastGeneratedCount();

// Internal status setters used by Vulkan and Deko3D backends.
void SwitchLSFG_SetAvailable(bool available);
void SwitchLSFG_SetHighRatePassthrough(bool highRate);
void SwitchLSFG_SetHighRateSource(bool highRate);
bool SwitchLSFG_TakeSessionReset();

bool SwitchLSFG_IsPrepared();
bool SwitchLSFG_IsAvailable();
bool SwitchLSFG_IsEnabled();
bool SwitchLSFG_IsHighRatePassthrough();
// A 50/60 FPS game while frame generation is on (kept until it is off): the Switch 2's docked 120 Hz trigger.
bool SwitchLSFG_IsHighRateSource();
bool SwitchLSFG_WantsFp16();
bool SwitchLSFG_IsHighRefresh120Hz();
void SwitchLSFG_RequestEnabled(bool enabled);

// Vulkan backend hooks (implemented in SwitchLSFG.cpp when ENABLE_VULKAN is set).
bool SwitchLSFG_PrepareDeviceFeatures(VkPhysicalDevice physicalDevice, void*& featureChain,
	VkPhysicalDeviceTimelineSemaphoreFeatures& timelineFeature,
	VkPhysicalDeviceShaderFloat16Int8Features& fp16Feature);
void SwitchLSFG_SetDevice(VkInstance instance, VkPhysicalDevice physicalDevice, VkDevice device,
	VkQueue queue, uint32_t queueFamily, PFN_vkGetInstanceProcAddr getInstanceProcAddr);
void SwitchLSFG_ResetDevice();

bool SwitchLSFG_AdjustSwapchainCreateInfo(bool mainWindow, VkSwapchainCreateInfoKHR& createInfo,
	const VkSurfaceCapabilitiesKHR& capabilities);
void SwitchLSFG_AttachSwapchain(bool mainWindow, VkSwapchainKHR swapchain, VkExtent2D extent,
	const VkImage* images, uint32_t imageCount, bool compatible);
void SwitchLSFG_DetachSwapchain(VkSwapchainKHR swapchain);

bool SwitchLSFG_Present(VkQueue queue, const VkPresentInfoKHR& presentInfo, VkResult& result,
	bool hasGameFrame = true);
