// Custom Vulkan driver loading through libadrenotools, with direct ICD fallback for
// standalone Mali/PanVK builds that export Vulkan ICD entry points without an Android HAL HMI.
#include "vulkan_driver.h"
#ifdef NFS_CUSTOM_DRIVERS
#include <adrenotools/driver.h>
#endif
#include <android/log.h>
#include <dlfcn.h>
#include <string>

namespace {
#ifdef NFS_CUSTOM_DRIVERS
bool enumeratesAnyDevice(void* handle) {
    auto getProc = nfsVulkanEntry(handle);
    if (!getProc) return false;
    auto createInstance = reinterpret_cast<PFN_vkCreateInstance>(getProc(nullptr, "vkCreateInstance"));
    if (!createInstance) return false;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "NFSU2 loader check";
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    VkInstance instance{};
    if (createInstance(&info, nullptr, &instance) != VK_SUCCESS || !instance) return false;
    auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(getProc(instance, "vkEnumeratePhysicalDevices"));
    auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(getProc(instance, "vkDestroyInstance"));
    uint32_t count = 0;
    bool ok = enumerate && enumerate(instance, &count, nullptr) == VK_SUCCESS && count > 0;
    if (destroy) destroy(instance, nullptr);
    return ok;
}
#endif
}  // namespace

void* nfsOpenVulkan(const char* hooks, const char* temp, const char* directory, const char* library) {
    if (!library || !*library) return dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
#ifndef NFS_CUSTOM_DRIVERS
    // 32-bit builds: libadrenotools is arm64-only, so only the system driver exists.
    (void)hooks; (void)temp; (void)directory;
    __android_log_print(ANDROID_LOG_ERROR, "NFSU2", "Custom Vulkan drivers need the 64-bit build: %s", library);
    return nullptr;
#else
    if (!hooks || !*hooks || !directory || !*directory) return nullptr;
    std::string path(directory);
    if (path.back() != '/') path += '/';
    std::string fullPath = path + library;

    void* handle = adrenotools_open_libvulkan(RTLD_NOW, ADRENOTOOLS_DRIVER_CUSTOM,
        temp && *temp ? temp : nullptr, hooks, path.c_str(), library, nullptr, nullptr);
    if (handle && enumeratesAnyDevice(handle)) {
        __android_log_print(ANDROID_LOG_INFO, "NFSU2",
            "Custom Vulkan driver opened via adrenotools: %s", fullPath.c_str());
        return handle;
    }
    if (handle) {
        __android_log_print(ANDROID_LOG_WARN, "NFSU2",
            "adrenotools handle exposed 0 Vulkan GPUs for %s; trying direct ICD dlopen", fullPath.c_str());
        dlclose(handle);
        handle = nullptr;
    }

    dlerror();
    void* direct = dlopen(fullPath.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (direct && nfsVulkanEntry(direct)) {
        __android_log_print(ANDROID_LOG_INFO, "NFSU2",
            "Custom Vulkan ICD opened directly: %s", fullPath.c_str());
        return direct;
    }
    const char* err = dlerror();
    if (direct) dlclose(direct);
    __android_log_print(ANDROID_LOG_ERROR, "NFSU2",
        "Custom Vulkan driver failed to open: %s (%s)", fullPath.c_str(), err ? err : "missing Vulkan entry point");
    return nullptr;
#endif
}

PFN_vkGetInstanceProcAddr nfsVulkanEntry(void* handle) {
    if (!handle) return nullptr;
    if (auto entry = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(handle, "vkGetInstanceProcAddr")))
        return entry;
    auto icdEntry = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(handle, "vk_icdGetInstanceProcAddr"));
    if (icdEntry) {
        using NegotiateFn = VkResult (VKAPI_PTR*)(uint32_t*);
        if (auto negotiate = reinterpret_cast<NegotiateFn>(dlsym(handle, "vk_icdNegotiateLoaderICDInterfaceVersion"))) {
            uint32_t version = 5;
            negotiate(&version);
        }
    }
    return icdEntry;
}
