#include "caps_probe.h"
#include "shaderc_probe.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <errno.h>
#include <hilog/log.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define INFO(...) OH_LOG_Print(LOG_APP, LOG_INFO, 0x0001, "VkProbe", __VA_ARGS__)
#define ERROR(...) OH_LOG_Print(LOG_APP, LOG_ERROR, 0x0001, "VkProbe", __VA_ARGS__)

static SDL_AudioStream *g_audio_stream;
static bool g_audio_inited;
static bool g_gamepad_inited;

static bool has_ext(const VkExtensionProperties *exts, uint32_t count, const char *name)
{
    for (uint32_t i = 0; i < count; ++i) {
        if (strcmp(exts[i].extensionName, name) == 0) return true;
    }
    return false;
}

static bool push_silence_50ms(SDL_AudioStream *stream)
{
    if (!stream) return false;
    // 48000 Hz * 0.05 s = 2400 frames, stereo S16 = 9600 bytes of silence.
    static const uint8_t silence[2400 * 2 * sizeof(int16_t)] = {0};
    return SDL_PutAudioStreamData(stream, silence, (int)sizeof(silence));
}

static void probe_vulkan_12(bool *inst_ok_out, bool *dev_ok_out, uint32_t *api_ver_out)
{
    *inst_ok_out = false;
    *dev_ok_out = false;
    *api_ver_out = 0;

    uint32_t inst_ver = VK_API_VERSION_1_0;
    PFN_vkEnumerateInstanceVersion enum_ver =
        (PFN_vkEnumerateInstanceVersion)vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion");
    VkResult ver_rc = enum_ver ? enum_ver(&inst_ver) : VK_SUCCESS;
    INFO("caps_probe vk_inst_version rc=%{public}d ver=%{public}u.%{public}u.%{public}u",
         (int)ver_rc, VK_VERSION_MAJOR(inst_ver), VK_VERSION_MINOR(inst_ver), VK_VERSION_PATCH(inst_ver));

    uint32_t ni = 0;
    vkEnumerateInstanceExtensionProperties(NULL, &ni, NULL);
    VkExtensionProperties *ip = ni ? (VkExtensionProperties *)SDL_calloc(ni, sizeof(*ip)) : NULL;
    if (ip) vkEnumerateInstanceExtensionProperties(NULL, &ni, ip);

    bool has_caps2 = ip && has_ext(ip, ni, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
    bool has_cs = ip && has_ext(ip, ni, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
    bool has_dbg = ip && has_ext(ip, ni, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    SDL_free(ip);
    INFO("caps_probe vk_inst_exts total=%{public}u caps2=%{public}d colorspace=%{public}d debug_utils=%{public}d",
         ni, has_caps2 ? 1 : 0, has_cs ? 1 : 0, has_dbg ? 1 : 0);

    uint32_t n_sdl = 0;
    const char *const *sdl_ext = SDL_Vulkan_GetInstanceExtensions(&n_sdl);
    const char *ext[16];
    uint32_t n_ext = 0;
    for (uint32_t i = 0; sdl_ext && i < n_sdl && n_ext < 13; ++i) {
        ext[n_ext++] = sdl_ext[i];
    }
    if (has_caps2 && n_ext < 16) ext[n_ext++] = VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME;
    if (has_cs && n_ext < 16) ext[n_ext++] = VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME;

    VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "VkProbeCaps",
        .pEngineName = "VkProbeCaps",
        .apiVersion = VK_API_VERSION_1_2,
    };
    VkInstanceCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app,
        .enabledExtensionCount = n_ext,
        .ppEnabledExtensionNames = ext,
    };

    VkInstance inst = VK_NULL_HANDLE;
    VkResult rc = vkCreateInstance(&ci, NULL, &inst);
    INFO("caps_probe vkCreateInstance_v12 rc=%{public}d", (int)rc);
    if (rc != VK_SUCCESS || !inst) return;
    *inst_ok_out = true;

    uint32_t npd = 0;
    vkEnumeratePhysicalDevices(inst, &npd, NULL);
    if (!npd) {
        ERROR("caps_probe vk no physical devices");
        vkDestroyInstance(inst, NULL);
        return;
    }
    VkPhysicalDevice *pds = (VkPhysicalDevice *)SDL_calloc(npd, sizeof(*pds));
    if (!pds) {
        vkDestroyInstance(inst, NULL);
        return;
    }
    vkEnumeratePhysicalDevices(inst, &npd, pds);

    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props = {0};
    for (uint32_t i = 0; i < npd; ++i) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pds[i], &p);
        if (p.apiVersion < VK_API_VERSION_1_2) continue;
        phys = pds[i];
        props = p;
        if (p.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU) break;
    }
    SDL_free(pds);
    if (!phys) {
        ERROR("caps_probe no Vulkan 1.2 physical device");
        vkDestroyInstance(inst, NULL);
        return;
    }
    *api_ver_out = props.apiVersion;

    VkPhysicalDeviceDriverProperties dp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &dp};
    vkGetPhysicalDeviceProperties2(phys, &p2);
    INFO("caps_probe vk_gpu name=%{public}s api=%{public}u.%{public}u.%{public}u drv=0x%{public}x type=%{public}d "
         "drv_id=%{public}u drv_name=%{public}s drv_info=%{public}s",
         props.deviceName,
         VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion), VK_VERSION_PATCH(props.apiVersion),
         props.driverVersion, (int)props.deviceType,
         (unsigned)dp.driverID, dp.driverName, dp.driverInfo);

    INFO("caps_probe vk_limits aniso=%{public}.1f img2d=%{public}u desc_sets=%{public}u push=%{public}u "
         "ubo_range=%{public}u ubo_align=%{public}llu",
         props.limits.maxSamplerAnisotropy, props.limits.maxImageDimension2D,
         props.limits.maxBoundDescriptorSets, props.limits.maxPushConstantsSize,
         props.limits.maxUniformBufferRange, (unsigned long long)props.limits.minUniformBufferOffsetAlignment);

    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, NULL);
    VkQueueFamilyProperties *qp = nq ? (VkQueueFamilyProperties *)SDL_calloc(nq, sizeof(*qp)) : NULL;
    if (qp) vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, qp);
    uint32_t qfam = UINT32_MAX;
    for (uint32_t i = 0; qp && i < nq; ++i) {
        if ((qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (qp[i].queueFlags & VK_QUEUE_COMPUTE_BIT)) {
            qfam = i;
            INFO("caps_probe vk_queue qfam=%{public}u flags=0x%{public}x count=%{public}u",
                 i, (unsigned)qp[i].queueFlags, qp[i].queueCount);
            break;
        }
    }
    SDL_free(qp);

    uint32_t ne = 0;
    vkEnumerateDeviceExtensionProperties(phys, NULL, &ne, NULL);
    VkExtensionProperties *ep = ne ? (VkExtensionProperties *)SDL_calloc(ne, sizeof(*ep)) : NULL;
    if (ep) vkEnumerateDeviceExtensionProperties(phys, NULL, &ne, ep);

    bool e_swapchain = ep && has_ext(ep, ne, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    bool e_robust2 = ep && has_ext(ep, ne, "VK_EXT_robustness2");
    bool e_cbc = ep && has_ext(ep, ne, "VK_EXT_custom_border_color");
    bool e_div = ep && has_ext(ep, ne, "VK_EXT_vertex_attribute_divisor");
    bool e_stencil = ep && has_ext(ep, ne, "VK_EXT_shader_stencil_export");
    bool e_bias = ep && has_ext(ep, ne, "VK_EXT_depth_bias_control");
    bool e_hdr = ep && has_ext(ep, ne, "VK_EXT_hdr_metadata");
    bool e_mirror = ep && has_ext(ep, ne, VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME);
    SDL_free(ep);

    INFO("caps_probe vk_dev_exts total=%{public}u swapchain=%{public}d robust2=%{public}d cbc=%{public}d "
         "divisor=%{public}d stencil_exp=%{public}d depth_bias=%{public}d hdr=%{public}d mirror_clamp=%{public}d",
         ne, e_swapchain ? 1 : 0, e_robust2 ? 1 : 0, e_cbc ? 1 : 0,
         e_div ? 1 : 0, e_stencil ? 1 : 0, e_bias ? 1 : 0, e_hdr ? 1 : 0, e_mirror ? 1 : 0);

    VkPhysicalDeviceVulkan12Features f12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan11Features f11 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &f12};
    void *tail = &f12;

#ifdef VK_EXT_robustness2
    VkPhysicalDeviceRobustness2FeaturesEXT r2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
    if (e_robust2) { ((VkBaseOutStructure *)tail)->pNext = (VkBaseOutStructure *)&r2; tail = &r2; }
#endif
#ifdef VK_EXT_custom_border_color
    VkPhysicalDeviceCustomBorderColorFeaturesEXT cbc = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT};
    if (e_cbc) { ((VkBaseOutStructure *)tail)->pNext = (VkBaseOutStructure *)&cbc; tail = &cbc; }
