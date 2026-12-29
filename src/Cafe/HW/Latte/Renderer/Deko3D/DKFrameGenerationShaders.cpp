// Copyright 2026 Dolphin Emulator Project
// Copyright 2026 PalindromicBreadLoaf (palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-2.0-or-later

#include "DKFrameGenerator.h"
#include "platform/switch/SwitchLSFG.h"

#include <chrono>
#include <fstream>
#include <stdexcept>
#include <thread>
#include <vector>

#include <fmt/format.h>
#include <lsfg/common/cache_format.hpp>
#include <lsfg/common/cache_store.hpp>
#include <lsfg/common/error.hpp>
#include <lsfg/common/prepare.hpp>
#include <lsfg/common/sha256.hpp>
#include <lsfg/common/version.hpp>

namespace Deko3D::FrameGeneration
{
	std::string GetCacheRoot()
	{
#if defined(__SWITCH2__)
		// (uam2rt's Ampere code, apart from the Switch's)
		return "sdmc:/switch/cemu/lsfg/Cache/Drako3D/v2";
#else
		return "sdmc:/switch/cemu/lsfg/Cache/Deko3D/v2";
#endif
	}

	PreparedShaders PrepareShaders(bool performance, bool request_fp16, bool request_lsfg4, const std::atomic_bool& cancel)
	{
		PreparedShaders result;
		try
		{
			if (cancel.load(std::memory_order_acquire))
			{
				result.cancelled = true;
				return result;
			}

			const auto t0 = std::chrono::steady_clock::now();
			std::ifstream file(SwitchLSFG_DllPath(), std::ios::binary | std::ios::ate);
			const auto size = file ? file.tellg() : std::streampos(-1);
			if (size <= 0 || size > 512 * 1024 * 1024)
			{
				result.error = "Lossless.dll could not be read";
				return result;
			}
			std::vector<u8> image(static_cast<size_t>(size));
			file.seekg(0);
			if (!file.read(reinterpret_cast<char*>(image.data()), image.size()))
			{
				result.error = "Lossless.dll could not be read";
				return result;
			}

			result.used_lsfg4 = request_lsfg4 && lsfg::shaders::has_lsfg4(image);
			const auto digest = lsfg::sha256(image);
			const auto t1 = std::chrono::steady_clock::now();
			result.read_hash_ms = static_cast<u32>(
				std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count());

			const std::string cache_root = GetCacheRoot();
			auto try_precision = [&](lsfg::shaders::Precision shader_precision, lsfg::cache::Precision cache_precision,
									 std::string& out_dir, std::string& out_err, bool& out_cache_hit) -> bool {
				out_cache_hit = false;
				lsfg::prepare::Options options;
				options.precision = shader_precision;
				options.graph.performance = performance;
				options.graph.lsfg4 = result.used_lsfg4;

				const auto key = lsfg::cache::cache_key({
					image,
					lsfg::cache::extractor_version,
					lsfg::version::spirv_cross_revision,
					lsfg::version::uam_revision,
					options.translation.glsl_version,
					lsfg::cache::pack_options(cache_precision, options.graph),
					lsfg::cache::backend_abi_version,
				});
				out_dir = lsfg::cache::directory_for(cache_root, key);

				lsfg::cache::Loaded cached;
				if (lsfg::succeeded(lsfg::cache::read(out_dir, cached)) &&
					cached.header.dll_hash == digest &&
					cached.header.dll_size == image.size() &&
					cached.header.shader_precision == static_cast<u32>(cache_precision) &&
					lsfg::cache::pack_options(cache_precision, lsfg::cache::configuration(cached.header)) ==
						lsfg::cache::pack_options(cache_precision, options.graph))
				{
					out_cache_hit = true;
					return true;
				}

				lsfg::prepare::Result prepared;
				const auto status = lsfg::prepare::run(image, options, prepared, [&](const auto&) {
					if (cancel.load(std::memory_order_acquire))
						throw std::runtime_error("LSFG shader preparation cancelled");
					// Let the emulator's own shader compiler take UAM between modules.
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				});
				if (cancel.load(std::memory_order_acquire))
					return false;
				if (!lsfg::succeeded(status))
				{
					out_err = fmt::format("LSFG shaders could not be prepared ({})", lsfg::error_name(status));
					return false;
				}

				std::error_code fs_error;
				fs::create_directories(out_dir, fs_error);
				if (fs_error ||
					!lsfg::succeeded(lsfg::cache::write(out_dir, prepared.contents)) ||
					!lsfg::succeeded(lsfg::cache::read(out_dir, cached)) ||
					!lsfg::cache::same_modules(cached, prepared.contents))
				{
					out_err = "LSFG shader cache could not be saved and verified";
					return false;
				}
				return true;
			};

#if defined(__SWITCH2__)
			// On Switch 2 (uam2rt), attempt FP16 if requested and fall back cleanly to FP32 if rejected.
			if (request_fp16)
			{
				std::string fp16_dir, fp16_err;
				bool hit = false;
				if (try_precision(lsfg::shaders::Precision::low, lsfg::cache::Precision::low,
								  fp16_dir, fp16_err, hit))
				{
					result.directory = std::move(fp16_dir);
					result.used_fp16 = true;
					result.cache_hit = hit;
					result.prepare_ms = static_cast<u32>(
						std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t1).count());
					result.cancelled = cancel.load(std::memory_order_acquire);
					return result;
				}
				if (cancel.load(std::memory_order_acquire))
				{
					result.cancelled = true;
					return result;
				}
			}
#else
			(void)request_fp16;
#endif

			std::string fp32_dir, fp32_err;
			bool hit = false;
			if (try_precision(lsfg::shaders::Precision::high, lsfg::cache::Precision::high,
							  fp32_dir, fp32_err, hit))
			{
				result.directory = std::move(fp32_dir);
				result.used_fp16 = false;
				result.cache_hit = hit;
				result.prepare_ms = static_cast<u32>(
					std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t1).count());
				result.cancelled = cancel.load(std::memory_order_acquire);
				return result;
			}

			result.cancelled = cancel.load(std::memory_order_acquire);
			if (!result.cancelled)
				result.error = std::move(fp32_err);
		}
		catch (const std::exception& error)
		{
			result.cancelled = cancel.load(std::memory_order_acquire);
			if (!result.cancelled)
				result.error = error.what();
		}
		return result;
	}
} // namespace Deko3D::FrameGeneration
