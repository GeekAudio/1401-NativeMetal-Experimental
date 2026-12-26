#pragma once
#include <stdint.h>
#include <vulkan/vulkan_core.h>

struct m1_capture {
    uint64_t program, available, qmd_va, root_va, set_va, push_va, cb1_va;
    uint32_t mode, seen, prefetch, words[3];
    uint8_t bytes[240], qmd[256], root[2048];
};

typedef VkResult (*m1_make_fn)(VkDevice, VkShaderEXT *, struct m1_capture *);
typedef int (*m1_view_fn)(VkDevice, VkShaderEXT, VkCommandBuffer, VkDescriptorSet, struct m1_capture *);
