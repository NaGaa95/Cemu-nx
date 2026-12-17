// SPDX-License-Identifier: GPL-3.0-or-later

#include "DKMakoPost.h"
#include "DKCommandBufferManager.h"
#include "DKContext.h"
#include "DKMemoryTracker.h"
#include "UamBridge.h"
#include "Cafe/HW/Latte/Renderer/MakoShaders.h"
#include "Cafe/HW/Latte/Renderer/MakoSmaaTables.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>

namespace Deko3D
{
	namespace
	{
		constexpr u32 kDkshMagic = 0x48534b44u;
		constexpr u32 kUniformStride = AlignUp(static_cast<u32>(32), static_cast<u32>(DK_UNIFORM_BUF_ALIGNMENT));

		struct DkshHeader
		{
			u32 magic;
			u32 headerSize;
			u32 controlSize;
			u32 codeSize;
			u32 programsOffset;
			u32 programs;
		};

		struct ScaleUniforms
		{
			sint32 srcOffset[2];
			sint32 srcSize[2];
			sint32 dstSize[2];
			float sharpness;
			float pad0;
		};
		static_assert(sizeof(ScaleUniforms) == 32);

		dk::UniqueMemBlock AllocBlock(u32 size, u32 flags, std::string_view label)
		{
			const u32 aligned = AlignUp(size, static_cast<u32>(DK_MEMBLOCK_ALIGNMENT));
			if (aligned == 0)
				return {};
			dk::UniqueMemBlock block = dk::MemBlockMaker{g_dk_context->GetDevice(), aligned}
										   .setFlags(flags)
										   .create();
			if (block)
				MemoryTracker::RegisterMemBlock(block, label);
			return std::move(block);
		}

		void FreeBlock(dk::UniqueMemBlock& block)
		{
			if (!block)
				return;
			MemoryTracker::UnregisterMemBlock(block);
			DeferMemBlockDestruction(std::move(block));
		}

		bool UploadRgbaLut(DkCmdBuf cmdbuf, u32 width, u32 height, const u8* rgba, std::unique_ptr<DKImage>& outImage)
		{
			auto image = DKImage::Create(width, height, DkImageFormat_RGBA8_Unorm, DkImageFlags_Usage2DEngine);
			if (!image)
				return false;
			const u32 byteSize = width * height * 4u;
			dk::UniqueMemBlock staging = AllocBlock(byteSize, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached,
													"MAKO LUT upload");
			if (!staging)
				return false;
			std::memcpy(staging.getCpuAddr(), rgba, byteSize);
			const DkImageView view = image->MakeView();
			const DkImageRect region{0, 0, 0, width, height, 1};
			const DkCopyBuf copyBuf{staging.getGpuAddr(), width * 4u, 0};
			dkCmdBufCopyBufferToImage(cmdbuf, &copyBuf, &view, &region, 0);
			g_dk_command_buffer_mgr->NotifyCpuUpload();
			FreeBlock(staging);
			outImage = std::move(image);
			return true;
		}

		bool ParseDksh(const std::vector<u8>& binary, DkshHeader& header)
		{
			if (binary.size() < sizeof(DkshHeader))
				return false;
			std::memcpy(&header, binary.data(), sizeof(DkshHeader));
			return header.magic == kDkshMagic &&
				   header.headerSize >= sizeof(DkshHeader) &&
				   header.controlSize <= binary.size() &&
				   header.codeSize > 0 &&
				   header.codeSize <= binary.size() - header.controlSize &&
				   header.programs >= 1;
		}
	} // namespace

	DKMakoPost::~DKMakoPost()
	{
		m_areaTex.reset();
		m_searchTex.reset();
		m_edges.reset();
		m_weights.reset();
		m_smaaOut.reset();
		m_scaleOut.reset();
		FreeBlock(m_descriptorMemory);
		FreeBlock(m_uniformMemory);
		FreeBlock(m_scaleCodeMemory);
		FreeBlock(m_smaaCodeMemory);
	}

