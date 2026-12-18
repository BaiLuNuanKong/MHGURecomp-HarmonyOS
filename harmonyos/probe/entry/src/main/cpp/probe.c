#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <SDL3/SDL_vulkan.h>
#include <hilog/log.h>
#include <vulkan/vulkan.h>
#include "addr_probe.h"
#include "caps_probe.h"
#include "ohos_gamepad.h"
#include "triangle.h"

static void pad_probe_log(const char *msg)
{
    OH_LOG_Print(LOG_APP, LOG_INFO, 0x0001, "MHGU_PROBE", "%{public}s", msg);
}

#define INFO(...) OH_LOG_Print(LOG_APP, LOG_INFO, 0x0001, "VkProbe", __VA_ARGS__)
#define ERROR(...) OH_LOG_Print(LOG_APP, LOG_ERROR, 0x0001, "VkProbe", __VA_ARGS__)
#define CHECK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) { \
    ERROR("%{public}s result=%{public}d", #call, (int)r_); return r_; } } while (0)

static SDL_Window *window;
static VkInstance instance;
static VkPhysicalDevice gpu;
static VkDevice device;
static VkQueue queue;
static uint32_t family;
static VkCommandPool pool;
static VkCommandBuffer cmd;
static VkSurfaceKHR surface;
static VkSwapchainKHR chain;
static VkImage *images;
static VkSemaphore acquired, *ready;
static uint32_t ready_count;
static unsigned generation;

static VkResult make_surface(void)
{
    if (!SDL_Vulkan_CreateSurface(window, instance, NULL, &surface)) {
        ERROR("SDL_Vulkan_CreateSurface %{public}s", SDL_GetError());
        return VK_ERROR_SURFACE_LOST_KHR;
    }
    INFO("surface created");
    return VK_SUCCESS;
}

static VkResult init_gpu(void)
{
    uint32_t n = 0;
    const char *const *extensions = SDL_Vulkan_GetInstanceExtensions(&n);
    if (!extensions) {
        ERROR("extensions %{public}s", SDL_GetError());
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "VkProbe", .apiVersion = VK_API_VERSION_1_0 };
    VkInstanceCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app, .enabledExtensionCount = n, .ppEnabledExtensionNames = extensions };
    CHECK(vkCreateInstance(&ci, NULL, &instance));
    INFO("instance created requested API 1.0");
    CHECK(make_surface());
    CHECK(vkEnumeratePhysicalDevices(instance, &n, NULL));
    VkPhysicalDevice *devices = SDL_calloc(n, sizeof(*devices));
    if (!devices) return VK_ERROR_OUT_OF_HOST_MEMORY;
    VkResult result = vkEnumeratePhysicalDevices(instance, &n, devices);
    for (uint32_t i = 0; result == VK_SUCCESS && i < n && !gpu; ++i) {
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(devices[i], &props);
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) continue;
        uint32_t count;
        vkGetPhysicalDeviceQueueFamilyProperties(devices[i], &count, NULL);
        VkQueueFamilyProperties *q = SDL_calloc(count, sizeof(*q));
        if (!q) { result = VK_ERROR_OUT_OF_HOST_MEMORY; break; }
        vkGetPhysicalDeviceQueueFamilyProperties(devices[i], &count, q);
        for (family = 0; family < count; ++family) {
            VkBool32 supported;
            result = vkGetPhysicalDeviceSurfaceSupportKHR(devices[i], family, surface, &supported);
            if (result != VK_SUCCESS) break;
            if (supported && (q[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                gpu = devices[i];
                INFO("GPU %{public}s API %{public}u.%{public}u.%{public}u", props.deviceName,
                    VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion),
                    VK_VERSION_PATCH(props.apiVersion));
                break;
            }
        }
        SDL_free(q);
    }
    SDL_free(devices);
    CHECK(result);
    if (!gpu) return VK_ERROR_FEATURE_NOT_PRESENT;
    float priority = 1;
    VkDeviceQueueCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority };
    const char *ext = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceCreateInfo di = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi,
        .enabledExtensionCount = 1, .ppEnabledExtensionNames = &ext };
    CHECK(vkCreateDevice(gpu, &di, NULL, &device));
    vkGetDeviceQueue(device, family, 0, &queue);
    VkCommandPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = family, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    CHECK(vkCreateCommandPool(device, &pi, NULL, &pool));
    VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .commandBufferCount = 1, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY };
    CHECK(vkAllocateCommandBuffers(device, &ai, &cmd));
    CHECK(triangle_init(device));
    return VK_SUCCESS;
}

