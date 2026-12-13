// A Vulkan layer for tests that loses devices on demand, as when the graphics
// card stops and the system resets it. Once the file FT_DEVICE_LOSS_FILE
// names exists, every device made before reports VK_ERROR_DEVICE_LOST from
// its submissions, waits, acquires and presents; devices made after work as
// usual. (The calls still reach the driver, which knows nothing of it: its
// own state stays whole, as a real lost device's need not be. A submission
// reported lost is waited for first: the caller then takes its command
// buffers as idle, as with a real lost device.) Its manifest is
// device_loss_layer.json beside it:
//
//   VK_LAYER_PATH=<that folder> VK_INSTANCE_LAYERS=VK_LAYER_FOREVERTAS_device_loss
//   FT_DEVICE_LOSS_FILE=/tmp/lose  (touch it to lose the devices)
#include <vulkan/vk_layer.h>
#include <vulkan/vulkan.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <mutex>
#include <string_view>
#include <sys/stat.h>

#define LAYER_EXPORT extern "C" __attribute__((visibility("default")))

namespace {

struct Device {
    PFN_vkGetDeviceProcAddr next = nullptr;
    PFN_vkDestroyDevice destroy = nullptr;
    PFN_vkGetDeviceQueue getQueue = nullptr;
    PFN_vkGetDeviceQueue2 getQueue2 = nullptr;
    PFN_vkDeviceWaitIdle waitIdle = nullptr;
    PFN_vkQueueSubmit submit = nullptr;
    PFN_vkQueueSubmit2 submit2 = nullptr;
    PFN_vkQueueWaitIdle queueWaitIdle = nullptr;
    PFN_vkWaitForFences waitForFences = nullptr;
    PFN_vkGetFenceStatus fenceStatus = nullptr;
    PFN_vkAcquireNextImageKHR acquire = nullptr;
    PFN_vkQueuePresentKHR present = nullptr;
    // made once the file existed: never lost
    bool bornAfter = false;
    bool lost = false;
};

std::mutex &Lock() {
    static std::mutex lock;
    return lock;
}
std::map<VkInstance, PFN_vkGetInstanceProcAddr> &Instances() {
    static std::map<VkInstance, PFN_vkGetInstanceProcAddr> instances;
    return instances;
}
std::map<VkPhysicalDevice, VkInstance> &Physicals() {
    static std::map<VkPhysicalDevice, VkInstance> physicals;
    return physicals;
}
std::map<VkDevice, Device> &Devices() {
    static std::map<VkDevice, Device> devices;
    return devices;
}
std::map<VkQueue, VkDevice> &Queues() {
    static std::map<VkQueue, VkDevice> queues;
    return queues;
}

bool Triggered() {
    const char *file = std::getenv("FT_DEVICE_LOSS_FILE");
    struct stat info {};
    return file != nullptr && stat(file, &info) == 0;
}

// Whether the device is lost now.
bool Lost(VkDevice device, Device **found) {
    std::lock_guard<std::mutex> lock(Lock());
    auto entry = Devices().find(device);
    if (entry == Devices().end()) return false;
    Device &data = entry->second;
    *found = &data;
    if (!data.lost && !data.bornAfter && Triggered()) {
        data.lost = true;
        std::fprintf(stderr, "device-loss layer: device %p lost\n", static_cast<void *>(device));
    }
    return data.lost;
}

VkDevice QueueDevice(VkQueue queue) {
    std::lock_guard<std::mutex> lock(Lock());
    auto entry = Queues().find(queue);
    return entry != Queues().end() ? entry->second : VK_NULL_HANDLE;
}

VKAPI_ATTR VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo *info, const VkAllocationCallbacks *allocator,
                                              VkInstance *instance) {
    auto *chain = static_cast<const VkLayerInstanceCreateInfo *>(info->pNext);
    while (chain != nullptr && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO &&
                                 chain->function == VK_LAYER_LINK_INFO)) {
        chain = static_cast<const VkLayerInstanceCreateInfo *>(chain->pNext);
    }
    if (chain == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
    const PFN_vkGetInstanceProcAddr next = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    const_cast<VkLayerInstanceCreateInfo *>(chain)->u.pLayerInfo = chain->u.pLayerInfo->pNext;
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(next(VK_NULL_HANDLE, "vkCreateInstance"));
    const VkResult result = create(info, allocator, instance);
    if (result == VK_SUCCESS) {
        std::lock_guard<std::mutex> lock(Lock());
        Instances()[*instance] = next;
    }
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL EnumeratePhysicalDevices(VkInstance instance, uint32_t *count,
                                                        VkPhysicalDevice *devices) {
    PFN_vkGetInstanceProcAddr next = nullptr;
    {
        std::lock_guard<std::mutex> lock(Lock());
        next = Instances()[instance];
    }
    const auto enumerate =
            reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(next(instance, "vkEnumeratePhysicalDevices"));
    const VkResult result = enumerate(instance, count, devices);
    if (devices != nullptr && (result == VK_SUCCESS || result == VK_INCOMPLETE)) {
        std::lock_guard<std::mutex> lock(Lock());
        for (uint32_t index = 0; index < *count; ++index) Physicals()[devices[index]] = instance;
    }
    return result;
}

template <typename Function>
Function Next(Device &device, VkDevice handle, const char *name) {
    return reinterpret_cast<Function>(device.next(handle, name));
}

VKAPI_ATTR VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo *info,
                                            const VkAllocationCallbacks *allocator, VkDevice *device) {
    auto *chain = static_cast<const VkLayerDeviceCreateInfo *>(info->pNext);
    while (chain != nullptr && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO &&
                                 chain->function == VK_LAYER_LINK_INFO)) {
        chain = static_cast<const VkLayerDeviceCreateInfo *>(chain->pNext);
    }
    if (chain == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
    const PFN_vkGetInstanceProcAddr nextInstance = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    const PFN_vkGetDeviceProcAddr nextDevice = chain->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    const_cast<VkLayerDeviceCreateInfo *>(chain)->u.pLayerInfo = chain->u.pLayerInfo->pNext;
    VkInstance instance = VK_NULL_HANDLE;
    {
        std::lock_guard<std::mutex> lock(Lock());
        instance = Physicals()[physical];
    }
    const auto create = reinterpret_cast<PFN_vkCreateDevice>(nextInstance(instance, "vkCreateDevice"));
    const VkResult result = create(physical, info, allocator, device);
    if (result != VK_SUCCESS) return result;
    Device data;
    data.next = nextDevice;
    data.destroy = Next<PFN_vkDestroyDevice>(data, *device, "vkDestroyDevice");
    data.getQueue = Next<PFN_vkGetDeviceQueue>(data, *device, "vkGetDeviceQueue");
    data.getQueue2 = Next<PFN_vkGetDeviceQueue2>(data, *device, "vkGetDeviceQueue2");
    data.waitIdle = Next<PFN_vkDeviceWaitIdle>(data, *device, "vkDeviceWaitIdle");
    data.submit = Next<PFN_vkQueueSubmit>(data, *device, "vkQueueSubmit");
    data.submit2 = Next<PFN_vkQueueSubmit2>(data, *device, "vkQueueSubmit2");
    if (data.submit2 == nullptr) data.submit2 = Next<PFN_vkQueueSubmit2>(data, *device, "vkQueueSubmit2KHR");
    data.queueWaitIdle = Next<PFN_vkQueueWaitIdle>(data, *device, "vkQueueWaitIdle");
    data.waitForFences = Next<PFN_vkWaitForFences>(data, *device, "vkWaitForFences");
    data.fenceStatus = Next<PFN_vkGetFenceStatus>(data, *device, "vkGetFenceStatus");
    data.acquire = Next<PFN_vkAcquireNextImageKHR>(data, *device, "vkAcquireNextImageKHR");
    data.present = Next<PFN_vkQueuePresentKHR>(data, *device, "vkQueuePresentKHR");
    data.bornAfter = Triggered();
    std::lock_guard<std::mutex> lock(Lock());
    Devices()[*device] = data;
    return result;
}

