/* Android feasibility probe, part 3: can Vulkan memory sit at a FIXED address of our choosing?
 *
 * Adreno has no VK_EXT_external_memory_host, so the PC way (import the game's memory into Vulkan) is out. The other
 * direction: put GPU memory at the game's address, so the game's pool IS GPU memory. Ways tried:
 *   1. mremap: vkMapMemory, then move that mapping to the target (MREMAP_FIXED)        [v4: EINVAL on Adreno 740]
 *   2. opaque fd, dedicated allocation: export, mmap the fd MAP_FIXED at the target     [v4 non-dedicated: export failed]
 *   3. AHardwareBuffer (v5): an Android BLOB buffer, its dma-buf fd (sent over a Unix socket to ourselves) mmapped
 *      MAP_FIXED at the target, the same buffer imported into Vulkan
 *   4. AHardwareBuffer_lock (v5): gralloc's own CPU mapping, moved with mremap
 * Each placed mapping gets a GPU round trip: the CPU writes through the target address, the GPU copies it and fills
 * another part, the CPU checks both through the target address. If that fails on a dma-buf, it is tried again with
 * DMA_BUF_IOCTL_SYNC around the CPU access (cache maintenance). Then CPU speed on that memory (the game reads and
 * writes its pools from the CPU a lot; uncached memory would be slow). Targets are in the "moved lower" window. */
#define _GNU_SOURCE
#define VK_USE_PLATFORM_ANDROID_KHR 1
#include <android/hardware_buffer.h>
#include <errno.h>
#include <inttypes.h>
#include <linux/dma-buf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

void out(const char *fmt, ...);
int step_begin(const char *name);
void step_end(const char *name);
char share_summary[256];
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

#define TEST_SIZE (64ull << 20)
#define REGION (16ull << 20)
#define TARGET_BASE 0x1000000000ull /* "moved lower" window; each try gets its own 1 GiB slot */
#define NSLOTS 12

static VkInstance inst;
static VkPhysicalDevice gpu;
static VkDevice dev;
static VkQueue queue;
static uint32_t qfam;
static VkCommandPool cpool;
static VkPhysicalDeviceMemoryProperties mp;
static int has_fd, has_ahb, has_foreign;
static PFN_vkGetMemoryFdKHR get_fd;
static PFN_vkGetAndroidHardwareBufferPropertiesANDROID get_ahb_props;
static int slot;
static char ok_list[256];

static uint64_t next_target(void) { return TARGET_BASE + (uint64_t)(slot++ % NSLOTS) * (1ull << 30); }

static void ok_add(const char *name) {
    size_t l = strlen(ok_list);
    snprintf(ok_list + l, sizeof ok_list - l, "%s%s", l ? ", " : "", name);
}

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

/* a host-visible coherent type in bits that is cached (want_cached 1) or not (0); -1 if none */
static int pick_type(uint32_t bits, int want_cached) {
    VkMemoryPropertyFlags need = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        VkMemoryPropertyFlags f = mp.memoryTypes[i].propertyFlags;
        if ((bits & (1u << i)) && (f & need) == need && !!(f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) == want_cached)
            return (int)i;
    }
    return -1;
}

/* the /proc/self/maps line covering p: what kind of mapping the driver made */
static void show_mapping(const char *what, const void *p) {
    FILE *f = fopen("/proc/self/maps", "r");
    char line[512];
    uint64_t a = (uint64_t)(uintptr_t)p;
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        uint64_t lo, hi;
        if (sscanf(line, "%" SCNx64 "-%" SCNx64, &lo, &hi) == 2 && a >= lo && a < hi) {
            line[strcspn(line, "\n")] = 0;
            out("    %s mapping: %s", what, line);
            break;
        }
    }
    fclose(f);
}

