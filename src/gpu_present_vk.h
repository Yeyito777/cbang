/* Included by gpu_vulkan.c. The presenter borrows the game's graphics queue
 * only for the blit submission. Acquisition, presentation and retirement of
 * swapchains can wait on the window system, so they use no game locks and
 * presentation has its own queue. On a single queue use floor.c's SDL path. */
static struct {
    int kind;
    void *display, *window;
    VkSurfaceKHR surface;
    VkSurfaceFormatKHR format;
    VkSwapchainKHR chain;
    int requested_w, requested_h;
    VkExtent2D size;
    uint32_t count;
    VkImage *images;
    VkSemaphore *ready;          /* one per image, reusable upon reacquisition */
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkFence fence;
    int submitted, presented;
    Buffer upload, badge;
    Image pixels;
    int pw, ph;
} wsi;

static int wsi_blit_format(VkFormat format, VkFormatFeatureFlags flags) {
    VkFormatProperties props;
    vkGetPhysicalDeviceFormatProperties(phys, format, &props);
    return (props.optimalTilingFeatures & flags) == flags;
}

static int wsi_open(void) {
    VkResult r;
#ifdef _WIN32
    VkWin32SurfaceCreateInfoKHR ci = { .sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
        .hinstance = wsi.display, .hwnd = wsi.window };
    r = vkCreateWin32SurfaceKHR(inst, &ci, NULL, &wsi.surface);
#else
    if (wsi.kind == 2) {
#ifdef VK_USE_PLATFORM_XLIB_KHR
        PFN_vkCreateXlibSurfaceKHR create = (PFN_vkCreateXlibSurfaceKHR)vkGetInstanceProcAddr(inst, "vkCreateXlibSurfaceKHR");
        if (!create) return 0;
        VkXlibSurfaceCreateInfoKHR ci = { .sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR,
            .dpy = wsi.display, .window = (Window)(uintptr_t)wsi.window };
        r = create(inst, &ci, NULL, &wsi.surface);
#else
        return 0;
#endif
    } else {
        PFN_vkCreateWaylandSurfaceKHR create = (PFN_vkCreateWaylandSurfaceKHR)vkGetInstanceProcAddr(inst, "vkCreateWaylandSurfaceKHR");
        if (!create) return 0;
        VkWaylandSurfaceCreateInfoKHR ci = { .sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR,
            .display = wsi.display, .surface = wsi.window };
        r = create(inst, &ci, NULL, &wsi.surface);
    }
#endif
    if (r != VK_SUCCESS) { wsi.surface = VK_NULL_HANDLE; return 0; }
    VkBool32 supported = 0;
    VkSurfaceCapabilitiesKHR caps;
    uint32_t n = 0;
    if (vkGetPhysicalDeviceSurfaceSupportKHR(phys, present_family, wsi.surface, &supported) != VK_SUCCESS || !supported ||
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys, wsi.surface, &caps) != VK_SUCCESS ||
        !(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
        !(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ||
        vkGetPhysicalDeviceSurfaceFormatsKHR(phys, wsi.surface, &n, NULL) != VK_SUCCESS || !n) return 0;

    /* The canvas already contains display values. An sRGB destination would
     * encode them a second time. Opaque compositing ignores the source alpha. */
    VkSurfaceFormatKHR *formats = calloc(n, sizeof *formats);
    if (!formats) return 0;
    int ok = 0;
    if (vkGetPhysicalDeviceSurfaceFormatsKHR(phys, wsi.surface, &n, formats) == VK_SUCCESS) {
        for (uint32_t i = 0; i < n; i++) {
            VkFormat fmt = formats[i].format;
            if (fmt == VK_FORMAT_UNDEFINED) fmt = VK_FORMAT_B8G8R8A8_UNORM;
            if ((fmt == VK_FORMAT_B8G8R8A8_UNORM || fmt == VK_FORMAT_R8G8B8A8_UNORM) &&
                formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR && wsi_blit_format(fmt, VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
                wsi.format = formats[i];
                wsi.format.format = fmt;
                ok = 1;
                break;
            }
        }
    }
    free(formats);
    return ok;
}

static void wsi_drop_chain(void) {
    if (!wsi.chain) return;
    if (wsi.presented) vkQueueWaitIdle(present_queue);
    wsi.presented = 0;
    if (wsi.ready)
        for (uint32_t i = 0; i < wsi.count; i++) vkDestroySemaphore(dev, wsi.ready[i], NULL);
    free(wsi.ready);
    free(wsi.images);
    wsi.ready = NULL;
    wsi.images = NULL;
    vkDestroySwapchainKHR(dev, wsi.chain, NULL);
    wsi.chain = VK_NULL_HANDLE;
}

#ifdef _WIN32
static _Atomic int mailbox;

/* When ticks outrun the desktop, replace the queued picture with the newest
 * one at the next refresh. FIFO is guaranteed on every surface. */
static VkPresentModeKHR wsi_present_mode(void) {
    uint32_t n = 0;
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (vkGetPhysicalDeviceSurfacePresentModesKHR(phys, wsi.surface, &n, NULL) != VK_SUCCESS || !n) return mode;
    VkPresentModeKHR *modes = calloc(n, sizeof *modes);
    if (!modes) return mode;
    if (vkGetPhysicalDeviceSurfacePresentModesKHR(phys, wsi.surface, &n, modes) == VK_SUCCESS)
        for (uint32_t i = 0; i < n; i++)
            if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) mode = modes[i];
    free(modes);
    return mode;
}
#endif

static int wsi_resize(int w, int h) {
    wsi_drop_chain();
    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys, wsi.surface, &caps) != VK_SUCCESS) return 0;
    VkExtent2D size = caps.currentExtent;
    if (size.width == UINT32_MAX) {   /* Wayland leaves the choice to us */
        size = (VkExtent2D){ (uint32_t)w, (uint32_t)h };
        if (size.width < caps.minImageExtent.width) size.width = caps.minImageExtent.width;
        if (size.height < caps.minImageExtent.height) size.height = caps.minImageExtent.height;
        if (size.width > caps.maxImageExtent.width) size.width = caps.maxImageExtent.width;
        if (size.height > caps.maxImageExtent.height) size.height = caps.maxImageExtent.height;
    }
    if (!size.width || !size.height || size.width > INT32_MAX || size.height > INT32_MAX) return 0;
    uint32_t families[] = { family, present_family };
    VkSwapchainCreateInfoKHR ci = { .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = wsi.surface, .minImageCount = caps.minImageCount + 1,
        .imageFormat = wsi.format.format, .imageColorSpace = wsi.format.colorSpace,
        .imageExtent = size, .imageArrayLayers = 1, .imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .imageSharingMode = family == present_family ? VK_SHARING_MODE_EXCLUSIVE : VK_SHARING_MODE_CONCURRENT,
        .queueFamilyIndexCount = 2, .pQueueFamilyIndices = families, .preTransform = caps.currentTransform,
        .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = VK_TRUE };
    if (caps.maxImageCount && ci.minImageCount > caps.maxImageCount) ci.minImageCount = caps.maxImageCount;
