/* Android feasibility probe, part 2: does this GPU have what runtime/src/window.c asks for?
 * Lists the Vulkan features and extensions vk_init_extensions / vk_init_device use, the BC texture formats the
 * game's textures are in, and the memory heaps. Nothing is drawn: instance + physical device queries only. */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

void out(const char *fmt, ...);
int gpu_missing_must;  /* set by gpu_probe: how many "needed today" items are missing */
char gpu_summary[512];

static const char *yn(VkBool32 b) { return b ? "yes" : "NO"; }

static void add_missing(const char *what) {
    size_t n = strlen(gpu_summary);
    snprintf(gpu_summary + n, sizeof gpu_summary - n, "%s%s", n ? ", " : "", what);
}

void gpu_probe(void) {
    out("=== GPU (Vulkan) ===");
    gpu_missing_must = 0;
    gpu_summary[0] = 0;
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "yw4probe",
                             .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance inst;
    VkResult r = vkCreateInstance(&ici, NULL, &inst);
    if (r != VK_SUCCESS) {
        out("no Vulkan instance (error %d)", r);
        gpu_missing_must = 99;
        snprintf(gpu_summary, sizeof gpu_summary, "no Vulkan at all");
        return;
    }
    uint32_t n = 1;
    VkPhysicalDevice gpu;
    if (vkEnumeratePhysicalDevices(inst, &n, &gpu) < 0 || !n) {
        out("no Vulkan GPU");
        gpu_missing_must = 99;
        snprintf(gpu_summary, sizeof gpu_summary, "no Vulkan GPU");
        vkDestroyInstance(inst, NULL);
        return;
    }

    VkPhysicalDeviceDriverProperties drv = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &drv};
    vkGetPhysicalDeviceProperties2(gpu, &p2);
    const VkPhysicalDeviceProperties *p = &p2.properties;
    out("GPU: %s", p->deviceName);
    out("Vulkan %u.%u.%u, driver: %s %s", VK_VERSION_MAJOR(p->apiVersion), VK_VERSION_MINOR(p->apiVersion),
        VK_VERSION_PATCH(p->apiVersion), drv.driverName, drv.driverInfo);
    if (p->apiVersion < VK_API_VERSION_1_3) out("  note: below Vulkan 1.3; dynamic rendering may still come as an extension");

    /* extensions */
    uint32_t ne = 0;
    vkEnumerateDeviceExtensionProperties(gpu, NULL, &ne, NULL);
    VkExtensionProperties *e = calloc(ne ? ne : 1, sizeof *e);
    vkEnumerateDeviceExtensionProperties(gpu, NULL, &ne, e);
    int host_import = 0, cond = 0, push = 0, budget = 0, border = 0;
    for (uint32_t i = 0; i < ne; i++) {
        const char *x = e[i].extensionName;
        if (!strcmp(x, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME)) host_import = 1;
        if (!strcmp(x, VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME)) cond = 1;
        if (!strcmp(x, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME)) push = 1;
        if (!strcmp(x, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)) budget = 1;
        if (!strcmp(x, VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME)) border = 1;
    }
    free(e);

    /* features, the same list vk_init_device enables */
    VkPhysicalDeviceVulkan13Features f13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features f12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &f13};
    VkPhysicalDeviceVulkan11Features f11 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &f12};
    VkPhysicalDeviceFeatures2 f2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f11};
    vkGetPhysicalDeviceFeatures2(gpu, &f2);
    const VkPhysicalDeviceFeatures *f = &f2.features;

    out("-- needed today (no fallback in the runtime yet) --");
    out("  host memory import (EXT_external_memory_host): %s", yn(host_import));
    if (!host_import) gpu_missing_must++, add_missing("host memory import");
    out("  BC texture formats (textureCompressionBC):      %s", yn(f->textureCompressionBC));
    if (!f->textureCompressionBC) gpu_missing_must++, add_missing("BC textures");
    out("  dynamic rendering (1.3):                        %s", yn(f13.dynamicRendering));
    if (!f13.dynamicRendering) gpu_missing_must++, add_missing("dynamic rendering");

    out("-- used when the GPU has it (check what breaks without) --");
    struct { const char *name; VkBool32 v; } opt[] = {
        {"geometryShader", f->geometryShader},
        {"depthClamp", f->depthClamp},
        {"depthBiasClamp", f->depthBiasClamp},
        {"fillModeNonSolid", f->fillModeNonSolid},
        {"independentBlend", f->independentBlend},
        {"dualSrcBlend", f->dualSrcBlend},
        {"logicOp", f->logicOp},
        {"multiDrawIndirect", f->multiDrawIndirect},
        {"imageCubeArray", f->imageCubeArray},
        {"fragmentStoresAndAtomics", f->fragmentStoresAndAtomics},
        {"vertexPipelineStoresAndAtomics", f->vertexPipelineStoresAndAtomics},
        {"shaderStorageImageWriteWithoutFormat", f->shaderStorageImageWriteWithoutFormat},
        {"occlusionQueryPrecise", f->occlusionQueryPrecise},
        {"samplerAnisotropy", f->samplerAnisotropy},
        {"shaderDrawParameters (1.1)", f11.shaderDrawParameters},
        {"timelineSemaphore (1.2)", f12.timelineSemaphore},
        {"bufferDeviceAddress (1.2)", f12.bufferDeviceAddress},
        {"shaderFloat16 (1.2)", f12.shaderFloat16},
        {"shaderDemoteToHelperInvocation (1.3)", f13.shaderDemoteToHelperInvocation},
        {"synchronization2 (1.3)", f13.synchronization2},
        {"conditional rendering (EXT)", cond},
        {"push descriptors (KHR)", push},
        {"memory budget (EXT)", budget},
        {"custom border color (EXT)", border},
    };
    for (unsigned i = 0; i < sizeof opt / sizeof opt[0]; i++) out("  %-38s %s", opt[i].name, yn(opt[i].v));
    out("  (texture formats phones do have: ASTC %s, ETC2 %s)", yn(f->textureCompressionASTC_LDR),
        yn(f->textureCompressionETC2));

    /* BC formats one by one: some drivers sample a few without claiming the whole feature */
    struct { const char *name; VkFormat fmt; } bc[] = {
        {"BC1", VK_FORMAT_BC1_RGBA_UNORM_BLOCK}, {"BC2", VK_FORMAT_BC2_UNORM_BLOCK},
        {"BC3", VK_FORMAT_BC3_UNORM_BLOCK},      {"BC4", VK_FORMAT_BC4_UNORM_BLOCK},
        {"BC5", VK_FORMAT_BC5_UNORM_BLOCK},      {"BC7", VK_FORMAT_BC7_UNORM_BLOCK},
    };
    char line[256] = "  BC formats sampleable:";
    for (unsigned i = 0; i < sizeof bc / sizeof bc[0]; i++) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(gpu, bc[i].fmt, &fp);
        size_t l = strlen(line);
        snprintf(line + l, sizeof line - l, " %s=%s", bc[i].name,
                 (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) ? "yes" : "NO");
    }
    out("%s", line);

    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(gpu, &mp);
    for (uint32_t i = 0; i < mp.memoryHeapCount; i++)
        out("  memory heap %u: %" PRIu64 " MiB%s", i, (uint64_t)(mp.memoryHeaps[i].size >> 20),
            (mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) ? " (GPU)" : "");
    out("  limits: max texture %u, max push constants %u, max bound sets %u", p->limits.maxImageDimension2D,
        p->limits.maxPushConstantsSize, p->limits.maxBoundDescriptorSets);
    vkDestroyInstance(inst, NULL);
}