VKAPI_ATTR void VKAPI_CALL DestroyDevice(VkDevice device, const VkAllocationCallbacks *allocator) {
    PFN_vkDestroyDevice destroy = nullptr;
    {
        std::lock_guard<std::mutex> lock(Lock());
        auto entry = Devices().find(device);
        if (entry == Devices().end()) return;
        destroy = entry->second.destroy;
        Devices().erase(entry);
        for (auto queue = Queues().begin(); queue != Queues().end();) {
            queue = queue->second == device ? Queues().erase(queue) : std::next(queue);
        }
    }
    destroy(device, allocator);
}

VKAPI_ATTR void VKAPI_CALL GetDeviceQueue(VkDevice device, uint32_t family, uint32_t index, VkQueue *queue) {
    Device *data = nullptr;
    Lost(device, &data);
    data->getQueue(device, family, index, queue);
    std::lock_guard<std::mutex> lock(Lock());
    Queues()[*queue] = device;
}

VKAPI_ATTR void VKAPI_CALL GetDeviceQueue2(VkDevice device, const VkDeviceQueueInfo2 *info, VkQueue *queue) {
    Device *data = nullptr;
    Lost(device, &data);
    data->getQueue2(device, info, queue);
    std::lock_guard<std::mutex> lock(Lock());
    Queues()[*queue] = device;
}

