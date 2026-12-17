// Type-0 shell native side: Vulkan bring-up with a pulsing (never black) clear colour, a
// render watchdog surface for Java, and a best-effort native crash reporter.
//
// This file has NOT been compiled in the authoring environment (no NDK there). The first
// GitHub Actions run is its first compile; expect to fix errors from that log.
#define VK_USE_PLATFORM_ANDROID_KHR 1
#include <vulkan/vulkan.h>

#include <android/log.h>
#include <android/native_window_jni.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <jni.h>
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <unwind.h>

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr const char *kTag = "type0shell";

// ---------------------------------------------------------------- shared state ------------
enum State { kIdle = 0, kInit = 1, kRunning = 2, kFailed = 3 };
std::atomic<int> g_state{kIdle};
std::atomic<uint64_t> g_frames{0};
std::atomic<const char *> g_stage{"idle"};
std::atomic<bool> g_run{false};
std::mutex g_mu;
std::string g_lastError;
std::string g_deviceReport;
std::string g_pendingLog;
std::thread g_thread;
ANativeWindow *g_window = nullptr;

void logf(const char *level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void logf(const char *level, const char *fmt, ...) {
    char buf[768];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    __android_log_print(level[0] == 'E' ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, kTag, "%s", buf);
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_pendingLog.size() < 64 * 1024) {
        g_pendingLog += level;
        g_pendingLog += ": ";
        g_pendingLog += buf;
        g_pendingLog += '\n';
    }
}

void setError(const std::string &e) {
    logf("E", "%s", e.c_str());
    std::lock_guard<std::mutex> lk(g_mu);
    g_lastError = e;
}

const char *vkName(VkResult r) {
    switch (r) {
    case VK_SUCCESS: return "VK_SUCCESS";
    case VK_NOT_READY: return "VK_NOT_READY";
    case VK_TIMEOUT: return "VK_TIMEOUT";
    case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
    case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
    case VK_ERROR_MEMORY_MAP_FAILED: return "VK_ERROR_MEMORY_MAP_FAILED";
    case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
    case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
    case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
    case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
    case VK_ERROR_TOO_MANY_OBJECTS: return "VK_ERROR_TOO_MANY_OBJECTS";
    case VK_ERROR_FORMAT_NOT_SUPPORTED: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
    case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
    case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
    case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
    default: return "VK_(other)";
    }
}

// ------------------------------------------------------------------- Vulkan ---------------
struct Vk {
    VkInstance inst = VK_NULL_HANDLE;
    VkSurfaceKHR surf = VK_NULL_HANDLE;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    uint32_t qfam = 0;
    VkQueue q = VK_NULL_HANDLE;
    VkSwapchainKHR sc = VK_NULL_HANDLE;
    VkFormat fmt = VK_FORMAT_UNDEFINED;
    VkExtent2D ext{};
    std::vector<VkImage> imgs;
    std::vector<VkSemaphore> semRel;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    VkSemaphore semAcq = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
};

bool vkFail(const char *what, VkResult r) {
    char b[256];
    snprintf(b, sizeof b, "%s failed: %s (%d)", what, vkName(r), static_cast<int>(r));
    setError(b);
    return false;
}

void destroySwapchain(Vk &v) {
    if (v.dev == VK_NULL_HANDLE) return;
    for (VkSemaphore s : v.semRel) vkDestroySemaphore(v.dev, s, nullptr);
    v.semRel.clear();
    v.imgs.clear();
    if (v.sc != VK_NULL_HANDLE) vkDestroySwapchainKHR(v.dev, v.sc, nullptr);
    v.sc = VK_NULL_HANDLE;
}

