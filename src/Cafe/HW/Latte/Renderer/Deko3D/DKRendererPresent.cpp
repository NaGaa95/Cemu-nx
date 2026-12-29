#include "DKRendererInternal.h"
#include "config/CemuConfig.h"
#include "config/ActiveSettings.h"
#include "WindowSystem.h"
#include "platform/switch/SwitchLSFG.h"
#include "platform/switch/SwitchLSFGDeko.h"
#include "platform/switch/SwitchPlatform.h"
#include "platform/switch/SwitchSwkbd.h"
#include "platform/switch/SwitchThread.h"
#if defined(__SWITCH2__)
extern "C"
{
#include <switch/display/native_window.h>
}
#endif

using namespace Deko3D;

namespace
{
	u32 CurrentDisplayRefreshHz()
	{
		const int hz = SwitchPlatform_DisplayRefreshRate();
#if defined(__SWITCH2__)
		return static_cast<u32>(std::clamp(hz, 40, 120));
#else
		(void)hz;
		return 60u;
#endif
	}

	double MonotonicSeconds()
	{
		return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
	}
} // namespace

void Deko3DRenderer::State::BindDisplay(bool guest)
{
	auto view = (guest ? *guestDisplay : ActiveDisplay()).MakeView();
	const DkImageView* target = &view;
	dkCmdBufBindRenderTargets(Cmd(), &target, 1, nullptr);
	Invalidate();
}

void Deko3DRenderer::State::BindUtility(const DKShaderProgram* vertex, const DKShaderProgram* fragment, bool blend)
{
	Invalidate();
	vertex->code->PrepareForUse(Cmd());
	fragment->code->PrepareForUse(Cmd());
	const DkShader* shaders[]{&vertex->shader, &fragment->shader};
	dkCmdBufBindShaders(Cmd(), DkStageFlag_GraphicsMask, shaders, 2);
	DkRasterizerState raster;
	dkRasterizerStateDefaults(&raster);
	raster.cullMode = DkFace_None;
	dkCmdBufBindRasterizerState(Cmd(), &raster);
	DkDepthStencilState depth;
	dkDepthStencilStateDefaults(&depth);
	depth.depthTestEnable = false;
	depth.depthWriteEnable = false;
	dkCmdBufBindDepthStencilState(Cmd(), &depth);
	DkColorState color;
	dkColorStateDefaults(&color);
	color.blendEnableMask = blend ? 1 : 0;
	dkCmdBufBindColorState(Cmd(), &color);
	const DkColorWriteState write{0xf};
	dkCmdBufBindColorWriteState(Cmd(), &write);
	DkBlendState blending;
	dkBlendStateDefaults(&blending);
	blending.srcAlphaBlendFactor = DkBlendFactor_One;
	blending.dstAlphaBlendFactor = DkBlendFactor_InvSrcAlpha;
	BindBlendStates({&blending, 1});
	DkMultisampleState multisample;
	dkMultisampleStateDefaults(&multisample);
	dkCmdBufBindMultisampleState(Cmd(), &multisample);
	dkCmdBufSetPrimitiveRestart(Cmd(), false, ~0u);
	dkCmdBufSetSampleMask(Cmd(), 0xffff);
	FlushDescriptors();
	Invalidate();
}

bool Deko3DRenderer::BeginFrame(bool mainWindow)
{
	if (HandleAppletSuspension())
		return false;
	if (!mainWindow && m_state->guestSwapchain)
	{
		if (!m_state->guestCompositeStarted)
		{
			m_state->BindDisplay(true);
			const DkScissor scissor{0, 0, m_state->guestDisplay->Width(), m_state->guestDisplay->Height()};
			dkCmdBufSetScissors(m_state->Cmd(), 0, &scissor, 1);
			const float black[4]{};
			dkCmdBufClearColor(m_state->Cmd(), 0, DkColorMask_RGBA, black);
			m_state->guestCompositeStarted = true;
		}
		return true;
	}
	if (!mainWindow && !SwitchPlatform_IsGamePadOutputActive())
		return false;
	if (!m_state->compositeStarted)
	{
		m_state->activeDisplay = (m_state->frameGenerator && !m_state->frameGenerator->Failed() && SwitchLSFG_IsEnabled())
									 ? m_state->frameGenerator->GetInputTarget(m_state->display->Width(), m_state->display->Height())
									 : nullptr;
		m_state->BindDisplay();
		const auto& target = m_state->ActiveDisplay();
		const DkScissor scissor{0, 0, target.Width(), target.Height()};
		dkCmdBufSetScissors(m_state->Cmd(), 0, &scissor, 1);
		const float black[4]{};
		dkCmdBufClearColor(m_state->Cmd(), 0, DkColorMask_RGBA, black);
		m_state->compositeStarted = true;
	}
	return true;
}