static int has_ext(VkExtensionProperties *e, uint32_t n, const char *name) {
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(e[i].extensionName, name)) return 1;
    return 0;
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
    has_fd = has_ext(e, ne, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
    has_ahb = has_ext(e, ne, VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME);
    has_foreign = has_ext(e, ne, VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME);
    free(e);
    out("extensions: external_memory_fd %s, android_hardware_buffer %s, queue_family_foreign %s",
        has_fd ? "yes" : "NO", has_ahb ? "yes" : "NO", has_foreign ? "yes" : "NO");

    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &nq, NULL);
    VkQueueFamilyProperties qp[16];
    if (nq > 16) nq = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &nq, qp);
    qfam = 0;
    for (uint32_t i = 0; i < nq; i++)
        if (qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { qfam = i; break; }

    const char *exts[4];
    uint32_t nexts = 0;
    if (has_fd) exts[nexts++] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
    if (has_ahb) exts[nexts++] = VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME;
    if (has_ahb && has_foreign) exts[nexts++] = VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME;
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qfam,
                                   .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
                              .pQueueCreateInfos = &qci, .enabledExtensionCount = nexts, .ppEnabledExtensionNames = exts};
    VkResult r = vkCreateDevice(gpu, &dci, NULL, &dev);
    if (r != VK_SUCCESS) {
        out("vkCreateDevice failed: %d", r);
        return -1;
    }
    vkGetDeviceQueue(dev, qfam, 0, &queue);
    VkCommandPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qfam,
                                   .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    vkCreateCommandPool(dev, &pci, NULL, &cpool);
    if (has_fd) get_fd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(dev, "vkGetMemoryFdKHR");
    if (has_ahb)
        get_ahb_props = (PFN_vkGetAndroidHardwareBufferPropertiesANDROID)vkGetDeviceProcAddr(
            dev, "vkGetAndroidHardwareBufferPropertiesANDROID");
    return 0;
}

static void dmabuf_sync(int fd, uint64_t flags) {
    if (fd < 0) return;
    struct dma_buf_sync s = {.flags = flags};
    ioctl(fd, DMA_BUF_IOCTL_SYNC, &s);
}

static uint32_t pattern(uint64_t i) { return (uint32_t)(i * 2654435761u) ^ 0x1234u; }

/* CPU writes B through p, GPU copies B->C and fills A, CPU checks through p. sync_fd >= 0: bracket the CPU access
 * with DMA_BUF_IOCTL_SYNC on that dma-buf. */
static int round_trip(VkBuffer buf, volatile uint32_t *p, int sync_fd) {
    dmabuf_sync(sync_fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW);
    for (uint64_t i = 0; i < REGION / 4; i++) p[i] = pattern(i);
    for (uint64_t i = 0; i < 2 * REGION / 4; i++) p[REGION / 4 + i] = 0;  /* clear C and A so stale data can't pass */
    dmabuf_sync(sync_fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW);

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
    dmabuf_sync(sync_fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
    uint64_t bad_copy = 0, bad_fill = 0;
    for (uint64_t i = 0; i < REGION / 4; i++) {
        if (p[REGION / 4 + i] != pattern(i)) bad_copy++;
        if (p[2 * REGION / 4 + i] != 0x5A5A5A5Au) bad_fill++;
    }
    dmabuf_sync(sync_fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);
    out("    round trip%s: GPU reads CPU writes %s | CPU sees GPU writes %s", sync_fd >= 0 ? " (with dma-buf sync)" : "",
        bad_copy ? "WRONG" : "OK", bad_fill ? "WRONG" : "OK");
    if (bad_copy || bad_fill) out("    (%" PRIu64 " / %" PRIu64 " words of %" PRIu64 " wrong)", bad_copy, bad_fill, REGION / 4);
    return !bad_copy && !bad_fill;
}

/* CPU speed through p (MB/s): write, then read */
static void speed(const char *what, void *p, uint64_t size) {
    double t0 = now();
    memset(p, 0x33, size);
    double t1 = now();
    volatile uint64_t sum = 0;
    const uint64_t *q = (const uint64_t *)p;
    for (uint64_t i = 0; i < size / 8; i++) sum += q[i];
    double t2 = now();
    out("    CPU speed %s: write %.0f MB/s, read %.0f MB/s", what, size / 1e6 / (t1 - t0), size / 1e6 / (t2 - t1));
    (void)sum;
}

static VkBuffer make_buffer_sized(VkExternalMemoryHandleTypeFlags ht, uint64_t size) {
    VkExternalMemoryBufferCreateInfo ebi = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = ht};
    VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = ht ? &ebi : NULL,
                              .size = size,
                              .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                                       VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT};
    VkBuffer buf = VK_NULL_HANDLE;
    VkResult r = vkCreateBuffer(dev, &bci, NULL, &buf);
    if (r != VK_SUCCESS) out("    vkCreateBuffer failed: %d", r);
    return r == VK_SUCCESS ? buf : VK_NULL_HANDLE;
}