bool createSwapchain(Vk &v) {
    g_stage = "create_swapchain";
    VkSurfaceCapabilitiesKHR caps{};
    VkResult r = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(v.pd, v.surf, &caps);
    if (r != VK_SUCCESS) return vkFail("vkGetPhysicalDeviceSurfaceCapabilitiesKHR", r);
    logf("I", "surface caps: images %u..%u, current %ux%u, usage 0x%x, transform 0x%x, alpha 0x%x", caps.minImageCount,
        caps.maxImageCount, caps.currentExtent.width, caps.currentExtent.height, caps.supportedUsageFlags,
        caps.currentTransform, caps.supportedCompositeAlpha);
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        setError("surface does not support TRANSFER_DST usage");
        return false;
    }
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(v.pd, v.surf, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> fm(n);
    if (n == 0) {
        setError("surface reports no formats");
        return false;
    }
    r = vkGetPhysicalDeviceSurfaceFormatsKHR(v.pd, v.surf, &n, fm.data());
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) return vkFail("vkGetPhysicalDeviceSurfaceFormatsKHR", r);
    VkSurfaceFormatKHR pick = fm[0];
    for (const auto &f : fm) {
        if (f.format == VK_FORMAT_R8G8B8A8_UNORM || f.format == VK_FORMAT_B8G8R8A8_UNORM) {
            pick = f;
            break;
        }
    }
    v.fmt = pick.format;
    v.ext = caps.currentExtent;
    if (v.ext.width == 0xFFFFFFFFu) {
        v.ext.width = static_cast<uint32_t>(ANativeWindow_getWidth(g_window));
        v.ext.height = static_cast<uint32_t>(ANativeWindow_getHeight(g_window));
    }
    if (v.ext.width == 0 || v.ext.height == 0) {
        setError("surface has zero size");
        return false;
    }
    uint32_t count = caps.minImageCount + 1;
    if (caps.maxImageCount != 0 && count > caps.maxImageCount) count = caps.maxImageCount;
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & alpha)) {
        alpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) ? VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR
                                                                                    : VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
    }
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = v.surf;
    ci.minImageCount = count;
    ci.imageFormat = v.fmt;
    ci.imageColorSpace = pick.colorSpace;
    ci.imageExtent = v.ext;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = alpha;
    ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    ci.clipped = VK_TRUE;
    r = vkCreateSwapchainKHR(v.dev, &ci, nullptr, &v.sc);
    if (r != VK_SUCCESS) return vkFail("vkCreateSwapchainKHR", r);
    uint32_t ic = 0;
    vkGetSwapchainImagesKHR(v.dev, v.sc, &ic, nullptr);
    v.imgs.resize(ic);
    r = vkGetSwapchainImagesKHR(v.dev, v.sc, &ic, v.imgs.data());
    if (r != VK_SUCCESS) return vkFail("vkGetSwapchainImagesKHR", r);
    v.semRel.resize(ic);
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (auto &s : v.semRel) {
        r = vkCreateSemaphore(v.dev, &si, nullptr, &s);
        if (r != VK_SUCCESS) return vkFail("vkCreateSemaphore(release)", r);
    }
    logf("I", "swapchain: %ux%u format=%d images=%u present=FIFO", v.ext.width, v.ext.height, static_cast<int>(v.fmt), ic);
    return true;
}

bool initVulkan(Vk &v) {
    g_stage = "create_instance";
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "type0-shell";
    app.apiVersion = VK_API_VERSION_1_1;
    const char *iext[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = iext;
    VkResult r = vkCreateInstance(&ici, nullptr, &v.inst);
    if (r != VK_SUCCESS) return vkFail("vkCreateInstance(1.1)", r);

    g_stage = "create_surface";
    VkAndroidSurfaceCreateInfoKHR sci{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
    sci.window = g_window;
    r = vkCreateAndroidSurfaceKHR(v.inst, &sci, nullptr, &v.surf);
    if (r != VK_SUCCESS) return vkFail("vkCreateAndroidSurfaceKHR", r);

    g_stage = "pick_device";
    uint32_t n = 0;
    r = vkEnumeratePhysicalDevices(v.inst, &n, nullptr);
    if (r != VK_SUCCESS) return vkFail("vkEnumeratePhysicalDevices", r);
    if (n == 0) {
        setError("no Vulkan physical devices");
        return false;
    }
    std::vector<VkPhysicalDevice> pds(n);
    vkEnumeratePhysicalDevices(v.inst, &n, pds.data());
    std::string report;
    for (VkPhysicalDevice pd : pds) {
        VkPhysicalDeviceProperties p{};
        vkGetPhysicalDeviceProperties(pd, &p);
        char b[400];
        snprintf(b, sizeof b, "device: %s api=%u.%u.%u driver=0x%x vendor=0x%x id=0x%x type=%d\n", p.deviceName,
            VK_VERSION_MAJOR(p.apiVersion), VK_VERSION_MINOR(p.apiVersion), VK_VERSION_PATCH(p.apiVersion), p.driverVersion,
            p.vendorID, p.deviceID, static_cast<int>(p.deviceType));
        report += b;
        uint32_t qn = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, nullptr);
        std::vector<VkQueueFamilyProperties> qf(qn);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, qf.data());
        for (uint32_t i = 0; i < qn && v.pd == VK_NULL_HANDLE; ++i) {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(pd, i, v.surf, &present);
            if ((qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) {
                v.pd = pd;
                v.qfam = i;
            }
        }
    }
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_deviceReport = report;
    }
    logf("I", "%s", report.c_str());
    if (v.pd == VK_NULL_HANDLE) {
        setError("no device has a graphics+present queue for this surface");
        return false;
    }

    g_stage = "create_device";
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = v.qfam;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    const char *dext[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = dext;
    r = vkCreateDevice(v.pd, &dci, nullptr, &v.dev);
    if (r != VK_SUCCESS) return vkFail("vkCreateDevice", r);
    vkGetDeviceQueue(v.dev, v.qfam, 0, &v.q);

    if (!createSwapchain(v)) return false;

    g_stage = "create_commands";
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = v.qfam;
    r = vkCreateCommandPool(v.dev, &pci, nullptr, &v.pool);
    if (r != VK_SUCCESS) return vkFail("vkCreateCommandPool", r);
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = v.pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    r = vkAllocateCommandBuffers(v.dev, &cai, &v.cb);
    if (r != VK_SUCCESS) return vkFail("vkAllocateCommandBuffers", r);
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    r = vkCreateSemaphore(v.dev, &si, nullptr, &v.semAcq);
    if (r != VK_SUCCESS) return vkFail("vkCreateSemaphore(acquire)", r);
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    r = vkCreateFence(v.dev, &fi, nullptr, &v.fence);
    if (r != VK_SUCCESS) return vkFail("vkCreateFence", r);
    return true;
}

void barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to, VkAccessFlags sa, VkAccessFlags da,
    VkPipelineStageFlags ss, VkPipelineStageFlags ds) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = sa;
    b.dstAccessMask = da;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cb, ss, ds, 0, 0, nullptr, 0, nullptr, 1, &b);
}

