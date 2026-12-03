/* Android feasibility probe, part 3 (v4): can Vulkan memory sit at a FIXED address of our choosing?
 *
 * Adreno has no VK_EXT_external_memory_host, so the PC way (import the game's memory into Vulkan) is out. The other
 * direction: allocate Vulkan memory and put it at the game's address, so the game's pool IS GPU memory. Three ways:
 *   1. mremap: vkMapMemory, then move that mapping to the target address (MREMAP_FIXED)
 *   2. dma-buf: export the memory as a dma-buf fd, mmap it MAP_FIXED at the target
 *   3. opaque fd: the same with Vulkan's opaque fd
 * Each is checked with a GPU round trip: the CPU writes through the target address, the GPU copies it and fills
 * another part, the CPU checks both through the target address. Then CPU speed on that memory (the game reads and
 * writes its pools from the CPU a lot; uncached memory would be slow). Targets are in the "moved lower" window. */
#define _GNU_SOURCE
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

void out(const char *fmt, ...);
char share_summary[256];
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

#define TEST_SIZE (64ull << 20)
#define REGION (16ull << 20)
#define TARGET_BASE 0x1000000000ull /* "moved lower" window, a different 1 GiB slot per method */

static VkInstance inst;
static VkPhysicalDevice gpu;
static VkDevice dev;
static VkQueue queue;
static uint32_t qfam;
static VkCommandPool cpool;
static VkPhysicalDeviceMemoryProperties mp;
static int has_fd, has_dmabuf;
static PFN_vkGetMemoryFdKHR get_fd;

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

static void flags_str(VkMemoryPropertyFlags f, char *s, size_t n) {
    snprintf(s, n, "%s%s%s%s", (f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ? "gpu " : "",
             (f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) ? "visible " : "",
             (f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) ? "coherent " : "",
             (f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) ? "CACHED" : "uncached");
}

/* best host-visible + coherent type in bits, cached ones first when want_cached */
static int pick_type(uint32_t bits, int want_cached) {
    VkMemoryPropertyFlags need = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    int best = -1;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        VkMemoryPropertyFlags f = mp.memoryTypes[i].propertyFlags;
        if (!(bits & (1u << i)) || (f & need) != need) continue;
        int cached = !!(f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        if (best < 0 || cached == want_cached) best = (int)i;
        if (cached == want_cached) break;
    }
    return best;
}

static int setup(void) {
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    if (vkCreateInstance(&ici, NULL, &inst) != VK_SUCCESS) return -1;
    uint32_t n = 1;
    if (vkEnumeratePhysicalDevices(inst, &n, &gpu) < 0 || !n) return -1;
    vkGetPhysicalDeviceMemoryProperties(gpu, &mp);

    uint32_t ne = 0;
    vkEnumerateDeviceExtensionProperties(gpu, NULL, &ne, NULL);
    VkExtensionProperties *e = calloc(ne ? ne : 1, sizeof *e);
    vkEnumerateDeviceExtensionProperties(gpu, NULL, &ne, e);
    for (uint32_t i = 0; i < ne; i++) {
        if (!strcmp(e[i].extensionName, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME)) has_fd = 1;
        if (!strcmp(e[i].extensionName, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME)) has_dmabuf = 1;
    }
    free(e);
    out("extensions: external_memory_fd %s, external_memory_dma_buf %s", has_fd ? "yes" : "NO",
        has_dmabuf ? "yes" : "NO");

    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &nq, NULL);
    VkQueueFamilyProperties qp[16];
    if (nq > 16) nq = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &nq, qp);
    qfam = 0;
    for (uint32_t i = 0; i < nq; i++)
        if (qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { qfam = i; break; }

    const char *exts[2];
    uint32_t nexts = 0;
    if (has_fd) exts[nexts++] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
    if (has_fd && has_dmabuf) exts[nexts++] = VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME;
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qfam,
                                   .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
                              .pQueueCreateInfos = &qci, .enabledExtensionCount = nexts, .ppEnabledExtensionNames = exts};
    if (vkCreateDevice(gpu, &dci, NULL, &dev) != VK_SUCCESS) return -1;
    vkGetDeviceQueue(dev, qfam, 0, &queue);
    VkCommandPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qfam,
                                   .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    vkCreateCommandPool(dev, &pci, NULL, &cpool);
    if (has_fd) get_fd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(dev, "vkGetMemoryFdKHR");
    return 0;
}

