#pragma once
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

namespace evrm {
struct NativeMToonProbeCopyCapabilities {
    VkPhysicalDeviceLimits limits{};
    VkPhysicalDeviceMemoryProperties memory{};
    VkFormatFeatureFlags coefficient_format_features=0;
};
} // namespace evrm