static void release_surface(void)
{
    if (device) {
        VkResult r = vkDeviceWaitIdle(device);
        if (r != VK_SUCCESS) ERROR("idle %{public}d", (int)r);
        triangle_release(device);
        vkDestroySemaphore(device, acquired, NULL);
        acquired = VK_NULL_HANDLE;
        while (ready_count) vkDestroySemaphore(device, ready[--ready_count], NULL);
        SDL_free(ready);
        ready = NULL;
        vkDestroySwapchainKHR(device, chain, NULL);
        chain = VK_NULL_HANDLE;
        SDL_free(images);
        images = NULL;
    }
    if (surface) {
        SDL_Vulkan_DestroySurface(instance, surface, NULL);
        surface = VK_NULL_HANDLE;
        INFO("surface released generation=%{public}u", generation);
    }
}

static VkResult rebuild(void)
{
    if (!surface) CHECK(make_surface());
    VkSurfaceCapabilitiesKHR caps;
    CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps));
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    VkExtent2D size = caps.currentExtent;
    if (size.width == UINT32_MAX) {
        int w, h;
        if (!SDL_GetWindowSizeInPixels(window, &w, &h) || w <= 0 || h <= 0) return VK_NOT_READY;
        size.width = SDL_clamp((uint32_t)w, caps.minImageExtent.width, caps.maxImageExtent.width);
        size.height = SDL_clamp((uint32_t)h, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (!size.width || !size.height) return VK_NOT_READY;
    uint32_t count = 1;
    VkSurfaceFormatKHR fmt;
    VkResult r = vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, &fmt);
    if (r != VK_INCOMPLETE) CHECK(r);
    if (!count) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    if (fmt.format == VK_FORMAT_UNDEFINED) fmt.format = VK_FORMAT_R8G8B8A8_UNORM;
    VkSwapchainCreateInfoKHR ci = { .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = surface, .minImageCount = caps.minImageCount,
        .imageFormat = fmt.format, .imageColorSpace = fmt.colorSpace, .imageExtent = size,
        .imageArrayLayers = 1, .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE, .preTransform = caps.currentTransform,
        .compositeAlpha = caps.supportedCompositeAlpha & (0u - caps.supportedCompositeAlpha),
        .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = VK_TRUE };
    CHECK(vkCreateSwapchainKHR(device, &ci, NULL, &chain));
    CHECK(vkGetSwapchainImagesKHR(device, chain, &count, NULL));
    images = SDL_calloc(count, sizeof(*images));
    if (!images) return VK_ERROR_OUT_OF_HOST_MEMORY;
    CHECK(vkGetSwapchainImagesKHR(device, chain, &count, images));
    CHECK(triangle_build(device, fmt.format, size, count, images));
    VkSemaphoreCreateInfo si = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    CHECK(vkCreateSemaphore(device, &si, NULL, &acquired));
    // Reacquiring the image guarantees its previous present wait has finished.
    ready = SDL_calloc(count, sizeof(*ready));
    if (!ready) return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (; ready_count < count; ++ready_count)
        CHECK(vkCreateSemaphore(device, &si, NULL, &ready[ready_count]));
    ++generation;
    INFO("swapchain created generation=%{public}u %{public}ux%{public}u", generation, size.width, size.height);
    INFO("triangle pipeline generation=%{public}u size=%{public}ux%{public}u", generation, size.width, size.height);
    return VK_SUCCESS;
}

