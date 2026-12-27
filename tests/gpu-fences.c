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
