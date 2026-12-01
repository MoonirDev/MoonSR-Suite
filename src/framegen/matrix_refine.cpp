#include "framegen/matrix_refine.h"

#include "core/log.h"

#include <d3d11_4.h>
#include <d3d12.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <mutex>
#include <vector>

#ifdef MOONSR_MATRIX_REFINE
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>
#endif

namespace moonsr {

MatrixRefineTestHooks& MatrixRefineHooks() {
    static MatrixRefineTestHooks hooks;
    return hooks;
}

#ifndef MOONSR_MATRIX_REFINE

std::unique_ptr<MatrixRefine> MatrixRefine::Create(GpuDevice&, std::wstring& error) {
    error = L"this build has no Vulkan backend";
    return nullptr;
}

#else

using Microsoft::WRL::ComPtr;

namespace {

using Hooks = MatrixRefineTestHooks;

const uint32_t kSpv1Float[] =
#include "fg_refine_matrix_1_float.inc"
    ;
const uint32_t kSpv1Half[] =
#include "fg_refine_matrix_1_float16_t.inc"
    ;
const uint32_t kSpv2Float[] =
#include "fg_refine_matrix_2_float.inc"
    ;
const uint32_t kSpv2Half[] =
#include "fg_refine_matrix_2_float16_t.inc"
    ;

constexpr uint32_t kRing = 8; // pairs in flight
constexpr uint32_t kInvocations = 128;
constexpr uint64_t kStallNs = 500'000'000;
constexpr uint64_t kTeardownNs = 2'000'000'000;
constexpr DWORD kWatchMs = 100;
constexpr uint32_t kWatchTicks = 5;
constexpr uint32_t kConstantBytes = 96;
constexpr uint32_t kRows[2] = {112, 96}; // slabs per tier, padded to multiples of 16 (fg_refine_matrix.comp)
constexpr uint32_t kMembershipBytes = 16 * (112 + 96) * 2;

#define MSR_VK_GLOBAL(X) X(vkCreateInstance)
#define MSR_VK_INSTANCE(X) \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties2) X(vkGetPhysicalDeviceFeatures2) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) X(vkEnumerateDeviceExtensionProperties) \
    X(vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR) X(vkGetPhysicalDeviceExternalSemaphoreProperties) \
    X(vkGetPhysicalDeviceImageFormatProperties2) X(vkGetPhysicalDeviceFormatProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr)
#define MSR_VK_DEVICE(X) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkImportSemaphoreWin32HandleKHR) \
    X(vkWaitSemaphores) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) \
    X(vkGetMemoryWin32HandlePropertiesKHR) X(vkAllocateMemory) X(vkFreeMemory) X(vkBindImageMemory) X(vkCreateImageView) \
    X(vkDestroyImageView) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) \
    X(vkCreateSampler) X(vkDestroySampler) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateShaderModule) X(vkDestroyShaderModule) \
    X(vkCreateComputePipelines) X(vkDestroyPipeline) X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) \
    X(vkResetDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreateCommandPool) \
    X(vkDestroyCommandPool) X(vkResetCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
    X(vkCmdPipelineBarrier2) X(vkCmdUpdateBuffer) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) \
    X(vkCmdDispatch) X(vkQueueSubmit2) X(vkQueueWaitIdle)

struct VkTable {
#define X(name) PFN_##name name = nullptr;
    MSR_VK_GLOBAL(X)
    MSR_VK_INSTANCE(X)
    MSR_VK_DEVICE(X)
#undef X
};

class UniqueHandle {
public:
    UniqueHandle() = default;
    ~UniqueHandle() {
        if (h_) CloseHandle(h_);
    }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    HANDLE* Put() { return &h_; }
    HANDLE Get() const { return h_; }

private:
    HANDLE h_ = nullptr;
};

// Keeps other programs' implicit layers (overlays, recorders) out of the instances created while it lives: the device is never
// presented to, and such a layer can crash when vkCreateDevice fails (RivaTuner's did). The loader reads the variable in
// vkCreateInstance; loaders older than 1.3.234 ignore it.
class NoImplicitLayers {
public:
    NoImplicitLayers() {
        const DWORD n = GetEnvironmentVariableW(kName, nullptr, 0);
        had_ = n != 0;
        old_.resize(n);
        if (n) old_.resize(GetEnvironmentVariableW(kName, old_.data(), n));
        SetEnvironmentVariableW(kName, L"~implicit~");
    }
    ~NoImplicitLayers() { SetEnvironmentVariableW(kName, had_ ? old_.c_str() : nullptr); }
    NoImplicitLayers(const NoImplicitLayers&) = delete;
    NoImplicitLayers& operator=(const NoImplicitLayers&) = delete;

private:
    static constexpr const wchar_t* kName = L"VK_LOADER_LAYERS_DISABLE";
    std::wstring old_;
    bool had_ = false;
};

VKAPI_ATTR VkBool32 VKAPI_CALL OnMessage(VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
                                         const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    if (MatrixRefineHooks().messages++ < 12) std::printf("    [vulkan] %s\n", data->pMessage);
    return VK_FALSE;
}

// The entry point of the Vulkan loader. It stays loaded: drivers do not always survive being unloaded.
PFN_vkGetInstanceProcAddr Loader() {
    static const PFN_vkGetInstanceProcAddr get = [] {
        const HMODULE m = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return m ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void*>(GetProcAddress(m, "vkGetInstanceProcAddr")))
                 : nullptr;
    }();
    return get;
}

// The Vulkan side and the fences. Leaked as a whole (with its running watchdog) if the GPU never finishes its work.
class Core {
public:
    Core() { ++MatrixRefineHooks().instances; }
    Core(const Core&) = delete;
    Core& operator=(const Core&) = delete;

