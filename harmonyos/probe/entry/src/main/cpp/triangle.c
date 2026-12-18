#include "triangle.h"

#include <hilog/log.h>
#include <shaderc/shaderc.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(call) do { VkResult r = (call); if (r != VK_SUCCESS) return r; } while (0)

static const char vertex_source[] =
    "#version 450\n"
    "layout(location=0) out vec3 tint;\n"
    "const vec2 positions[3] = vec2[](vec2(0,-0.65), vec2(-0.75,0.65), vec2(0.75,0.65));\n"
    "const vec3 colors[3] = vec3[](vec3(1,0.04,0.18), vec3(0.03,1,0.36), vec3(0.14,0.48,1));\n"
    "void main() {\n"
    "    gl_Position = vec4(positions[gl_VertexIndex], 0, 1);\n"
    "    tint = colors[gl_VertexIndex];\n"
    "}\n";

static const char fragment_source[] =
    "#version 450\n"
    "layout(location=0) in vec3 tint;\n"
    "layout(location=0) out vec4 color;\n"
    "void main() { color = vec4(tint, 1); }\n";

static VkShaderModule vert, frag;
static VkPipelineLayout layout;
static VkPipeline pipeline;
static VkRenderPass pass;
static VkExtent2D size;
static struct Target {
    VkImageView view;
    VkFramebuffer framebuffer;
} *targets;
static uint32_t target_count;

static VkResult compile(VkDevice device, shaderc_compiler_t compiler, shaderc_compile_options_t options,
                        shaderc_shader_kind kind, const char *source, VkShaderModule *module)
{
    shaderc_compilation_result_t result = shaderc_compile_into_spv(
        compiler, source, strlen(source), kind, "triangle", "main", options);
    if (!result) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult rc = VK_ERROR_INITIALIZATION_FAILED;
    if (shaderc_result_get_compilation_status(result) == shaderc_compilation_status_success) {
        VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = shaderc_result_get_length(result),
            .pCode = (const uint32_t *)shaderc_result_get_bytes(result) };
        VkShaderModule created;
        rc = vkCreateShaderModule(device, &ci, NULL, &created);
        if (rc == VK_SUCCESS) *module = created;
    } else {
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0x0001, "VkProbe", "triangle compile: %{public}s",
                     shaderc_result_get_error_message(result));
    }
    shaderc_result_release(result);
    return rc;
}

VkResult triangle_init(VkDevice device)
{
    shaderc_compiler_t compiler = shaderc_compiler_initialize();
    shaderc_compile_options_t options = shaderc_compile_options_initialize();
    VkResult rc = VK_ERROR_INITIALIZATION_FAILED;
    if (compiler && options) {
        shaderc_compile_options_set_target_env(options, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_0);
        rc = compile(device, compiler, options, shaderc_vertex_shader, vertex_source, &vert);
        if (rc == VK_SUCCESS)
            rc = compile(device, compiler, options, shaderc_fragment_shader, fragment_source, &frag);
    }
    if (options) shaderc_compile_options_release(options);
    if (compiler) shaderc_compiler_release(compiler);
    if (rc != VK_SUCCESS) return rc;
    VkPipelineLayoutCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkPipelineLayout created;
    CHECK(vkCreatePipelineLayout(device, &ci, NULL, &created));
    layout = created;
    return VK_SUCCESS;
}

void triangle_shutdown(VkDevice device)
{
    vkDestroyPipelineLayout(device, layout, NULL);
    vkDestroyShaderModule(device, frag, NULL);
    vkDestroyShaderModule(device, vert, NULL);
}

static VkResult create_pipeline(VkDevice device)
{
    VkPipelineShaderStageCreateInfo stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vert, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = frag, .pName = "main" }
    };
    VkPipelineVertexInputStateCreateInfo input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    // A centered square viewport keeps proportions on both tablet and phone screens.
    float side = (float)(size.width < size.height ? size.width : size.height);
    VkViewport viewport = { (size.width - side) / 2, (size.height - side) / 2, side, side, 0, 1 };
    VkRect2D scissor = { .extent = size };
    VkPipelineViewportStateCreateInfo view = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .pViewports = &viewport, .scissorCount = 1, .pScissors = &scissor };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1 };
    VkPipelineMultisampleStateCreateInfo samples = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState color = { .colorWriteMask = VK_COLOR_COMPONENT_R_BIT |
        VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT };
    VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &color };
    VkGraphicsPipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2, .pStages = stages, .pVertexInputState = &input, .pInputAssemblyState = &assembly,
        .pViewportState = &view, .pRasterizationState = &raster, .pMultisampleState = &samples,
        .pColorBlendState = &blend, .layout = layout, .renderPass = pass };
    VkPipeline created;
    CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &ci, NULL, &created));
    pipeline = created;
    return VK_SUCCESS;
}

VkResult triangle_build(VkDevice device, VkFormat format, VkExtent2D extent,
                        uint32_t count, const VkImage *images)
{
    size = extent;
    VkAttachmentDescription attachment = { .format = format, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR };
    VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription subpass = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1, .pColorAttachments = &ref };
    VkSubpassDependency dep = { .srcSubpass = VK_SUBPASS_EXTERNAL, .dstSubpass = 0,
        .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT };
    VkRenderPassCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &attachment, .subpassCount = 1, .pSubpasses = &subpass,
        .dependencyCount = 1, .pDependencies = &dep };
    // Only publish successful handles: cleanup also runs after partial builds.
    VkRenderPass created;
    CHECK(vkCreateRenderPass(device, &ci, NULL, &created));
    pass = created;
    CHECK(create_pipeline(device));
    targets = calloc(count, sizeof(*targets));
    if (!targets) return VK_ERROR_OUT_OF_HOST_MEMORY;
    target_count = count;
    for (uint32_t i = 0; i < count; ++i) {
        VkImageViewCreateInfo view = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = images[i], .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
        VkImageView image_view;
        CHECK(vkCreateImageView(device, &view, NULL, &image_view));
        targets[i].view = image_view;
        VkFramebufferCreateInfo fb = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            .renderPass = pass, .attachmentCount = 1, .pAttachments = &targets[i].view,
            .width = size.width, .height = size.height, .layers = 1 };
        VkFramebuffer framebuffer;
        CHECK(vkCreateFramebuffer(device, &fb, NULL, &framebuffer));
        targets[i].framebuffer = framebuffer;
    }
    return VK_SUCCESS;
}

void triangle_release(VkDevice device)
{
    for (uint32_t i = 0; i < target_count; ++i) {
        vkDestroyFramebuffer(device, targets[i].framebuffer, NULL);
        vkDestroyImageView(device, targets[i].view, NULL);
    }
    free(targets);
    targets = NULL;
    target_count = 0;
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyRenderPass(device, pass, NULL);
    pipeline = VK_NULL_HANDLE;
    pass = VK_NULL_HANDLE;
}

void triangle_draw(VkCommandBuffer cmd, uint32_t index, VkClearColorValue background)
{
    VkClearValue clear = { .color = background };
    VkRenderPassBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = pass, .framebuffer = targets[index].framebuffer, .renderArea = { .extent = size },
        .clearValueCount = 1, .pClearValues = &clear };
    vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);
}
