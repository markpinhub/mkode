// MKOD 1.0.7: the umbrella header Vulkan applications include. The MKOD source
// tree vendors only the core header (vulkan_core.h + vk_platform.h) - enough for
// std.gfx3d and for Dear ImGui's Vulkan backend, both of which load the entry
// points at run time (VK_NO_PROTOTYPES) and need no SDK, no import library and
// no platform surface headers.
#ifndef VULKAN_H_
#define VULKAN_H_ 1

#include "vk_platform.h"
#include "vulkan_core.h"

#endif  // VULKAN_H_
