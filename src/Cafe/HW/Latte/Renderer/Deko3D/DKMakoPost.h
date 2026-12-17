// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "DKCommon.h"
#include "DKImage.h"
#include "platform/switch/SwitchLSFG.h"

#include <array>
#include <memory>
#include <vector>

namespace Deko3D
{
	// Open MAKO SMAA 1x (HIGH) + Spatial Scaler compute post-processor for Deko3D / Drako3D.
	// Completely independent of LSFG and Lossless.dll.
	class DKMakoPost
	{
	  public:
		DKMakoPost() = default;
		~DKMakoPost();

		DKMakoPost(const DKMakoPost&) = delete;
		DKMakoPost& operator=(const DKMakoPost&) = delete;

		// Runs enabled MAKO passes (SMAA first at src size, then Spatial Scaler if src < dst).
		// On return true, outView holds the resulting 2D RGBA8 image view to present and
		// outScaled indicates whether the Spatial Scaler upscaled the image to (dstW, dstH).
		// Returns false if neither pass ran (or on allocation/compilation failure); caller
		// should present the original source view unchanged.
		// NOTE: Changes the active compute descriptor sets; caller must invalidate cached state.
		bool Process(DkCmdBuf cmdbuf, const DkImageView& srcView, u32 srcW, u32 srcH, u32 dstW, u32 dstH,
					 const SwitchMakoPostConfig& cfg, DkImageView& outView, bool& outScaled);

	  private:
		static constexpr u32 kRingSlots = 16;
		static constexpr u32 kDescriptorsPerSlot = 16;
		static constexpr u32 kTotalImageDescriptors = kRingSlots * kDescriptorsPerSlot;
		static constexpr u32 kSamplerLinear = 0;
		static constexpr u32 kSamplerNearest = 1;
		static constexpr u32 kSamplerCount = 2;

		struct CompiledShader
		{
			std::vector<u8> control;
			DkShader shader{};
			bool valid = false;
		};

		bool EnsureCommonResources();
		bool EnsureScaleShader();
		bool EnsureSmaaShaders();
		bool EnsureSmaaLuts(DkCmdBuf cmdbuf);
		bool EnsureTarget(std::unique_ptr<DKImage>& target, u32 width, u32 height);
		bool CompileComputeShader(const char* source, const char* label, std::vector<u8>& outBinary);

		dk::UniqueMemBlock m_descriptorMemory;
		dk::UniqueMemBlock m_uniformMemory;
		dk::UniqueMemBlock m_scaleCodeMemory;
		dk::UniqueMemBlock m_smaaCodeMemory;

		CompiledShader m_scaleShader;
		std::array<CompiledShader, 3> m_smaaShaders; // 0=edges, 1=weights, 2=blend

		bool m_commonFailed = false;
		bool m_scaleAttempted = false;
		bool m_smaaAttempted = false;
		bool m_smaaLutsFailed = false;

		std::unique_ptr<DKImage> m_areaTex;
		std::unique_ptr<DKImage> m_searchTex;
		std::unique_ptr<DKImage> m_edges;
		std::unique_ptr<DKImage> m_weights;
		std::unique_ptr<DKImage> m_smaaOut;
		std::unique_ptr<DKImage> m_scaleOut;

		u32 m_ringCursor = 0;
	};
} // namespace Deko3D