bool recreateSwapchain(Vk &v) {
    g_stage = "recreate_swapchain";
    vkDeviceWaitIdle(v.dev);
    destroySwapchain(v);
    return createSwapchain(v);
}

bool renderFrame(Vk &v, double t) {
    constexpr uint64_t kTimeoutNs = 2'000'000'000ull;
    g_stage = "wait_fence";
    VkResult r = vkWaitForFences(v.dev, 1, &v.fence, VK_TRUE, kTimeoutNs);
    if (r == VK_TIMEOUT) return vkFail("vkWaitForFences (GPU not finishing, possible hang)", r);
    if (r != VK_SUCCESS) return vkFail("vkWaitForFences", r);

    g_stage = "acquire";
    uint32_t idx = 0;
    r = vkAcquireNextImageKHR(v.dev, v.sc, kTimeoutNs, v.semAcq, VK_NULL_HANDLE, &idx);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) return recreateSwapchain(v);
    if (r == VK_TIMEOUT || r == VK_NOT_READY) return vkFail("vkAcquireNextImageKHR (no image available)", r);
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return vkFail("vkAcquireNextImageKHR", r);

    g_stage = "record";
    vkResetFences(v.dev, 1, &v.fence);
    vkResetCommandBuffer(v.cb, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    r = vkBeginCommandBuffer(v.cb, &bi);
    if (r != VK_SUCCESS) return vkFail("vkBeginCommandBuffer", r);
    barrier(v.cb, v.imgs[idx], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    const float pulse = 0.5f + 0.5f * static_cast<float>(std::sin(t * 2.0));
    VkClearColorValue color;
    color.float32[0] = 0.05f;
    color.float32[1] = 0.25f + 0.25f * pulse;  // never black: green channel >= 0.25
    color.float32[2] = 0.45f + 0.30f * pulse;
    color.float32[3] = 1.0f;
    VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(v.cb, v.imgs[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
    barrier(v.cb, v.imgs[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT,
        0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    r = vkEndCommandBuffer(v.cb);
    if (r != VK_SUCCESS) return vkFail("vkEndCommandBuffer", r);

    g_stage = "submit";
    const VkPipelineStageFlags wait = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo sub{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    sub.waitSemaphoreCount = 1;
    sub.pWaitSemaphores = &v.semAcq;
    sub.pWaitDstStageMask = &wait;
    sub.commandBufferCount = 1;
    sub.pCommandBuffers = &v.cb;
    sub.signalSemaphoreCount = 1;
    sub.pSignalSemaphores = &v.semRel[idx];
    r = vkQueueSubmit(v.q, 1, &sub, v.fence);
    if (r != VK_SUCCESS) return vkFail("vkQueueSubmit", r);

    g_stage = "present";
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &v.semRel[idx];
    pi.swapchainCount = 1;
    pi.pSwapchains = &v.sc;
    pi.pImageIndices = &idx;
    r = vkQueuePresentKHR(v.q, &pi);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) return recreateSwapchain(v);
    if (r != VK_SUCCESS) return vkFail("vkQueuePresentKHR", r);
    return true;
}

void destroyAll(Vk &v) {
    g_stage = "teardown";
    if (v.dev != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(v.dev);
        destroySwapchain(v);
        if (v.fence != VK_NULL_HANDLE) vkDestroyFence(v.dev, v.fence, nullptr);
        if (v.semAcq != VK_NULL_HANDLE) vkDestroySemaphore(v.dev, v.semAcq, nullptr);
        if (v.pool != VK_NULL_HANDLE) vkDestroyCommandPool(v.dev, v.pool, nullptr);
        vkDestroyDevice(v.dev, nullptr);
    }
    if (v.surf != VK_NULL_HANDLE) vkDestroySurfaceKHR(v.inst, v.surf, nullptr);
    if (v.inst != VK_NULL_HANDLE) vkDestroyInstance(v.inst, nullptr);
    v = Vk{};
}

// ------------------------------------------------------------- crash reporting ------------
char g_crashPath[512];
char g_session[64];
bool g_handlersInstalled = false;

void wr(int fd, const char *s) {
    if (write(fd, s, strlen(s)) < 0) { /* nothing more to do in a crash handler */ }
}
void wrNum(int fd, unsigned long v, int base) {
    char b[32];
    int i = 31;
    b[i] = 0;
    if (v == 0) b[--i] = '0';
    while (v > 0 && i > 0) {
        b[--i] = "0123456789abcdef"[v % static_cast<unsigned>(base)];
        v /= static_cast<unsigned>(base);
    }
    wr(fd, base == 16 ? "0x" : "");
    wr(fd, b + i);
}

struct BtState {
    uintptr_t pcs[64];
    int n = 0;
};
_Unwind_Reason_Code unwindCb(_Unwind_Context *ctx, void *arg) {
    auto *s = static_cast<BtState *>(arg);
    uintptr_t pc = _Unwind_GetIP(ctx);
    if (pc != 0 && s->n < 64) s->pcs[s->n++] = pc;
    return s->n >= 64 ? _URC_END_OF_STACK : _URC_NO_REASON;
}

void crashHandler(int sig, siginfo_t *info, void *) {
    int fd = open(g_crashPath, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) {
        wr(fd, "NATIVE CRASH\nsession=");
        wr(fd, g_session);
        wr(fd, "\nsignal=");
        wrNum(fd, static_cast<unsigned long>(sig), 10);
        wr(fd, " code=");
        wrNum(fd, static_cast<unsigned long>(info ? info->si_code : 0), 10);
        wr(fd, " fault_addr=");
        wrNum(fd, reinterpret_cast<unsigned long>(info ? info->si_addr : nullptr), 16);
        wr(fd, "\ntid=");
        wrNum(fd, static_cast<unsigned long>(syscall(SYS_gettid)), 10);
        wr(fd, "\nrender_stage=");
        wr(fd, g_stage.load());
        wr(fd, "\nframes=");
        wrNum(fd, static_cast<unsigned long>(g_frames.load()), 10);
        wr(fd, "\n(best effort: backtrace uses dladdr, which is not strictly async-signal-safe)\n");
        BtState bt;
        _Unwind_Backtrace(unwindCb, &bt);
        for (int i = 0; i < bt.n; ++i) {
            Dl_info di{};
            wr(fd, "#");
            wrNum(fd, static_cast<unsigned long>(i), 10);
            wr(fd, " pc=");
            wrNum(fd, bt.pcs[i], 16);
            if (dladdr(reinterpret_cast<void *>(bt.pcs[i]), &di) && di.dli_fname) {
                wr(fd, " ");
                wr(fd, di.dli_fname);
                wr(fd, "+");
                wrNum(fd, bt.pcs[i] - reinterpret_cast<uintptr_t>(di.dli_fbase), 16);
                if (di.dli_sname) {
                    wr(fd, " (");
                    wr(fd, di.dli_sname);
                    wr(fd, ")");
                }
            }
            wr(fd, "\n");
        }
        close(fd);
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

void installAltStack() {
    constexpr size_t kSize = 64 * 1024;
    stack_t ss{};
    ss.ss_sp = malloc(kSize);
    ss.ss_size = kSize;
    if (ss.ss_sp) sigaltstack(&ss, nullptr);
}

void installHandlers() {
    if (g_handlersInstalled) return;
    g_handlersInstalled = true;
    installAltStack();
    struct sigaction sa{};
    sa.sa_sigaction = crashHandler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    for (int s : {SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL, SIGTRAP, SIGSYS}) sigaction(s, &sa, nullptr);
}

// --------------------------------------------------------------- render thread ------------
void renderThread() {
    installAltStack();
    g_frames = 0;
    g_state = kInit;
    Vk v;
    if (!initVulkan(v)) {
        g_state = kFailed;
        destroyAll(v);
        return;
    }
    g_state = kRunning;
    logf("I", "render loop started");
    const auto start = std::chrono::steady_clock::now();
    while (g_run.load()) {
        const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (!renderFrame(v, t)) {
            g_state = kFailed;
            break;
        }
        ++g_frames;
        g_stage = "idle_between_frames";
    }
    logf("I", "render loop ended after %llu frames", static_cast<unsigned long long>(g_frames.load()));
    destroyAll(v);
    if (g_state.load() != kFailed) g_state = kIdle;
}

void stopRender() {
    g_run = false;
    if (g_thread.joinable()) g_thread.join();
    if (g_window) {
        ANativeWindow_release(g_window);
        g_window = nullptr;
    }
}

jstring jstr(JNIEnv *env, const std::string &s) { return env->NewStringUTF(s.c_str()); }

}  // namespace

// ----------------------------------------------------------------------- JNI ---------------
extern "C" {

JNIEXPORT void JNICALL Java_app_type0_shell_NativeBridge_nativeInit(JNIEnv *env, jclass, jstring crashPath, jstring session) {
    const char *p = env->GetStringUTFChars(crashPath, nullptr);
    const char *s = env->GetStringUTFChars(session, nullptr);
    snprintf(g_crashPath, sizeof g_crashPath, "%s", p);
    snprintf(g_session, sizeof g_session, "%s", s);
    env->ReleaseStringUTFChars(crashPath, p);
    env->ReleaseStringUTFChars(session, s);
    installHandlers();
    logf("I", "native init; crash reports go to %s", g_crashPath);
}

JNIEXPORT void JNICALL Java_app_type0_shell_NativeBridge_nativeSurfaceCreated(JNIEnv *env, jclass, jobject surface) {
    stopRender();
    g_window = ANativeWindow_fromSurface(env, surface);
    if (!g_window) {
        setError("ANativeWindow_fromSurface returned null");
        g_state = kFailed;
        return;
    }
    logf("I", "window %dx%d", ANativeWindow_getWidth(g_window), ANativeWindow_getHeight(g_window));
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_lastError.clear();
    }
    g_run = true;
    g_thread = std::thread(renderThread);
}

JNIEXPORT void JNICALL Java_app_type0_shell_NativeBridge_nativeSurfaceDestroyed(JNIEnv *, jclass) {
    stopRender();
    if (g_state.load() != kFailed) g_state = kIdle;
}

JNIEXPORT jint JNICALL Java_app_type0_shell_NativeBridge_nativeState(JNIEnv *, jclass) { return g_state.load(); }
JNIEXPORT jlong JNICALL Java_app_type0_shell_NativeBridge_nativeFrames(JNIEnv *, jclass) {
    return static_cast<jlong>(g_frames.load());
}
JNIEXPORT jstring JNICALL Java_app_type0_shell_NativeBridge_nativeStage(JNIEnv *env, jclass) { return env->NewStringUTF(g_stage.load()); }
JNIEXPORT jstring JNICALL Java_app_type0_shell_NativeBridge_nativeLastError(JNIEnv *env, jclass) {
    std::lock_guard<std::mutex> lk(g_mu);
    return jstr(env, g_lastError);
}
JNIEXPORT jstring JNICALL Java_app_type0_shell_NativeBridge_nativeDeviceReport(JNIEnv *env, jclass) {
    std::lock_guard<std::mutex> lk(g_mu);
    return jstr(env, g_deviceReport);
}
JNIEXPORT jstring JNICALL Java_app_type0_shell_NativeBridge_nativeDrainLog(JNIEnv *env, jclass) {
    std::string out;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        out.swap(g_pendingLog);
    }
    return jstr(env, out);
}
JNIEXPORT void JNICALL Java_app_type0_shell_NativeBridge_nativeCrashNow(JNIEnv *, jclass) {
    logf("E", "deliberate native crash requested (test)");
    *static_cast<volatile int *>(nullptr) = 1;
}

}  // extern "C"