#ifdef _WIN32
    ci.presentMode = wsi_present_mode();
#endif
    VkSwapchainKHR chain;
    if (vkCreateSwapchainKHR(dev, &ci, NULL, &chain) != VK_SUCCESS) return 0;
    wsi.chain = chain;
    if (vkGetSwapchainImagesKHR(dev, chain, &wsi.count, NULL) != VK_SUCCESS || !wsi.count) goto fail;
    wsi.images = calloc(wsi.count, sizeof *wsi.images);
    wsi.ready = calloc(wsi.count, sizeof *wsi.ready);
    if (!wsi.images || !wsi.ready || vkGetSwapchainImagesKHR(dev, chain, &wsi.count, wsi.images) != VK_SUCCESS) goto fail;
    VkSemaphoreCreateInfo si = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    for (uint32_t i = 0; i < wsi.count; i++) {
        VkSemaphore sem;
        if (vkCreateSemaphore(dev, &si, NULL, &sem) != VK_SUCCESS) goto fail;
        wsi.ready[i] = sem;
    }
    wsi.requested_w = w ? w : (int)size.width;
    wsi.requested_h = h ? h : (int)size.height;
    wsi.size = size;
#ifdef _WIN32
    mailbox = ci.presentMode == VK_PRESENT_MODE_MAILBOX_KHR;
#endif
    return 1;
fail:
    wsi_drop_chain();
    return 0;
}