void Deko3DRenderer::ClearColorbuffer(bool padView)
{
	if (!BeginFrame(!padView))
		return;
	const bool guest = padView && m_state->guestSwapchain;
	const auto& target = guest ? *m_state->guestDisplay : m_state->ActiveDisplay();
	m_state->BindDisplay(guest);
	int x = 0, y = 0, width = target.Width(), height = target.Height();
	if (!guest)
		SwitchPlatform_GetGamePadViewRegion(padView, target.Width(), target.Height(), x, y, width, height);
	const DkScissor scissor{static_cast<u32>(x), static_cast<u32>(y), static_cast<u32>(width), static_cast<u32>(height)};
	dkCmdBufSetScissors(m_state->Cmd(), 0, &scissor, 1);
	const float black[4]{};
	dkCmdBufClearColor(m_state->Cmd(), 0, DkColorMask_RGBA, black);
}

void Deko3DRenderer::DrawEmptyFrame(bool mainWindow)
{
	if (BeginFrame(mainWindow))
		SwapBuffers(mainWindow, !mainWindow);
}

void Deko3DRenderer::DrawBackbufferQuad(LatteTextureView* source, RendererOutputShader* shader,
										bool linear, sint32 x, sint32 y, sint32 width, sint32 height, bool padView, bool clear)
{
	if ((!padView && SwitchPlatform_IsGamePadOnly()) || !BeginFrame(!padView))
		return;
	auto* texture = static_cast<LatteTextureViewDK*>(source);
	auto& state = *m_state;
	const bool guest = padView && state.guestSwapchain;
	const auto& target = guest ? *state.guestDisplay : state.ActiveDisplay();
	state.TextureBarrier(*texture->Texture(), false);
	if (!guest && SwitchPlatform_IsGamePadCompositeActive())
		SwitchPlatform_GetGamePadImageRect(padView, target.Width(), target.Height(),
										   source->baseTexture->width, source->baseTexture->height, x, y, width, height);
	if (clear)
		ClearColorbuffer(padView);
	DkImageView presentView = texture->MakeView();
	if (!guest && source->dim == Latte::E_DIM::DIM_2D && !source->baseTexture->isDepth && width > 0 && height > 0)
	{
		const SwitchMakoPostConfig makoCfg = SwitchLSFG_GetMakoPostConfig();
		if (makoCfg.smaaEnabled || makoCfg.scalerEnabled)
		{
			sint32 effW = 0, effH = 0;
			source->baseTexture->GetEffectiveSize(effW, effH, source->firstMip);
			if (effW > 0 && effH > 0)
			{
				if (!state.makoPost)
					state.makoPost = std::make_unique<DKMakoPost>();
				DkImageView processedView{};
				bool makoScaled = false;
				if (state.makoPost->Process(state.Cmd(), presentView, static_cast<u32>(effW), static_cast<u32>(effH),
											static_cast<u32>(width), static_cast<u32>(height), makoCfg, processedView, makoScaled))
				{
					state.Invalidate();
					presentView = processedView;
					if (makoScaled)
					{
						if (shader == RendererOutputShader::s_bicubic_shader || shader == RendererOutputShader::s_hermit_shader)
						{
							shader = RendererOutputShader::s_copy_shader;
							linear = false;
						}
						else if (shader == RendererOutputShader::s_bicubic_shader_ud || shader == RendererOutputShader::s_hermit_shader_ud)
						{
							shader = RendererOutputShader::s_copy_shader_ud;
							linear = false;
						}
						else if (shader == RendererOutputShader::s_copy_shader || shader == RendererOutputShader::s_copy_shader_ud)
						{
							linear = false;
						}
					}
				}
			}
		}
	}
	const auto* vertex = static_cast<RendererShaderDK*>(shader->GetVertexShader())->GetProgram();
	const auto* fragment = static_cast<RendererShaderDK*>(shader->GetFragmentShader())->GetProgram();
	if (!vertex || !fragment)
		return;
	DkSampler sampler;
	dkSamplerDefaults(&sampler);
	sampler.minFilter = sampler.magFilter = linear ? DkFilter_Linear : DkFilter_Nearest;
	for (auto& wrap : sampler.wrapMode)
		wrap = DkWrapMode_ClampToEdge;
	const u32 samplerID = state.Sampler(sampler);
	const auto parameters = shader->FillUniformBlockBuffer(*source, {width, height}, padView);
	DkResHandle handle;
	UploadAllocation uniforms;
	while (true)
	{
		const u64 fence = g_dk_command_buffer_mgr->GetCurrentFenceCounter();
		handle = state.TextureHandle(presentView, samplerID);
		uniforms = state.Upload({reinterpret_cast<const u8*>(&parameters), sizeof(parameters)});
		if (fence == g_dk_command_buffer_mgr->GetCurrentFenceCounter())
			break;
	}
	state.BindDisplay(guest);
	state.BindUtility(vertex, fragment, false);
	const DkViewport viewport{static_cast<float>(x), static_cast<float>(y), static_cast<float>(width), static_cast<float>(height), 0, 1};
	const DkScissor scissor{0, 0, target.Width(), target.Height()};
	SetViewport(state.Cmd(), viewport);
	dkCmdBufSetScissors(state.Cmd(), 0, &scissor, 1);
	const DkBufExtents buffer{uniforms.gpu, uniforms.size};
	if (fragment->bindings.uniforms[1] >= 0)
		dkCmdBufBindUniformBuffers(state.Cmd(), DkStage_Fragment, fragment->bindings.uniforms[1], &buffer, 1);
	if (fragment->bindings.textures[0] >= 0)
		dkCmdBufBindTextures(state.Cmd(), DkStage_Fragment, fragment->bindings.textures[0], &handle, 1);
	dkCmdBufDraw(state.Cmd(), DkPrimitive_Triangles, 6, 1, 0, 0);
	if (!guest)
		state.gameFrame = true;
}

