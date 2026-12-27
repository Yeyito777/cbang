/* Included by gpu_vulkan.c on Windows. The system loader exports core and
 * WSI commands. Load it once on first use so even a machine without a Vulkan
 * driver can run the compiler, headless tests and pixel-buffer programs. */
#define VK_COMMANDS(X) \
    X(AcquireNextImageKHR) X(AllocateCommandBuffers) X(AllocateDescriptorSets) X(AllocateMemory) \
    X(BeginCommandBuffer) X(BindBufferMemory) X(BindImageMemory) X(CmdBeginRendering) \
    X(CmdBindDescriptorSets) X(CmdBindIndexBuffer) X(CmdBindPipeline) X(CmdBindVertexBuffers) X(CmdBlitImage) \
    X(CmdClearColorImage) X(CmdClearDepthStencilImage) X(CmdCopyBuffer) X(CmdCopyBufferToImage) \
    X(CmdCopyImage) X(CmdCopyImageToBuffer) X(CmdDispatch) X(CmdDraw) X(CmdDrawIndexed) X(CmdDrawIndirect) \
    X(CmdEndRendering) X(CmdExecuteCommands) X(CmdFillBuffer) X(CmdPipelineBarrier) X(CmdResetQueryPool) \
    X(CmdSetScissor) X(CmdSetViewport) X(CmdUpdateBuffer) X(CmdWriteTimestamp) X(CreateBuffer) \
    X(CreateCommandPool) X(CreateComputePipelines) X(CreateDescriptorPool) X(CreateDescriptorSetLayout) \
    X(CreateDevice) X(CreateFence) X(CreateGraphicsPipelines) X(CreateImage) X(CreateImageView) \
    X(CreateInstance) X(CreatePipelineCache) X(CreatePipelineLayout) X(CreateQueryPool) X(CreateSampler) X(CreateSemaphore) \
    X(CreateShaderModule) X(CreateSwapchainKHR) X(CreateWin32SurfaceKHR) X(DestroyBuffer) \
    X(DestroyCommandPool) X(DestroyDescriptorPool) X(DestroyDescriptorSetLayout) X(DestroyDevice) \
    X(DestroyFence) X(DestroyImage) X(DestroyImageView) X(DestroyInstance) X(DestroyPipeline) \
    X(DestroyPipelineCache) X(DestroyPipelineLayout) X(DestroyQueryPool) X(DestroySampler) X(DestroySemaphore) X(DestroyShaderModule) \
    X(DestroySurfaceKHR) X(DestroySwapchainKHR) X(DeviceWaitIdle) X(EndCommandBuffer) \
    X(EnumerateDeviceExtensionProperties) X(EnumerateInstanceExtensionProperties) X(EnumeratePhysicalDevices) \
    X(FreeMemory) X(GetBufferMemoryRequirements) X(GetDeviceQueue) X(GetFenceStatus) \
    X(GetImageMemoryRequirements) X(GetPhysicalDeviceFeatures2) X(GetPhysicalDeviceFormatProperties) \
    X(GetPhysicalDeviceImageFormatProperties) X(GetPhysicalDeviceMemoryProperties) X(GetPhysicalDeviceMemoryProperties2) \
    X(GetPhysicalDeviceProperties) X(GetPhysicalDeviceProperties2) X(GetPipelineCacheData) X(GetPhysicalDeviceQueueFamilyProperties) \
    X(GetPhysicalDeviceSurfaceCapabilitiesKHR) X(GetPhysicalDeviceSurfaceFormatsKHR) \
    X(GetPhysicalDeviceSurfacePresentModesKHR) X(GetPhysicalDeviceSurfaceSupportKHR) \
    X(GetPhysicalDeviceWin32PresentationSupportKHR) \
    X(GetQueryPoolResults) X(GetSwapchainImagesKHR) X(MapMemory) \
    X(QueuePresentKHR) X(QueueSubmit) X(QueueWaitIdle) X(ResetCommandPool) X(ResetFences) X(UnmapMemory) \
    X(UpdateDescriptorSets) X(WaitForFences)

#define DECLARE(name) static PFN_vk##name vk##name;
VK_COMMANDS(DECLARE)
#undef DECLARE

static const char *load_vulkan(void) {
    HMODULE dll = LoadLibraryExW(L"vulkan-1.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return "Windows could not load the system Vulkan loader (vulkan-1.dll).";
#define LOAD(name) if (!(vk##name = (PFN_vk##name)(void *)GetProcAddress(dll, "vk" #name))) { \
        FreeLibrary(dll); return "The system Vulkan loader lacks vk" #name "."; }
    VK_COMMANDS(LOAD)
#undef LOAD
    return NULL;
}
#undef VK_COMMANDS

/* Keep the reason for skipping a discrete GPU even when an integrated one
 * works. Append only whole lines so a UTF-8 device name is never split. */
static char rejected[768];
static int reject_adapter(const VkPhysicalDeviceProperties *p, const char *why) {
    char line[512];
    int n = snprintf(line, sizeof line, "\n  %s (Vulkan %u.%u). %s", p->deviceName,
                     VK_API_VERSION_MAJOR(p->apiVersion), VK_API_VERSION_MINOR(p->apiVersion), why);
    size_t used = strlen(rejected);
    if (n > 0 && (size_t)n < sizeof line && used + n < sizeof rejected) memcpy(rejected + used, line, n + 1);
    return 0;
}

static const char *driver_error(VkResult r) {
    switch (r) {
    case VK_ERROR_INCOMPATIBLE_DRIVER: return "No compatible Vulkan driver was found.";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "Out of graphics memory. Close other games and try again.";
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "Out of system memory. Close other programs and try again.";
    case VK_ERROR_DEVICE_LOST: return "The graphics device was lost.";
    case VK_ERROR_FEATURE_NOT_PRESENT: return "The driver refused a required feature.";
    case VK_ERROR_EXTENSION_NOT_PRESENT: return "A required Vulkan extension is missing.";
    default: return "Vulkan initialization failed.";
    }
}
