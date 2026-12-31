# Investigating a multicore freeze in Paper Mario: Color Splash on Switch

[Issue #21](https://github.com/NaGaa95/Cemu-nx/issues/21) describes freezes on Cemu NX 1.3.6. A separate recording from a personal build on an original Switch suggests a specific condition to check on 1.3.7. **Does a worker stay parked while its own queue has runnable work?**

## What to look for

During a freeze in the second level of the European game, video and audio stopped together. Four Quick Menu requests registered, but no menu appeared. The worker for emulated core 2 appeared to be waiting with work queued while core 1 continued dispatching. These are Wii U core indices, not Switch CPU assignments.

Check queue depth, waiting state and dispatch progress **on the same core** across consecutive samples. A global dispatch total can hide a stalled worker. Exclude intentional pauses, loss of focus and system sleep. If a worker keeps dispatching, or its queue stays empty, investigate other causes before attributing the stall to signaling.

## What the personal build changed

Upstream [1.3.7](https://github.com/NaGaa95/Cemu-nx/blob/1ea763e1965ca86d7f4a215ddc710d1f58524104/src/Cafe/OS/libs/coreinit/coreinit_Thread.cpp#L124-L140) already shares the queue count, waiting bit and stop bit in one atomic state. It checks the condition under a mutex before waiting on a condition variable. The original freeze predates that baseline.

The personal build retains that protocol. For the supported European revision in multicore mode, it gives each wait in the [non-main worker path](https://github.com/NaGaa95/Cemu-nx/blob/1ea763e1965ca86d7f4a215ddc710d1f58524104/src/Cafe/OS/libs/coreinit/coreinit_Thread.cpp#L1364-L1372) an **8 ms timeout**. A normal notification can still wake the worker immediately. After a wake or timeout the worker checks the count and stop flag again. It waits again if idle, returns to scheduling if work is ready, and honors shutdown. The main core's alarm wait is separate.

The timeout is a recovery opportunity, not a frame delay or a guarantee that the host OS will schedule the thread within 8 ms. An idle worker may now wake periodically. Check CPU use, battery consumption and audio timing before considering a default change.

## Evidence and limits

A Windows desktop test exercised the two versions of `RunQueueCount` using C++ mutexes and condition variables in place of Switch OS calls. The table counts returns from `waitUntilNonZero()` within 100 ms of enqueue, before the test requested shutdown.

| Notification delivered to the worker | 1.3.7 | Personal build with 8 ms wait |
| --- | ---: | ---: |
| Normal | 20/20 | 20/20 |
| Deliberately suppressed | 0/20 | 20/20 |

To repeat the experiment, start each trial with an empty queue and a single consumer. Observe entry to the condition wait under the queue mutex before enqueueing one item. For the fault case suppress only the wake notification, leaving the queue increment intact. After 100 ms restore signaling, stop the queue, join the worker and drain the item. Run both cases 20 times per version. A separate stress test of the personal build recorded 23 recoveries for 23 suppressed signals and exercised stop, restart and concurrent producers.

This deliberately introduces a fault. It does **not** show that 1.3.7 loses notifications in normal use or that the original freeze had this cause. Desktop synchronization also cannot reproduce Switch scheduling.

An earlier handheld test of the personal build (1.5.6, Deko3D) covered 33 minutes 54 seconds of distinct samples, including loads and menus. The diagnostics recorded 19 timeouts with runnable work present, four on core 0 and fifteen on core 2. They recorded no wait errors or sustained queue stalls. A task can arrive near the deadline, so these counts do not measure freezes prevented.

## Comparing on hardware

1. Start with stock 1.3.7. Verify the per-game multicore setting, game revision, renderer, graphics packs, audio, clock profile and handheld or docked mode. Use the same save and route for each run.
2. Repeat a second-level visit, dialogue, battle, room change and the Port Prisma fountain. Test HOME and resume separately, then exit and relaunch.
3. If the freeze reproduces, compare against a build changing only the worker wait. Record each worker's queue depth, wait state, dispatch count, timeouts with work present and errors. Also compare idle CPU time, frame times and audio underruns.
4. If the freeze persists while workers are making progress, check guest synchronization, graphics waits and audio independently. Test other games and single-core mode before generalizing any result.
