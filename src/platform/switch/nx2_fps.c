// nx2_fps: the frame rate and the resolution for overlays (Nintendo Switch 2), shared by the NX ports. See nx2_fps.h.
// SPDX-License-Identifier: MIT
#if defined(__SWITCH2__)

#include "nx2_fps.h"

#include <stddef.h>
#include <switch/types.h>
#include <switch/arm/counter.h>
#include <switch/kernel/mutex.h>

#define NX2_FPS_MAGIC 0x3130305350464B48ull         // "HKFPS001"
#define NX2_RESOLUTIONS_MAGIC 0x31305345524D4147ull // "GAMRES01"
#define NX2_FPS_COUNTING 0x4u
#define NX2_RESOLUTIONS_SEEN 0xB0u // depth targets, viewports, and a size of them
#define NX2_FRAME_TIMES 10u

typedef struct {
	u16 width, height;
	u32 calls;
} Nx2Resolution;

typedef struct {
	u64 magic;
	u32 version, status;
	u32 sequence; // odd while it is written
	u32 modules, links;
	u32 fps; // pictures of the last whole second
	u64 frames, last_tick;
	u32 frame_ticks[NX2_FRAME_TIMES], next_frame_ticks;
	u32 windows, window_fps[4];
	u32 resolutions_offset;
} Nx2Fps;

typedef struct {
	u64 magic;
	u32 version, status, sequence, variables;
	Nx2Resolution depth[8], viewport[8];
	u32 others[24];
} Nx2Resolutions;

// Nothing else is in the page: kaiHEN can't read one that a service is using.
typedef union {
	struct {
		Nx2Fps fps;
		_Alignas(0x80) Nx2Resolutions resolutions;
	};
	u8 page[0x1000];
} Nx2FpsPage;

_Static_assert(offsetof(Nx2FpsPage, fps.resolutions_offset) == 0x70, "the frame rate's version 2");
_Static_assert(offsetof(Nx2FpsPage, resolutions) == 0x80 && sizeof(Nx2Resolutions) == 0xF8, "the resolutions' version 4");
_Static_assert(sizeof(Nx2FpsPage) == 0x1000, "one page");

static _Alignas(0x1000) volatile Nx2FpsPage s_page = {
	.fps = {.magic = NX2_FPS_MAGIC, .version = 2, .resolutions_offset = offsetof(Nx2FpsPage, resolutions)},
	.resolutions = {.magic = NX2_RESOLUTIONS_MAGIC, .version = 4},
};

static Mutex s_mutex;
static u64 s_second_start;
static u64 s_second_frames;

static void nx2FpsBeginWrite(volatile u32* sequence)
{
	__atomic_store_n(sequence, *sequence + 1, __ATOMIC_RELAXED);
	__atomic_thread_fence(__ATOMIC_RELEASE);
}

static void nx2FpsEndWrite(volatile u32* sequence)
{
	__atomic_store_n(sequence, *sequence + 1, __ATOMIC_RELEASE);
}

static void nx2FpsWriteResolution(u32 width, u32 height, u32 out_width, u32 out_height)
{
	volatile Nx2Resolutions* const sizes = &s_page.resolutions;
	if (sizes->depth[0].width == width && sizes->depth[0].height == height && sizes->viewport[0].width == out_width &&
		sizes->viewport[0].height == out_height)
		return;

	nx2FpsBeginWrite(&sizes->sequence);
	sizes->status = width ? NX2_RESOLUTIONS_SEEN : 0;
	sizes->depth[0].width = (u16)width;
	sizes->depth[0].height = (u16)height;
	sizes->depth[0].calls = width ? 1 : 0;
	sizes->viewport[0].width = (u16)out_width;
	sizes->viewport[0].height = (u16)out_height;
	sizes->viewport[0].calls = out_width ? 1 : 0;
	nx2FpsEndWrite(&sizes->sequence);
}

void nx2FpsSetResolution(uint32_t width, uint32_t height, uint32_t out_width, uint32_t out_height)
{
	if (!width || !height || !out_width || !out_height)
		return;
	mutexLock(&s_mutex);
	nx2FpsWriteResolution(width, height, out_width, out_height);
	mutexUnlock(&s_mutex);
}

void nx2FpsFrame(uint32_t count)
{
	volatile Nx2Fps* const fps = &s_page.fps;
	if (!count)
		count = 1;

	mutexLock(&s_mutex);
	const u64 now = armGetSystemTick();
	const u64 last = fps->last_tick;
	if (last)
		s_second_frames += count;
	else
		s_second_start = now;

	nx2FpsBeginWrite(&fps->sequence);
	if (last && now > last)
	{
		const u64 ticks = (now - last) / count;
		for (u32 i = 0; i < count && i < NX2_FRAME_TIMES; i++)
		{
			fps->frame_ticks[fps->next_frame_ticks] = ticks > UINT32_MAX ? UINT32_MAX : (u32)ticks;
			fps->next_frame_ticks = (fps->next_frame_ticks + 1) % NX2_FRAME_TIMES;
		}
	}
	const u64 elapsed = now - s_second_start, second = armGetSystemTickFreq();
	if (elapsed >= second)
	{
		fps->fps = (u32)((s_second_frames * second + elapsed / 2) / elapsed);
		fps->window_fps[0] = fps->fps;
		s_second_start = now;
		s_second_frames = 0;
	}
	fps->status = NX2_FPS_COUNTING;
	fps->windows = 1;
	fps->frames += count;
	fps->last_tick = now;
	nx2FpsEndWrite(&fps->sequence);
	mutexUnlock(&s_mutex);
}

void nx2FpsStop(void)
{
	volatile Nx2Fps* const fps = &s_page.fps;
	mutexLock(&s_mutex);
	nx2FpsBeginWrite(&fps->sequence);
	fps->status = 0;
	fps->fps = 0;
	fps->frames = 0;
	fps->last_tick = 0;
	for (u32 i = 0; i < NX2_FRAME_TIMES; i++)
		fps->frame_ticks[i] = 0;
	fps->next_frame_ticks = 0;
	fps->windows = 0;
	fps->window_fps[0] = 0;
	nx2FpsEndWrite(&fps->sequence);
	nx2FpsWriteResolution(0, 0, 0, 0);
	s_second_frames = 0;
	mutexUnlock(&s_mutex);
}

#endif // __SWITCH2__
