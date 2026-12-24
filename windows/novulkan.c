/* The app's own vulkan-1.dll for PCs without one. Since mpv 0.42 libmpv-2.dll cannot be loaded
 * without a vulkan-1.dll. That file is not part of Windows, it comes with the graphics driver, and virtual machines or
 * old PCs have none: the app would play nothing there. The app draws with OpenGL and never asks mpv for Vulkan, so it is
 * enough that the functions exist; whoever asks is told that there is no Vulkan. build.py puts it into lib\novulkan\,
 * where nobody finds it by accident, and media_windows.c loads it only when Windows has no vulkan-1.dll.
 * A newer libmpv may import more functions: build.py stops then (check_novulkan). */
#define NONE(name) __declspec(dllexport) int name(void) { return -3; }        /* VK_ERROR_INITIALIZATION_FAILED */
#define VOID(name) __declspec(dllexport) void name(void) { }

__declspec(dllexport) void *vkGetInstanceProcAddr(void *instance, const char *name)
{
    (void)instance; (void)name;
    return 0;
}

NONE(vkCreateDisplayPlaneSurfaceKHR)
NONE(vkEnumeratePhysicalDevices)
NONE(vkGetDisplayModePropertiesKHR)
NONE(vkGetDisplayPlaneSupportedDisplaysKHR)
NONE(vkGetPhysicalDeviceDisplayPlanePropertiesKHR)
NONE(vkGetPhysicalDeviceDisplayPropertiesKHR)
VOID(vkGetPhysicalDeviceProperties)
VOID(vkGetPhysicalDeviceProperties2)
VOID(vkGetPhysicalDeviceQueueFamilyProperties2)

int __stdcall DllMain(void *module, unsigned long why, void *reserved)
{
    (void)module; (void)why; (void)reserved;
    return 1;
}