static VkBuffer make_buffer(VkExternalMemoryHandleTypeFlags ht) { return make_buffer_sized(ht, TEST_SIZE); }

/* After a mapping is at the target: round trip (then again with sync if it failed and there is a dma-buf), speed. */
static int check_at(const char *name, VkBuffer buf, void *at, int dmabuf_fd) {
    show_mapping("placed", at);
    int ok = round_trip(buf, (volatile uint32_t *)at, -1);
    if (!ok && dmabuf_fd >= 0) ok = round_trip(buf, (volatile uint32_t *)at, dmabuf_fd) ? 2 : 0;
    speed("(at the game's address)", at, TEST_SIZE);
    if (ok) {
        char n[96];
        snprintf(n, sizeof n, "%s%s", name, ok == 2 ? " (needs dma-buf sync)" : "");
        ok_add(n);
    }
    return ok;
}

/* 1. mremap of the driver's own mapping */
static void try_mremap(int cached) {
    uint64_t target = next_target();
    out("  [1%s] mremap a vkMapMemory pointer -> %#" PRIx64, cached ? "c" : "u", target);
    VkBuffer buf = make_buffer(0);
    if (!buf) return;
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev, buf, &mr);
    int type = pick_type(mr.memoryTypeBits, cached);
    if (type < 0) {
        out("    no %s host-visible coherent type", cached ? "cached" : "uncached");
        vkDestroyBuffer(dev, buf, NULL);
        return;
    }
    char fs[64];
    flags_str(mp.memoryTypes[type].propertyFlags, fs, sizeof fs);
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                                .memoryTypeIndex = (uint32_t)type};
    VkDeviceMemory mem;
    if (vkAllocateMemory(dev, &mai, NULL, &mem) != VK_SUCCESS) {
        out("    vkAllocateMemory failed");
        vkDestroyBuffer(dev, buf, NULL);
        return;
    }
    vkBindBufferMemory(dev, buf, mem, 0);
    out("    memory type %d: %s", type, fs);
    void *p = NULL, *at = NULL;
    if (vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &p) == VK_SUCCESS) {
        show_mapping("driver's", p);
        speed("(driver's own mapping)", p, TEST_SIZE);
        at = mremap(p, mr.size, mr.size, MREMAP_MAYMOVE | MREMAP_FIXED, (void *)(uintptr_t)target);
        if (at == MAP_FAILED) {
            out("    mremap FAILED: %s", strerror(errno));
            at = NULL;
        } else {
            check_at(cached ? "mremap(cached)" : "mremap(uncached)", buf, at, -1);
            munmap(at, mr.size);
        }
    } else {
        out("    vkMapMemory failed");
    }
    vkDestroyBuffer(dev, buf, NULL);
    if (!at) vkUnmapMemory(dev, mem);
    vkFreeMemory(dev, mem, NULL);
}

