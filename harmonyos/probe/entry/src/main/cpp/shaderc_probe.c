#include "shaderc_probe.h"

#include <hilog/log.h>
#include <shaderc/shaderc.h>
#include <stdbool.h>
#include <string.h>

#define INFO(...) OH_LOG_Print(LOG_APP, LOG_INFO, 0x0001, "VkProbe", __VA_ARGS__)
#define ERROR(...) OH_LOG_Print(LOG_APP, LOG_ERROR, 0x0001, "VkProbe", __VA_ARGS__)

typedef struct {
    const char *stage;
    shaderc_shader_kind kind;
    shaderc_optimization_level optimization;
    const char *source;
} Sample;

static const Sample samples[] = {
    {"vert", shaderc_vertex_shader, shaderc_optimization_level_zero,
     "#version 450\nvoid main() { gl_Position = vec4(0.0, 0.0, 0.0, 1.0); }\n"},
    {"frag", shaderc_fragment_shader, shaderc_optimization_level_size,
     "#version 450\nlayout(location=0) out vec4 color;\n"
     "void main() { color = vec4(0.1, 0.4, 0.8, 1.0); }\n"},
    {"comp", shaderc_compute_shader, shaderc_optimization_level_performance,
     "#version 450\nlayout(local_size_x=1) in;\n"
     "layout(set=0, binding=0) buffer Output { uint value; } result;\n"
     "void main() { result.value = gl_GlobalInvocationID.x + 1u; }\n"},
};

static bool test_stage(VkDevice device, shaderc_compiler_t compiler, shaderc_compile_options_t options,
                       unsigned minor, const Sample *sample)
{
    shaderc_compile_options_set_optimization_level(options, sample->optimization);
    shaderc_compilation_result_t result = shaderc_compile_into_spv(
        compiler, sample->source, strlen(sample->source), sample->kind, sample->stage, "main", options);
    if (!result) {
        ERROR("shaderc_probe no result stage=%{public}s", sample->stage);
        return false;
    }

    bool ok = false;
    if (shaderc_result_get_compilation_status(result) != shaderc_compilation_status_success) {
        ERROR("shaderc_probe compile failed vk=1.%{public}u stage=%{public}s %{public}s",
              minor, sample->stage, shaderc_result_get_error_message(result));
    } else {
        size_t size = shaderc_result_get_length(result);
        const uint32_t *code = (const uint32_t *)shaderc_result_get_bytes(result);
        uint32_t max_version = minor == 1 ? 0x00010300u : 0x00010500u;
        if (code && size > 5 * sizeof(uint32_t) && size % sizeof(uint32_t) == 0 &&
            code[0] == 0x07230203u && code[1] >= 0x00010000u && code[1] <= max_version &&
            (code[1] & 0xff) == 0 && code[3] != 0 && code[4] == 0) {
            VkShaderModuleCreateInfo info = {
                .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size, .pCode = code,
            };
            VkShaderModule module = VK_NULL_HANDLE;
            VkResult rc = vkCreateShaderModule(device, &info, NULL, &module);
            ok = rc == VK_SUCCESS && module != VK_NULL_HANDLE;
            INFO("shaderc_probe vk=1.%{public}u stage=%{public}s bytes=%{public}u "
                 "spirv=1.%{public}u module=%{public}d",
                 minor, sample->stage, (unsigned)size, (code[1] >> 8) & 0xffu, (int)rc);
            if (ok) vkDestroyShaderModule(device, module, NULL);
        } else {
            ERROR("shaderc_probe invalid SPIR-V stage=%{public}s", sample->stage);
        }
    }
    shaderc_result_release(result);
    return ok;
}

void shaderc_probe_run(VkDevice device)
{
    INFO("shaderc_probe begin");
    shaderc_compiler_t compiler = shaderc_compiler_initialize();
    shaderc_compile_options_t options = shaderc_compile_options_initialize();
    unsigned passed = 0;
    bool rejected = false;
    if (compiler && options) {
        for (unsigned minor = 1; minor <= 2; ++minor) {
            shaderc_compile_options_set_target_env(options, shaderc_target_env_vulkan,
                minor == 1 ? shaderc_env_version_vulkan_1_1 : shaderc_env_version_vulkan_1_2);
            for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i)
                passed += test_stage(device, compiler, options, minor, &samples[i]);
        }
        static const char invalid[] = "#version 450\nvoid main() { gl_Position = ; }\n";
        shaderc_compilation_result_t bad = shaderc_compile_into_spv(
            compiler, invalid, sizeof(invalid) - 1, shaderc_vertex_shader, "invalid", "main", options);
        if (bad) {
            rejected = shaderc_result_get_compilation_status(bad) == shaderc_compilation_status_compilation_error
                       && shaderc_result_get_num_errors(bad) > 0;
            shaderc_result_release(bad);
        }
    } else {
        ERROR("shaderc_probe initialization failed");
    }
    if (options) shaderc_compile_options_release(options);
    if (compiler) shaderc_compiler_release(compiler);
    INFO("shaderc_probe summary passed=%{public}u rejected=%{public}d", passed, (int)rejected);
}
