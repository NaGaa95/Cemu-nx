// Copyright 2026 Dolphin Emulator Project
// Copyright 2026 PalindromicBreadLoaf (palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "DKImage.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <string>

namespace Deko3D
{
	struct FrameGenerationConfig
	{
		bool performance = true;
		u32 generated_frames = 1; // 1..3 (2x..4x)
		u32 flow_scale = 4;
		bool use_fp16 = false; // Switch 2 (__SWITCH2__) only
		bool lsfg4 = false;	   // as the shaders were prepared
	};

	struct FrameRect
	{
		int left, top, width, height;
		int GetWidth() const
		{
			return width;
		}
		int GetHeight() const
		{
			return height;
		}
	};

	class FrameGenerator
	{
	  public:
		virtual ~FrameGenerator() = default;
		virtual const DKImage* GetInputTarget(u32 width, u32 height) = 0;
		// Generates up to `count` intermediate frames at normalized `timestamps` in (0, 1).
		// Returns the number of generated frames ready for presentation (0 during warmup or when count == 0).
		virtual u32 Generate(const DKImage* frame, const FrameRect& rect, const float* timestamps, u32 count) = 0;
		virtual const DKImage* GetGeneratedFrame(u32 index) const = 0;
		virtual u32 GetGeneratedFrameCount() const = 0;
		virtual std::chrono::nanoseconds GetDisplayInterval() const = 0;
		virtual bool Failed() const = 0;
		virtual void Reset() = 0;
	};

	std::unique_ptr<FrameGenerator> CreateFrameGenerator(const FrameGenerationConfig& config, const std::string& directory);
	void InvalidateCachedState();

	namespace FrameGeneration
	{
		struct PreparedShaders
		{
			std::string directory;
			std::string error;
			bool cancelled = false;
			bool used_fp16 = false;
			bool used_lsfg4 = false;
			bool cache_hit = false;
			u32 read_hash_ms = 0;
			u32 prepare_ms = 0;
		};

		std::string GetCacheRoot();
		// LSFG 4 needs the Lossless.dll of Lossless Scaling 3.3 or later: with an older one it prepares LSFG 3.1.
		PreparedShaders PrepareShaders(bool performance, bool request_fp16, bool request_lsfg4, const std::atomic_bool& cancel);
	} // namespace FrameGeneration
} // namespace Deko3D
