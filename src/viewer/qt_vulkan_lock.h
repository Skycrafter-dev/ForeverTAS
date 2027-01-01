#pragma once

#include <qvulkaninstance.h>

class QVulkanInstance;

namespace forevertas::viewer {

// Qt holds the queue it shares with In-game only while it submits and presents
// a window's frame (render_module_library.cpp). It also waits for the whole
// device whenever it makes a window's swapchain again, which it announces with
// no signal. Vulkan allows no submission on another thread meanwhile: a map
// whose lighting was being baked then stopped the window for good.
//
// From now on, Qt's own submissions and waits on `device` hold the queue: lock
// and unlock are the module's, which one thread may take more than once. False
// when Qt's functions of the device were not found. Before Qt draws on it.
bool LockQueueInQtCalls(QVulkanInstance *instance, VkDevice device, void (*lock)(), void (*unlock)());

} // namespace forevertas::viewer