    ~Core() { // the caller has made sure that no work is pending
        if (timer_) {
            SetThreadpoolTimer(timer_, nullptr, 0, 0);
            WaitForThreadpoolTimerCallbacks(timer_, TRUE);
            CloseThreadpoolTimer(timer_);
        }
        // Last writer of both fences, so nothing in the D3D11 queue can wait for a value that will not come.
        ReleaseWaiters();
        if (device_) {
            DestroyImages();
            for (VkPipeline p : pipeline_) vk_.vkDestroyPipeline(device_, p, nullptr);
            vk_.vkDestroyPipelineLayout(device_, layout_, nullptr);
            vk_.vkDestroyDescriptorPool(device_, descriptorPool_, nullptr);
            vk_.vkDestroyDescriptorSetLayout(device_, setLayout_, nullptr);
            vk_.vkDestroySampler(device_, sampler_, nullptr);
            vk_.vkDestroyCommandPool(device_, commandPool_, nullptr);
            vk_.vkDestroyBuffer(device_, membership_, nullptr);
            vk_.vkFreeMemory(device_, membershipMemory_, nullptr);
            for (VkSemaphore s : {toVk_, fromVk_, done_}) vk_.vkDestroySemaphore(device_, s, nullptr);
            vk_.vkDestroyDevice(device_, nullptr);
        }
        if (instance_) {
            if (messenger_) {
                const auto destroy = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                    Loader()(instance_, "vkDestroyDebugUtilsMessengerEXT"));
                if (destroy) destroy(instance_, messenger_, nullptr);
            }
            vk_.vkDestroyInstance(instance_, nullptr);
        }
        --MatrixRefineHooks().instances;
    }

    bool Init(GpuDevice& gpu, std::wstring& error) {
        if (MatrixRefineHooks().fault == Hooks::Create) return Fail(error, L"test fault");
        return CreateInstance(error) && ChooseDevice(gpu.Info().luid, error) && CreateFences(gpu, error) &&
               CreateDevice(error) && CreateObjects(error);
    }

    bool Attach(const MatrixRefineTextures& t, const void* constants, uint32_t tier, Size cells, std::wstring& error) {
        if (!Detach(error)) return false;
        if (MatrixRefineHooks().fault == Hooks::Attach) return Fail(error, L"test fault");
        if (!healthy_) return Fail(error, L"a previous failure");
        if (tier != 1 && tier != 2) return Fail(error, L"unsupported parent grid");
        if (!CreatePipeline(tier - 1, error)) return false;
        ID3D11Texture2D* sources[kImages] = {t.luma[0], t.luma[1], t.parent, t.hud, t.out};
        for (uint32_t i = 0; i < kImages; ++i)
            if (!Import(sources[i], i, error)) return false;
        if (!WriteDescriptors(tier - 1, error) || !RecordCommands(constants, tier - 1, cells, error)) return false;
        ArmWatchdog(true);
        return true;
    }

    // False: the GPU does not finish the pending work.
    bool Detach(std::wstring& error) {
        if (!WaitIdle()) return Fail(error, L"the pending work does not finish");
        // Not while a result is missing: the watchdog then still has to release D3D11.
        if (healthy_ && fromVk12_ && fromVk12_->GetCompletedValue() >= submitted_) ArmWatchdog(false);
        DestroyImages();
        attached_ = false;
        return true;
    }

    bool Run(ID3D11DeviceContext4* ctx, uint32_t current, std::wstring& error) {
        const int fault = MatrixRefineHooks().fault;
        if (!healthy_) return Fail(error, L"the matrix work of an earlier pair did not finish");
        if (!attached_) return Fail(error, L"nothing attached");
        // The slot was used kRing submissions ago. Waits only when that many pairs are queued.
        const uint32_t slot = static_cast<uint32_t>(runs_ % kRing);
        if (slotDone_[slot] != 0 && !Check(WaitDone(slotDone_[slot], kStallNs), L"wait for a free command buffer", error)) {
            Break();
            return false;
        }
        const uint64_t value = runs_ + 1;
        // The watchdog must know the value before D3D11 can wait for it.
        const HRESULT hr = fault == Hooks::Signal ? E_FAIL : ctx->Signal(toVk11_.Get(), value);
        if (FAILED(hr)) {
            Break();
            return Fail(error, L"ID3D11DeviceContext4::Signal: " + HrToString(hr));
        }
        ctx->Flush();
        runs_ = value;

        waitValue_ = fault == Hooks::NeverStart ? value + (1ull << 30) : value;
        const VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, toVk_, waitValue_,
                                         VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, 0};
        const VkSemaphoreSubmitInfo signal[2] = {
            {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, done_, doneValue_ + 1, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0},
            {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, fromVk_, value, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0}};
        const VkCommandBufferSubmitInfo cmd{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, commands_[slot][current & 1], 0};
        const VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2, nullptr, 0, 1, &wait, 1, &cmd,
                                   fault == Hooks::NeverSignal ? 1u : 2u, signal};
        if (!Check(fault == Hooks::Submit ? VK_ERROR_DEVICE_LOST : vk_.vkQueueSubmit2(queue_, 1, &submit, VK_NULL_HANDLE),
                   L"vkQueueSubmit2", error)) {
            Break(); // nothing in the D3D11 queue waits for this value
            return false;
        }
        slotDone_[slot] = ++doneValue_;
        submitted_ = value;
        const HRESULT waited = ctx->Wait(fromVk11_.Get(), value);
        if (FAILED(waited)) {
            Break();
            return Fail(error, L"ID3D11DeviceContext4::Wait: " + HrToString(waited));
        }
        ++MatrixRefineHooks().runs;
        return true;
    }

    bool Healthy() const { return healthy_; }

    // Every submission has finished. If that does not happen by itself, both fences are released from the CPU and the wait is
    // repeated (a submission waiting for D3D11 runs then; its result is not used any more).
    bool WaitIdle() {
        if (!device_ || doneValue_ == 0) return true;
        if (WaitDone(doneValue_, kTeardownNs) != VK_SUCCESS) {
            Break();
            if (WaitDone(doneValue_, kTeardownNs) != VK_SUCCESS) return false;
        }
        // The batch is complete only when its other signal has executed too; that cannot block any more.
        return vk_.vkQueueWaitIdle(queue_) == VK_SUCCESS;
    }

    const std::wstring& Description() const { return description_; }