VKAPI_ATTR VkResult VKAPI_CALL DeviceWaitIdle(VkDevice device) {
    Device *data = nullptr;
    Lost(device, &data);
    const VkResult result = data->waitIdle(device);
    return Lost(device, &data) ? VK_ERROR_DEVICE_LOST : result;
}

VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo *submits, VkFence fence) {
    Device *data = nullptr;
    Lost(QueueDevice(queue), &data);
    const VkResult result = data->submit(queue, count, submits, fence);
    if (!Lost(QueueDevice(queue), &data)) return result;
    data->queueWaitIdle(queue);
    return VK_ERROR_DEVICE_LOST;
}

VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits,
                                            VkFence fence) {
    Device *data = nullptr;
    Lost(QueueDevice(queue), &data);
    const VkResult result = data->submit2(queue, count, submits, fence);
    if (!Lost(QueueDevice(queue), &data)) return result;
    data->queueWaitIdle(queue);
    return VK_ERROR_DEVICE_LOST;
}

VKAPI_ATTR VkResult VKAPI_CALL QueueWaitIdle(VkQueue queue) {
    Device *data = nullptr;
    Lost(QueueDevice(queue), &data);
    const VkResult result = data->queueWaitIdle(queue);
    return Lost(QueueDevice(queue), &data) ? VK_ERROR_DEVICE_LOST : result;
}

VKAPI_ATTR VkResult VKAPI_CALL WaitForFences(VkDevice device, uint32_t count, const VkFence *fences, VkBool32 all,
                                             uint64_t timeout) {
    Device *data = nullptr;
    Lost(device, &data);
    const VkResult result = data->waitForFences(device, count, fences, all, timeout);
    return Lost(device, &data) ? VK_ERROR_DEVICE_LOST : result;
}

VKAPI_ATTR VkResult VKAPI_CALL GetFenceStatus(VkDevice device, VkFence fence) {
    Device *data = nullptr;
    Lost(device, &data);
    const VkResult result = data->fenceStatus(device, fence);
    return Lost(device, &data) ? VK_ERROR_DEVICE_LOST : result;
}

VKAPI_ATTR VkResult VKAPI_CALL AcquireNextImage(VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout,
                                                VkSemaphore semaphore, VkFence fence, uint32_t *index) {
    Device *data = nullptr;
    Lost(device, &data);
    const VkResult result = data->acquire(device, swapchain, timeout, semaphore, fence, index);
    return Lost(device, &data) ? VK_ERROR_DEVICE_LOST : result;
}