#endif
#ifdef VK_EXT_vertex_attribute_divisor
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT div = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT};
    if (e_div) { ((VkBaseOutStructure *)tail)->pNext = (VkBaseOutStructure *)&div; tail = &div; }
#endif
#ifdef VK_EXT_depth_bias_control
    VkPhysicalDeviceDepthBiasControlFeaturesEXT dbc = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_BIAS_CONTROL_FEATURES_EXT};
    if (e_bias) { ((VkBaseOutStructure *)tail)->pNext = (VkBaseOutStructure *)&dbc; tail = &dbc; }
#endif

    VkPhysicalDeviceFeatures2 f2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f11};
    vkGetPhysicalDeviceFeatures2(phys, &f2);
    const VkPhysicalDeviceFeatures *b = &f2.features;

    INFO("caps_probe vk_core1 indepBlend=%{public}d dualSrc=%{public}d logicOp=%{public}d wire=%{public}d "
         "aniso=%{public}d bc=%{public}d astc=%{public}d int64=%{public}d biasClamp=%{public}d depthClamp=%{public}d "
         "pts=%{public}d lines=%{public}d",
         b->independentBlend, b->dualSrcBlend, b->logicOp, b->fillModeNonSolid,
         b->samplerAnisotropy, b->textureCompressionBC, b->textureCompressionASTC_LDR, b->shaderInt64,
         b->depthBiasClamp, b->depthClamp, b->largePoints, b->wideLines);

    INFO("caps_probe vk_core2 cubeArr=%{public}d sampleRate=%{public}d fragStore=%{public}d vertStore=%{public}d "
         "robustBuf=%{public}d clipDist=%{public}d multiVp=%{public}d imgWriteWoFmt=%{public}d "
         "geom=%{public}d tess=%{public}d",
         b->imageCubeArray, b->sampleRateShading, b->fragmentStoresAndAtomics, b->vertexPipelineStoresAndAtomics,
         b->robustBufferAccess, b->shaderClipDistance, b->multiViewport, b->shaderStorageImageWriteWithoutFormat,
         b->geometryShader, b->tessellationShader);

    INFO("caps_probe vk_11_12 sb16=%{public}d timeline=%{public}d int8=%{public}d fp16=%{public}d "
         "mirror=%{public}d uboSb8=%{public}d sb8=%{public}d scalar=%{public}d",
         f11.storageBuffer16BitAccess, f12.timelineSemaphore, f12.shaderInt8, f12.shaderFloat16,
         f12.samplerMirrorClampToEdge, f12.uniformAndStorageBuffer8BitAccess, f12.storageBuffer8BitAccess,
         f12.scalarBlockLayout);