private:
    enum : uint32_t { kLuma0, kLuma1, kParent, kHud, kOut, kImages };

    bool Fail(std::wstring& error, const std::wstring& what) const {
        error = what;
        return false;
    }
    bool Check(VkResult r, const wchar_t* what, std::wstring& error) const {
        if (r == VK_SUCCESS) return true;
        error = std::format(L"{} failed ({})", what, static_cast<int>(r));
        return false;
    }

    VkResult WaitDone(uint64_t value, uint64_t timeout) const {
        const VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, 0, 1, &done_, &value};
        return vk_.vkWaitSemaphores(device_, &wi, timeout);
    }

    void ReleaseWaiters() {
        // The smallest values that suffice, and never downwards (a CPU signal may lower a fence).
        const uint64_t start = waitValue_, result = submitted_;
        if (toVk12_ && toVk12_->GetCompletedValue() < start) toVk12_->Signal(start);
        if (fromVk12_ && fromVk12_->GetCompletedValue() < result) fromVk12_->Signal(result);
    }
    void Break() {
        healthy_ = false;
        ReleaseWaiters();
    }

    static void CALLBACK OnWatch(PTP_CALLBACK_INSTANCE, void* self, PTP_TIMER) { static_cast<Core*>(self)->Watch(); }

    // Work counts as stuck when D3D11 has signalled its start and the result did not come for kWatchTicks calls in a row
    // (calls instead of a clock: a suspended or starved process is not a stall). A late GPU-side signal can lower a released
    // fence again, so a broken instance keeps releasing it.
    void Watch() {
        const uint64_t done = fromVk12_->GetCompletedValue();
        if (!healthy_) {
            if (done < submitted_) ReleaseWaiters();
            return;
        }
        const bool stuck = done < submitted_ && toVk12_->GetCompletedValue() > done && done == watchedDone_;
        watchedTicks_ = stuck ? watchedTicks_ + 1 : 0;
        watchedDone_ = done;
        if (watchedTicks_ >= kWatchTicks) Break();
    }

    bool CreateInstance(std::wstring& error) {
        const auto get = Loader();
        if (!get) return Fail(error, L"no Vulkan driver (vulkan-1.dll)");
        vk_.vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(get(nullptr, "vkCreateInstance"));
        if (!vk_.vkCreateInstance) return Fail(error, L"vkCreateInstance missing");
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.apiVersion = VK_API_VERSION_1_3;
        VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ci.pApplicationInfo = &app;
        const bool validate = MatrixRefineHooks().validation;
        const char* layer = "VK_LAYER_KHRONOS_validation";
        const char* extension = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
        const VkBool32 on = VK_TRUE;
        const VkLayerSettingEXT sync{layer, "validate_sync", VK_LAYER_SETTING_TYPE_BOOL32_EXT, 1, &on};
        const VkLayerSettingsCreateInfoEXT settings{VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT, nullptr, 1, &sync};
        if (validate) {
            ci.pNext = &settings;
            ci.enabledLayerCount = ci.enabledExtensionCount = 1;
            ci.ppEnabledLayerNames = &layer;
            ci.ppEnabledExtensionNames = &extension;
        }
        {
            // Other threads of the process see the variable during the call; two guards must not overlap.
            static std::mutex one;
            const std::lock_guard lock(one);
            const NoImplicitLayers none;
            if (!Check(vk_.vkCreateInstance(&ci, nullptr, &instance_), L"vkCreateInstance", error)) {
                instance_ = VK_NULL_HANDLE;
                return false;
            }
        }
#define X(name) \
    vk_.name = reinterpret_cast<PFN_##name>(get(instance_, #name)); \
    if (!vk_.name) missing = L"" #name;
        std::wstring missing;
        MSR_VK_INSTANCE(X)
#undef X
        if (!missing.empty() && missing != L"vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR")
            return vk_.vkDestroyInstance ? Fail(error, missing + L" missing") : (instance_ = VK_NULL_HANDLE, Fail(error, L"incomplete Vulkan loader"));
        if (!vk_.vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR) return Fail(error, L"the Vulkan loader or driver is too old");
        if (validate) {
            VkDebugUtilsMessengerCreateInfoEXT mi{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
            mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
            mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT;
            mi.pfnUserCallback = OnMessage;
            const auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(get(instance_, "vkCreateDebugUtilsMessengerEXT"));
            if (!create || create(instance_, &mi, nullptr, &messenger_) != VK_SUCCESS) return Fail(error, L"no debug messenger");
        }
        return true;
    }

    // First device of the adapter that has everything. `error` = what the last candidate lacks.
    bool ChooseDevice(const LUID& luid, std::wstring& error) {
        uint32_t n = 0;
        if (!Check(vk_.vkEnumeratePhysicalDevices(instance_, &n, nullptr), L"vkEnumeratePhysicalDevices", error)) return false;
        std::vector<VkPhysicalDevice> devices(n);
        if (!Check(vk_.vkEnumeratePhysicalDevices(instance_, &n, devices.data()), L"vkEnumeratePhysicalDevices", error)) return false;
        devices.resize(n);
        error = L"no Vulkan device for this GPU";
        for (VkPhysicalDevice d : devices) {
            VkPhysicalDeviceSubgroupSizeControlProperties sg{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES};
            VkPhysicalDeviceCooperativeMatrixPropertiesKHR cm{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_PROPERTIES_KHR, &sg};
            VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES, &cm};
            VkPhysicalDeviceProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
            vk_.vkGetPhysicalDeviceProperties2(d, &p);
            if (!id.deviceLUIDValid || memcmp(id.deviceLUID, &luid, sizeof(luid)) != 0) continue;
            if (p.properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU &&
                p.properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU)
                continue;
            if (Usable(d, p.properties, cm, sg, error)) {
                physical_ = d;
                return true;
            }
        }
        return false;
    }

    bool Usable(VkPhysicalDevice d, const VkPhysicalDeviceProperties& p, const VkPhysicalDeviceCooperativeMatrixPropertiesKHR& cm,
                const VkPhysicalDeviceSubgroupSizeControlProperties& sg, std::wstring& error) {
        if (p.apiVersion < VK_API_VERSION_1_3) return Fail(error, L"the GPU driver has no Vulkan 1.3");
        uint32_t n = 0;
        if (!Check(vk_.vkEnumerateDeviceExtensionProperties(d, nullptr, &n, nullptr), L"vkEnumerateDeviceExtensionProperties", error)) return false;
        std::vector<VkExtensionProperties> extensions(n);
        if (!Check(vk_.vkEnumerateDeviceExtensionProperties(d, nullptr, &n, extensions.data()), L"vkEnumerateDeviceExtensionProperties", error)) return false;
        for (const char* want : kExtensions)
            if (std::none_of(extensions.begin(), extensions.end(), [&](const auto& e) { return strcmp(e.extensionName, want) == 0; }))
                return Fail(error, L"the GPU or its driver has no " + std::wstring(want, want + strlen(want)));

        Features f;
        vk_.vkGetPhysicalDeviceFeatures2(d, &f.all);
        if (!f.matrix.cooperativeMatrix || !f.v11.storageBuffer16BitAccess || !f.v12.shaderFloat16 || !f.v12.vulkanMemoryModel ||
            !f.v12.timelineSemaphore || !f.v13.computeFullSubgroups || !f.v13.subgroupSizeControl || !f.v13.synchronization2 ||
            !(cm.cooperativeMatrixSupportedStages & VK_SHADER_STAGE_COMPUTE_BIT))
            return Fail(error, L"a required Vulkan feature is missing");
        if (p.limits.maxComputeWorkGroupInvocations < kInvocations || p.limits.maxComputeWorkGroupSize[0] < kInvocations ||
            p.limits.maxComputeSharedMemorySize < kSharedBytes || p.limits.maxPushConstantsSize < kConstantBytes ||
            sg.maxSubgroupSize == 0 || kInvocations % sg.maxSubgroupSize != 0)
            return Fail(error, L"a Vulkan limit is too low");

        if (!Check(vk_.vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR(d, &n, nullptr), L"cooperative matrix properties", error)) return false;
        std::vector<VkCooperativeMatrixPropertiesKHR> types(n, {VK_STRUCTURE_TYPE_COOPERATIVE_MATRIX_PROPERTIES_KHR});
        if (!Check(vk_.vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR(d, &n, types.data()), L"cooperative matrix properties", error)) return false;
        int best = -1;
        for (const auto& t : types) {
            if (t.AType != VK_COMPONENT_TYPE_FLOAT16_KHR || t.BType != VK_COMPONENT_TYPE_FLOAT16_KHR || t.CType != t.ResultType ||
                (t.ResultType != VK_COMPONENT_TYPE_FLOAT32_KHR && t.ResultType != VK_COMPONENT_TYPE_FLOAT16_KHR) ||
                t.scope != VK_SCOPE_SUBGROUP_KHR || t.saturatingAccumulation || t.KSize != 16 || (t.MSize != 16 && t.MSize != 8) ||
                (t.NSize != 16 && t.NSize != 8))
                continue;
            const bool half = t.ResultType == VK_COMPONENT_TYPE_FLOAT16_KHR;
            const Hooks& hooks = MatrixRefineHooks();
            if (hooks.forceHalfResult && !half) continue;
            if (hooks.forceDims && hooks.forceDims != static_cast<int>(t.MSize * 100 + t.NSize)) continue;
            const int score = (half ? 0 : 1000) + static_cast<int>(t.MSize * t.NSize); // 32-bit results first, then the largest
            if (score <= best) continue;
            best = score;
            m_ = t.MSize;
            n_ = t.NSize;
            half_ = half;
        }
        if (best < 0) return Fail(error, L"the GPU has no matrix type of this kind (16-bit float, 16 inner elements)");

        uint32_t families = 0;
        vk_.vkGetPhysicalDeviceQueueFamilyProperties(d, &families, nullptr);
        std::vector<VkQueueFamilyProperties> q(families);
        vk_.vkGetPhysicalDeviceQueueFamilyProperties(d, &families, q.data());
        family_ = UINT32_MAX;
        for (uint32_t i = 0; i < families; ++i) { // compute only if there is one
            if (!(q[i].queueFlags & VK_QUEUE_COMPUTE_BIT)) continue;
            if (family_ == UINT32_MAX) family_ = i;
            if (!(q[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                family_ = i;
                break;
            }
        }
        if (family_ == UINT32_MAX) return Fail(error, L"no compute queue");

        VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, VK_SEMAPHORE_TYPE_TIMELINE, 0};
        const VkPhysicalDeviceExternalSemaphoreInfo si{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO, &type,
                                                       VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT};
        VkExternalSemaphoreProperties sp{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
        vk_.vkGetPhysicalDeviceExternalSemaphoreProperties(d, &si, &sp);
        if (!(sp.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT))
            return Fail(error, L"Direct3D fences cannot be used in Vulkan");
        for (uint32_t i = 0; i < kImages; ++i) {
            const VkPhysicalDeviceExternalImageFormatInfo ei{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, nullptr,
                                                             VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT};
            const VkPhysicalDeviceImageFormatInfo2 fi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, &ei, kFormat[i],
                                                      VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, Usage(i), 0};
            VkExternalImageFormatProperties ep{VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
            VkImageFormatProperties2 fp{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, &ep};
            VkFormatProperties props{};
            vk_.vkGetPhysicalDeviceFormatProperties(d, kFormat[i], &props);
            const bool filtered = i == kLuma0 || i == kLuma1 || i == kHud;
            if (vk_.vkGetPhysicalDeviceImageFormatProperties2(d, &fi, &fp) != VK_SUCCESS ||
                !(ep.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) ||
                (filtered && !(props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)))
                return Fail(error, L"Direct3D textures cannot be used in Vulkan");
        }
        description_ = std::format(L"{}x16x{}, {}-bit result, subgroups of {}..{}, queue family {}", m_, n_, half_ ? 16 : 32,
                                   sg.minSubgroupSize, sg.maxSubgroupSize, family_);
        return true;
    }

    bool CreateFences(GpuDevice& gpu, std::wstring& error) {
        ComPtr<ID3D11Device5> d11;
        HRESULT hr = gpu.Device()->QueryInterface(IID_PPV_ARGS(&d11));
        if (SUCCEEDED(hr)) hr = d11->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&toVk11_));
        if (SUCCEEDED(hr)) hr = d11->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fromVk11_));
        if (SUCCEEDED(hr)) hr = toVk11_->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, toHandle_.Put());
        if (SUCCEEDED(hr)) hr = fromVk11_->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, fromHandle_.Put());
        // The same fences on a D3D12 device: the only way to signal them from the CPU (D3D12 devices are per-adapter
        // singletons, usually the one CrossAdapterLink uses already).
        ComPtr<ID3D12Device> d12;
        if (SUCCEEDED(hr)) hr = D3D12CreateDevice(gpu.Adapter(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&d12));
        if (SUCCEEDED(hr)) hr = d12->OpenSharedHandle(toHandle_.Get(), IID_PPV_ARGS(&toVk12_));
        if (SUCCEEDED(hr)) hr = d12->OpenSharedHandle(fromHandle_.Get(), IID_PPV_ARGS(&fromVk12_));
        if (FAILED(hr)) return Fail(error, L"shared fences: " + HrToString(hr));
        return true;
    }

    bool CreateDevice(std::wstring& error) {
        Features f;
        f.matrix.cooperativeMatrix = f.v11.storageBuffer16BitAccess = f.v12.shaderFloat16 = f.v12.vulkanMemoryModel =
            f.v12.timelineSemaphore = f.v13.computeFullSubgroups = f.v13.subgroupSizeControl = f.v13.synchronization2 = VK_TRUE;
        const float priority = 1.0f;
        const VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family_, 1, &priority};
        VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f.all};
        di.queueCreateInfoCount = 1;
        di.pQueueCreateInfos = &qi;
        di.enabledExtensionCount = static_cast<uint32_t>(std::size(kExtensions));
        di.ppEnabledExtensionNames = kExtensions;
        VkDevice device = VK_NULL_HANDLE;
        if (!Check(vk_.vkCreateDevice(physical_, &di, nullptr, &device), L"vkCreateDevice", error)) return false;
        std::wstring missing;