VKAPI_ATTR VkResult VKAPI_CALL QueuePresent(VkQueue queue, const VkPresentInfoKHR *info) {
    Device *data = nullptr;
    Lost(QueueDevice(queue), &data);
    const VkResult result = data->present(queue, info);
    if (!Lost(QueueDevice(queue), &data)) return result;
    data->queueWaitIdle(queue);
    return VK_ERROR_DEVICE_LOST;
}

PFN_vkVoidFunction Intercepted(const char *name) {
    static const std::map<std::string_view, PFN_vkVoidFunction> functions{
            {"vkDestroyDevice", reinterpret_cast<PFN_vkVoidFunction>(&DestroyDevice)},
            {"vkGetDeviceQueue", reinterpret_cast<PFN_vkVoidFunction>(&GetDeviceQueue)},
            {"vkGetDeviceQueue2", reinterpret_cast<PFN_vkVoidFunction>(&GetDeviceQueue2)},
            {"vkDeviceWaitIdle", reinterpret_cast<PFN_vkVoidFunction>(&DeviceWaitIdle)},
            {"vkQueueSubmit", reinterpret_cast<PFN_vkVoidFunction>(&QueueSubmit)},
            {"vkQueueSubmit2", reinterpret_cast<PFN_vkVoidFunction>(&QueueSubmit2)},
            {"vkQueueSubmit2KHR", reinterpret_cast<PFN_vkVoidFunction>(&QueueSubmit2)},
            {"vkQueueWaitIdle", reinterpret_cast<PFN_vkVoidFunction>(&QueueWaitIdle)},
            {"vkWaitForFences", reinterpret_cast<PFN_vkVoidFunction>(&WaitForFences)},
            {"vkGetFenceStatus", reinterpret_cast<PFN_vkVoidFunction>(&GetFenceStatus)},
            {"vkAcquireNextImageKHR", reinterpret_cast<PFN_vkVoidFunction>(&AcquireNextImage)},
            {"vkQueuePresentKHR", reinterpret_cast<PFN_vkVoidFunction>(&QueuePresent)},
    };
    const auto entry = functions.find(name);
    return entry != functions.end() ? entry->second : nullptr;
}

}  // namespace

LAYER_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL DeviceLoss_GetDeviceProcAddr(VkDevice device, const char *name);

LAYER_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL DeviceLoss_GetInstanceProcAddr(VkInstance instance,
                                                                                      const char *name) {
    if (std::strcmp(name, "vkGetInstanceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&DeviceLoss_GetInstanceProcAddr);
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&DeviceLoss_GetDeviceProcAddr);
    if (std::strcmp(name, "vkCreateInstance") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&CreateInstance);
    if (std::strcmp(name, "vkCreateDevice") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&CreateDevice);
    if (std::strcmp(name, "vkEnumeratePhysicalDevices") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&EnumeratePhysicalDevices);
    if (PFN_vkVoidFunction function = Intercepted(name)) return function;
    PFN_vkGetInstanceProcAddr next = nullptr;
    {
        std::lock_guard<std::mutex> lock(Lock());
        auto entry = Instances().find(instance);
        if (entry != Instances().end()) next = entry->second;
    }
    return next != nullptr ? next(instance, name) : nullptr;
}

LAYER_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL DeviceLoss_GetDeviceProcAddr(VkDevice device, const char *name) {
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&DeviceLoss_GetDeviceProcAddr);
    PFN_vkGetDeviceProcAddr next = nullptr;
    {
        std::lock_guard<std::mutex> lock(Lock());
        auto entry = Devices().find(device);
        if (entry != Devices().end()) next = entry->second.next;
    }
    if (next == nullptr) return nullptr;
    // (only what the device has)
    if (PFN_vkVoidFunction function = Intercepted(name)) return next(device, name) != nullptr ? function : nullptr;
    return next(device, name);
}
