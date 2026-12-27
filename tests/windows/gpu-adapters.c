/* No physical GPU or loader is needed. From the repo root, with the headers
 * prepared by make windows, build only the parts of the driver used here:
 * x86_64-w64-mingw32-gcc-posix -std=gnu11 -O2 -flto -fwhole-program -static \
 *   -D_WIN32_WINNT=0x0A00 -DCB_NATIVE_GPU -Ibuild/windows/vk-include -Isrc \
 *   tests/windows/gpu-adapters.c -lpthread -o build/windows/adapters.exe
 */
#include <assert.h>
#include "gpu_vulkan.c"

struct VkPhysicalDevice_T {
    char *name;
    VkPhysicalDeviceType type;
    int old, small, no_dynamic, no_robust, no_compute, no_surface, no_memory, no_canvas;
};
static struct VkPhysicalDevice_T integrated, discrete;
static uint32_t count, families, primary, present_mask, dropped;
static VkResult result;

static VkResult enumerate(VkInstance instance, uint32_t *n, VkPhysicalDevice *list) {
    (void)instance;
    assert(*n >= 2);
    list[0] = &integrated;
    list[1] = &discrete;
    *n = count;
    return result;
}
static void properties(VkPhysicalDevice g, VkPhysicalDeviceProperties *p) {
    *p = (VkPhysicalDeviceProperties){ .deviceType = g->type, .apiVersion = g->old ? VK_API_VERSION_1_2 : VK_API_VERSION_1_3,
        .limits = { .maxImageDimension2D = g->small ? 4096 : 8192, .maxFramebufferWidth = 8192, .maxFramebufferHeight = 8192 } };
    strcpy(p->deviceName, g->name);
}
static void capabilities(VkPhysicalDevice g, VkPhysicalDeviceFeatures2 *f) {
    assert(!g->old);
    ((VkPhysicalDeviceDynamicRenderingFeatures *)f->pNext)->dynamicRendering = !g->no_dynamic;
    f->features.robustBufferAccess = !g->no_robust;
}
static void queues(VkPhysicalDevice g, uint32_t *n, VkQueueFamilyProperties *p) {
    *n = families;
    p[0] = (VkQueueFamilyProperties){ .queueFlags = VK_QUEUE_GRAPHICS_BIT | (g->no_compute ? 0 : VK_QUEUE_COMPUTE_BIT), .queueCount = primary };
    p[1] = (VkQueueFamilyProperties){ .queueFlags = VK_QUEUE_COMPUTE_BIT, .queueCount = 1 };
    p[2] = (VkQueueFamilyProperties){ .queueFlags = VK_QUEUE_GRAPHICS_BIT, .queueCount = 1 };
}
static VkBool32 can_present(VkPhysicalDevice g, uint32_t i) {
    (void)g;
    assert(swapchain_ok && i < families);
    return !!(present_mask & (1u << i));
}
static VkResult extensions(VkPhysicalDevice g, const char *layer, uint32_t *n, VkExtensionProperties *p) {
    (void)layer;
    *n = !g->no_surface;
    strcpy(p->extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    return VK_SUCCESS;
}
static VkResult create(VkPhysicalDevice g, const VkDeviceCreateInfo *ci, const VkAllocationCallbacks *a, VkDevice *d) {
    (void)a;
    assert(ci->pQueueCreateInfos[0].queueCount <= primary);
    if (g->no_memory) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *d = (VkDevice)g;
    /* Reuse a matching canvas for successful devices. The failing path has
     * to try allocating it and discard the device before trying the next. */
    canvas.image = g->no_canvas ? VK_NULL_HANDLE : (VkImage)1;
    return VK_SUCCESS;
}
static void heaps(VkPhysicalDevice g, VkPhysicalDeviceMemoryProperties *p) { (void)g; (void)p; }
static void get_queue(VkDevice d, uint32_t i, uint32_t j, VkQueue *q) {
    (void)d;
    *q = (VkQueue)(uintptr_t)(1 + i * 2 + j);
}
static VkResult pool(VkDevice d, const VkCommandPoolCreateInfo *p, const VkAllocationCallbacks *a, VkCommandPool *out) {
    (void)d; (void)p; (void)a; (void)out;
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}
static void destroy(VkDevice d, const VkAllocationCallbacks *a) { (void)d; (void)a; dropped++; }
#define EMPTY(type) static void drop_##type(VkDevice d, Vk##type obj, const VkAllocationCallbacks *a) \
    { (void)d; (void)a; assert(!obj); }
EMPTY(DescriptorPool)
EMPTY(Sampler)
EMPTY(ImageView)
EMPTY(Image)
EMPTY(Buffer)

static void expect(VkPhysicalDevice chosen, const char *reason) {
    swapchain_ok = 1;
    dropped = 0;
    gpu_msg[0] = rejected[0] = 0;
    assert(select_adapter() == !!chosen);
    char text[1024];
    g_message(NULL, (CbSlice){ text, sizeof text });
    if (chosen) assert(phys == chosen && !*text);
    else {
        assert(strstr(text, "Vulkan 1.3") && strstr(text, "driver"));
        assert(strstr(text, reason));
    }
}

int main(void) {
    vkEnumeratePhysicalDevices = enumerate;
    vkGetPhysicalDeviceProperties = properties;
    vkGetPhysicalDeviceFeatures2 = capabilities;
    vkGetPhysicalDeviceQueueFamilyProperties = queues;
    vkGetPhysicalDeviceWin32PresentationSupportKHR = can_present;
    vkEnumerateDeviceExtensionProperties = extensions;
    vkCreateDevice = create;
    vkGetPhysicalDeviceMemoryProperties = heaps;
    vkGetDeviceQueue = get_queue;
    vkCreateCommandPool = pool;
    vkDestroyDevice = destroy;
    vkDestroyDescriptorPool = drop_DescriptorPool;
    vkDestroySampler = drop_Sampler;
    vkDestroyImageView = drop_ImageView;
    vkDestroyImage = drop_Image;
    vkDestroyBuffer = drop_Buffer;

    integrated.name = "Mock Intel";
    integrated.type = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    discrete.name = "Mock Radeon";
    discrete.type = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    primary = 1;
    families = 3;
    present_mask = 4;
    count = 2;
    expect(&discrete, NULL);
    assert(present_family == 2 && present_queue != queue);
    result = VK_INCOMPLETE;
    discrete.old = 1;
    expect(&integrated, NULL);
    assert(strstr(rejected, "Mock Radeon") && strstr(rejected, "1.2"));
    result = VK_SUCCESS;
    discrete.old = 0;
    discrete.no_memory = 1;
    expect(&integrated, NULL);
    discrete.no_memory = 0;
    discrete.no_surface = discrete.no_canvas = 1;
    expect(&integrated, NULL);
    assert(dropped == 1 && swapchain_ok && !retired && !active);
    discrete.no_surface = discrete.no_canvas = 0;
    integrated.type = VK_PHYSICAL_DEVICE_TYPE_CPU;
    discrete.type = VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU;
    expect(&discrete, NULL);

    count = 1;
    integrated.type = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    families = present_mask = 1;
    expect(&integrated, NULL);
    assert(queue == present_queue); /* SDL can copy a frame on a single queue */
    primary = 2;
    expect(&integrated, NULL);
    assert(queue != present_queue && family == present_family);
    present_mask = 0;
    expect(&integrated, NULL);
    assert(queue == present_queue);
    present_mask = 4;
    families = 3;
    expect(&integrated, NULL);
    assert(present_family == 2 && present_queue != queue);
    count = 2;
    integrated.no_dynamic = discrete.old = 1;
    expect(NULL, "Mock Intel");
    assert(strstr(gpu_msg, "Mock Radeon") && strstr(gpu_msg, "dynamic rendering"));
    integrated.no_dynamic = discrete.old = 0;
    count = 1;
#define REJECTED(flag, text) do { integrated.flag = 1; expect(NULL, text); integrated.flag = 0; } while (0)
    REJECTED(old, "Mock Intel (Vulkan 1.2)");
    REJECTED(small, "8192");
    REJECTED(no_dynamic, "dynamic rendering");
    REJECTED(no_robust, "robust buffer access");
    REJECTED(no_compute, "graphics and compute");
    REJECTED(no_memory, "graphics memory");
    REJECTED(no_canvas, "Canvas allocation");
    count = 0;
    expect(NULL, "no graphics devices");
    result = VK_ERROR_INCOMPATIBLE_DRIVER;
    expect(NULL, "compatible Vulkan driver");
    puts("Windows Vulkan adapter selection and diagnostics passed");
}
