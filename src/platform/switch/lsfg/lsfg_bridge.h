/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Same-device LSFG-VK bridge for the Switch Vulkan renderer.
 *
 * The implementation is C++20, but this deliberately small C ABI keeps the
 * Cemu integration independent of the vendored C++ backend. LSFG owns only
 * its private images, pipelines and synchronization; every Cemu Vulkan handle
 * is borrowed.
 */
#ifndef CEMU_SWITCH_LSFG_BRIDGE_H
#define CEMU_SWITCH_LSFG_BRIDGE_H

#include <stdbool.h>
#include <stdint.h>
#include <vulkan/vulkan_core.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LsfgNxRuntime LsfgNxRuntime;

typedef struct LsfgNxCreateInfo {
  VkInstance instance;
  VkPhysicalDevice physical_device;
  VkDevice device;
  VkQueue queue;
  uint32_t queue_family_index;
  PFN_vkGetInstanceProcAddr get_instance_proc_addr;

  VkSwapchainKHR swapchain;
  VkExtent2D extent;
  const VkImage *swapchain_images;
  uint32_t swapchain_image_count;

  const char *shader_dll_path;
  const char *pipeline_cache_path; /* optional: NULL selects Cemu's default cache path */
  float flow_scale;
  bool performance_mode;
  uint32_t max_generated_frames; /* 1..3 (2x..4x) */
  bool allow_fp16;               /* true only when shaderFloat16 is enabled on device */
  bool allow_lsfg4;              /* LSFG 4 if the DLL has it, else LSFG 3.1 */
} LsfgNxCreateInfo;

LsfgNxRuntime *lsfg_nx_create(const LsfgNxCreateInfo *info);
void lsfg_nx_destroy(LsfgNxRuntime *runtime);
void lsfg_nx_reset_history(LsfgNxRuntime *runtime);

/*
 * Returns true when the bridge consumed the presentation and wrote result.
 * Runtime faults are reported as errors. They deliberately do not fall back to
 * an ordinary presentation while the user has LSFG enabled.
 */
bool lsfg_nx_present(LsfgNxRuntime *runtime, VkQueue queue,
                     const VkPresentInfoKHR *present_info,
                     const float *timestamps, uint32_t generated_count,
                     uint32_t *out_generated_presented, VkResult *result);

#ifdef __cplusplus
}
#endif

#endif /* CEMU_SWITCH_LSFG_BRIDGE_H */