/* 2. opaque fd, dedicated allocation */
static void try_opaque(int cached) {
    uint64_t target = next_target();
    out("  [2%s] opaque fd (dedicated) + mmap fixed -> %#" PRIx64, cached ? "c" : "u", target);
    if (!has_fd || !get_fd) {
        out("    skipped: no external_memory_fd");
        return;
    }
    VkExternalMemoryHandleTypeFlagBits ht = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    VkPhysicalDeviceExternalBufferInfo q = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO,
                                            .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                            .handleType = ht};
    VkExternalBufferProperties ep = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
    vkGetPhysicalDeviceExternalBufferProperties(gpu, &q, &ep);
    VkExternalMemoryFeatureFlags ef = ep.externalMemoryProperties.externalMemoryFeatures;
    out("    driver says: exportable %s, needs dedicated %s", (ef & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) ? "yes" : "NO",
        (ef & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT) ? "yes" : "no");
    VkBuffer buf = make_buffer(ht);
    if (!buf) return;
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev, buf, &mr);
    int type = pick_type(mr.memoryTypeBits, cached);
    if (type < 0) {
        out("    no %s host-visible coherent type for an exportable buffer", cached ? "cached" : "uncached");
        vkDestroyBuffer(dev, buf, NULL);
        return;
    }
    char fs[64];
    flags_str(mp.memoryTypes[type].propertyFlags, fs, sizeof fs);
    VkMemoryDedicatedAllocateInfo ded = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .buffer = buf};
    VkExportMemoryAllocateInfo exp = {.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, .pNext = &ded, .handleTypes = ht};
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &exp,
                                .allocationSize = mr.size, .memoryTypeIndex = (uint32_t)type};
    VkDeviceMemory mem;
    VkResult r = vkAllocateMemory(dev, &mai, NULL, &mem);
    if (r != VK_SUCCESS) {
        out("    vkAllocateMemory (type %d: %s) failed: %d", type, fs, r);
        vkDestroyBuffer(dev, buf, NULL);
        return;
    }
    vkBindBufferMemory(dev, buf, mem, 0);
    out("    memory type %d: %s", type, fs);
    int fd = -1;
    VkMemoryGetFdInfoKHR gi = {.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .memory = mem, .handleType = ht};
    r = get_fd(dev, &gi, &fd);
    if (r != VK_SUCCESS) {
        out("    vkGetMemoryFdKHR failed: %d", r);
    } else {
        void *at = mmap((void *)(uintptr_t)target, mr.size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
        if (at == MAP_FAILED) {
            out("    mmap of the fd FAILED: %s", strerror(errno));
        } else {
            check_at(cached ? "opaque-fd(cached)" : "opaque-fd(uncached)", buf, at, fd);
            munmap(at, mr.size);
        }
        close(fd);
    }
    vkDestroyBuffer(dev, buf, NULL);
    vkFreeMemory(dev, mem, NULL);
}

/* The AHardwareBuffer's file descriptors, received through a Unix socket pair (the NDK's public way to reach them).
 * Returns how many fds were received into fds[]. */
static int ahb_fds(AHardwareBuffer *ahb, int *fds, int max) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv)) {
        out("    socketpair failed: %s", strerror(errno));
        return 0;
    }
    int n = 0, e = AHardwareBuffer_sendHandleToUnixSocket(ahb, sv[0]);
    if (e) {
        out("    AHardwareBuffer_sendHandleToUnixSocket failed: %d", e);
    } else {
        char data[4096];
        char ctl[CMSG_SPACE(sizeof(int) * 16)];
        struct iovec iov = {.iov_base = data, .iov_len = sizeof data};
        struct msghdr m = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = ctl, .msg_controllen = sizeof ctl};
        if (recvmsg(sv[1], &m, 0) < 0) {
            out("    recvmsg failed: %s", strerror(errno));
        } else {
            for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
                if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
                    int k = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
                    for (int i = 0; i < k && n < max; i++) memcpy(&fds[n++], CMSG_DATA(c) + i * sizeof(int), sizeof(int));
                }
        }
    }
    close(sv[0]);
    close(sv[1]);
    return n;
}

