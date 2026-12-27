/* Keep Vulkan submissions pending until the test creates CB_RELEASE. A long
 * wait gives up at once, or takes its time while the file CB_PATIENT exists. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <vulkan/vulkan.h>
static int released;
VkResult vkGetFenceStatus(VkDevice dev, VkFence fence) {
    if (!released && access(getenv("CB_RELEASE"), F_OK)) return VK_NOT_READY;
    PFN_vkGetFenceStatus next = dlsym(RTLD_NEXT, "vkGetFenceStatus");
    return next(dev, fence);
}
VkResult vkWaitForFences(VkDevice dev, uint32_t count, const VkFence *fences,
                         VkBool32 all, uint64_t timeout) {
    if (!released && timeout != UINT64_MAX && access(getenv("CB_RELEASE"), F_OK)) {
        if (timeout <= 500000000ULL) return VK_TIMEOUT;
        const char *patient = getenv("CB_PATIENT");
        if (patient && !access(patient, F_OK)) {
            for (uint64_t ns = 0; access(getenv("CB_RELEASE"), F_OK); ns += 10000000) {
                if (ns >= timeout) return VK_TIMEOUT;
                usleep(10000);
            }
            PFN_vkWaitForFences next = dlsym(RTLD_NEXT, "vkWaitForFences");
            return next(dev, count, fences, all, timeout);
        }
        fprintf(stderr, "full queue wait\n");
        if (!getenv("CB_UNBLOCK")) return VK_TIMEOUT;
        released = 1;
    }
    PFN_vkWaitForFences next = dlsym(RTLD_NEXT, "vkWaitForFences");
    return next(dev, count, fences, all, timeout);
}

/* The upload test uses just a few MiB of resources. Let it queue enough
 * writes to reach half of one small heap, or lose an allocation well
 * before that point, while the first two frames are still in flight. */
void vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice gpu, VkPhysicalDeviceMemoryProperties *props) {
    PFN_vkGetPhysicalDeviceMemoryProperties next = dlsym(RTLD_NEXT, "vkGetPhysicalDeviceMemoryProperties");
    next(gpu, props);
    if (getenv("CB_SMALL_HEAP"))
        for (uint32_t i = 0; i < props->memoryHeapCount; ++i) props->memoryHeaps[i].size = 48 * 1024 * 1024;
}

/* With a 32x32 canvas the only allocations of a MiB or more are the
 * test's render targets. Make room for one at a time on this heap. */
static VkDeviceMemory target;
VkResult vkAllocateMemory(VkDevice dev, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *callbacks,
                          VkDeviceMemory *memory) {
    static int chunks;
    if (getenv("CB_REFUSE_UPLOAD") && !released && info->allocationSize == 262144 && ++chunks >= 3) {
        fprintf(stderr, "staging allocation refused\n");
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    PFN_vkAllocateMemory next = dlsym(RTLD_NEXT, "vkAllocateMemory");
    if (getenv("CB_ONE_IMAGE") && info->allocationSize >= 1024 * 1024) {
        if (target) {
            fprintf(stderr, "old image still allocated\n");
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
        VkResult result = next(dev, info, callbacks, memory);
        if (result == VK_SUCCESS) target = *memory;
        return result;
    }
    return next(dev, info, callbacks, memory);
}

void vkFreeMemory(VkDevice dev, VkDeviceMemory memory, const VkAllocationCallbacks *callbacks) {
    PFN_vkFreeMemory next = dlsym(RTLD_NEXT, "vkFreeMemory");
    if (memory == target) target = VK_NULL_HANDLE;
    next(dev, memory, callbacks);
}