#ifdef VK_EXT_robustness2
    if (e_robust2) INFO("caps_probe vk_ext_robust2 buf2=%{public}d img2=%{public}d null=%{public}d",
                        r2.robustBufferAccess2, r2.robustImageAccess2, r2.nullDescriptor);
#endif
#ifdef VK_EXT_custom_border_color
    if (e_cbc) INFO("caps_probe vk_ext_cbc colors=%{public}d woFmt=%{public}d",
                    cbc.customBorderColors, cbc.customBorderColorWithoutFormat);
#endif
#ifdef VK_EXT_vertex_attribute_divisor
    if (e_div) INFO("caps_probe vk_ext_div instRate=%{public}d zero=%{public}d",
                    div.vertexAttributeInstanceRateDivisor, div.vertexAttributeInstanceRateZeroDivisor);
#endif
#ifdef VK_EXT_depth_bias_control
    if (e_bias) INFO("caps_probe vk_ext_dbc ctl=%{public}d unorm=%{public}d",
                     dbc.depthBiasControl, dbc.leastRepresentableValueForceUnormRepresentation);
#endif

    VkFormatProperties fp_d24s8 = {0}, fp_d32s8 = {0}, fp_astc = {0}, fp_bc1 = {0}, fp_bc7 = {0};
    vkGetPhysicalDeviceFormatProperties(phys, VK_FORMAT_D24_UNORM_S8_UINT, &fp_d24s8);
    vkGetPhysicalDeviceFormatProperties(phys, VK_FORMAT_D32_SFLOAT_S8_UINT, &fp_d32s8);
    vkGetPhysicalDeviceFormatProperties(phys, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, &fp_astc);
    vkGetPhysicalDeviceFormatProperties(phys, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, &fp_bc1);
    vkGetPhysicalDeviceFormatProperties(phys, VK_FORMAT_BC7_UNORM_BLOCK, &fp_bc7);
    INFO("caps_probe vk_formats d24s8=0x%{public}x d32s8=0x%{public}x astc4x4=0x%{public}x bc1=0x%{public}x bc7=0x%{public}x",
         (unsigned)fp_d24s8.optimalTilingFeatures, (unsigned)fp_d32s8.optimalTilingFeatures,
         (unsigned)fp_astc.optimalTilingFeatures, (unsigned)fp_bc1.optimalTilingFeatures,
         (unsigned)fp_bc7.optimalTilingFeatures);

    if (qfam != UINT32_MAX) {
        const char *dev_ext[16];
        uint32_t n_dev_ext = 0;
        if (e_swapchain) dev_ext[n_dev_ext++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
        if (e_stencil) dev_ext[n_dev_ext++] = "VK_EXT_shader_stencil_export";
        if (e_hdr) dev_ext[n_dev_ext++] = "VK_EXT_hdr_metadata";

        VkPhysicalDeviceVulkan12Features en12 = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
            .timelineSemaphore = f12.timelineSemaphore,
            .shaderInt8 = f12.shaderInt8,
            .shaderFloat16 = f12.shaderFloat16,
            .samplerMirrorClampToEdge = f12.samplerMirrorClampToEdge,
            .uniformAndStorageBuffer8BitAccess = f12.uniformAndStorageBuffer8BitAccess,
            .storageBuffer8BitAccess = f12.storageBuffer8BitAccess,
            .scalarBlockLayout = f12.scalarBlockLayout,
        };
        VkPhysicalDeviceVulkan11Features en11 = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
            .storageBuffer16BitAccess = f11.storageBuffer16BitAccess,
            .pNext = &en12,
        };
        VkPhysicalDeviceFeatures2 en2 = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
            .pNext = &en11,
            .features = f2.features,
        };

        float prio = 1.0f;
        VkDeviceQueueCreateInfo qi = {
            .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .queueFamilyIndex = qfam,
            .queueCount = 1,
            .pQueuePriorities = &prio,
        };
        VkDeviceCreateInfo di = {
            .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
            .pNext = &en2,
            .queueCreateInfoCount = 1,
            .pQueueCreateInfos = &qi,
            .enabledExtensionCount = n_dev_ext,
            .ppEnabledExtensionNames = dev_ext,
        };
        VkDevice dev = VK_NULL_HANDLE;
        VkResult drc = vkCreateDevice(phys, &di, NULL, &dev);
        INFO("caps_probe vkCreateDevice_v12 rc=%{public}d exts=%{public}u", (int)drc, n_dev_ext);
        if (drc == VK_SUCCESS && dev) {
            *dev_ok_out = true;
            shaderc_probe_run(dev);
            vkDestroyDevice(dev, NULL);
        }
    }

    vkDestroyInstance(inst, NULL);
}