/* CPU writes B through p, GPU copies B->C and fills A, CPU checks through p. */
static int round_trip(VkBuffer buf, volatile uint32_t *p) {
    uint32_t *w = (uint32_t *)p;
    for (uint64_t i = 0; i < REGION / 4; i++) w[i] = (uint32_t)(i * 2654435761u) ^ 0x1234u;
    VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cpool,
                                      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cb;
    vkAllocateCommandBuffers(dev, &ai, &cb);
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                   .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkBeginCommandBuffer(cb, &bi);
    VkMemoryBarrier hb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT,
                          .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &hb, 0, NULL, 0, NULL);
    VkBufferCopy c = {.srcOffset = 0, .dstOffset = REGION, .size = REGION};
    vkCmdCopyBuffer(cb, buf, buf, 1, &c);
    vkCmdFillBuffer(cb, buf, 2 * REGION, REGION, 0x5A5A5A5Au);
    VkMemoryBarrier tb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                          .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &tb, 0, NULL, 0, NULL);
    vkEndCommandBuffer(cb);
    VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    vkCreateFence(dev, &fci, NULL, &fence);
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    VkResult r = vkQueueSubmit(queue, 1, &si, fence);
    if (r == VK_SUCCESS) r = vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
    vkDestroyFence(dev, fence, NULL);
    vkFreeCommandBuffers(dev, cpool, 1, &cb);
    if (r != VK_SUCCESS) {
        out("    GPU submit/wait failed: %d", r);
        return 0;
    }
    uint64_t bad_copy = 0, bad_fill = 0;
    for (uint64_t i = 0; i < REGION / 4; i++) {
        if (p[REGION / 4 + i] != ((uint32_t)(i * 2654435761u) ^ 0x1234u)) bad_copy++;
        if (p[2 * REGION / 4 + i] != 0x5A5A5A5Au) bad_fill++;
    }
    out("    GPU reads CPU writes: %s | CPU sees GPU writes: %s",
        bad_copy ? "WRONG" : "OK", bad_fill ? "WRONG" : "OK");
    if (bad_copy || bad_fill) out("    (%" PRIu64 " / %" PRIu64 " words wrong)", bad_copy, bad_fill);
    return !bad_copy && !bad_fill;
}

/* CPU speed through p (MB/s): write, then read */
static void speed(const char *what, void *p, uint64_t size) {
    double t0 = now();
    memset(p, 0x33, size);
    double t1 = now();
    volatile uint64_t sum = 0;
    const uint64_t *q = (const uint64_t *)p;
    for (uint64_t i = 0; i < size / 8; i += 1) sum += q[i];
    double t2 = now();
    out("    CPU speed %s: write %.0f MB/s, read %.0f MB/s", what, size / 1e6 / (t1 - t0), size / 1e6 / (t2 - t1));
    (void)sum;
}

/* One method. method 0 mremap, 1 dma-buf, 2 opaque fd. Returns 1 if the round trip passed. */
static int try_method(int method, int cached) {
    static const char *names[] = {"mremap a vkMapMemory pointer", "dma-buf fd + mmap fixed", "opaque fd + mmap fixed"};
    uint64_t target = TARGET_BASE + (uint64_t)(method * 2 + cached) * (1ull << 30);
    out("  [%d%s] %s -> %#" PRIx64, method + 1, cached ? "c" : "u", names[method], target);
    VkExternalMemoryHandleTypeFlags ht = method == 1 ? VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT
                                       : method == 2 ? VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT : 0;
    if (method && (!has_fd || (method == 1 && !has_dmabuf) || !get_fd)) {
        out("    skipped: extension missing");
        return 0;
    }
    VkExternalMemoryBufferCreateInfo ebi = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = ht};
    VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = method ? &ebi : NULL,
                              .size = TEST_SIZE,
                              .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                                       VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT};
    VkBuffer buf;
    if (vkCreateBuffer(dev, &bci, NULL, &buf) != VK_SUCCESS) {
        out("    vkCreateBuffer failed");
        return 0;
    }
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev, buf, &mr);
    int type = pick_type(mr.memoryTypeBits, cached);
    if (type < 0) {
        out("    no host-visible coherent memory type for this buffer");
        vkDestroyBuffer(dev, buf, NULL);
        return 0;
    }
    char fs[64];
    flags_str(mp.memoryTypes[type].propertyFlags, fs, sizeof fs);
    if (cached && !(mp.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) {
        out("    no cached type allowed here (type %d: %s)", type, fs);
        vkDestroyBuffer(dev, buf, NULL);
        return 0;
    }
    VkExportMemoryAllocateInfo exp = {.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, .handleTypes = ht};
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = method ? &exp : NULL,
                                .allocationSize = mr.size, .memoryTypeIndex = (uint32_t)type};
    VkDeviceMemory mem;
    VkResult r = vkAllocateMemory(dev, &mai, NULL, &mem);
    if (r != VK_SUCCESS) {
        out("    vkAllocateMemory (type %d: %s) failed: %d", type, fs, r);
        vkDestroyBuffer(dev, buf, NULL);
        return 0;
    }
    vkBindBufferMemory(dev, buf, mem, 0);
    out("    memory type %d: %s", type, fs);

    void *at = NULL;
    int ok = 0, fd = -1;
    if (method == 0) {
        void *p = NULL;
        if (vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS) {
            out("    vkMapMemory failed");
            goto done;
        }
        speed("(driver's own mapping)", p, TEST_SIZE);
        at = mremap(p, mr.size, mr.size, MREMAP_MAYMOVE | MREMAP_FIXED, (void *)(uintptr_t)target);
        if (at == MAP_FAILED) {
            out("    mremap to the target FAILED: %s", strerror(errno));
            at = NULL;
            goto done;
        }
    } else {
        VkMemoryGetFdInfoKHR gi = {.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .memory = mem, .handleType = ht};
        r = get_fd(dev, &gi, &fd);
        if (r != VK_SUCCESS) {
            out("    vkGetMemoryFdKHR failed: %d", r);
            goto done;
        }
        at = mmap((void *)(uintptr_t)target, mr.size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
        if (at == MAP_FAILED) {
            out("    mmap of the fd at the target FAILED: %s", strerror(errno));
            at = NULL;
            goto done;
        }
    }
    out("    placed at the target: %s", (uint64_t)(uintptr_t)at == target ? "OK" : "WRONG ADDRESS");
    if ((uint64_t)(uintptr_t)at != target) goto done;
    ok = round_trip(buf, (volatile uint32_t *)at);
    speed("(at the game's address)", at, TEST_SIZE);
done:
    if (at) munmap(at, mr.size);  /* for mremap the driver's pointer moved; we never unmap it through Vulkan */
    if (fd >= 0) close(fd);
    vkDestroyBuffer(dev, buf, NULL);
    vkFreeMemory(dev, mem, NULL);
    return ok;
}