static VkResult draw(bool orange, const char *phase)
{
    if (!chain) {
        VkResult r = rebuild();
        if (r != VK_SUCCESS) return r;
    }
    uint32_t index;
    VkResult acquire = vkAcquireNextImageKHR(device, chain, 100000000, acquired, VK_NULL_HANDLE, &index);
    if (acquire != VK_SUBOPTIMAL_KHR && acquire != VK_SUCCESS) return acquire;
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK(vkBeginCommandBuffer(cmd, &bi));
    VkClearColorValue color = { .float32 = { orange ? 1.f : 0.f, orange ? 0.25f : 0.08f,
        orange ? 0.f : 1.f, 1.f } };
    triangle_draw(cmd, index, color);
    CHECK(vkEndCommandBuffer(cmd));
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount = 1, .pWaitSemaphores = &acquired, .pWaitDstStageMask = &stage,
        .commandBufferCount = 1, .pCommandBuffers = &cmd,
        .signalSemaphoreCount = 1, .pSignalSemaphores = &ready[index] };
    CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
    VkPresentInfoKHR present = { .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = 1, .pWaitSemaphores = &ready[index],
        .swapchainCount = 1, .pSwapchains = &chain, .pImageIndices = &index };
    VkResult status = vkQueuePresentKHR(queue, &present);
    INFO("vkQueuePresentKHR result=%{public}d phase=%{public}s generation=%{public}u color=%{public}s vertices=3",
        (int)status, phase, generation, orange ? "orange" : "blue");
    // Only one frame in flight. This probe draws on events, never at refresh rate.
    CHECK(vkQueueWaitIdle(queue));
    return status;
}

// SDL_SendAppEvent only calls watchers for these lifecycle notifications.
// Queue a copy without recursively invoking watchers on the UI thread.
static Uint32 lifecycle;
static bool SDLCALL watch_lifecycle(void *userdata, SDL_Event *event)
{
    (void)userdata;
    switch (event->type) {
    case SDL_EVENT_TERMINATING:
    case SDL_EVENT_WILL_ENTER_BACKGROUND:
    case SDL_EVENT_DID_ENTER_BACKGROUND:
    case SDL_EVENT_WILL_ENTER_FOREGROUND:
    case SDL_EVENT_DID_ENTER_FOREGROUND: {
        SDL_Event copy = { 0 };
        copy.type = lifecycle;
        copy.user.code = (Sint32)event->type;
        if (SDL_PeepEvents(&copy, 1, SDL_ADDEVENT, 0, 0) != 1)
            ERROR("queue lifecycle event %{public}u failed", event->type);
        break;
    }
    }
    return true;
}

