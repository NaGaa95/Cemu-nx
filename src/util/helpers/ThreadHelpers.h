#pragma once
#include <functional>
#include <memory>
#include <system_error>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>

#if defined(__SWITCH__)
#include <pthread.h>
#include "platform/switch/SwitchThread.h"
#endif

template<typename Function, typename... Args>
void cemuCreateDetachedThread(Function&& function, Args&&... args)
{
#if defined(__SWITCH__)
	auto bound = [callable = std::decay_t<Function>(std::forward<Function>(function)),
		arguments = std::tuple<std::decay_t<Args>...>(std::forward<Args>(args)...)]() mutable {
		std::apply(
			[&callable](auto&&... unpacked) {
				std::invoke(std::move(callable), std::forward<decltype(unpacked)>(unpacked)...);
			},
			std::move(arguments));
	};
	using Task = decltype(bound);
	auto task = std::make_unique<Task>(std::move(bound));

	SwitchThread_JoinDetached();
	pthread_t thread{};
	const int error = pthread_create(&thread, nullptr,
		[](void* opaque) -> void* {
			auto ownedTask = std::unique_ptr<Task>(static_cast<Task*>(opaque));
			try
			{
				std::invoke(std::move(*ownedTask));
			}
			catch (...)
			{
				std::terminate();
			}
			SwitchThread_DetachedDone();
			return nullptr;
		}, task.get());
	if (error != 0)
		throw std::system_error(error, std::generic_category(), "failed to create detached thread");
	task.release();
#else
	std::thread(std::forward<Function>(function), std::forward<Args>(args)...).detach();
#endif
}
