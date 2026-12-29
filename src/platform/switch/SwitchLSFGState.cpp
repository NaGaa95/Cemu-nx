// SPDX-License-Identifier: GPL-3.0-or-later

#include "platform/switch/SwitchLSFG.h"

#include <algorithm>
#include <atomic>
#include <cstdio>

#include <lsfg/dll.hpp>

namespace
{
constexpr const char* kSharedShaderDllPath = "/config/lsfg/Lossless.dll";
constexpr const char* kShaderDllPath = "/switch/cemu/lsfg/Lossless.dll";

std::atomic_bool s_installed{false};
std::atomic_bool s_hasFp16{false};
std::atomic_bool s_prepared{false};
std::atomic_bool s_available{false};
std::atomic_bool s_enabledRequested{false};
std::atomic_bool s_highRatePassthrough{false};
std::atomic_bool s_highRateSource{false};
std::atomic_bool s_sessionReset{false};

std::atomic<uint8_t> s_mode{static_cast<uint8_t>(SwitchLSFGMode::Adaptive)};
std::atomic_uint32_t s_multiplier{2};
std::atomic_uint32_t s_targetFps{0};
#if defined(__SWITCH2__)
std::atomic<float> s_flowScale{0.5f};
#else
std::atomic<float> s_flowScale{0.25f};
#endif
std::atomic_bool s_performanceMode{true};
std::atomic_bool s_lsfg4{false};
std::atomic_bool s_useFp16{false};
std::atomic_bool s_highRefresh120Hz{false};

std::atomic_bool s_makoScaler{false};
std::atomic_uint32_t s_makoSharpness{50};
std::atomic_bool s_makoSmaa{false};

// Bit 0 is fast-forward active; upper bits count transitions.
std::atomic_uint32_t s_speedControlState{0};
std::atomic_bool s_nextFrameIsNew{true};
std::atomic_uint32_t s_lastGeneratedCount{0};

bool FileReadable(const char* path)
{
	std::FILE* file = std::fopen(path, "rb");
	if (!file)
		return false;
	std::fclose(file);
	return true;
}

float NormalizeFlowScale(float flowScale)
{
	return flowScale >= 1.0f ? 1.0f : flowScale >= 0.5f ? 0.5f : 0.25f;
}

uint32_t NormalizeTargetFps(uint32_t targetFps)
{
	if (targetFps == 0u)
		return 0u;
#if defined(__SWITCH2__)
	return std::clamp(targetFps, 40u, 120u);
#else
	return std::clamp(targetFps, 40u, 60u);
#endif
}
} // namespace

const char* SwitchLSFG_DllPath()
{
	return !FileReadable(kSharedShaderDllPath) && FileReadable(kShaderDllPath)
		? kShaderDllPath
		: kSharedShaderDllPath;
}

bool SwitchLSFG_IsInstalled()
{
	return s_installed.load(std::memory_order_acquire);
}

bool SwitchLSFG_HasFp16()
{
	return s_hasFp16.load(std::memory_order_acquire);
}