static SDL_Window *create_window(void)
{
    return SDL_CreateWindow("VkProbe", 800, 600, SDL_WINDOW_VULKAN | SDL_WINDOW_FULLSCREEN);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    int exit_code = 1;
    bool watching = false, loader = false;
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD) ||
        !(lifecycle = SDL_RegisterEvents(1)) ||
        !(watching = SDL_AddEventWatch(watch_lifecycle, NULL)) ||
        !(loader = SDL_Vulkan_LoadLibrary(NULL)) ||
        !(window = create_window())) {
        ERROR("SDL startup %{public}s", SDL_GetError());
        goto done;
    }
    INFO("video driver %{public}s", SDL_GetCurrentVideoDriver());
    addr_probe_run_runtime_tests();
    ohos_gamepad_set_logger(pad_probe_log);
    ohos_gamepad_set_verbose(true);
    ohos_gamepad_init();
    caps_probe_run();
    VkResult result = init_gpu();
    if (result != VK_SUCCESS) {
        ERROR("init_gpu result=%{public}d", (int)result);
        goto done;
    }

    bool background = false, orange = false, dirty = true, first = true, resumed = false;
    unsigned retries = 0, before_background = 0;
    for (;;) {
        ohos_gamepad_pump();
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_GAMEPAD_ADDED) {
                SDL_Gamepad *gp = SDL_OpenGamepad(e.gdevice.which);
                OH_LOG_Print(LOG_APP, LOG_INFO, 0x0001, "MHGU_PROBE",
                             "SDL_EVENT_GAMEPAD_ADDED id=%{public}u name=%{public}s open=%{public}d",
                             (unsigned)e.gdevice.which,
                             gp && SDL_GetGamepadName(gp) ? SDL_GetGamepadName(gp) : "?",
                             gp ? 1 : 0);
            } else if (e.type == SDL_EVENT_GAMEPAD_REMOVED) {
                SDL_Gamepad *gp = SDL_GetGamepadFromID(e.gdevice.which);
                OH_LOG_Print(LOG_APP, LOG_INFO, 0x0001, "MHGU_PROBE",
                             "SDL_EVENT_GAMEPAD_REMOVED id=%{public}u", (unsigned)e.gdevice.which);
                if (gp) SDL_CloseGamepad(gp);
            } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
                OH_LOG_Print(LOG_APP, LOG_INFO, 0x0001, "MHGU_PROBE",
                             "SDL_EVENT_GAMEPAD_BUTTON_%{public}s id=%{public}u btn=%{public}s",
                             e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ? "DOWN" : "UP",
                             (unsigned)e.gbutton.which,
                             SDL_GetGamepadStringForButton((SDL_GamepadButton)e.gbutton.button));
            } else if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && (e.gaxis.value > 8000 || e.gaxis.value < -8000)) {
                OH_LOG_Print(LOG_APP, LOG_INFO, 0x0001, "MHGU_PROBE",
                             "SDL_EVENT_GAMEPAD_AXIS_MOTION id=%{public}u axis=%{public}s val=%{public}d",
                             (unsigned)e.gaxis.which,
                             SDL_GetGamepadStringForAxis((SDL_GamepadAxis)e.gaxis.axis),
                             (int)e.gaxis.value);
            }
            Uint32 type = e.type == lifecycle ? (Uint32)e.user.code : e.type;
            switch (type) {
            case SDL_EVENT_QUIT:
            case SDL_EVENT_TERMINATING:
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                exit_code = 0;
                goto done;
            case SDL_EVENT_WILL_ENTER_BACKGROUND:
            case SDL_EVENT_DID_ENTER_BACKGROUND:
                INFO("background event=%{public}u", type);
                if (!background) caps_probe_on_background();
                before_background = generation;
                background = true;
                release_surface();
                break;
            case SDL_EVENT_WILL_ENTER_FOREGROUND:
                INFO("will foreground");
                break;
            case SDL_EVENT_DID_ENTER_FOREGROUND:
                INFO("did foreground");
                if (background) {
                    // The OHOS backend caches the native window at SDL window creation.
                    if (window) SDL_DestroyWindow(window);
                    window = NULL;
                    background = false;
                    caps_probe_on_foreground();
                    resumed = orange = !first;
                    dirty = true;
                    retries = 0;
                }
                break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                INFO("resize %{public}dx%{public}d", e.window.data1, e.window.data2);
                if (chain) release_surface();
                dirty = true;
                break;
            case SDL_EVENT_WINDOW_EXPOSED:
                dirty = true;
                break;
            }
        }
        if (background || !dirty) {
            SDL_Delay(20);
            continue;
        }
        if (!window) {
            window = create_window();
            if (!window) {
                if (++retries > 30) {
                    ERROR("window recreation failed %{public}s", SDL_GetError());
                    break;
                }
                if (retries == 1) INFO("waiting for native window");
                SDL_Delay(100);
                continue;
            }
            INFO("SDL window recreated");
        }
        result = draw(orange, resumed ? "resume" : first ? "first" : "redraw");
        if (result == VK_SUCCESS) {
            if (resumed) {
                if (generation <= before_background) {
                    ERROR("resume reused old swapchain");
                    break;
                }
                INFO("resume verified generation=%{public}u -> %{public}u", before_background, generation);
            }
            dirty = resumed = first = false;
            retries = 0;
        } else if ((result == VK_TIMEOUT || result == VK_NOT_READY) && ++retries <= 60) {
            if (retries == 1 || retries % 20 == 0)
                INFO("waiting result=%{public}d attempt=%{public}u", (int)result, retries);
            SDL_Delay(50);
        } else if ((result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_ERROR_SURFACE_LOST_KHR ||
                    result == VK_SUBOPTIMAL_KHR) && ++retries <= 30) {
            INFO("rebuild result=%{public}d", (int)result);
            release_surface();
            if (result == VK_ERROR_SURFACE_LOST_KHR) {
                SDL_DestroyWindow(window);
                window = NULL;
            }
            SDL_Delay(100);
        } else {
            ERROR("draw failed result=%{public}d", (int)result);
            break;
        }
    }
done:
    ohos_gamepad_shutdown();
    if (watching) SDL_RemoveEventWatch(watch_lifecycle, NULL);
    release_surface();
    if (device) {
        triangle_shutdown(device);
        vkDestroyCommandPool(device, pool, NULL);
        vkDestroyDevice(device, NULL);
    }
    if (instance) vkDestroyInstance(instance, NULL);
    if (window) SDL_DestroyWindow(window);
    if (loader) SDL_Vulkan_UnloadLibrary();
    caps_probe_shutdown();
    SDL_Quit();
    return exit_code;
}
