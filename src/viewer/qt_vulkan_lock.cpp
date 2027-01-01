#include "viewer/qt_vulkan_lock.h"

#include <QVulkanFunctions>
#include <QVulkanInstance>

#if __has_include(<QtGui/private/qvulkanfunctions_p.h>)
#include <QtGui/private/qvulkanfunctions_p.h>
#define FOREVERTAS_LOCKS_QT_CALLS 1
#endif

#include <atomic>
#include <cstdint>

namespace forevertas::viewer {

#if defined(FOREVERTAS_LOCKS_QT_CALLS)
namespace {

// QVulkanDeviceFunctions keeps the table that Qt Quick calls through in a
// private member; an explicit instantiation may name it.
using QtFunctions = QScopedPointer<QVulkanDeviceFunctionsPrivate> QVulkanDeviceFunctions::*;
QtFunctions TableOf();
template<QtFunctions Member>
struct NameTable {
    friend QtFunctions TableOf() { return Member; }
};
template struct NameTable<&QVulkanDeviceFunctions::d_ptr>;

std::atomic<void (*)()> gLock{nullptr};
std::atomic<void (*)()> gUnlock{nullptr};
std::atomic<PFN_vkQueueSubmit> gQueueSubmit{nullptr};
std::atomic<PFN_vkQueueWaitIdle> gQueueWaitIdle{nullptr};
std::atomic<PFN_vkDeviceWaitIdle> gDeviceWaitIdle{nullptr};

struct Hold {
    Hold() { gLock.load()(); }
    ~Hold() { gUnlock.load()(); }
    Hold(const Hold &) = delete;
    Hold &operator=(const Hold &) = delete;
};

VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit(VkQueue queue, std::uint32_t count, const VkSubmitInfo *submits,
                                           VkFence fence) {
    const Hold hold;
    return gQueueSubmit.load()(queue, count, submits, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL QueueWaitIdle(VkQueue queue) {
    const Hold hold;
    return gQueueWaitIdle.load()(queue);
}

VKAPI_ATTR VkResult VKAPI_CALL DeviceWaitIdle(VkDevice device) {
    const Hold hold;
    return gDeviceWaitIdle.load()(device);
}

} // namespace

bool LockQueueInQtCalls(QVulkanInstance *instance, VkDevice device, void (*lock)(), void (*unlock)()) {
    const auto find = reinterpret_cast<PFN_vkGetDeviceProcAddr>(instance->getInstanceProcAddr("vkGetDeviceProcAddr"));
    QVulkanDeviceFunctions *const functions = instance->deviceFunctions(device);
    if (find == nullptr || functions == nullptr) return false;
    const PFN_vkVoidFunction submit = find(device, "vkQueueSubmit");
    const PFN_vkVoidFunction queueIdle = find(device, "vkQueueWaitIdle");
    const PFN_vkVoidFunction deviceIdle = find(device, "vkDeviceWaitIdle");
    if (submit == nullptr || queueIdle == nullptr || deviceIdle == nullptr) return false;
    auto &table = (functions->*TableOf())->m_funcs;
    PFN_vkVoidFunction *places[3] = {};
    for (PFN_vkVoidFunction &entry : table) {
        // (or ours already)
        if (entry == submit || entry == reinterpret_cast<PFN_vkVoidFunction>(&QueueSubmit)) places[0] = &entry;
        if (entry == queueIdle || entry == reinterpret_cast<PFN_vkVoidFunction>(&QueueWaitIdle)) places[1] = &entry;
        if (entry == deviceIdle || entry == reinterpret_cast<PFN_vkVoidFunction>(&DeviceWaitIdle)) places[2] = &entry;
    }
    for (PFN_vkVoidFunction *place : places) {
        if (place == nullptr) return false;
    }
    gLock = lock;
    gUnlock = unlock;
    gQueueSubmit = reinterpret_cast<PFN_vkQueueSubmit>(submit);
    gQueueWaitIdle = reinterpret_cast<PFN_vkQueueWaitIdle>(queueIdle);
    gDeviceWaitIdle = reinterpret_cast<PFN_vkDeviceWaitIdle>(deviceIdle);
    *places[0] = reinterpret_cast<PFN_vkVoidFunction>(&QueueSubmit);
    *places[1] = reinterpret_cast<PFN_vkVoidFunction>(&QueueWaitIdle);
    *places[2] = reinterpret_cast<PFN_vkVoidFunction>(&DeviceWaitIdle);
    return true;
}

#else

bool LockQueueInQtCalls(QVulkanInstance *, VkDevice, void (*)(), void (*)()) { return false; }

#endif

} // namespace forevertas::viewer
