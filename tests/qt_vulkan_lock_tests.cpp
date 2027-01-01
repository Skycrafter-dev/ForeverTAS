// Qt's own calls on the device it shares with In-game hold the queue's lock.
// Vulkan on the processor (Mesa's llvmpipe) only; 77 without it.
#include "viewer/qt_vulkan_lock.h"

#include <QGuiApplication>
#include <QVersionNumber>
#include <QVulkanFunctions>
#include <QVulkanInstance>
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0) && __has_include(<rhi/qrhi.h>)
#include <rhi/qrhi.h>
#define FOREVERTAS_TESTS_QRHI 1
#endif

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace {

std::recursive_mutex gQueue;
std::atomic<int> gLocks{0};
std::atomic<int> gHeld{0};

void Lock() {
    gQueue.lock();
    ++gLocks;
    ++gHeld;
}

void Unlock() {
    --gHeld;
    gQueue.unlock();
}

int gFailures = 0;

void Check(bool ok, const char *what) {
    if (ok) return;
    std::printf("FAIL %s\n", what);
    ++gFailures;
}

} // namespace

int main(int argc, char **argv) {
    QGuiApplication application(argc, argv);
    QVulkanInstance instance;
    instance.setApiVersion(QVersionNumber(1, 2));
    if (!instance.create()) {
        std::puts("skipped: no Vulkan");
        return 77;
    }
    std::uint32_t count = 0u;
    instance.functions()->vkEnumeratePhysicalDevices(instance.vkInstance(), &count, nullptr);
    std::vector<VkPhysicalDevice> cards(count);
    instance.functions()->vkEnumeratePhysicalDevices(instance.vkInstance(), &count, cards.data());
    VkPhysicalDevice processor = VK_NULL_HANDLE;
    for (const VkPhysicalDevice card : cards) {
        VkPhysicalDeviceProperties properties{};
        instance.functions()->vkGetPhysicalDeviceProperties(card, &properties);
        if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) processor = card;
    }
    if (processor == VK_NULL_HANDLE) {
        std::puts("skipped: no Vulkan on the processor");
        return 77;
    }
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queueInfo{};
    queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queueInfo.queueCount = 1u;
    queueInfo.pQueuePriorities = &priority;
    VkDeviceCreateInfo deviceInfo{};
    deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    deviceInfo.queueCreateInfoCount = 1u;
    deviceInfo.pQueueCreateInfos = &queueInfo;
    VkDevice device = VK_NULL_HANDLE;
    if (instance.functions()->vkCreateDevice(processor, &deviceInfo, nullptr, &device) != VK_SUCCESS) {
        std::puts("FAIL no device");
        return 1;
    }

    using forevertas::viewer::LockQueueInQtCalls;
    Check(LockQueueInQtCalls(&instance, device, &Lock, &Unlock), "Qt's functions of the device were not found");
    // (a window made later asks for the same device again)
    Check(LockQueueInQtCalls(&instance, device, &Lock, &Unlock), "a second time it did not find its own functions");

    // Qt Quick's renderer calls through this same object.
    QVulkanDeviceFunctions *const qt = instance.deviceFunctions(device);
    VkQueue queue = VK_NULL_HANDLE;
    qt->vkGetDeviceQueue(device, 0u, 0u, &queue);
    Check(gLocks == 0, "a call that does not use the queue held it");
    Check(qt->vkDeviceWaitIdle(device) == VK_SUCCESS && gLocks == 1, "waiting for the device did not hold the queue once");
    Check(qt->vkQueueWaitIdle(queue) == VK_SUCCESS && gLocks == 2, "waiting for the queue did not hold it once");
    Check(qt->vkQueueSubmit(queue, 0u, nullptr, VK_NULL_HANDLE) == VK_SUCCESS && gLocks == 3,
          "submitting did not hold the queue once");
    Check(gHeld == 0, "a call kept the queue");

#if defined(FOREVERTAS_TESTS_QRHI)
    // The renderer itself, given the device as a window is: it waits for it when it goes.
    {
        QRhiVulkanInitParams parameters;
        parameters.inst = &instance;
        QRhiVulkanNativeHandles handles;
        handles.physDev = processor;
        handles.dev = device;
        handles.gfxQueueFamilyIdx = 0;
        handles.gfxQueue = queue;
        std::unique_ptr<QRhi> renderer(QRhi::create(QRhi::Vulkan, &parameters, {}, &handles));
        Check(renderer != nullptr, "Qt's renderer did not start on the device");
        const int before = gLocks;
        renderer.reset();
        Check(gLocks > before && gHeld == 0, "Qt's renderer waited for the device without the queue");
    }
#endif

    // Within a window's frame, whose thread holds the queue already.
    Lock();
    Check(qt->vkDeviceWaitIdle(device) == VK_SUCCESS, "a wait within the frame failed");
    Unlock();

    // While In-game submits on another thread, Qt waits for its turn.
    std::atomic<bool> returned{false};
    Lock();
    std::thread window([&] {
        qt->vkDeviceWaitIdle(device);
        returned = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    Check(!returned, "Qt waited for the device while another thread used the queue");
    Unlock();
    window.join();
    Check(returned && gHeld == 0, "Qt's wait did not go on after the queue was free");

    qt->vkDestroyDevice(device, nullptr);
    instance.resetDeviceFunctions(device);
    if (gFailures == 0) std::puts("ok");
    return gFailures == 0 ? 0 : 1;
}