	bool DKMakoPost::EnsureCommonResources()
	{
		if (m_descriptorMemory && m_uniformMemory)
			return true;
		if (m_commonFailed)
			return false;

		const u32 imageDescBytes = kTotalImageDescriptors * static_cast<u32>(sizeof(DkImageDescriptor));
		const u32 samplerDescBytes = kSamplerCount * static_cast<u32>(sizeof(DkSamplerDescriptor));
		m_descriptorMemory = AllocBlock(imageDescBytes + samplerDescBytes,
										DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached,
										"MAKO descriptors");
		m_uniformMemory = AllocBlock(kRingSlots * kUniformStride,
									 DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached,
									 "MAKO uniforms");
		if (!m_descriptorMemory || !m_uniformMemory)
		{
			FreeBlock(m_descriptorMemory);
			FreeBlock(m_uniformMemory);
			m_commonFailed = true;
			return false;
		}

		auto* samplers = reinterpret_cast<DkSamplerDescriptor*>(
			static_cast<u8*>(m_descriptorMemory.getCpuAddr()) + imageDescBytes);

		DkSampler linear{};
		dkSamplerDefaults(&linear);
		linear.minFilter = DkFilter_Linear;
		linear.magFilter = DkFilter_Linear;
		linear.mipFilter = DkMipFilter_Nearest;
		for (auto& wrap : linear.wrapMode)
			wrap = DkWrapMode_ClampToEdge;
		dkSamplerDescriptorInitialize(&samplers[kSamplerLinear], &linear);

		DkSampler nearest{};
		dkSamplerDefaults(&nearest);
		nearest.minFilter = DkFilter_Nearest;
		nearest.magFilter = DkFilter_Nearest;
		nearest.mipFilter = DkMipFilter_Nearest;
		for (auto& wrap : nearest.wrapMode)
			wrap = DkWrapMode_ClampToEdge;
		dkSamplerDescriptorInitialize(&samplers[kSamplerNearest], &nearest);

		return true;
	}

	bool DKMakoPost::CompileComputeShader(const char* source, const char* label, std::vector<u8>& outBinary)
	{
		size_t size = 0;
		char* log = nullptr;
		std::unique_ptr<void, decltype(&std::free)> raw(UamCompileGlsl(source, UamStage_Compute, &size, &log), &std::free);
		std::unique_ptr<char, decltype(&std::free)> diag(log, &std::free);
		if (!raw || size == 0)
		{
			cemuLog_log(LogType::Force, "Deko3D MAKO: failed to compile {}: {}", label, log ? log : "unknown error");
			return false;
		}
		outBinary.assign(static_cast<const u8*>(raw.get()), static_cast<const u8*>(raw.get()) + size);
		DkshHeader header{};
		if (!ParseDksh(outBinary, header))
		{
			cemuLog_log(LogType::Force, "Deko3D MAKO: invalid DKSH produced for {}", label);
			outBinary.clear();
			return false;
		}
		return true;
	}

	bool DKMakoPost::EnsureScaleShader()
	{
		if (m_scaleShader.valid)
			return true;
		if (m_scaleAttempted)
			return false;
		m_scaleAttempted = true;

		std::vector<u8> binary;
		if (!CompileComputeShader(MakoShaders::kDekoScaleComp, "mako_scale", binary))
			return false;

		DkshHeader header{};
		ParseDksh(binary, header);
		const u32 codeBytes = AlignUp(header.codeSize, static_cast<u32>(DK_SHADER_CODE_ALIGNMENT)) +
							  static_cast<u32>(DK_SHADER_CODE_UNUSABLE_SIZE);
		m_scaleCodeMemory = AllocBlock(codeBytes,
									   DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code,
									   "MAKO scaler shader");
		if (!m_scaleCodeMemory)
			return false;

		std::memcpy(m_scaleCodeMemory.getCpuAddr(), binary.data() + header.controlSize, header.codeSize);
		m_scaleShader.control.assign(binary.begin(), binary.begin() + header.controlSize);
		DkShaderMaker maker{};
		dkShaderMakerDefaults(&maker, m_scaleCodeMemory, 0);
		maker.control = m_scaleShader.control.data();
		dkShaderInitialize(&m_scaleShader.shader, &maker);
		if (!dkShaderIsValid(&m_scaleShader.shader))
		{
			cemuLog_log(LogType::Force, "Deko3D MAKO: Deko3D rejected mako_scale shader");
			FreeBlock(m_scaleCodeMemory);
			m_scaleShader.control.clear();
			return false;
		}
		m_scaleShader.valid = true;
		return true;
	}