void Deko3DRenderer::State::PollFrameGeneration(bool allowDestroyGenerator)
{
	try
	{
		if (framePreparation.valid() && framePreparation.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
		{
			framePreparationThread.reset();
			const FrameGeneration::PreparedShaders prepared = framePreparation.get();
			const size_t doneSlot = (framePrepPerformance ? 1u : 0u) | (framePrepFp16 ? 2u : 0u) | (framePrepLsfg4 ? 4u : 0u);
			if (!prepared.cancelled)
			{
				if (!prepared.error.empty() || prepared.directory.empty())
				{
					frameGenFailed = true;
					SwitchLSFGDeko_SetAvailable(false);
					cemuLog_log(LogType::Force, "Deko3D frame generation: {}",
								prepared.error.empty() ? "Shader preparation failed" : prepared.error);
				}
				else
				{
					frameShaderCache[doneSlot] = {true, prepared.directory, prepared.used_fp16, prepared.used_lsfg4};
					frameGenFailed = false;
					SwitchLSFGDeko_SetAvailable(true);
					cemuLog_log(LogType::Force,
								"Deko3D frame generation: LSFG {} shaders ready (perf={}, fp16={}, cacheHit={}, hash={}ms, prep={}ms)",
								prepared.used_lsfg4 ? "4" : "3.1", framePrepPerformance, prepared.used_fp16, prepared.cache_hit,
								prepared.read_hash_ms, prepared.prepare_ms);
				}
			}
		}

		const SwitchLSFGConfig cfg = SwitchLSFG_GetConfig();
		const bool enabled = SwitchLSFG_IsEnabled();
		if (!cfg.prepared || shutdown)
		{
			SwitchLSFGDeko_SetPreparing(false);
			return;
		}

		const SwitchLSFGDekoConfig dekoCfg = SwitchLSFGDeko_GetConfig();
		const bool wantPerf = dekoCfg.performance;
#if defined(__SWITCH2__)
		const bool wantFp16 = dekoCfg.useFp16;
#else
		const bool wantFp16 = false;
#endif
		const bool wantLsfg4 = dekoCfg.lsfg4;
		const u32 wantFlowDenom = dekoCfg.flowDenominator;
		const SwitchLSFGSchedulerConfig schedCfg{
			.mode = cfg.mode,
			.multiplier = cfg.multiplier,
			.targetFps = cfg.targetFps,
			.displayRefreshHz = CurrentDisplayRefreshHz(),
		};
		const u32 wantCapacity = std::clamp(SwitchLSFGScheduler::RequiredGeneratedCapacity(schedCfg), 1u, 3u);
		const size_t wantSlot = (wantPerf ? 1u : 0u) | (wantFp16 ? 2u : 0u) | (wantLsfg4 ? 4u : 0u);

		if (frameShaderCache[wantSlot].valid)
		{
			if (framePreparedSlot != static_cast<int>(wantSlot))
			{
				framePreparedDir = frameShaderCache[wantSlot].directory;
				framePreparedFp16 = frameShaderCache[wantSlot].usedFp16;
				framePreparedLsfg4 = frameShaderCache[wantSlot].usedLsfg4;
				framePreparedSlot = static_cast<int>(wantSlot);
			}
		}
		else
		{
			framePreparedDir.clear();
			framePreparedFp16 = false;
			framePreparedLsfg4 = false;
			framePreparedSlot = -1;
			if (framePreparation.valid())
			{
				if (framePrepPerformance != wantPerf || framePrepFp16 != wantFp16 || framePrepLsfg4 != wantLsfg4)
					framePreparationCancel.store(true, std::memory_order_release);
			}
			else if (!frameGenFailed || framePrepPerformance != wantPerf || framePrepFp16 != wantFp16 || framePrepLsfg4 != wantLsfg4)
			{
				// Pre-warm shaders in the background whenever LSFG is prepared (even while disabled).
				frameGenFailed = false;
				framePreparationCancel.store(false, std::memory_order_release);
				framePrepPerformance = wantPerf;
				framePrepFp16 = wantFp16;
				framePrepLsfg4 = wantLsfg4;
				std::atomic_bool* cancelFlag = &framePreparationCancel;
				auto task = std::make_shared<std::packaged_task<FrameGeneration::PreparedShaders()>>(
					[wantPerf, wantFp16, wantLsfg4, cancelFlag] {
						SwitchThread_AllowHelperCore("Deko3D frame generation shaders");
						return FrameGeneration::PrepareShaders(wantPerf, wantFp16, wantLsfg4, *cancelFlag);
					});
				framePreparation = task->get_future();
				framePreparationThread = std::make_unique<ShaderThread>([task] { (*task)(); });
			}
		}

		SwitchLSFGDeko_SetPreparing(enabled && framePreparedDir.empty() && framePreparation.valid());

		if (enabled && !framePreparedDir.empty())
		{
			const bool needsRebuild = !frameGenerator || frameGenerator->Failed() ||
									  frameGenPerformance != wantPerf ||
									  frameGenFp16 != framePreparedFp16 ||
									  frameGenLsfg4 != framePreparedLsfg4 ||
									  frameGenFlowDenominator != wantFlowDenom ||
									  frameGenCapacity != wantCapacity;
			if (needsRebuild && allowDestroyGenerator)
			{
				frameGenerator.reset();
				const FrameGenerationConfig genCfg{wantPerf, wantCapacity, wantFlowDenom, framePreparedFp16, framePreparedLsfg4};
				frameGenerator = CreateFrameGenerator(genCfg, framePreparedDir);
				if (frameGenerator)
				{
					frameGenPerformance = wantPerf;
					frameGenFp16 = framePreparedFp16;
					frameGenLsfg4 = framePreparedLsfg4;
					frameGenFlowDenominator = wantFlowDenom;
					frameGenCapacity = wantCapacity;
					frameGenFailed = false;
					frameGeneratedLast = false;
					frameScheduler.Reset();
					SwitchLSFGDeko_SetAvailable(true);
				}
				else
				{
					frameGenFailed = true;
					SwitchLSFGDeko_SetAvailable(false);
				}
			}
		}
	} catch (const std::exception& error)
	{
		framePreparationCancel.store(true, std::memory_order_release);
		if (framePreparation.valid())
			framePreparation.wait();
		framePreparationThread.reset();
		framePreparation = {};
		frameGenFailed = true;
		SwitchLSFGDeko_SetPreparing(false);
		SwitchLSFGDeko_SetAvailable(false);
		if (allowDestroyGenerator)
		{
			activeDisplay = nullptr;
			frameGenerator.reset();
		}
		cemuLog_log(LogType::Force, "Deko3D frame generation: {}", error.what());
	}
}

u32 Deko3DRenderer::State::GenerateFrame(bool hasNewFrame)
{
	const SwitchLSFGConfig cfg = SwitchLSFG_GetConfig();
	const bool enabled = SwitchLSFG_IsEnabled();
	const bool resetSession = SwitchLSFG_TakeSessionReset();
	const bool generatedLast = std::exchange(frameGeneratedLast, false);
	const bool active = enabled && frameGenerator && !frameGenerator->Failed() && !SwitchLSFG_IsFastForward();

	const SwitchLSFGSchedulerConfig schedCfg{
		.mode = cfg.mode,
		.multiplier = cfg.multiplier,
		.targetFps = cfg.targetFps,
		.displayRefreshHz = CurrentDisplayRefreshHz(),
	};
	frameScheduler.Configure(schedCfg);

	const SwitchLSFGFramePlan plan = frameScheduler.Evaluate(
		MonotonicSeconds(), active, hasNewFrame, SwitchLSFG_GetSpeedControlState(), resetSession);

#if defined(__SWITCH2__)
	// (against 60 Hz whatever the display runs at, and kept while frame generation is on)
	if (!enabled)
		SwitchLSFGDeko_SetHighRateSource(false);
	else if (active && plan.smoothedSourceFps >= 44.0f)
		SwitchLSFGDeko_SetHighRateSource(true);
#endif

	if (!active)
	{
		SwitchLSFGDeko_SetHighRate(false);
		if (resetSession && frameGenerator)
			frameGenerator->Reset();
		return 0u;
	}

	if (plan.highRatePassthrough && !plan.updateHistory)
	{
		SwitchLSFGDeko_SetHighRate(true);
		return 0u;
	}

	if (!plan.updateHistory)
	{
		if (!hasNewFrame)
			frameGeneratedLast = generatedLast;
		SwitchLSFGDeko_SetHighRate(false);
		return 0u;
	}

	SwitchLSFGDeko_SetHighRate(plan.highRatePassthrough);
	if (!generatedLast || plan.resetHistory)
		frameGenerator->Reset();

	try
	{
		const auto& source = ActiveDisplay();
		const u32 count = frameGenerator->Generate(
			&source,
			{0, 0, static_cast<int>(source.Width()), static_cast<int>(source.Height())},
			plan.count > 0u ? plan.timestamps.data() : nullptr,
			plan.count);
		frameGeneratedLast = true;
		return count;
	} catch (const std::exception& error)
	{
		SwitchLSFGDeko_SetAvailable(false);
		frameGenFailed = true;
		activeDisplay = nullptr;
		frameGenerator.reset();
		InvalidateCachedState();
		cemuLog_log(LogType::Force, "Deko3D frame generation: {}", error.what());
		return 0u;
	}
}

void Deko3DRenderer::State::PresentImage(const DKImage& image, DKSwapChain* target)
{
	auto& chain = target ? *target : *swapchain;
	const int slot = chain.Acquire();
	if (slot < 0)
		throw std::runtime_error("Deko3D could not acquire a presentation image");
	auto source = image.MakeView();
	DkImageView destination;
	dkImageViewDefaults(&destination, &chain.GetImage(slot));
	const DkImageRect region{0, 0, 0, std::min(image.Width(), chain.Width()), std::min(image.Height(), chain.Height()), 1};
	Barrier(DkBarrier_Full, DkInvalidateFlags_Image);
	dkCmdBufBlitImage(Cmd(), &source, &region, &destination, &region, DkBlitFlag_FilterNearest, 0);
	Submit(false, &chain, slot);
}

bool Deko3DRenderer::OpenGuestScreen(void* window)
{
	auto& state = *m_state;
	state.guestSwapchain = DKSwapChain::Create(window);
	if (!state.guestSwapchain)
		return false;
	state.guestDisplay = DKImage::Create(state.guestSwapchain->Width(), state.guestSwapchain->Height(), DkImageFormat_RGBA8_Unorm,
										 DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine);
	if (!state.guestDisplay)
	{
		state.guestSwapchain.reset();
		return false;
	}
	state.guestCompositeStarted = false;
	return true;
}

void Deko3DRenderer::CloseGuestScreen()
{
	auto& state = *m_state;
	if (!state.guestSwapchain)
		return;
	state.Submit(true);
	g_dk_context->WaitIdle();
	state.guestSwapchain.reset();
	state.guestDisplay.reset();
	state.guestCompositeStarted = false;
}

void Deko3DRenderer::State::FollowWindowSize()
{
	// Docking changes the window's size: a new swapchain and display image.
	u32 width = 0, height = 0;
#if defined(__SWITCH2__)
	// (libounce resizes its default window itself, also for the TV's resolution and frame generation: 1440 lines at 120 Hz docked)
	if (R_FAILED(nwindowGetDimensions(nwindowGetDefault(), &width, &height)) || !width || !height)
		return;
#else
	int windowWidth, windowHeight;
	WindowSystem::GetWindowPhysSize(windowWidth, windowHeight);
	width = static_cast<u32>(windowWidth);
	height = static_cast<u32>(windowHeight);
#endif
	if (width == swapchain->Width() && height == swapchain->Height())
		return;
	Submit(true);
	g_dk_context->WaitIdle();
	swapchain.reset();
	SwitchPlatform_ApplyWindowSurfaceSize(width, height);
	swapchain = DKSwapChain::Create();
	if (!swapchain)
		throw std::runtime_error("Deko3D could not recreate the swapchain");
	display = DKImage::Create(swapchain->Width(), swapchain->Height(), DkImageFormat_RGBA8_Unorm,
							  DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine);
	if (!display)
		throw std::bad_alloc();
	if (frameGenerator)
		frameGenerator->Reset();
	activeDisplay = nullptr;
	frameGeneratedLast = false;
	frameScheduler.Reset();
	Invalidate();
}

void Deko3DRenderer::SwapBuffers(bool tv, bool drc)
{
	auto& state = *m_state;
	const bool mainOutput = tv || (drc && SwitchPlatform_IsGamePadOutputActive());
	const bool guestOutput = drc && state.guestSwapchain && state.guestCompositeStarted;
	if (HandleAppletSuspension() || !(mainOutput || guestOutput))
		return;
	if (guestOutput)
	{
		state.PresentImage(*state.guestDisplay, state.guestSwapchain.get());
		state.guestCompositeStarted = false;
		if (!mainOutput)
			return;
	}
	const bool hasNewFrame = SwitchLSFG_TakeNextFrameIsNew();
	SwitchLSFG_SetLastGeneratedCount(0);
	if (SwitchPlatform_TakeGamePadLayoutChange())
	{
		if (state.frameGenerator)
			state.frameGenerator->Reset();
		state.frameGeneratedLast = false;
		state.frameScheduler.Reset();
	}
	state.PollFrameGeneration(state.activeDisplay == nullptr);
	const u32 generatedCount = state.gameFrame ? state.GenerateFrame(hasNewFrame) : 0u;
	state.swapchain->SetVSync(generatedCount > 0u || GetConfig().vsync.GetValue() != 0);
	u32 presentedGenerated = 0u;
	if (generatedCount > 0u && state.frameGenerator)
	{
		for (u32 i = 0; i < generatedCount; ++i)
		{
			if (const DKImage* generatedImage = state.frameGenerator->GetGeneratedFrame(i))
			{
				state.PresentImage(*generatedImage);
				++presentedGenerated;
			}
		}
	}
	SwitchLSFG_SetLastGeneratedCount(presentedGenerated);
	state.PresentImage(state.ActiveDisplay());
	state.activeDisplay = nullptr;
	state.compositeStarted = false;
	state.gameFrame = false;
	state.PollFrameGeneration(true);
	state.FollowWindowSize();
	if (ActiveSettings::FlushGPUCacheOnSwap())
		++state.snapshotEpoch;
	SwitchPlatform_NotifyGameFrameSubmitted();
}