static void vk_present_shutdown(void) {
    if (wsi.submitted) vkWaitForFences(dev, 1, &wsi.fence, VK_TRUE, UINT64_MAX);
    wsi_drop_chain();
    if (wsi.surface) vkDestroySurfaceKHR(inst, wsi.surface, NULL);
    if (wsi.pool) vkDestroyCommandPool(dev, wsi.pool, NULL);
    if (wsi.fence) vkDestroyFence(dev, wsi.fence, NULL);
    free_buffer(&wsi.upload);
    free_buffer(&wsi.badge);
    free_image(&wsi.pixels);
    memset(&wsi, 0, sizeof wsi);
    surface_ok = 0;
}

int gpu_window_attach(int kind, void *a, void *b, int hidden) {
    if (surface_ok ||
#ifdef _WIN32
        kind != 4 ||
#else
        (kind != 2 && kind != 3) ||
#endif
        !a || !b || !gpu_start() || !swapchain_ok ||
        !present_queue || present_queue == queue ||
        !wsi_blit_format(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) ||
        !wsi_blit_format(VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_FEATURE_BLIT_SRC_BIT)) return 0;
    wsi.kind = kind;
    wsi.display = a;
    wsi.window = b;
    VkCommandPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family };
    VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandBufferCount = 1 };
    VkFenceCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    /* Probe the actual swapchain before floor.c commits to direct output.
     * Some compositors advertise formats but cannot import the images.
     * Until SDL reports the pixel size, use the window extent or Wayland minimum. */
    if (!wsi_open() || !wsi_resize(0, 0)) goto fail;
    if (hidden) wsi_drop_chain();       /* it will have another size by the time it is shown */
    if (vkCreateCommandPool(dev, &pi, NULL, &wsi.pool) != VK_SUCCESS) { wsi.pool = VK_NULL_HANDLE; goto fail; }
    ai.commandPool = wsi.pool;
    if (vkAllocateCommandBuffers(dev, &ai, &wsi.cmd) != VK_SUCCESS) goto fail;
    if (vkCreateFence(dev, &fi, NULL, &wsi.fence) != VK_SUCCESS) { wsi.fence = VK_NULL_HANDLE; goto fail; }
    surface_ok = 1;
    return 1;
fail:
    vk_present_shutdown();
    return 0;
}

int gpu_window_shown(void) { return surface_ok; }
double gpu_window_early(void) { return 0; }

static int wsi_upload(const uint32_t *fb, int w, int h) {
    if (!fb || w < 1 || h < 1 || w > MAX_CANVAS || h > MAX_CANVAS) return 0;
    size_t bytes = (size_t)w * h * 4;
    if (w != wsi.pw || h != wsi.ph) {
        free_buffer(&wsi.upload);
        free_image(&wsi.pixels);
        wsi.pw = wsi.ph = 0;
        VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
            .format = VK_FORMAT_B8G8R8A8_UNORM, .extent = { (uint32_t)w, (uint32_t)h, 1 }, .mipLevels = 1,
            .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
        if (!make_buffer(&wsi.upload, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 1) || !alloc_image(&wsi.pixels, &ci)) {
            free_buffer(&wsi.upload);
            free_image(&wsi.pixels);
            return 0;
        }
        wsi.pw = w;
        wsi.ph = h;
    }
    memcpy(wsi.upload.map, fb, bytes);
    return 1;
}

static void wsi_barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout old, VkImageLayout next, VkAccessFlags before, VkAccessFlags after) {
    VkImageMemoryBarrier b = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = before, .dstAccessMask = after,
        .oldLayout = old, .newLayout = next, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 0, NULL, 0, NULL, 1, &b);
}

