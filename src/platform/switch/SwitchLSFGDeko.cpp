// SPDX-License-Identifier: GPL-3.0-or-later

#include "platform/switch/SwitchLSFG.h"
#include "platform/switch/SwitchLSFGDeko.h"

#include <atomic>

namespace
{
	std::atomic_bool s_preparing{false};
} // namespace

SwitchLSFGDekoConfig SwitchLSFGDeko_GetConfig()
{
	const SwitchLSFGConfig cfg = SwitchLSFG_GetConfig();
	SwitchLSFGDekoConfig out;
	out.flowDenominator = cfg.flowScale >= 1.0f ? 1u : cfg.flowScale >= 0.5f ? 2u : 4u;
	out.performance = cfg.performanceMode;
	out.lsfg4 = cfg.lsfg4;
#if defined(__SWITCH2__)
	out.useFp16 = cfg.useFp16;
#else
	out.useFp16 = false;
#endif
	return out;
}

bool SwitchLSFGDeko_IsPreparing()
{
	return s_preparing.load(std::memory_order_acquire);
}

void SwitchLSFGDeko_SetPreparing(bool preparing)
{
	s_preparing.store(preparing, std::memory_order_release);
}

void SwitchLSFGDeko_SetAvailable(bool available)
{
	SwitchLSFG_SetAvailable(available);
}

void SwitchLSFGDeko_SetHighRate(bool highRate)
{
	SwitchLSFG_SetHighRatePassthrough(highRate);
}

void SwitchLSFGDeko_SetHighRateSource(bool highRate)
{
	SwitchLSFG_SetHighRateSource(highRate);
}