	bool DKMakoPost::EnsureSmaaShaders()
	{
		if (m_smaaShaders[0].valid && m_smaaShaders[1].valid && m_smaaShaders[2].valid)
			return true;
		if (m_smaaAttempted)
			return false;
		m_smaaAttempted = true;

		static constexpr const char* kDefines[3] = {
			"MAKO_SMAA_EDGES",
			"MAKO_SMAA_WEIGHTS",
			"MAKO_SMAA_BLEND",
		};
		static constexpr const char* kLabels[3] = {
			"mako_smaa_edges",
			"mako_smaa_weights",
			"mako_smaa_blend",
		};

		std::array<std::vector<u8>, 3> binaries;
		std::array<DkshHeader, 3> headers{};
		std::array<u32, 3> offsets{};
		u32 totalCode = 0;

		for (size_t i = 0; i < 3; ++i)
		{
			std::string src = "#version 460 core\n#define ";
			src += kDefines[i];
			src += " 1\n";
			src += MakoShaders::kDekoSmaaCompBody;
			if (!CompileComputeShader(src.c_str(), kLabels[i], binaries[i]))
				return false;
			ParseDksh(binaries[i], headers[i]);
			offsets[i] = AlignUp(totalCode, static_cast<u32>(DK_SHADER_CODE_ALIGNMENT));
			totalCode = offsets[i] + headers[i].codeSize;
		}
		totalCode += static_cast<u32>(DK_SHADER_CODE_UNUSABLE_SIZE);

		m_smaaCodeMemory = AllocBlock(totalCode,
									  DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code,
									  "MAKO SMAA shaders");
		if (!m_smaaCodeMemory)
			return false;

		u8* codeBase = static_cast<u8*>(m_smaaCodeMemory.getCpuAddr());
		for (size_t i = 0; i < 3; ++i)
		{
			std::memcpy(codeBase + offsets[i], binaries[i].data() + headers[i].controlSize, headers[i].codeSize);
			m_smaaShaders[i].control.assign(binaries[i].begin(), binaries[i].begin() + headers[i].controlSize);
			DkShaderMaker maker{};
			dkShaderMakerDefaults(&maker, m_smaaCodeMemory, offsets[i]);
			maker.control = m_smaaShaders[i].control.data();
			dkShaderInitialize(&m_smaaShaders[i].shader, &maker);
			if (!dkShaderIsValid(&m_smaaShaders[i].shader))
			{
				cemuLog_log(LogType::Force, "Deko3D MAKO: Deko3D rejected {}", kLabels[i]);
				FreeBlock(m_smaaCodeMemory);
				for (auto& s : m_smaaShaders)
				{
					s.control.clear();
					s.valid = false;
				}
				return false;
			}
			m_smaaShaders[i].valid = true;
		}
		return true;
	}

	bool DKMakoPost::EnsureSmaaLuts(DkCmdBuf cmdbuf)
	{
		if (m_areaTex && m_searchTex)
			return true;
		if (m_smaaLutsFailed)
			return false;

		using namespace mako::layer::embedded;
		std::vector<u8> areaRgba(static_cast<size_t>(smaaAreaTableWidth) * smaaAreaTableHeight * 4u);
		for (size_t i = 0; i < static_cast<size_t>(smaaAreaTableWidth) * smaaAreaTableHeight; ++i)
		{
			areaRgba[i * 4u + 0u] = smaaAreaTable[i * 2u + 0u];
			areaRgba[i * 4u + 1u] = smaaAreaTable[i * 2u + 1u];
			areaRgba[i * 4u + 2u] = 0u;
			areaRgba[i * 4u + 3u] = 255u;
		}

		std::vector<u8> searchRgba(static_cast<size_t>(smaaSearchTableWidth) * smaaSearchTableHeight * 4u);
		for (size_t i = 0; i < static_cast<size_t>(smaaSearchTableWidth) * smaaSearchTableHeight; ++i)
		{
			searchRgba[i * 4u + 0u] = smaaSearchTable[i];
			searchRgba[i * 4u + 1u] = 0u;
			searchRgba[i * 4u + 2u] = 0u;
			searchRgba[i * 4u + 3u] = 255u;
		}

		if (!UploadRgbaLut(cmdbuf, smaaAreaTableWidth, smaaAreaTableHeight, areaRgba.data(), m_areaTex) ||
			!UploadRgbaLut(cmdbuf, smaaSearchTableWidth, smaaSearchTableHeight, searchRgba.data(), m_searchTex))
		{
			m_areaTex.reset();
			m_searchTex.reset();
			m_smaaLutsFailed = true;
			return false;
		}
		dkCmdBufBarrier(cmdbuf, DkBarrier_Full, DkInvalidateFlags_Image);
		return true;
	}