/* The game's pools are up to 1.4 GB: can one allocation be that big, and exported? */
static void big_alloc(void) {
    VkPhysicalDeviceMaintenance3Properties m3 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES};
    VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &m3};
    vkGetPhysicalDeviceProperties2(gpu, &p2);
    out("  max single allocation: %" PRIu64 " MiB, max allocations: %u", (uint64_t)(m3.maxMemoryAllocationSize >> 20),
        p2.properties.limits.maxMemoryAllocationCount);
    int type = pick_type(~0u, 1);
    if (type < 0) return;
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = 1536ull << 20,
                                .memoryTypeIndex = (uint32_t)type};
    VkDeviceMemory mem;
    double t0 = now();
    VkResult r = vkAllocateMemory(dev, &mai, NULL, &mem);
    out("  one 1.5 GiB allocation: %s (%.0f ms)", r == VK_SUCCESS ? "OK" : "FAILED", (now() - t0) * 1e3);
    if (r == VK_SUCCESS) vkFreeMemory(dev, mem, NULL);
}

void share_probe(void) {
    out("=== GPU memory at a fixed address (v4) ===");
    snprintf(share_summary, sizeof share_summary, "no Vulkan");
    if (setup()) {
        out("Vulkan setup failed");
        return;
    }
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        char fs[64];
        flags_str(mp.memoryTypes[i].propertyFlags, fs, sizeof fs);
        out("  memory type %u: heap %u, %s", i, mp.memoryTypes[i].heapIndex, fs);
    }
    void *plain = malloc(TEST_SIZE);
    if (plain) {
        speed("(normal app memory, for comparison)", plain, TEST_SIZE);
        free(plain);
    }
    /* keep the targets reserved so nothing else lands there between tests */
    mmap((void *)(uintptr_t)TARGET_BASE, 6ull << 30, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE |
         MAP_FIXED_NOREPLACE, -1, 0);
    const char *ok_names[6];
    int nok = 0;
    static const char *short_names[] = {"mremap", "mremap", "dma-buf", "dma-buf", "opaque-fd", "opaque-fd"};
    for (int m = 0; m < 3; m++)
        for (int c = 1; c >= 0; c--)
            if (try_method(m, c)) ok_names[nok++] = c ? (m == 0 ? "mremap(cached)" : m == 1 ? "dma-buf(cached)"
                                                                                   : "opaque-fd(cached)")
                                                     : short_names[m * 2];
    munmap((void *)(uintptr_t)TARGET_BASE, 6ull << 30);
    big_alloc();
    share_summary[0] = 0;
    for (int i = 0; i < nok; i++) {
        size_t l = strlen(share_summary);
        snprintf(share_summary + l, sizeof share_summary - l, "%s%s", i ? ", " : "", ok_names[i]);
    }
    if (!nok) snprintf(share_summary, sizeof share_summary, "NONE worked");
    vkDestroyCommandPool(dev, cpool, NULL);
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(inst, NULL);
}