/* BLOB buffer for CPU + GPU; falls back to looser usage flags (a CPU-"rarely" buffer is likely uncached) */
static AHardwareBuffer *ahb_alloc(uint64_t size) {
    static const struct { uint64_t usage; const char *name; } tries[] = {
        {AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER,
         "cpu often + gpu data"},
        {AHARDWAREBUFFER_USAGE_CPU_READ_RARELY | AHARDWAREBUFFER_USAGE_CPU_WRITE_RARELY | AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER,
         "cpu rarely + gpu data"},
        {AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, "cpu often only (no gpu flag)"},
    };
    for (unsigned i = 0; i < sizeof tries / sizeof tries[0]; i++) {
        AHardwareBuffer_Desc d = {.width = (uint32_t)size, .height = 1, .layers = 1,
                                  .format = AHARDWAREBUFFER_FORMAT_BLOB, .usage = tries[i].usage};
        AHardwareBuffer *ahb = NULL;
        int e = AHardwareBuffer_allocate(&d, &ahb);
        if (!e) {
            out("    AHardwareBuffer %" PRIu64 " MiB: %s", size >> 20, tries[i].name);
            return ahb;
        }
        out("    AHardwareBuffer_allocate (%" PRIu64 " MiB, %s) failed: %d", size >> 20, tries[i].name, e);
    }
    return NULL;
}

/* the AHardwareBuffer imported into Vulkan, bound to a new buffer */
static int ahb_import(AHardwareBuffer *ahb, VkBuffer *buf, VkDeviceMemory *mem) {
    if (!has_ahb || !get_ahb_props) {
        out("    no VK_ANDROID_external_memory_android_hardware_buffer");
        return 0;
    }
    VkAndroidHardwareBufferPropertiesANDROID pr = {.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    VkResult r = get_ahb_props(dev, ahb, &pr);
    if (r != VK_SUCCESS) {
        out("    vkGetAndroidHardwareBufferPropertiesANDROID failed: %d", r);
        return 0;
    }
    int type = -1;
    for (uint32_t i = 0; i < mp.memoryTypeCount && type < 0; i++)
        if (pr.memoryTypeBits & (1u << i)) type = (int)i;
    char fs[64] = "?";
    if (type >= 0) flags_str(mp.memoryTypes[type].propertyFlags, fs, sizeof fs);
    out("    Vulkan import: %" PRIu64 " MiB, memory types %#x (using %d: %s)", (uint64_t)(pr.allocationSize >> 20),
        pr.memoryTypeBits, type, fs);
    *buf = make_buffer(VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID);
    if (!*buf || type < 0) return 0;
    VkMemoryDedicatedAllocateInfo ded = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .buffer = *buf};
    VkImportAndroidHardwareBufferInfoANDROID imp = {.sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID,
                                                     .pNext = &ded, .buffer = ahb};
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &imp,
                                .allocationSize = pr.allocationSize, .memoryTypeIndex = (uint32_t)type};
    r = vkAllocateMemory(dev, &mai, NULL, mem);
    if (r != VK_SUCCESS) {
        /* some drivers want buffers imported without the dedicated struct */
        imp.pNext = NULL;
        r = vkAllocateMemory(dev, &mai, NULL, mem);
    }
    if (r != VK_SUCCESS) {
        out("    import into Vulkan failed: %d", r);
        vkDestroyBuffer(dev, *buf, NULL);
        *buf = VK_NULL_HANDLE;
        return 0;
    }
    r = vkBindBufferMemory(dev, *buf, *mem, 0);
    if (r != VK_SUCCESS) {
        out("    vkBindBufferMemory failed: %d", r);
        return 0;
    }
    return 1;
}