void SwitchLSFG_Configure(const SwitchLSFGConfig& config, bool deko3d)
{
	const bool installed = FileReadable(SwitchLSFG_DllPath());
	const bool prepared = config.prepared && installed;
	s_installed.store(installed, std::memory_order_release);
	s_hasFp16.store(lsfg::dll_has_half_precision(SwitchLSFG_DllPath()), std::memory_order_release);
	s_prepared.store(prepared, std::memory_order_release);
	s_available.store(deko3d && prepared, std::memory_order_release);
	s_enabledRequested.store(false, std::memory_order_release);
	s_highRatePassthrough.store(false, std::memory_order_release);
	s_highRateSource.store(false, std::memory_order_release);
	s_sessionReset.store(true, std::memory_order_release);

	s_mode.store(static_cast<uint8_t>(config.mode == SwitchLSFGMode::Fixed ? SwitchLSFGMode::Fixed : SwitchLSFGMode::Adaptive),
		std::memory_order_release);
	s_multiplier.store(std::clamp(config.multiplier, 2u, 4u), std::memory_order_release);
	s_targetFps.store(NormalizeTargetFps(config.targetFps), std::memory_order_release);
	s_flowScale.store(NormalizeFlowScale(config.flowScale), std::memory_order_release);
	s_performanceMode.store(config.performanceMode, std::memory_order_release);
	s_lsfg4.store(config.lsfg4, std::memory_order_release);
#if defined(__SWITCH2__)
	s_useFp16.store(config.useFp16, std::memory_order_release);
	s_highRefresh120Hz.store(config.highRefresh120Hz, std::memory_order_release);
#else
	// Switch 1 (Maxwell SM 53): neither Deko3D (uam) nor Vulkan (NVK/NAK) supports FP16 or 120 Hz.
	s_useFp16.store(false, std::memory_order_release);
	s_highRefresh120Hz.store(false, std::memory_order_release);
#endif
	s_speedControlState.store(0, std::memory_order_release);
	s_nextFrameIsNew.store(true, std::memory_order_release);
	s_lastGeneratedCount.store(0, std::memory_order_release);
}

SwitchLSFGConfig SwitchLSFG_GetConfig()
{
	SwitchLSFGConfig config;
	config.prepared = s_prepared.load(std::memory_order_acquire);
	config.mode = static_cast<SwitchLSFGMode>(s_mode.load(std::memory_order_acquire));
	config.multiplier = s_multiplier.load(std::memory_order_acquire);
	config.targetFps = s_targetFps.load(std::memory_order_acquire);
	config.flowScale = s_flowScale.load(std::memory_order_acquire);
	config.performanceMode = s_performanceMode.load(std::memory_order_acquire);
	config.lsfg4 = s_lsfg4.load(std::memory_order_acquire);
	config.useFp16 = s_useFp16.load(std::memory_order_acquire);
	config.highRefresh120Hz = s_highRefresh120Hz.load(std::memory_order_acquire);
	return config;
}

void SwitchLSFG_SetMode(SwitchLSFGMode mode)
{
	s_mode.store(static_cast<uint8_t>(mode == SwitchLSFGMode::Fixed ? SwitchLSFGMode::Fixed : SwitchLSFGMode::Adaptive),
		std::memory_order_release);
}

void SwitchLSFG_SetMultiplier(uint32_t multiplier)
{
	s_multiplier.store(std::clamp(multiplier, 2u, 4u), std::memory_order_release);
}

void SwitchLSFG_SetTargetFps(uint32_t targetFps)
{
	s_targetFps.store(NormalizeTargetFps(targetFps), std::memory_order_release);
}

void SwitchLSFG_SetFlowScale(float flowScale)
{
	s_flowScale.store(NormalizeFlowScale(flowScale), std::memory_order_release);
}

void SwitchLSFG_SetPerformanceMode(bool performanceMode)
{
	s_performanceMode.store(performanceMode, std::memory_order_release);
}

void SwitchLSFG_SetLsfg4(bool lsfg4)
{
	s_lsfg4.store(lsfg4, std::memory_order_release);
}

void SwitchLSFG_SetHighRefresh120Hz(bool enabled)
{
#if defined(__SWITCH2__)
	s_highRefresh120Hz.store(enabled, std::memory_order_release);
#else
	(void)enabled;
	s_highRefresh120Hz.store(false, std::memory_order_release);
#endif
}

void SwitchLSFG_ConfigureMakoPost(const SwitchMakoPostConfig& config)
{
	s_makoScaler.store(config.scalerEnabled, std::memory_order_release);
	s_makoSharpness.store(std::clamp(config.scalerSharpness, 0u, 100u), std::memory_order_release);
	s_makoSmaa.store(config.smaaEnabled, std::memory_order_release);
}