#define X(name) \
    vk_.name = reinterpret_cast<PFN_##name>(vk_.vkGetDeviceProcAddr(device, #name)); \
    if (!vk_.name) missing = L"" #name;
        MSR_VK_DEVICE(X)
#undef X
        if (!missing.empty()) {
            if (vk_.vkDestroyDevice) vk_.vkDestroyDevice(device, nullptr);
            return Fail(error, missing + L" missing");
        }
        device_ = device;
        vk_.vkGetDeviceQueue(device_, family_, 0, &queue_);
        vk_.vkGetPhysicalDeviceMemoryProperties(physical_, &memory_);
        return true;
    }

    bool CreateObjects(std::wstring& error) {
        const VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, VK_SEMAPHORE_TYPE_TIMELINE, 0};
        const VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
        for (VkSemaphore* s : {&toVk_, &fromVk_, &done_})
            if (!Check(vk_.vkCreateSemaphore(device_, &si, nullptr, s), L"vkCreateSemaphore", error)) return false;
        const std::pair<VkSemaphore, HANDLE> imports[] = {{toVk_, toHandle_.Get()}, {fromVk_, fromHandle_.Get()}};
        for (const auto& [semaphore, handle] : imports) {
            const VkImportSemaphoreWin32HandleInfoKHR ii{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR, nullptr, semaphore, 0,
                                                         VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT, handle, nullptr};
            if (!Check(vk_.vkImportSemaphoreWin32HandleKHR(device_, &ii), L"vkImportSemaphoreWin32HandleKHR", error)) return false;
        }

        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = kMembershipBytes;
        bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (!Check(vk_.vkCreateBuffer(device_, &bi, nullptr, &membership_), L"vkCreateBuffer", error)) return false;
        VkMemoryRequirements mr;
        vk_.vkGetBufferMemoryRequirements(device_, membership_, &mr);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = mr.size;
        ai.memoryTypeIndex = MemoryType(mr.memoryTypeBits);
        if (!Check(vk_.vkAllocateMemory(device_, &ai, nullptr, &membershipMemory_), L"vkAllocateMemory", error) ||
            !Check(vk_.vkBindBufferMemory(device_, membership_, membershipMemory_, 0), L"vkBindBufferMemory", error))
            return false;

        VkSamplerCreateInfo sc{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sc.magFilter = sc.minFilter = VK_FILTER_LINEAR;
        sc.addressModeU = sc.addressModeV = sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (!Check(vk_.vkCreateSampler(device_, &sc, nullptr, &sampler_), L"vkCreateSampler", error)) return false;

        VkDescriptorSetLayoutBinding lb[6]{};
        for (uint32_t i = 0; i < 6; ++i) lb[i] = {i, kBinding[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        const VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 6, lb};
        if (!Check(vk_.vkCreateDescriptorSetLayout(device_, &li, nullptr, &setLayout_), L"vkCreateDescriptorSetLayout", error)) return false;
        const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, kConstantBytes};
        const VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &setLayout_, 1, &range};
        if (!Check(vk_.vkCreatePipelineLayout(device_, &pl, nullptr, &layout_), L"vkCreatePipelineLayout", error)) return false;
        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 6}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2},
                                              {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}};
        const VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 2,
                                            static_cast<uint32_t>(std::size(sizes)), sizes};
        if (!Check(vk_.vkCreateDescriptorPool(device_, &dp, nullptr, &descriptorPool_), L"vkCreateDescriptorPool", error)) return false;
        const VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, family_};
        if (!Check(vk_.vkCreateCommandPool(device_, &cp, nullptr, &commandPool_), L"vkCreateCommandPool", error)) return false;
        VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, commandPool_,
                                       VK_COMMAND_BUFFER_LEVEL_PRIMARY, 2};
        for (auto& c : commands_)
            if (!Check(vk_.vkAllocateCommandBuffers(device_, &ca, c.data()), L"vkAllocateCommandBuffers", error)) return false;
        ca.commandBufferCount = 1;
        if (!Check(vk_.vkAllocateCommandBuffers(device_, &ca, &setup_), L"vkAllocateCommandBuffers", error)) return false;

        timer_ = CreateThreadpoolTimer(OnWatch, this, nullptr);
        if (!timer_) return Fail(error, L"CreateThreadpoolTimer failed");
        return true;
    }

    // Runs only while textures are attached; a broken instance keeps it.
    void ArmWatchdog(bool on) {
        ULARGE_INTEGER due;
        due.QuadPart = static_cast<ULONGLONG>(-static_cast<LONGLONG>(kWatchMs) * 10000);
        FILETIME when{due.LowPart, due.HighPart};
        SetThreadpoolTimer(timer_, on ? &when : nullptr, on ? kWatchMs : 0, on ? kWatchMs / 2 : 0);
    }

    uint32_t MemoryType(uint32_t bits) const { // device-local if possible
        for (uint32_t i = 0; i < memory_.memoryTypeCount; ++i)
            if ((bits >> i & 1) && (memory_.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) return i;
        for (uint32_t i = 0; i < memory_.memoryTypeCount; ++i)
            if (bits >> i & 1) return i;
        return 0;
    }

    bool CreatePipeline(uint32_t tier, std::wstring& error) {
        if (pipeline_[tier]) return true;
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        const auto code = [&](const auto& spv) {
            mi.codeSize = sizeof(spv);
            mi.pCode = spv;
        };
        if (tier == 0) half_ ? code(kSpv1Half) : code(kSpv1Float);
        else half_ ? code(kSpv2Half) : code(kSpv2Float);
        VkShaderModule module = VK_NULL_HANDLE;
        if (!Check(vk_.vkCreateShaderModule(device_, &mi, nullptr, &module), L"vkCreateShaderModule", error)) return false;
        const int32_t values[2] = {static_cast<int32_t>(m_), static_cast<int32_t>(n_)};
        const VkSpecializationMapEntry entries[2] = {{0, 0, 4}, {1, 4, 4}};
        const VkSpecializationInfo spec{2, entries, sizeof(values), values};
        // The driver picks the subgroup size that suits its matrix types; every subgroup must be complete.
        VkComputePipelineCreateInfo pi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        pi.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr,
                    VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT, VK_SHADER_STAGE_COMPUTE_BIT, module, "main", &spec};
        pi.layout = layout_;
        const VkResult r = vk_.vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pi, nullptr, &pipeline_[tier]);
        vk_.vkDestroyShaderModule(device_, module, nullptr);
        return Check(r, L"vkCreateComputePipelines", error);
    }

    // Matches the D3D11 bind flags of the shared textures (shader resource and unordered access).
    static VkImageUsageFlags Usage(uint32_t) { return VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT; }

    bool Import(ID3D11Texture2D* texture, uint32_t i, std::wstring& error) {
        if (!texture) return Fail(error, L"missing texture");
        D3D11_TEXTURE2D_DESC td;
        texture->GetDesc(&td);
        if (td.Format != kDxgi[i] || td.ArraySize != (i == kParent || i == kOut ? 2u : 1u)) return Fail(error, L"unexpected texture");
        ComPtr<IDXGIResource1> resource;
        UniqueHandle handle;
        HRESULT hr = texture->QueryInterface(IID_PPV_ARGS(&resource));
        if (SUCCEEDED(hr))
            hr = resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, handle.Put());
        if (FAILED(hr)) return Fail(error, L"share a texture: " + HrToString(hr));
        constexpr auto kType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
        const VkExternalMemoryImageCreateInfo em{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, nullptr, kType};
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &em};
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = kFormat[i];
        ci.extent = {td.Width, td.Height, 1};
        ci.mipLevels = 1;
        ci.arrayLayers = td.ArraySize;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = Usage(i);
        Image& im = images_[i];
        if (!Check(vk_.vkCreateImage(device_, &ci, nullptr, &im.image), L"vkCreateImage", error)) return false;
        VkMemoryRequirements mr;
        vk_.vkGetImageMemoryRequirements(device_, im.image, &mr);
        VkMemoryWin32HandlePropertiesKHR hp{VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
        if (!Check(vk_.vkGetMemoryWin32HandlePropertiesKHR(device_, kType, handle.Get(), &hp), L"vkGetMemoryWin32HandlePropertiesKHR", error))
            return false;
        const uint32_t bits = mr.memoryTypeBits & hp.memoryTypeBits;
        if (!bits) return Fail(error, L"no memory type for a shared texture");
        const VkMemoryDedicatedAllocateInfo da{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, im.image, VK_NULL_HANDLE};
        const VkImportMemoryWin32HandleInfoKHR ii{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, &da, kType, handle.Get(), nullptr};
        const VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &ii, mr.size, MemoryType(bits)};
        if (!Check(vk_.vkAllocateMemory(device_, &ai, nullptr, &im.memory), L"vkAllocateMemory (shared texture)", error) ||
            !Check(vk_.vkBindImageMemory(device_, im.image, im.memory, 0), L"vkBindImageMemory", error))
            return false;
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = im.image;
        vi.viewType = td.ArraySize > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        vi.format = kFormat[i];
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, td.ArraySize};
        return Check(vk_.vkCreateImageView(device_, &vi, nullptr, &im.view), L"vkCreateImageView", error);
    }

    void DestroyImages() {
        for (Image& im : images_) {
            vk_.vkDestroyImageView(device_, im.view, nullptr);
            vk_.vkDestroyImage(device_, im.image, nullptr);
            vk_.vkFreeMemory(device_, im.memory, nullptr);
            im = {};
        }
    }

    bool WriteDescriptors(uint32_t tier, std::wstring& error) {
        if (!Check(vk_.vkResetDescriptorPool(device_, descriptorPool_, 0), L"vkResetDescriptorPool", error)) return false;
        const VkDescriptorSetLayout layouts[2] = {setLayout_, setLayout_};
        const VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, descriptorPool_, 2, layouts};
        if (!Check(vk_.vkAllocateDescriptorSets(device_, &ai, sets_), L"vkAllocateDescriptorSets", error)) return false;
        for (uint32_t current = 0; current < 2; ++current) {
            const uint32_t source[5] = {current ^ 1u, current, kParent, kHud, kOut};
            VkDescriptorImageInfo info[5]{};
            VkWriteDescriptorSet w[6]{};
            for (uint32_t b = 0; b < 6; ++b) {
                w[b] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                w[b].dstSet = sets_[current];
                w[b].dstBinding = b;
                w[b].descriptorCount = 1;
                w[b].descriptorType = kBinding[b];
                if (b == 5) continue;
                info[b] = {kBinding[b] == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ? sampler_ : VK_NULL_HANDLE, images_[source[b]].view,
                           VK_IMAGE_LAYOUT_GENERAL};
                w[b].pImageInfo = &info[b];
            }
            const VkDescriptorBufferInfo membership{membership_, tier == 0 ? 0u : kRows[0] * 32u, kRows[tier] * 32u};
            w[5].pBufferInfo = &membership;
            vk_.vkUpdateDescriptorSets(device_, 6, w, 0, nullptr);
        }
        return true;
    }

    enum class Phase { Init, Acquire, Release };
    void Barrier(VkCommandBuffer c, Phase phase) const {
        VkImageMemoryBarrier2 b[kImages];
        for (uint32_t i = 0; i < kImages; ++i) {
            const VkAccessFlags2 access = i == kOut ? VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT : VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
            b[i] = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
            b[i].srcStageMask = b[i].dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            if (phase == Phase::Acquire) b[i].dstAccessMask = access;
            if (phase == Phase::Release) b[i].srcAccessMask = access;
            b[i].oldLayout = phase == Phase::Init ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL;
            b[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
            b[i].srcQueueFamilyIndex = phase == Phase::Init ? VK_QUEUE_FAMILY_IGNORED : phase == Phase::Acquire ? VK_QUEUE_FAMILY_EXTERNAL : family_;
            b[i].dstQueueFamilyIndex = phase == Phase::Init ? VK_QUEUE_FAMILY_IGNORED : phase == Phase::Acquire ? family_ : VK_QUEUE_FAMILY_EXTERNAL;
            b[i].image = images_[i].image;
            b[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS};
        }
        VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        d.imageMemoryBarrierCount = kImages;
        d.pImageMemoryBarriers = b;
        vk_.vkCmdPipelineBarrier2(c, &d);
    }

    // Sixteen rows (the cells of a group), one column per 2x2 px slab: 1 where the slab lies in the cell's 6x6 px window.
    static std::array<uint16_t, kMembershipBytes / 2> Membership() {
        constexpr uint16_t kOne = 0x3C00;
        std::array<uint16_t, kMembershipBytes / 2> m{};
        for (uint32_t cell = 0; cell < 16; ++cell) {
            const uint32_t cx = cell & 3, cy = cell >> 2, parent = (cx >> 1) + 2 * (cy >> 1);
            for (uint32_t s = 0; s < 9; ++s) {
                const uint32_t x = s % 3, y = s / 3;
                m[cell * kRows[0] + parent * 25 + ((cy & 1) * 2 + y) * 5 + (cx & 1) * 2 + x] = kOne;
                m[16 * kRows[0] + cell * kRows[1] + (cy * 2 + y) * 9 + cx * 2 + x] = kOne;
            }
        }
        return m;
    }

    bool RecordCommands(const void* constants, uint32_t tier, Size cells, std::wstring& error) {
        if (!Check(vk_.vkResetCommandPool(device_, commandPool_, 0), L"vkResetCommandPool", error)) return false;
        const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        if (!Check(vk_.vkBeginCommandBuffer(setup_, &begin), L"vkBeginCommandBuffer", error)) return false;
        const auto membership = Membership();
        vk_.vkCmdUpdateBuffer(setup_, membership_, 0, kMembershipBytes, membership.data());
        VkMemoryBarrier2 uploaded{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        uploaded.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        uploaded.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        uploaded.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        uploaded.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.memoryBarrierCount = 1;
        dep.pMemoryBarriers = &uploaded;
        vk_.vkCmdPipelineBarrier2(setup_, &dep);
        Barrier(setup_, Phase::Init); // discards the contents: the owner fills the textures afterwards
        Barrier(setup_, Phase::Release);
        if (!Check(vk_.vkEndCommandBuffer(setup_), L"vkEndCommandBuffer", error)) return false;

        for (auto& slot : commands_)
            for (uint32_t current = 0; current < 2; ++current) {
                VkCommandBuffer c = slot[current];
                if (!Check(vk_.vkBeginCommandBuffer(c, &begin), L"vkBeginCommandBuffer", error)) return false;
                Barrier(c, Phase::Acquire);
                vk_.vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_[tier]);
                vk_.vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &sets_[current], 0, nullptr);
                vk_.vkCmdPushConstants(c, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, kConstantBytes, constants);
                vk_.vkCmdDispatch(c, (cells.width + 3) / 4, (cells.height + 3) / 4, 2);
                Barrier(c, Phase::Release);
                if (!Check(vk_.vkEndCommandBuffer(c), L"vkEndCommandBuffer", error)) return false;
            }
        slotDone_.fill(0);

        const VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, done_, doneValue_ + 1,
                                           VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0};
        const VkCommandBufferSubmitInfo cmd{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, setup_, 0};
        const VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2, nullptr, 0, 0, nullptr, 1, &cmd, 1, &signal};
        if (!Check(vk_.vkQueueSubmit2(queue_, 1, &submit, VK_NULL_HANDLE), L"vkQueueSubmit2 (setup)", error)) return false;
        ++doneValue_;
        if (!Check(WaitDone(doneValue_, kTeardownNs), L"wait for the setup", error)) return false;
        attached_ = true;
        return true;
    }

    struct Features { // linked; must not be copied
        VkPhysicalDeviceCooperativeMatrixFeaturesKHR matrix{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR};
        VkPhysicalDeviceVulkan11Features v11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &matrix};
        VkPhysicalDeviceVulkan12Features v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &v11};
        VkPhysicalDeviceVulkan13Features v13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &v12};
        VkPhysicalDeviceFeatures2 all{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &v13};
        Features() = default;
        Features(const Features&) = delete;
        Features& operator=(const Features&) = delete;
    };
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };

    static constexpr const char* kExtensions[] = {VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME, VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME,
                                                  VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME};
    static constexpr uint32_t kSharedBytes = 18 * 1024; // of the larger shader variant, rounded up
    static constexpr VkFormat kFormat[kImages] = {VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT,
                                                  VK_FORMAT_R8_UNORM, VK_FORMAT_R32G32B32A32_SFLOAT};
    static constexpr DXGI_FORMAT kDxgi[kImages] = {DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT,
                                                   DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R32G32B32A32_FLOAT};
    static constexpr VkDescriptorType kBinding[6] = {
        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};

    VkTable vk_;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory_{};
    uint32_t family_ = 0, m_ = 16, n_ = 16;
    bool half_ = false;
    std::wstring description_;

    ComPtr<ID3D11Fence> toVk11_, fromVk11_;
    ComPtr<ID3D12Fence> toVk12_, fromVk12_;
    UniqueHandle toHandle_, fromHandle_;
    VkSemaphore toVk_ = VK_NULL_HANDLE, fromVk_ = VK_NULL_HANDLE;
    VkSemaphore done_ = VK_NULL_HANDLE; // Vulkan only: completion of every submission, independent of the shared fences
    uint64_t doneValue_ = 0;            // newest value whose signal was submitted

    VkBuffer membership_ = VK_NULL_HANDLE;
    VkDeviceMemory membershipMemory_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool_ = VK_NULL_HANDLE;
    VkDescriptorSet sets_[2] = {}; // by the slot of the newest frame
    VkCommandPool commandPool_ = VK_NULL_HANDLE;
    std::array<VkPipeline, 2> pipeline_{};
    std::array<Image, kImages> images_{};
    std::array<std::array<VkCommandBuffer, 2>, kRing> commands_{}; // [ring slot][slot of the newest frame], recorded by Attach
    VkCommandBuffer setup_ = VK_NULL_HANDLE;
    std::array<uint64_t, kRing> slotDone_{};
    bool attached_ = false;

    uint64_t runs_ = 0; // newest value of toVk / fromVk
    std::atomic<uint64_t> waitValue_{0}; // newest value of toVk the Vulkan queue waits for
    std::atomic<uint64_t> submitted_{0}; // newest value D3D11 may wait for
    std::atomic<bool> healthy_{true};
    PTP_TIMER timer_ = nullptr;
    uint64_t watchedDone_ = UINT64_MAX; // watchdog only
    uint32_t watchedTicks_ = 0;
};