/* 3. AHardwareBuffer: its dma-buf fd mmapped at the target */
static void try_ahb_fd(void) {
    uint64_t target = next_target();
    out("  [3] AHardwareBuffer dma-buf fd + mmap fixed -> %#" PRIx64, target);
    AHardwareBuffer *ahb = ahb_alloc(TEST_SIZE);
    if (!ahb) return;
    int fds[16], nfd = ahb_fds(ahb, fds, 16);
    out("    received %d fd(s)", nfd);
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    int imported = ahb_import(ahb, &buf, &mem);
    int done = 0;
    for (int i = 0; i < nfd && !done; i++) {
        off_t sz = lseek(fds[i], 0, SEEK_END);
        void *at = mmap((void *)(uintptr_t)target, TEST_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fds[i], 0);
        if (at == MAP_FAILED) {
            out("    fd %d (size %lld): mmap FAILED: %s", i, (long long)sz, strerror(errno));
            continue;
        }
        out("    fd %d (size %lld): mmapped at the target", i, (long long)sz);
        if (imported) check_at("AHardwareBuffer fd", buf, at, fds[i]);
        else speed("(at the game's address, no GPU check)", at, TEST_SIZE);
        munmap(at, TEST_SIZE);
        done = 1;
    }
    for (int i = 0; i < nfd; i++) close(fds[i]);
    if (buf) vkDestroyBuffer(dev, buf, NULL);
    if (mem) vkFreeMemory(dev, mem, NULL);
    AHardwareBuffer_release(ahb);
}

/* 4. AHardwareBuffer_lock: gralloc's CPU mapping, moved to the target */
static void try_ahb_lock(void) {
    uint64_t target = next_target();
    out("  [4] AHardwareBuffer_lock pointer + mremap -> %#" PRIx64, target);
    AHardwareBuffer *ahb = ahb_alloc(TEST_SIZE);
    if (!ahb) return;
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    int imported = ahb_import(ahb, &buf, &mem);
    void *p = NULL;
    int e = AHardwareBuffer_lock(ahb, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1,
                                 NULL, &p);
    if (e || !p) {
        out("    AHardwareBuffer_lock failed: %d", e);
    } else {
        show_mapping("gralloc's", p);
        speed("(gralloc's own mapping)", p, TEST_SIZE);
        void *at = mremap(p, TEST_SIZE, TEST_SIZE, MREMAP_MAYMOVE | MREMAP_FIXED, (void *)(uintptr_t)target);
        if (at == MAP_FAILED) {
            out("    mremap FAILED: %s", strerror(errno));
            AHardwareBuffer_unlock(ahb, NULL);
        } else {
            if (imported) check_at("AHardwareBuffer lock+mremap", buf, at, -1);
            else speed("(at the game's address, no GPU check)", at, TEST_SIZE);
            munmap(at, TEST_SIZE);
            /* not unlocked: gralloc would unmap an address that is no longer its mapping */
        }
    }
    if (buf) vkDestroyBuffer(dev, buf, NULL);
    if (mem) vkFreeMemory(dev, mem, NULL);
    AHardwareBuffer_release(ahb);
}

/* v6 size ladder. The game's pools are up to 1.4 GB and v5.1's 1 GiB AHardwareBuffer crashed the app, so: the
 * biggest chunk each working way gives. Every size is its own crash-journal step. A size passes when the memory is
 * allocated, mapped at a fixed address (touched at both ends) and accepted by Vulkan as a buffer of the full size. */
#define SIZE_TARGET 0x2000000000ull /* "moved lower" window, 0x2000000000: room for 2 GiB */
static uint64_t best_ahb, best_opaque;

static int touch_ends(void *at, uint64_t size) {
    volatile uint8_t *b = (volatile uint8_t *)at;
    b[0] = 0xA5;
    b[size - 1] = 0x5A;
    return b[0] == 0xA5 && b[size - 1] == 0x5A;
}