SwitchMakoPostConfig SwitchLSFG_GetMakoPostConfig()
{
	SwitchMakoPostConfig config;
	config.scalerEnabled = s_makoScaler.load(std::memory_order_acquire);
	config.scalerSharpness = s_makoSharpness.load(std::memory_order_acquire);
	config.smaaEnabled = s_makoSmaa.load(std::memory_order_acquire);
	return config;
}

void SwitchLSFG_SetFastForward(bool enabled)
{
	uint32_t state = s_speedControlState.load(std::memory_order_relaxed);
	while (((state & 1u) != 0u) != enabled)
	{
		const uint32_t next = ((state + 2u) & ~1u) | (enabled ? 1u : 0u);
		if (s_speedControlState.compare_exchange_weak(state, next, std::memory_order_release, std::memory_order_relaxed))
			break;
	}
}

bool SwitchLSFG_IsFastForward()
{
	return (s_speedControlState.load(std::memory_order_acquire) & 1u) != 0u;
}

uint32_t SwitchLSFG_GetSpeedControlState()
{
	return s_speedControlState.load(std::memory_order_acquire);
}

void SwitchLSFG_SetNextFrameIsNew(bool isNew)
{
	s_nextFrameIsNew.store(isNew, std::memory_order_release);
}

bool SwitchLSFG_TakeNextFrameIsNew()
{
	return s_nextFrameIsNew.exchange(true, std::memory_order_acq_rel);
}

void SwitchLSFG_SetLastGeneratedCount(uint32_t count)
{
	s_lastGeneratedCount.store(count, std::memory_order_release);
}

uint32_t SwitchLSFG_TakeLastGeneratedCount()
{
	return s_lastGeneratedCount.exchange(0, std::memory_order_acq_rel);
}

void SwitchLSFG_SetAvailable(bool available)
{
	const bool ok = available && s_prepared.load(std::memory_order_acquire);
	s_available.store(ok, std::memory_order_release);
	if (!ok)
		s_enabledRequested.store(false, std::memory_order_release);
}

void SwitchLSFG_SetHighRatePassthrough(bool highRate)
{
	s_highRatePassthrough.store(highRate, std::memory_order_release);
}

void SwitchLSFG_SetHighRateSource(bool highRate)
{
	s_highRateSource.store(highRate, std::memory_order_release);
}

bool SwitchLSFG_TakeSessionReset()
{
	return s_sessionReset.exchange(false, std::memory_order_acq_rel);
}

bool SwitchLSFG_IsPrepared()
{
	return s_prepared.load(std::memory_order_acquire);
}

bool SwitchLSFG_IsAvailable()
{
	return s_available.load(std::memory_order_acquire);
}

bool SwitchLSFG_IsEnabled()
{
	return s_prepared.load(std::memory_order_acquire) &&
		s_enabledRequested.load(std::memory_order_acquire);
}

bool SwitchLSFG_IsHighRatePassthrough()
{
	return SwitchLSFG_IsEnabled() &&
		s_highRatePassthrough.load(std::memory_order_acquire);
}

bool SwitchLSFG_IsHighRateSource()
{
	return SwitchLSFG_IsEnabled() &&
		s_highRateSource.load(std::memory_order_acquire);
}

bool SwitchLSFG_WantsFp16()
{
#if defined(__SWITCH2__)
	return s_prepared.load(std::memory_order_acquire) &&
		s_useFp16.load(std::memory_order_acquire);
#else
	return false;
#endif
}

bool SwitchLSFG_IsHighRefresh120Hz()
{
#if defined(__SWITCH2__)
	return s_highRefresh120Hz.load(std::memory_order_acquire);
#else
	return false;
#endif
}

void SwitchLSFG_RequestEnabled(bool enabled)
{
	if (enabled && (!s_prepared.load(std::memory_order_acquire) || !s_available.load(std::memory_order_acquire)))
		return;
	const bool prev = s_enabledRequested.exchange(enabled, std::memory_order_acq_rel);
	if (prev != enabled)
		s_sessionReset.store(true, std::memory_order_release);
}