class MatrixRefineImpl final : public MatrixRefine {
public:
    ~MatrixRefineImpl() override {
        if (core_->WaitIdle()) return;
        MSR_LOG_ERROR(L"Matrix hardware: the GPU does not finish its work; the Vulkan device is abandoned");
        (void)core_.release(); // destroying objects in use would crash; its watchdog keeps the fences released
    }

    bool Init(GpuDevice& device, std::wstring& error) {
        core_ = std::make_unique<Core>();
        const HRESULT hr = device.Context()->QueryInterface(IID_PPV_ARGS(&context_));
        if (FAILED(hr)) {
            error = L"ID3D11DeviceContext4: " + HrToString(hr);
            return false;
        }
        if (!core_->Init(device, error)) return false;
        MSR_LOG_INFO(L"Matrix hardware on '{}': {}", device.Info().name, core_->Description());
        return true;
    }

    bool Attach(const MatrixRefineTextures& textures, const void* constants, uint32_t tier, Size cells, std::wstring& error) override {
        return core_->Attach(textures, constants, tier, cells, error);
    }
    void Detach() override {
        std::wstring ignored;
        core_->Detach(ignored); // on failure the instance is broken (Healthy) and the next call says so
    }
    bool Run(uint32_t current, std::wstring& error) override { return core_->Run(context_.Get(), current, error); }
    bool Healthy() const override { return core_->Healthy(); }

private:
    std::unique_ptr<Core> core_;
    ComPtr<ID3D11DeviceContext4> context_;
};

} // namespace

std::unique_ptr<MatrixRefine> MatrixRefine::Create(GpuDevice& device, std::wstring& error) {
    auto p = std::make_unique<MatrixRefineImpl>();
    if (!p->Init(device, error)) return nullptr;
    return p;
}

#endif

} // namespace moonsr