static void size_ahb(uint64_t size) {
    AHardwareBuffer_Desc d = {.width = (uint32_t)size, .height = 1, .layers = 1, .format = AHARDWAREBUFFER_FORMAT_BLOB,
                              .usage = AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN |
                                       AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER};
    AHardwareBuffer *ahb = NULL;
    double t0 = now();
    int e = AHardwareBuffer_allocate(&d, &ahb);
    if (e) {
        out("    AHardwareBuffer %" PRIu64 " MiB: allocate FAILED (%d)", size >> 20, e);
        return;
    }
    double t1 = now();
    int fds[16], nfd = ahb_fds(ahb, fds, 16), ok = 0;
    if (nfd) {
        void *at = mmap((void *)(uintptr_t)SIZE_TARGET, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fds[0], 0);
        if (at == MAP_FAILED) {
            out("    AHardwareBuffer %" PRIu64 " MiB: mmap FAILED: %s", size >> 20, strerror(errno));
        } else {
            ok = touch_ends(at, size);
            munmap(at, size);
        }
    }
    for (int i = 0; i < nfd; i++) close(fds[i]);
    VkAndroidHardwareBufferPropertiesANDROID pr = {.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    int vk_ok = 0;
    if (ok && get_ahb_props && get_ahb_props(dev, ahb, &pr) == VK_SUCCESS) {
        VkBuffer buf = make_buffer_sized(VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID, size);
        int type = -1;
        for (uint32_t i = 0; i < mp.memoryTypeCount && type < 0; i++)
            if (pr.memoryTypeBits & (1u << i)) type = (int)i;
        if (buf && type >= 0) {
            VkMemoryDedicatedAllocateInfo ded = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .buffer = buf};
            VkImportAndroidHardwareBufferInfoANDROID imp = {
                .sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, .pNext = &ded, .buffer = ahb};
            VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &imp,
                                        .allocationSize = pr.allocationSize, .memoryTypeIndex = (uint32_t)type};
            VkDeviceMemory mem;
            if (vkAllocateMemory(dev, &mai, NULL, &mem) == VK_SUCCESS) {
                vk_ok = vkBindBufferMemory(dev, buf, mem, 0) == VK_SUCCESS;
                vkDestroyBuffer(dev, buf, NULL), buf = VK_NULL_HANDLE;
                vkFreeMemory(dev, mem, NULL);
            }
        }
        if (buf) vkDestroyBuffer(dev, buf, NULL);
    }
    AHardwareBuffer_release(ahb);
    out("    AHardwareBuffer %" PRIu64 " MiB: allocate %.0f ms, mapped %s, Vulkan buffer %s", size >> 20,
        (t1 - t0) * 1e3, ok ? "OK" : "FAILED", vk_ok ? "OK" : "FAILED");
    if (ok && vk_ok && size > best_ahb) best_ahb = size;
}

static void size_opaque(uint64_t size) {
    VkExternalMemoryHandleTypeFlagBits ht = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    VkBuffer buf = make_buffer_sized(ht, size);
    if (!buf) return;
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev, buf, &mr);
    int type = pick_type(mr.memoryTypeBits, 0);
    if (type < 0) type = pick_type(mr.memoryTypeBits, 1);
    int ok = 0;
    double t0 = now(), t1 = t0;
    if (type >= 0) {
        VkMemoryDedicatedAllocateInfo ded = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .buffer = buf};
        VkExportMemoryAllocateInfo exp = {.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, .pNext = &ded, .handleTypes = ht};
        VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &exp,
                                    .allocationSize = mr.size, .memoryTypeIndex = (uint32_t)type};
        VkDeviceMemory mem;
        VkResult r = vkAllocateMemory(dev, &mai, NULL, &mem);
        t1 = now();
        if (r != VK_SUCCESS) {
            out("    opaque fd %" PRIu64 " MiB: allocate FAILED (%d)", size >> 20, r);
        } else {
            vkBindBufferMemory(dev, buf, mem, 0);
            int fd = -1;
            VkMemoryGetFdInfoKHR gi = {.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .memory = mem, .handleType = ht};
            if (get_fd && get_fd(dev, &gi, &fd) == VK_SUCCESS) {
                void *at = mmap((void *)(uintptr_t)SIZE_TARGET, mr.size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
                if (at != MAP_FAILED) {
                    ok = touch_ends(at, size);
                    munmap(at, mr.size);
                } else {
                    out("    opaque fd %" PRIu64 " MiB: mmap FAILED: %s", size >> 20, strerror(errno));
                }
                close(fd);
            } else {
                out("    opaque fd %" PRIu64 " MiB: export FAILED", size >> 20);
            }
            vkDestroyBuffer(dev, buf, NULL), buf = VK_NULL_HANDLE;
            vkFreeMemory(dev, mem, NULL);
        }
    }
    if (buf) vkDestroyBuffer(dev, buf, NULL);
    out("    opaque fd %" PRIu64 " MiB: allocate %.0f ms, mapped %s", size >> 20, (t1 - t0) * 1e3, ok ? "OK" : "FAILED");
    if (ok && size > best_opaque) best_opaque = size;
}