#ifndef _WIN32
/* The single-queue SDL path and direct Vulkan presenter use the same pixels. */
int movie_overlay(int w, int h, int vw, int vh, uint32_t *px, int rgba, int *left, int *top) {
    MovieBadge b = movie_badge(w, h, vw, vh);
    int scale = MIN(8, (int)b.scale);
    if (!scale || b.left < 0 || b.top < 0 || b.left + 62 * scale > w || b.top + 15 * scale > h) return 0;
    *left = b.left;
    *top = b.top;
    for (int v = 0; v < 15; v++)
        for (int u = 0; u < 62; u++) {
            int dx = abs(u - 6), dy = abs(v - 7);
            uint32_t rgb = u && v && u < 61 && v < 14 ? 0x301b1f : 0x170d0f;
            if (dx <= 3 && dy <= 3 && dx + dy <= 4) rgb = ((uint32_t)(255 * b.light) << 16) | 0x2921;
            if (v >= 4 && v < 11 && (b.rows[v-4][u/32] >> (u%32) & 1u)) rgb = 0xfff9eb;
            if (rgba)
                rgb = (rgb & 0xff00) | ((rgb & 255) << 16) | (rgb >> 16);
            *px++ = 0xff000000 | rgb;
        }
    return scale;
}
#endif