static void probe_gamepad(bool *ok_out, int *n_joy_out, int *n_pad_out)
{
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "0");
    bool ok = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    g_gamepad_inited = ok;
    int nj = 0, np = 0;
    if (ok) {
        SDL_JoystickID *joys = SDL_GetJoysticks(&nj);
        SDL_free(joys);
        SDL_JoystickID *pads = SDL_GetGamepads(&np);
        SDL_free(pads);
        INFO("caps_probe gamepad ok=1 joysticks=%{public}d gamepads=%{public}d", nj, np);
    } else {
        ERROR("caps_probe gamepad ok=0 err=%{public}s", SDL_GetError());
    }
    *ok_out = ok;
    *n_joy_out = nj;
    *n_pad_out = np;
}

static void probe_audio(bool *ok_out, bool *drained_out)
{
    *ok_out = false;
    *drained_out = false;
    bool ok = SDL_InitSubSystem(SDL_INIT_AUDIO);
    g_audio_inited = ok;
    const char *drv = ok ? SDL_GetCurrentAudioDriver() : NULL;
    if (!ok) {
        ERROR("caps_probe audio init ok=0 err=%{public}s", SDL_GetError());
        return;
    }
    INFO("caps_probe audio init ok=1 driver=%{public}s", drv ? drv : "(null)");

    SDL_AudioSpec spec = {SDL_AUDIO_S16, 2, 48000};
    g_audio_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (!g_audio_stream) {
        ERROR("caps_probe audio open_stream failed err=%{public}s", SDL_GetError());
        return;
    }
    bool put_ok = push_silence_50ms(g_audio_stream);
    int q_before = SDL_GetAudioStreamQueued(g_audio_stream);
    bool res_ok = SDL_ResumeAudioStreamDevice(g_audio_stream);
    SDL_Delay(60);
    int q_after = SDL_GetAudioStreamQueued(g_audio_stream);
    *ok_out = put_ok && res_ok;
    *drained_out = (q_before > 0 && q_after < q_before);
    INFO("caps_probe audio stream put=%{public}d resume=%{public}d queued_before=%{public}d queued_after=%{public}d drained=%{public}d",
         put_ok ? 1 : 0, res_ok ? 1 : 0, q_before, q_after, *drained_out ? 1 : 0);
}