static void size_ladder(void) {
    VkPhysicalDeviceMaintenance3Properties m3 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES};
    VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &m3};
    vkGetPhysicalDeviceProperties2(gpu, &p2);
    out("  -- size ladder (v6): biggest single chunk --");
    out("    driver's max single Vulkan allocation: %" PRIu64 " MiB", (uint64_t)(m3.maxMemoryAllocationSize >> 20));
    mmap((void *)(uintptr_t)SIZE_TARGET, 2ull << 30, PROT_NONE,
         MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    static const uint32_t mib[] = {128, 256, 384, 512, 768, 1024};
    char name[64];
    for (unsigned i = 0; i < sizeof mib / sizeof mib[0]; i++) {
        snprintf(name, sizeof name, "size AHardwareBuffer %u MiB", mib[i]);
        if (has_ahb && step_begin(name)) size_ahb((uint64_t)mib[i] << 20), step_end(name);
    }
    for (unsigned i = 0; i < sizeof mib / sizeof mib[0]; i++) {
        snprintf(name, sizeof name, "size opaque fd %u MiB", mib[i]);
        if (has_fd && step_begin(name)) size_opaque((uint64_t)mib[i] << 20), step_end(name);
    }
    munmap((void *)(uintptr_t)SIZE_TARGET, 2ull << 30);
}

void share_probe(void) {
    out("=== GPU memory at a fixed address (v6) ===");
    snprintf(share_summary, sizeof share_summary, "no Vulkan");
    if (!step_begin("Vulkan setup for memory tests")) {
        snprintf(share_summary, sizeof share_summary, "not tested (Vulkan setup crashed before)");
        return;
    }
    int failed = setup();
    step_end("Vulkan setup for memory tests");
    if (failed) {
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
    /* keep the targets reserved so nothing else lands there between tries */
    mmap((void *)(uintptr_t)TARGET_BASE, (uint64_t)NSLOTS << 30, PROT_NONE,
         MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    ok_list[0] = 0;
    /* each try is a crash-journal step (probe.c): one that crashed the app before is skipped. The riskiest
     * (gralloc's mapping moved behind its back) goes last. */
    if (step_begin("1c mremap cached")) try_mremap(1), step_end("1c mremap cached");
    if (step_begin("1u mremap uncached")) try_mremap(0), step_end("1u mremap uncached");
    if (step_begin("2c opaque fd cached")) try_opaque(1), step_end("2c opaque fd cached");
    if (step_begin("2u opaque fd uncached")) try_opaque(0), step_end("2u opaque fd uncached");
    if (step_begin("3 AHardwareBuffer fd")) try_ahb_fd(), step_end("3 AHardwareBuffer fd");
    if (step_begin("4 AHardwareBuffer lock+mremap")) try_ahb_lock(), step_end("4 AHardwareBuffer lock+mremap");
    munmap((void *)(uintptr_t)TARGET_BASE, (uint64_t)NSLOTS << 30);
    size_ladder();
    snprintf(share_summary, sizeof share_summary, "%s | biggest chunk: AHardwareBuffer %" PRIu64 " MiB, opaque fd %" PRIu64
             " MiB", ok_list[0] ? ok_list : "NONE worked", best_ahb >> 20, best_opaque >> 20);
    vkDestroyCommandPool(dev, cpool, NULL);
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(inst, NULL);
}
