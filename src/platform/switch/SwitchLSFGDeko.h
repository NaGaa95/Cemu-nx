// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

struct SwitchLSFGDekoConfig
{
	unsigned flowDenominator = 4;
	bool performance = true;
	bool useFp16 = false;
	bool lsfg4 = false;
};

SwitchLSFGDekoConfig SwitchLSFGDeko_GetConfig();
void SwitchLSFGDeko_SetAvailable(bool available);
bool SwitchLSFGDeko_IsPreparing();
void SwitchLSFGDeko_SetPreparing(bool preparing);
void SwitchLSFGDeko_SetHighRate(bool highRate);
// See SwitchLSFG_IsHighRateSource.
void SwitchLSFGDeko_SetHighRateSource(bool highRate);