static void probe_paths(bool *pref_ok_out)
{
    *pref_ok_out = false;
    char *pref = SDL_GetPrefPath("io.github.bailunuankong.mhgurecomp", "vkprobe");
    const char *base = SDL_GetBasePath();
    INFO("caps_probe paths pref=%{public}s base=%{public}s",
         pref ? pref : "(null)", base ? base : "(null)");

    if (pref) {
        char path[1024];
        snprintf(path, sizeof(path), "%s/caps_probe_tmp.txt", pref);
        const char *msg = "caps_probe_rw_ok";
        FILE *f = fopen(path, "wb");
        if (f) {
            size_t wr = fwrite(msg, 1, strlen(msg), f);
            int c_rc = fclose(f);
            char buf[32] = {0};
            FILE *fr = fopen(path, "rb");
            size_t rd = fr ? fread(buf, 1, sizeof(buf) - 1, fr) : 0;
            if (fr) fclose(fr);
            int rm_rc = remove(path);
            *pref_ok_out = (wr == strlen(msg) && c_rc == 0 && rd == strlen(msg) &&
                            strcmp(buf, msg) == 0 && rm_rc == 0);
            INFO("caps_probe pref_rw ok=%{public}d wr=%{public}zu rd=%{public}zu rm=%{public}d",
                 *pref_ok_out ? 1 : 0, wr, rd, rm_rc);
        } else {
            ERROR("caps_probe pref_rw fopen failed errno=%{public}d", errno);
        }
        SDL_free(pref);
    }
}

void caps_probe_run(void)
{
    bool vk_inst_ok = false, vk_dev_ok = false;
    uint32_t vk_api = 0;
    probe_vulkan_12(&vk_inst_ok, &vk_dev_ok, &vk_api);
    if (!vk_dev_ok) ERROR("shaderc_probe skipped: no Vulkan 1.2 device");

    bool pad_ok = false;
    int nj = 0, np = 0;
    probe_gamepad(&pad_ok, &nj, &np);

    bool aud_ok = false, aud_drained = false;
    probe_audio(&aud_ok, &aud_drained);

    bool pref_ok = false;
    probe_paths(&pref_ok);

    INFO("caps_probe summary vk_inst=%{public}d vk_dev=%{public}d vk_api=%{public}u.%{public}u.%{public}u "
         "gamepad=%{public}d(%{public}d/%{public}d) audio=%{public}d(drained=%{public}d) pref_rw=%{public}d",
         vk_inst_ok ? 1 : 0, vk_dev_ok ? 1 : 0,
         VK_VERSION_MAJOR(vk_api), VK_VERSION_MINOR(vk_api), VK_VERSION_PATCH(vk_api),
         pad_ok ? 1 : 0, nj, np, aud_ok ? 1 : 0, aud_drained ? 1 : 0, pref_ok ? 1 : 0);
}

void caps_probe_on_background(void)
{
    if (!g_audio_stream) return;
    Uint64 t0 = SDL_GetTicksNS();
    bool ok = SDL_PauseAudioStreamDevice(g_audio_stream);
    double ms = (double)(SDL_GetTicksNS() - t0) / 1e6;
    INFO("caps_probe audio_bg pause ok=%{public}d elapsed_ms=%{public}.2f", ok ? 1 : 0, ms);
}

void caps_probe_on_foreground(void)
{
    if (!g_audio_stream) return;
    Uint64 t0 = SDL_GetTicksNS();
    bool put_ok = push_silence_50ms(g_audio_stream);
    bool res_ok = SDL_ResumeAudioStreamDevice(g_audio_stream);
    int queued = SDL_GetAudioStreamQueued(g_audio_stream);
    double ms = (double)(SDL_GetTicksNS() - t0) / 1e6;
    INFO("caps_probe audio_fg resume ok=%{public}d put=%{public}d queued=%{public}d elapsed_ms=%{public}.2f",
         res_ok ? 1 : 0, put_ok ? 1 : 0, queued, ms);
}

void caps_probe_shutdown(void)
{
    if (g_audio_stream) {
        SDL_DestroyAudioStream(g_audio_stream);
        g_audio_stream = NULL;
    }
    if (g_audio_inited) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        g_audio_inited = false;
    }
    if (g_gamepad_inited) {
        SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
        g_gamepad_inited = false;
    }
}
