#pragma once

#include <vulkan/vulkan.h>

// Shader modules live with the display device, not the temporary capabilities probe.
VkResult triangle_init(VkDevice device);
void triangle_shutdown(VkDevice device);

// These resources follow the swapchain. Release after waiting for the device to idle.
VkResult triangle_build(VkDevice device, VkFormat format, VkExtent2D extent,
                        uint32_t count, const VkImage *images);
void triangle_release(VkDevice device);
void triangle_draw(VkCommandBuffer cmd, uint32_t index, VkClearColorValue background);