/* Aspect-fit the canvas into either a swapchain image or a recording. */
static void wsi_fit(VkCommandBuffer cmd, VkImage src, VkImage dst, int pw, int ph, int w, int h, int canvas_frame, int display) {
    VkImageSubresourceLayers layer = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    wsi_barrier(cmd, src, canvas_frame ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    wsi_barrier(cmd, dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
    double scale = fmin((double)w / pw, (double)h / ph);
    int vw = (int)round(pw * scale), vh = (int)round(ph * scale);
    if (!vw) vw = 1;
    if (!vh) vh = 1;
    int x = (w - vw) / 2, y = (h - vh) / 2;
    if (vw != w || vh != h) {
        VkClearColorValue black = { .float32 = { 0, 0, 0, 1 } };
        VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        vkCmdClearColorImage(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &range);
        wsi_barrier(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    }
    VkImageBlit blit = { .srcSubresource = layer, .srcOffsets = { { 0, 0, 0 }, { pw, ph, 1 } },
        .dstSubresource = layer, .dstOffsets = { { x, y, 0 }, { x + vw, y + vh, 1 } } };
    VkFilter filter = canvas_frame && fabs(scale - round(scale)) > 0.001 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    vkCmdBlitImage(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, filter);
    if (canvas_frame)
        wsi_barrier(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
                    VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
#ifdef _WIN32
    (void)display;
#else
    if (display && movie_badge_ns) {
        uint32_t pixels[62 * 15];
        int left, top;
        int scale = movie_overlay(w, h, vw, vh, pixels, wsi.format.format == VK_FORMAT_R8G8B8A8_UNORM, &left, &top);
        if (!scale || !wsi.badge.map) return;
        int bw = 62 * scale, bh = 15 * scale;
        uint32_t *px = wsi.badge.map;
        for (int j = 0; j < bh; j++)
            for (int i = 0; i < bw; i++) *px++ = pixels[j / scale * 62 + i / scale];
        wsi_barrier(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        VkBufferImageCopy copy = { .imageSubresource = layer, .imageOffset = { left, top, 0 }, .imageExtent = { bw, bh, 1 } };
        vkCmdCopyBufferToImage(cmd, wsi.badge.buffer, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    }
#endif
}

/* The front image is always in GENERAL between submissions. canvas_mu keeps
 * it alive until the submission joins the game's ordered retirement queue. */
static int wsi_blit(uint32_t index, int pw, int ph, int canvas_frame) {
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    if (vkBeginCommandBuffer(wsi.cmd, &bi) != VK_SUCCESS) return 0;
    VkImage src = canvas_frame ? front.image : wsi.pixels.image, dst = wsi.images[index];
    VkImageSubresourceLayers layer = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    if (!canvas_frame) {
        wsi_barrier(wsi.cmd, src, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
        VkBufferImageCopy copy = { .imageSubresource = layer, .imageExtent = { (uint32_t)pw, (uint32_t)ph, 1 } };
        vkCmdCopyBufferToImage(wsi.cmd, wsi.upload.buffer, src, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    }
    wsi_fit(wsi.cmd, src, dst, pw, ph, wsi.size.width, wsi.size.height, canvas_frame, 1);
    wsi_barrier(wsi.cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0);
    if (vkEndCommandBuffer(wsi.cmd) != VK_SUCCESS) return 0;
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &wsi.cmd,
        .signalSemaphoreCount = 1, .pSignalSemaphores = &wsi.ready[index] };
    pthread_mutex_lock(&queue_mu);
    VkResult r = vkQueueSubmit(queue, 1, &submit, wsi.fence);
    pthread_mutex_unlock(&queue_mu);
    wsi.submitted = r == VK_SUCCESS;
    return wsi.submitted;
}

int gpu_window_present(const uint32_t *fb, int fbw, int fbh, int show_canvas) {
    if (!surface_ok || lost) return 0;
    int w = __atomic_load_n(&window_w, __ATOMIC_RELAXED), h = __atomic_load_n(&window_h, __ATOMIC_RELAXED);
    if (w < 1 || h < 1) goto skip;
    if (show_canvas) {
        pthread_mutex_lock(&canvas_mu);
        int ready = picture_ready;
        pthread_mutex_unlock(&canvas_mu);
        if (!ready) goto skip;
    }
    if (wsi.submitted) {
        if (vkWaitForFences(dev, 1, &wsi.fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) goto error;
        wsi.submitted = 0;
        if (vkResetFences(dev, 1, &wsi.fence) != VK_SUCCESS) goto error;
    }
    if (vkResetCommandPool(dev, wsi.pool, 0) != VK_SUCCESS) goto error;
#ifndef _WIN32
    if (movie_badge_ns && !wsi.badge.buffer &&
        !make_buffer(&wsi.badge, 62 * 15 * 8 * 8 * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 1)) free_buffer(&wsi.badge);
#endif
    if (!show_canvas && !wsi_upload(fb, fbw, fbh)) goto error;

    /* Wait on the presenter itself. Even a queue-side semaphore wait here
     * could strand unrelated work behind an invisible window. */
    uint32_t index;
    VkResult r;
    for (int attempt = 0; ; attempt++) {
        if (!wsi.surface && !wsi_open()) goto lost_surface;
        if (!wsi.chain || wsi.requested_w != w || wsi.requested_h != h)
            if (!wsi_resize(w, h)) goto lost_surface;
        r = vkAcquireNextImageKHR(dev, wsi.chain, 100000000, VK_NULL_HANDLE, wsi.fence, &index);
        if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) break;
        if (r == VK_TIMEOUT || r == VK_NOT_READY) goto skip;
        if (r == VK_ERROR_SURFACE_LOST_KHR) goto lost_surface;
        if (r != VK_ERROR_OUT_OF_DATE_KHR) goto error;
        wsi_drop_chain();
        if (attempt) goto skip;
    }
    if (vkWaitForFences(dev, 1, &wsi.fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS ||
        vkResetFences(dev, 1, &wsi.fence) != VK_SUCCESS) goto error;
    int ok;
    if (show_canvas) {
        pthread_mutex_lock(&canvas_mu);
        int ready = picture_ready && front.image && canvas_w > 0 && canvas_h > 0;
        ok = ready && wsi_blit(index, canvas_w, canvas_h, 1);
        pthread_mutex_unlock(&canvas_mu);
        if (!ready) { wsi_drop_chain(); goto skip; }
    } else ok = wsi_blit(index, fbw, fbh, 0);
    if (!ok) { wsi_drop_chain(); goto error; }
    VkPresentInfoKHR pi = { .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1,
        .pWaitSemaphores = &wsi.ready[index], .swapchainCount = 1, .pSwapchains = &wsi.chain, .pImageIndices = &index };
    VkResult shown = vkQueuePresentKHR(present_queue, &pi);
    wsi.presented = 1;
    if (shown != VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) wsi.requested_w = 0;
    if (shown == VK_ERROR_OUT_OF_DATE_KHR) goto skip;
    if (shown == VK_ERROR_SURFACE_LOST_KHR) {
        if (vkWaitForFences(dev, 1, &wsi.fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) goto error;
        goto lost_surface;
    }
    if (shown != VK_SUCCESS && shown != VK_SUBOPTIMAL_KHR) goto error;
    __atomic_add_fetch(&presents, 1, __ATOMIC_RELAXED);
    return 1;
lost_surface:
    wsi_drop_chain();
    if (wsi.surface) vkDestroySurfaceKHR(inst, wsi.surface, NULL);
    wsi.surface = VK_NULL_HANDLE;
skip:
    __atomic_add_fetch(&present_skips, 1, __ATOMIC_RELAXED);
    return 0;
error:
    __atomic_add_fetch(&present_errors, 1, __ATOMIC_RELAXED);
    return 0;
}
