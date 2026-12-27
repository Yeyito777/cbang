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
    X(GetPhysicalDeviceImageFormatProperties) X(GetPhysicalDeviceMemoryProperties) \
    X(GetPhysicalDeviceProperties) X(GetPhysicalDeviceProperties2) X(GetPipelineCacheData) X(GetPhysicalDeviceQueueFamilyProperties) \
    X(GetPhysicalDeviceSurfaceCapabilitiesKHR) X(GetPhysicalDeviceSurfaceFormatsKHR) \
    X(GetPhysicalDeviceSurfacePresentModesKHR) X(GetPhysicalDeviceSurfaceSupportKHR) \
    X(GetQueryPoolResults) X(GetSwapchainImagesKHR) X(MapMemory) \
    X(QueuePresentKHR) X(QueueSubmit) X(QueueWaitIdle) X(ResetCommandPool) X(ResetFences) X(UnmapMemory) \
    X(UpdateDescriptorSets) X(WaitForFences)

#define DECLARE(name) static PFN_vk##name vk##name;
VK_COMMANDS(DECLARE)
#undef DECLARE

static int load_vulkan(void) {
    HMODULE dll = LoadLibraryExW(L"vulkan-1.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return 0;
#define LOAD(name) if (!(vk##name = (PFN_vk##name)(void *)GetProcAddress(dll, "vk" #name))) { FreeLibrary(dll); return 0; }
    VK_COMMANDS(LOAD)
#undef LOAD
    return 1;
}
#undef VK_COMMANDS