	bool DKMakoPost::EnsureTarget(std::unique_ptr<DKImage>& target, u32 width, u32 height)
	{
		if (target && target->Width() == width && target->Height() == height)
			return true;
		target = DKImage::Create(width, height, DkImageFormat_RGBA8_Unorm,
								 DkImageFlags_UsageLoadStore | DkImageFlags_Usage2DEngine);
		return target != nullptr;
	}

	bool DKMakoPost::Process(DkCmdBuf cmdbuf, const DkImageView& srcView, u32 srcW, u32 srcH, u32 dstW, u32 dstH,
							 const SwitchMakoPostConfig& cfg, DkImageView& outView, bool& outScaled)
	{
		outScaled = false;
		if (!cfg.smaaEnabled && !cfg.scalerEnabled)
			return false;
		if (!cmdbuf || !srcView.pImage || srcW == 0 || srcH == 0 || dstW == 0 || dstH == 0)
			return false;
		if (srcW > 4096 || srcH > 4096 || dstW > 4096 || dstH > 4096)
			return false;

		const bool wantSmaa = cfg.smaaEnabled;
		const bool wantScale = cfg.scalerEnabled && (srcW < dstW || srcH < dstH);
		if (!wantSmaa && !wantScale)
			return false;

		if (!EnsureCommonResources())
			return false;

		const bool runSmaa = wantSmaa && EnsureSmaaShaders() && EnsureSmaaLuts(cmdbuf) &&
							 EnsureTarget(m_edges, srcW, srcH) &&
							 EnsureTarget(m_weights, srcW, srcH) &&
							 EnsureTarget(m_smaaOut, srcW, srcH);
		const bool runScale = wantScale && EnsureScaleShader() && EnsureTarget(m_scaleOut, dstW, dstH);
		if (!runSmaa && !runScale)
			return false;

		const u32 slot = m_ringCursor;
		m_ringCursor = (m_ringCursor + 1u) % kRingSlots;
		const u32 baseIdx = slot * kDescriptorsPerSlot;
		auto* descTable = static_cast<DkImageDescriptor*>(m_descriptorMemory.getCpuAddr());
		u32 nextIdx = baseIdx;

		auto writeImageDesc = [&](const DkImageView& view, bool storage) -> u32 {
			const u32 idx = nextIdx++;
			dkImageDescriptorInitialize(&descTable[idx], &view, storage, false);
			return idx;
		};

		const u32 imageDescBytes = kTotalImageDescriptors * static_cast<u32>(sizeof(DkImageDescriptor));
		dkCmdBufBindImageDescriptorSet(cmdbuf, m_descriptorMemory.getGpuAddr(), kTotalImageDescriptors);
		dkCmdBufBindSamplerDescriptorSet(cmdbuf, m_descriptorMemory.getGpuAddr() + imageDescBytes, kSamplerCount);
		dkCmdBufBarrier(cmdbuf, DkBarrier_Full,
						DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors | DkInvalidateFlags_Shader);

		DkImageView currentView = srcView;
		u32 currentW = srcW;
		u32 currentH = srcH;

		if (runSmaa)
		{
			const DkImageView edgesView = m_edges->MakeView();
			const DkImageView weightsView = m_weights->MakeView();
			const DkImageView smaaOutView = m_smaaOut->MakeView();
			const DkImageView areaView = m_areaTex->MakeView();
			const DkImageView searchView = m_searchTex->MakeView();

			const u32 srcSampled = writeImageDesc(currentView, false);
			const u32 edgesSampled = writeImageDesc(edgesView, false);
			const u32 weightsSampled = writeImageDesc(weightsView, false);
			const u32 areaSampled = writeImageDesc(areaView, false);
			const u32 searchSampled = writeImageDesc(searchView, false);
			const u32 edgesStorage = writeImageDesc(edgesView, true);
			const u32 weightsStorage = writeImageDesc(weightsView, true);
			const u32 smaaOutStorage = writeImageDesc(smaaOutView, true);

			const u32 gx = (currentW + 7u) / 8u;
			const u32 gy = (currentH + 7u) / 8u;

			// Pass 1: Edge detection
			{
				const DkResHandle tex0 = dkMakeTextureHandle(srcSampled, kSamplerNearest);
				const DkResHandle img0 = dkMakeImageHandle(edgesStorage);
				const DkShader* sh = &m_smaaShaders[0].shader;
				dkCmdBufBindShaders(cmdbuf, DkStageFlag_Compute, &sh, 1);
				dkCmdBufBindTextures(cmdbuf, DkStage_Compute, 0, &tex0, 1);
				dkCmdBufBindImages(cmdbuf, DkStage_Compute, 0, &img0, 1);
				dkCmdBufDispatchCompute(cmdbuf, gx, gy, 1);
				dkCmdBufBarrier(cmdbuf, DkBarrier_Primitives, DkInvalidateFlags_Image);
			}

			// Pass 2: Blending weight calculation
			{
				const DkResHandle texs[3] = {
					dkMakeTextureHandle(edgesSampled, kSamplerLinear),
					dkMakeTextureHandle(areaSampled, kSamplerLinear),
					dkMakeTextureHandle(searchSampled, kSamplerNearest),
				};
				const DkResHandle img0 = dkMakeImageHandle(weightsStorage);
				const DkShader* sh = &m_smaaShaders[1].shader;
				dkCmdBufBindShaders(cmdbuf, DkStageFlag_Compute, &sh, 1);
				dkCmdBufBindTextures(cmdbuf, DkStage_Compute, 0, texs, 3);
				dkCmdBufBindImages(cmdbuf, DkStage_Compute, 0, &img0, 1);
				dkCmdBufDispatchCompute(cmdbuf, gx, gy, 1);
				dkCmdBufBarrier(cmdbuf, DkBarrier_Primitives, DkInvalidateFlags_Image);
			}

			// Pass 3: Neighborhood blending
			{
				const DkResHandle texs[2] = {
					dkMakeTextureHandle(srcSampled, kSamplerLinear),
					dkMakeTextureHandle(weightsSampled, kSamplerLinear),
				};
				const DkResHandle img0 = dkMakeImageHandle(smaaOutStorage);
				const DkShader* sh = &m_smaaShaders[2].shader;
				dkCmdBufBindShaders(cmdbuf, DkStageFlag_Compute, &sh, 1);
				dkCmdBufBindTextures(cmdbuf, DkStage_Compute, 0, texs, 2);
				dkCmdBufBindImages(cmdbuf, DkStage_Compute, 0, &img0, 1);
				dkCmdBufDispatchCompute(cmdbuf, gx, gy, 1);
				dkCmdBufBarrier(cmdbuf, DkBarrier_Primitives, DkInvalidateFlags_Image);
			}

			currentView = smaaOutView;
		}

		if (runScale)
		{
			const DkImageView scaleOutView = m_scaleOut->MakeView();
			const u32 srcSampled = writeImageDesc(currentView, false);
			const u32 dstStorage = writeImageDesc(scaleOutView, true);

			const ScaleUniforms cb{
				{0, 0},
				{static_cast<sint32>(currentW), static_cast<sint32>(currentH)},
				{static_cast<sint32>(dstW), static_cast<sint32>(dstH)},
				std::clamp(static_cast<float>(cfg.scalerSharpness) / 100.0f, 0.0f, 1.0f),
				0.0f,
			};
			const u32 cbOffset = slot * kUniformStride;
			std::memcpy(static_cast<u8*>(m_uniformMemory.getCpuAddr()) + cbOffset, &cb, sizeof(cb));

			const DkResHandle tex0 = dkMakeTextureHandle(srcSampled, kSamplerLinear);
			const DkResHandle img0 = dkMakeImageHandle(dstStorage);
			const DkShader* sh = &m_scaleShader.shader;
			dkCmdBufBindShaders(cmdbuf, DkStageFlag_Compute, &sh, 1);
			dkCmdBufBindTextures(cmdbuf, DkStage_Compute, 0, &tex0, 1);
			dkCmdBufBindImages(cmdbuf, DkStage_Compute, 0, &img0, 1);
			dkCmdBufBindUniformBuffer(cmdbuf, DkStage_Compute, 0, m_uniformMemory.getGpuAddr() + cbOffset, kUniformStride);
			dkCmdBufDispatchCompute(cmdbuf, (dstW + 7u) / 8u, (dstH + 7u) / 8u, 1);
			dkCmdBufBarrier(cmdbuf, DkBarrier_Primitives, DkInvalidateFlags_Image);

			currentView = scaleOutView;
			outScaled = true;
		}

		dkCmdBufBarrier(cmdbuf, DkBarrier_Primitives, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);
		outView = currentView;
		return true;
	}
} // namespace Deko3D
