// SPDX-FileCopyrightText: Copyright 2024 Automat Authors
// SPDX-License-Identifier: MIT
#include "vk.hpp"

#include <VkBootstrap.h>
#include <include/core/SkAlphaType.h>
#include <include/core/SkColorSpace.h>
#include <include/core/SkColorType.h>
#include <include/core/SkData.h>
#include <include/core/SkImage.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkSurface.h>
#include <include/gpu/GpuTypes.h>
#include <include/gpu/MutableTextureState.h>
#include <include/gpu/ganesh/GrRecordingContext.h>
#include <include/gpu/graphite/BackendSemaphore.h>
#include <include/gpu/graphite/BackendTexture.h>
#include <include/gpu/graphite/Context.h>
#include <include/gpu/graphite/ContextOptions.h>
#include <include/gpu/graphite/GraphiteTypes.h>
#include <include/gpu/graphite/Image.h>
#include <include/gpu/graphite/Recorder.h>
#include <include/gpu/graphite/Surface.h>
#include <include/gpu/graphite/vk/VulkanGraphiteContext.h>
#include <include/gpu/graphite/vk/VulkanGraphiteTypes.h>
#include <include/gpu/vk/VulkanBackendContext.h>
#include <include/gpu/vk/VulkanExtensions.h>
#include <include/gpu/vk/VulkanMemoryAllocator.h>
#include <include/gpu/vk/VulkanMutableTextureState.h>
#include <include/gpu/vk/VulkanPreferredFeatures.h>
#include <src/gpu/GpuTypesPriv.h>
#include <src/gpu/graphite/vk/VulkanGraphiteUtils.h>
#include <src/gpu/vk/vulkanmemoryallocator/VulkanMemoryAllocatorPriv.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_core.h>

#include "build_variant.hpp"

#if defined(__linux__)
#include <drm/drm_fourcc.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#endif

#include <algorithm>
#include <bit>
#include <cassert>
#include <cerrno>
#include <cstring>
#include <tracy/Tracy.hpp>
#include <utility>
#include <vector>

#include "log.hpp"
#include "root_widget.hpp"
#include "status.hpp"

#if defined(_WIN32)
#include "win32.hpp"
#include "win32_window.hpp"
#undef CreateSemaphore  // Windows is evil
#elif defined(__linux__)
#include "xcb.hpp"
#include "xcb_window.hpp"
#endif

#pragma comment(lib, "vk-bootstrap")

namespace graphite = skgpu::graphite;

namespace automat::vk {

// Initialized in Instance::Init
PFN_vkGetInstanceProcAddr GetInstanceProcAddr;
PFN_vkGetDeviceProcAddr GetDeviceProcAddr;

// Initialized in InitFunctions
#define EACH_INSTANCE_PROC(X)                \
  X(GetPhysicalDeviceSurfaceCapabilitiesKHR) \
  X(GetPhysicalDeviceSurfaceFormatsKHR)      \
  X(GetPhysicalDeviceSurfacePresentModesKHR) \
  X(EnumerateDeviceExtensionProperties)      \
  X(GetPhysicalDeviceFeatures2)              \
  X(GetPhysicalDeviceMemoryProperties2)      \
  X(GetPhysicalDeviceProperties2)            \
  X(GetPhysicalDeviceFormatProperties)

#if defined(_WIN32)
#define EACH_MEMORY_IMPORT_PROC(X) X(GetMemoryWin32HandlePropertiesKHR)
#else
#define EACH_MEMORY_IMPORT_PROC(X) X(GetMemoryFdPropertiesKHR)
#endif

#define EACH_DEVICE_PROC(X)            \
  X(GetDeviceQueue)                    \
  X(CreateSwapchainKHR)                \
  X(DestroySwapchainKHR)               \
  X(GetSwapchainImagesKHR)             \
  X(AcquireNextImageKHR)               \
  X(QueuePresentKHR)                   \
  X(DeviceWaitIdle)                    \
  X(QueueWaitIdle)                     \
  X(DestroyDevice)                     \
  X(CreateSemaphore)                   \
  X(DestroySemaphore)                  \
  X(CreateFence)                       \
  X(DestroyFence)                      \
  X(ResetFences)                       \
  X(WaitForFences)                     \
  X(CreateImage)                       \
  X(DestroyImage)                      \
  X(CreateCommandPool)                 \
  X(DestroyCommandPool)                \
  X(AllocateCommandBuffers)            \
  X(BeginCommandBuffer)                \
  X(EndCommandBuffer)                  \
  X(CmdCopyImage)                      \
  X(QueueSubmit2)                      \
  X(BindImageMemory)                   \
  X(CmdPipelineBarrier2)               \
  X(AllocateMemory)                    \
  X(FreeMemory)                        \
  X(GetImageMemoryRequirements2)       \
  X(CreateBuffer)                      \
  X(DestroyBuffer)                     \
  X(BindBufferMemory)                  \
  X(GetBufferMemoryRequirements)       \
  X(CmdCopyBufferToImage)              \
  X(GetFenceStatus)                    \
  X(FreeCommandBuffers)                \
  X(GetMemoryHostPointerPropertiesEXT) \
  EACH_MEMORY_IMPORT_PROC(X)

#define VULKAN_DECLARE(F) PFN_vk##F vk##F;
EACH_INSTANCE_PROC(VULKAN_DECLARE)
EACH_DEVICE_PROC(VULKAN_DECLARE)
#undef VULKAN_DECLARE

constexpr auto kMinimumVulkanVersion = VK_API_VERSION_1_3;

#define CHECK_RESULT(call)                                               \
  if (auto res = call) {                                                 \
    AppendErrorMessage(status) += "Failure in " #call ": " + ToStr(res); \
    return;                                                              \
  }

skgpu::VulkanPreferredFeatures skia_features;

struct Instance : vkb::Instance {
  void Init(Status&);
  void Destroy();
  PFN_vkVoidFunction GetProc(const char* proc_name) {
    return GetInstanceProcAddr(instance, proc_name);
  }
  std::vector<const char*> extensions = {
#if defined(_WIN32)
      "VK_KHR_win32_surface"
#elif defined(__linux__)
      "VK_KHR_xcb_surface"
#endif
  };
} instance;

struct Surface {
  void Init(Status& status);
  void Destroy();
  operator VkSurfaceKHR() { return surface; }

  VkSurfaceKHR surface;
} surface;

struct PhysicalDevice : vkb::PhysicalDevice {
  void Init(Status& status);
  void Destroy();
} physical_device;

struct Device : vkb::Device {
  void Init(Status& status);
  void Destroy();
  PFN_vkVoidFunction GetProc(const char* proc_name) { return GetDeviceProcAddr(device, proc_name); }

  // Index within the physical device queue family list
  uint32_t graphics_queue_index;
  uint32_t present_queue_index;
  VkQueue graphics_queue = nullptr;
  VkQueue background_queue = nullptr;
  VkQueue present_queue = nullptr;
  skgpu::VulkanExtensions extensions;
  VkPhysicalDeviceFeatures2 features = {};
} device;

void Semaphore::Create(Status& status) {
  static const VkSemaphoreCreateInfo kVkSemaphoreCreateInfo = {
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = nullptr, .flags = 0};
  if (vk_semaphore == VK_NULL_HANDLE) {
    CHECK_RESULT(vkCreateSemaphore(device, &kVkSemaphoreCreateInfo, nullptr, &vk_semaphore));
  }
}
void Semaphore::Destroy() {
  if (vk_semaphore != VK_NULL_HANDLE) {
    vkDestroySemaphore(device, vk_semaphore, nullptr);
    vk_semaphore = VK_NULL_HANDLE;
  }
}

Semaphore::Semaphore(Status& status) { Create(status); }
Semaphore& Semaphore::operator=(Semaphore&& other) {
  Destroy();
  vk_semaphore = other.vk_semaphore;
  other.vk_semaphore = VK_NULL_HANDLE;
  return *this;
}
Semaphore::~Semaphore() { Destroy(); }

Semaphore::operator graphite::BackendSemaphore() {
  return graphite::BackendSemaphores::MakeVulkan(vk_semaphore);
}

void Fence::Create(Status& status) {
  static const VkFenceCreateInfo kVkFenceCreateInfo = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
                                                       .pNext = nullptr,
                                                       .flags = VK_FENCE_CREATE_SIGNALED_BIT};
  if (vk_fence == VK_NULL_HANDLE) {
    CHECK_RESULT(vkCreateFence(device, &kVkFenceCreateInfo, nullptr, &vk_fence));
  }
}
void Fence::Destroy() {
  if (vk_fence != VK_NULL_HANDLE) {
    vkDestroyFence(device, vk_fence, nullptr);
    vk_fence = VK_NULL_HANDLE;
  }
}
Fence::~Fence() { Destroy(); }
void Fence::Submit() {
  vkResetFences(device, 1, &vk_fence);
  vkQueueSubmit2(device.graphics_queue, 0, nullptr, vk_fence);
}
void Fence::Wait() { vkWaitForFences(device, 1, &vk_fence, VK_TRUE, UINT64_MAX); }

std::unique_ptr<graphite::Context> graphite_context, background_context;

sk_sp<skgpu::VulkanMemoryAllocator> memory_allocator;
bool memory_budget_available = false;  // VK_EXT_memory_budget
bool external_memory_host_available = false;
VkDeviceSize min_host_pointer_alignment = 0;

std::unique_ptr<graphite::Recorder> graphite_recorder;

// Dedicated recorder for wrapping imported dmabuf images (compositor thread only).
std::unique_ptr<graphite::Recorder> import_recorder;

struct CommandPool {
  VkCommandPool vk_command_pool = VK_NULL_HANDLE;
  void Create(VkCommandPoolCreateFlags flags, Status& status);
  void Destroy();
} command_pool, upload_command_pool;

struct ImportedBuffer {
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
};

struct PendingUpload {
  std::vector<ImportedBuffer> sources;
  std::vector<sk_sp<SkImage>> images;
  VkCommandBuffer command_buffer = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;
  Fn<void()> on_copy_done;
};

std::vector<PendingUpload> pending_uploads;

static void FinishPendingUpload(PendingUpload& upload) {
  vkDestroyFence(device, upload.fence, nullptr);
  if (upload.command_buffer != VK_NULL_HANDLE) {
    vkFreeCommandBuffers(device, upload_command_pool.vk_command_pool, 1, &upload.command_buffer);
  }
  for (ImportedBuffer& source : upload.sources) {
    vkDestroyBuffer(device, source.buffer, nullptr);
    vkFreeMemory(device, source.memory, nullptr);
  }
  if (upload.on_copy_done) upload.on_copy_done();
  upload = {};
}

void ReleaseFinishedTextureUploads() {
  std::erase_if(pending_uploads, [](PendingUpload& upload) {
    if (vkGetFenceStatus(device, upload.fence) != VK_SUCCESS) return false;
    FinishPendingUpload(upload);
    return true;
  });
}

struct Swapchain {
  void DestroyBuffers();
  void Create(int widthHint, int heightHint, Status& status);
  SkCanvas* AcquireCanvas();
  void Present();
  void WaitAndDestroy();
  operator VkSwapchainKHR() { return swapchain; }

  VkSwapchainKHR swapchain;

  std::vector<VkImage> images;

  struct Canvas {
    sk_sp<SkSurface> sk_surface;
    Semaphore sem_rendered;
  };
  std::vector<Canvas> canvases;

  uint32_t current_image_index = 0;

  // Semaphores that are signaled when a swapchain image is acquired and ready for rendering.
  std::vector<Semaphore> sem_acquired_ring;
  uint32_t sem_acquired_index = 0;

  // Skia milestone 137 includes a change that requires all window surfaces to support
  // VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT.
  // https://source.chromium.org/chromium/_/skia/skia/+/6627deb65939ee886c774d290d91269c6968eaf9
  // This feature is not supported by Windows Intel GPUs. As a workaround, we create a separate
  // target image that Skia can use as a render target and copy the results into the swapchain image
  // at present time.
  //
  // To see if Skia is fixed, configure it with:
  //
  // > bin\gn gen out/Static --args="skia_use_vulkan=true
  //   skia_enable_ganesh=true skia_enable_graphite=true skia_enable_tools=true"
  //
  // then build the viewer:
  //
  // > ninja -C out\Static viewer
  //
  // and run it (vulkan mode):
  //
  // > out\Static\viewer -b vk
  //
  // Finally, switch to the Graphite mode by typing '/' and changing the backend to 'graphite'. The
  // viewer should not crash with:
  //
  // [graphite] ** ERROR ** validate_backend_texture failed: backendTex.info =
  // Vulkan(viewFormat=BGRA8,flags=0x00000000,imageTiling=0,imageUsageFlags=0x00000017,sharingMode=0,aspectMask=1,bpp=4,sampleCount=1,mipmapped=0,protected=0);
  // colorType = 6
  struct OffscreenRenderingState {
    struct Backbuffer {
      graphite::BackendTexture texture = {};
      VkImage vk_image = VK_NULL_HANDLE;
      // For each swapchain image, we pre-record a command buffer that copies this backbuffer into
      // that swapchain image.
      std::vector<VkCommandBuffer> vk_command_buffers = {};
      Semaphore sem_copied = {};

      ~Backbuffer() {
        if (texture.isValid()) {
          graphite_recorder->deleteBackendTexture(texture);
        }
      }
    };
    std::array<Backbuffer, 2> backbuffers;
    int current = 0;
    OffscreenRenderingState() {}
  };
  Optional<OffscreenRenderingState> render_offscreen;
} swapchain;

void Instance::Init(Status& status) {
  if (instance != VK_NULL_HANDLE) {
    Destroy();
  }

  auto system_info = vkb::SystemInfo::get_system_info().value();
  skia_features = {};
  skia_features.init(kMinimumVulkanVersion);
  skia_features.addToInstanceExtensions(system_info.available_extensions.data(),
                                        system_info.available_extensions.size(), extensions);

  vkb::InstanceBuilder builder;
  builder.request_validation_layers(build_variant::NotRelease);
  builder.require_api_version(kMinimumVulkanVersion);
  builder.enable_extensions(extensions);
  auto result = builder.build();
  if (!result) {
    AppendErrorMessage(status) += result.error().message();
    return;
  } else {
    (*(vkb::Instance*)this) = result.value();
  }
  GetInstanceProcAddr = fp_vkGetInstanceProcAddr;
  GetDeviceProcAddr = fp_vkGetDeviceProcAddr;
}
void Instance::Destroy() {
  vkb::destroy_instance(*this);
  debug_messenger = VK_NULL_HANDLE;
  instance = VK_NULL_HANDLE;
}
PFN_vkVoidFunction GetProc(const char* proc_name, VkInstance vk_instance, VkDevice device) {
  if (device != VK_NULL_HANDLE) {
    return GetDeviceProcAddr(device, proc_name);
  }
  return GetInstanceProcAddr(vk_instance, proc_name);
};
void Surface::Init(Status& status) {
  if (surface != VK_NULL_HANDLE) {
    AppendErrorMessage(status) += "vk::Surface already initialized";
    return;
  }

#if defined(_WIN32)

  PFN_vkCreateWin32SurfaceKHR vkCreateWin32SurfaceKHR =
      (PFN_vkCreateWin32SurfaceKHR)instance.GetProc("vkCreateWin32SurfaceKHR");

  auto win32_window = dynamic_cast<Win32Window*>(automat::ui::root_widget->window.get());

  VkWin32SurfaceCreateInfoKHR surfaceCreateInfo = {
      .sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
      .pNext = nullptr,
      .flags = 0,
      .hinstance = win32::GetInstance(),
      .hwnd = win32_window->hwnd};

  VkResult res = vkCreateWin32SurfaceKHR(instance, &surfaceCreateInfo, nullptr, &surface);
  if (VK_SUCCESS != res) {
    AppendErrorMessage(status) += "Failure in vkCreateWin32SurfaceKHR";
    return;
  }

  if (VK_NULL_HANDLE == surface) {
    AppendErrorMessage(status) += "No surface after vkCreateWin32SurfaceKHR";
    return;
  }

#elif defined(__linux__)

  PFN_vkCreateXcbSurfaceKHR vkCreateXcbSurfaceKHR =
      (PFN_vkCreateXcbSurfaceKHR)instance.GetProc("vkCreateXcbSurfaceKHR");

  auto xcb_window =
      dynamic_cast<xcb::XCBWindow*>(automat::ui::root_widget->window.get())->xcb_window;

  VkXcbSurfaceCreateInfoKHR surfaceCreateInfo = {
      .sType = VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR,
      .pNext = nullptr,
      .flags = 0,
      .connection = xcb::connection,
      .window = xcb_window};

  VkResult res = vkCreateXcbSurfaceKHR(instance, &surfaceCreateInfo, nullptr, &surface);
  if (VK_SUCCESS != res) {
    AppendErrorMessage(status) += "Failure in vkCreateXcbSurfaceKHR.";
    return;
  }

  if (VK_NULL_HANDLE == surface) {
    AppendErrorMessage(status) += "No surface after vkCreateXcbSurfaceKHR";
    return;
  }

#endif
}
void Surface::Destroy() {
  vkb::destroy_surface(instance, surface);
  surface = VK_NULL_HANDLE;
}
void PhysicalDevice::Init(Status& status) {
  if (physical_device != VK_NULL_HANDLE) {
    AppendErrorMessage(status) += "vk::PhysicalDevice already initialized";
    return;
  }
  auto result = vkb::PhysicalDeviceSelector(instance)
                    .set_surface(vk::surface)
                    .add_required_extension(VK_KHR_SWAPCHAIN_EXTENSION_NAME)
                    .prefer_gpu_device_type()
                    .select();
  if (!result) {
    AppendErrorMessage(status) += result.error().message();
    return;
  }
  *(vkb::PhysicalDevice*)this = std::move(result.value());
}
void PhysicalDevice::Destroy() { physical_device = VK_NULL_HANDLE; }

void Device::Init(Status& status) {
  uint32_t extension_count = 0;
  vkEnumerateDeviceExtensionProperties(vk::physical_device, nullptr, &extension_count, nullptr);
  std::vector<VkExtensionProperties> device_extensions(extension_count);
  vkEnumerateDeviceExtensionProperties(vk::physical_device, nullptr, &extension_count,
                                       device_extensions.data());
  features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
  features.pNext = nullptr;

  skia_features.addFeaturesToQuery(device_extensions.data(), extension_count, features);

  vkGetPhysicalDeviceFeatures2(vk::physical_device, &features);

  std::vector<const char*> skia_extensions;
  skia_features.addFeaturesToEnable(skia_extensions, features);
  vk::physical_device.enable_extensions_if_present(skia_extensions);
  memory_budget_available =
      vk::physical_device.enable_extension_if_present(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
  external_memory_host_available =
      vk::physical_device.enable_extension_if_present(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
  if (external_memory_host_available) {
    VkPhysicalDeviceExternalMemoryHostPropertiesEXT host_properties = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 properties = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &host_properties};
    vkGetPhysicalDeviceProperties2(vk::physical_device, &properties);
    min_host_pointer_alignment = host_properties.minImportedHostPointerAlignment;
  }
  // All or nothing per call, so each platform's import extensions go separately.
#if defined(_WIN32)
  vk::physical_device.enable_extensions_if_present({
      VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME,
      VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME,
  });
#else
  vk::physical_device.enable_extensions_if_present({
      VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
      VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME,
      VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME,
      VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME,
  });
#endif

  // Workaround for a Skia bug: VulkanPreferredFeatures::addFeaturesToEnable unconditionally
  // chains uninitialized fSamplerYcbcrConversion (happens when fAPIVersion >= 1.2).
  //
  // If you remove this and Automat starts without Vulkan validation errors then it means that
  // it was fixed upstream in Skia and this workaround is no longer needed.
  for (auto* prev = (VkBaseOutStructure*)&features; prev->pNext;) {
    if (prev->pNext->sType == 0) {
      prev->pNext = prev->pNext->pNext;
    } else {
      prev = prev->pNext;
    }
  }

  vkb::DeviceBuilder device_builder(vk::physical_device);

  std::vector<vkb::CustomQueueDescription> queue_descriptions;

  auto queue_families = vk::physical_device.get_queue_families();
  graphics_queue_index = -1;
  present_queue_index = -1;
  int graphics_queue_count = 0;
  for (uint32_t i = 0; i < (uint32_t)queue_families.size(); i++) {
    if (queue_families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
      graphics_queue_index = i;
      // TODO: check for presentation support
      present_queue_index = i;
      graphics_queue_count = queue_families[i].queueCount;
      auto priorities = std::vector<float>(queue_families[i].queueCount, 1.0f);
      if (queue_families[i].queueCount > 1) {
        priorities.back() = 0.0f;
      }
      queue_descriptions.push_back(vkb::CustomQueueDescription(i, priorities));
    }
  }

  device_builder.custom_queue_setup(queue_descriptions);

  // If we set the pNext of the VkDeviceCreateInfo to our
  // VkPhysicalDeviceFeatures2 struct, the device creation will use that
  // instead of the ppEnabledFeatures.
  device_builder.add_pNext(&features);
  auto dev_ret = device_builder.build();
  if (!dev_ret) {
    AppendErrorMessage(status) += dev_ret.error().message();
    return;
  }
  *(vkb::Device*)this = dev_ret.value();

  std::vector<std::string> extensions_str = this->physical_device.get_extensions();
  std::vector<const char*> extensions_cstr;
  for (auto& ext : extensions_str) {
    extensions_cstr.push_back(ext.c_str());
  }

  extensions.init(vk::GetProc, instance, vk::physical_device, instance.extensions.size(),
                  instance.extensions.data(), extensions_cstr.size(), extensions_cstr.data());

  vkGetDeviceQueue = (PFN_vkGetDeviceQueue)GetProc("vkGetDeviceQueue");
  vkGetDeviceQueue(device, graphics_queue_index, 0, &graphics_queue);
  vkGetDeviceQueue(device, graphics_queue_index, graphics_queue_count - 1, &background_queue);
  vkGetDeviceQueue(device, present_queue_index, 0, &present_queue);
}
void Device::Destroy() {
  if (device != VK_NULL_HANDLE) {
    vkDestroyDevice(device, allocation_callbacks);
  }
  device = VK_NULL_HANDLE;
  extensions = {};
  features = {};
}
void InitGrContext() {
  skgpu::VulkanBackendContext foreground_backend = {
      .fInstance = instance,
      .fPhysicalDevice = physical_device,
      .fDevice = device,
      .fQueue = device.graphics_queue,
      .fGraphicsQueueIndex = device.graphics_queue_index,
      .fMaxAPIVersion = kMinimumVulkanVersion,
      .fVkExtensions = &device.extensions,
      .fDeviceFeatures2 = &device.features,
      .fGetProc = GetProc,
  };
  memory_allocator = foreground_backend.fMemoryAllocator =
      skgpu::VulkanMemoryAllocators::Make(foreground_backend, skgpu::ThreadSafe::kYes);

  skgpu::VulkanBackendContext background_backend = {
      .fInstance = instance,
      .fPhysicalDevice = physical_device,
      .fDevice = device,
      .fQueue = device.background_queue,
      .fGraphicsQueueIndex = device.graphics_queue_index,
      .fMaxAPIVersion = kMinimumVulkanVersion,
      .fVkExtensions = &device.extensions,
      .fDeviceFeatures2 = &device.features,
      .fGetProc = GetProc,
      .fMemoryAllocator = foreground_backend.fMemoryAllocator,
  };

  graphite::ContextOptions options{};

  graphite_context = graphite::ContextFactory::MakeVulkan(foreground_backend, options);
  background_context = graphite::ContextFactory::MakeVulkan(background_backend, options);
  graphite_recorder = graphite_context->makeRecorder();
  import_recorder = graphite_context->makeRecorder();
}
static void InitInstanceFunctions() {
#define GET_INSTANCE_PROC(P) vk##P = (PFN_vk##P)instance.GetProc("vk" #P);
  EACH_INSTANCE_PROC(GET_INSTANCE_PROC);
#undef GET_INSTANCE_PROC
}

static void InitDeviceFunctions() {
#define GET_DEVICE_PROC(P) vk##P = (PFN_vk##P)device.GetProc("vk" #P);
  EACH_DEVICE_PROC(GET_DEVICE_PROC);
#undef GET_DEVICE_PROC
}

void CommandPool::Create(VkCommandPoolCreateFlags flags, Status& status) {
  const VkCommandPoolCreateInfo create_info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .pNext = nullptr,
      .flags = flags,
      .queueFamilyIndex = device.graphics_queue_index,
  };
  CHECK_RESULT(vkCreateCommandPool(device, &create_info, nullptr, &vk_command_pool));
}

void CommandPool::Destroy() {
  if (VK_NULL_HANDLE != vk_command_pool) {
    vkDestroyCommandPool(device, vk_command_pool, nullptr);
    vk_command_pool = VK_NULL_HANDLE;
  }
}

void Swapchain::DestroyBuffers() {
  canvases.clear();
  images.clear();
}

Str ToStr(VkResult res) {
  switch (res) {
    case VK_SUCCESS:
      return "VK_SUCCESS";
    case VK_NOT_READY:
      return "VK_NOT_READY";
    case VK_TIMEOUT:
      return "VK_TIMEOUT";
    case VK_EVENT_SET:
      return "VK_EVENT_SET";
    case VK_EVENT_RESET:
      return "VK_EVENT_RESET";
    case VK_INCOMPLETE:
      return "VK_INCOMPLETE";
    case VK_ERROR_OUT_OF_HOST_MEMORY:
      return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY:
      return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case VK_ERROR_INITIALIZATION_FAILED:
      return "VK_ERROR_INITIALIZATION_FAILED";
    case VK_ERROR_DEVICE_LOST:
      return "VK_ERROR_DEVICE_LOST";
    case VK_ERROR_MEMORY_MAP_FAILED:
      return "VK_ERROR_MEMORY_MAP_FAILED";
    case VK_ERROR_LAYER_NOT_PRESENT:
      return "VK_ERROR_LAYER_NOT_PRESENT";
    case VK_ERROR_EXTENSION_NOT_PRESENT:
      return "VK_ERROR_EXTENSION_NOT_PRESENT";
    case VK_ERROR_FEATURE_NOT_PRESENT:
      return "VK_ERROR_FEATURE_NOT_PRESENT";
    case VK_ERROR_INCOMPATIBLE_DRIVER:
      return "VK_ERROR_INCOMPATIBLE_DRIVER";
    case VK_ERROR_TOO_MANY_OBJECTS:
      return "VK_ERROR_TOO_MANY_OBJECTS";
    case VK_ERROR_FORMAT_NOT_SUPPORTED:
      return "VK_ERROR_FORMAT_NOT_SUPPORTED";
    case VK_ERROR_FRAGMENTED_POOL:
      return "VK_ERROR_FRAGMENTED_POOL";
    case VK_ERROR_UNKNOWN:
      return "VK_ERROR_UNKNOWN";
    case VK_ERROR_OUT_OF_POOL_MEMORY:
      return "VK_ERROR_OUT_OF_POOL_MEMORY";
    case VK_ERROR_INVALID_EXTERNAL_HANDLE:
      return "VK_ERROR_INVALID_EXTERNAL_HANDLE";
    case VK_ERROR_FRAGMENTATION:
      return "VK_ERROR_FRAGMENTATION";
    case VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS:
      return "VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS";
    case VK_PIPELINE_COMPILE_REQUIRED:
      return "VK_PIPELINE_COMPILE_REQUIRED";
    case VK_ERROR_NOT_PERMITTED:
      return "VK_ERROR_NOT_PERMITTED";
    case VK_ERROR_SURFACE_LOST_KHR:
      return "VK_ERROR_SURFACE_LOST_KHR";
    case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR:
      return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
    case VK_SUBOPTIMAL_KHR:
      return "VK_SUBOPTIMAL_KHR";
    case VK_ERROR_OUT_OF_DATE_KHR:
      return "VK_ERROR_OUT_OF_DATE_KHR";
    case VK_ERROR_INCOMPATIBLE_DISPLAY_KHR:
      return "VK_ERROR_INCOMPATIBLE_DISPLAY_KHR";
    case VK_ERROR_VALIDATION_FAILED_EXT:
      return "VK_ERROR_VALIDATION_FAILED_EXT";
    case VK_ERROR_INVALID_SHADER_NV:
      return "VK_ERROR_INVALID_SHADER_NV";
    case VK_ERROR_IMAGE_USAGE_NOT_SUPPORTED_KHR:
      return "VK_ERROR_IMAGE_USAGE_NOT_SUPPORTED_KHR";
    case VK_ERROR_VIDEO_PICTURE_LAYOUT_NOT_SUPPORTED_KHR:
      return "VK_ERROR_VIDEO_PICTURE_LAYOUT_NOT_SUPPORTED_KHR";
    case VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR:
      return "VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR";
    case VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR:
      return "VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR";
    case VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR:
      return "VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR";
    case VK_ERROR_VIDEO_STD_VERSION_NOT_SUPPORTED_KHR:
      return "VK_ERROR_VIDEO_STD_VERSION_NOT_SUPPORTED_KHR";
    case VK_ERROR_INVALID_DRM_FORMAT_MODIFIER_PLANE_LAYOUT_EXT:
      return "VK_ERROR_INVALID_DRM_FORMAT_MODIFIER_PLANE_LAYOUT_EXT";
    case VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT:
      return "VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT";
    case VK_THREAD_IDLE_KHR:
      return "VK_THREAD_IDLE_KHR";
    case VK_THREAD_DONE_KHR:
      return "VK_THREAD_DONE_KHR";
    case VK_OPERATION_DEFERRED_KHR:
      return "VK_OPERATION_DEFERRED_KHR";
    case VK_OPERATION_NOT_DEFERRED_KHR:
      return "VK_OPERATION_NOT_DEFERRED_KHR";
    case VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR:
      return "VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR";
    case VK_ERROR_COMPRESSION_EXHAUSTED_EXT:
      return "VK_ERROR_COMPRESSION_EXHAUSTED_EXT";
    case VK_INCOMPATIBLE_SHADER_BINARY_EXT:
      return "VK_INCOMPATIBLE_SHADER_BINARY_EXT";
    case VK_PIPELINE_BINARY_MISSING_KHR:
      return "VK_PIPELINE_BINARY_MISSING_KHR";
    case VK_ERROR_NOT_ENOUGH_SPACE_KHR:
      return "VK_ERROR_NOT_ENOUGH_SPACE_KHR";
    default:
      return "Unknown error";
  }
}

struct StageAccess {
  VkPipelineStageFlags2 stage;
  VkAccessFlags2 access;

  StageAccess(VkImageLayout layout) {
    switch (layout) {
      case VK_IMAGE_LAYOUT_UNDEFINED:
        stage = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
        access = VK_ACCESS_2_NONE;
        break;
      case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        stage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        access = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        break;
      case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
        stage = VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT |
                VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT;
        access = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                 VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        break;
      case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
        stage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                VK_PIPELINE_STAGE_2_PRE_RASTERIZATION_SHADERS_BIT;
        access = VK_ACCESS_2_SHADER_READ_BIT;
        break;
      case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
        stage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        access = VK_ACCESS_2_TRANSFER_READ_BIT;
        break;
      case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
        stage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        access = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        break;
      case VK_IMAGE_LAYOUT_GENERAL:
        stage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        access = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT |
                 VK_ACCESS_2_TRANSFER_WRITE_BIT;
        break;
      case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
        stage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT |
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        access = VK_ACCESS_2_NONE | VK_ACCESS_2_SHADER_WRITE_BIT;
        break;
      default:
        ERROR_ONCE << "Unsupported image layout transition: " << layout;
        stage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        access = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        break;
    }
  }
};

static void ImageMemBarrier(VkCommandBuffer cmd_buffer, VkImage image, VkFormat format,
                            VkImageLayout old_layout, VkImageLayout new_layout) {
  StageAccess src = StageAccess(old_layout);
  StageAccess dst = StageAccess(new_layout);

  const VkImageMemoryBarrier2 barrier = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
      .srcStageMask = src.stage,
      .srcAccessMask = src.access,
      .dstStageMask = dst.stage,
      .dstAccessMask = dst.access,
      .oldLayout = old_layout,
      .newLayout = new_layout,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = image,
      .subresourceRange =
          {
              .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
              .baseMipLevel = 0,
              .levelCount = 1,
              .baseArrayLayer = 0,
              .layerCount = 1,
          },
  };

  const VkDependencyInfo depInfo{
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .imageMemoryBarrierCount = 1,
      .pImageMemoryBarriers = &barrier,
  };

  vkCmdPipelineBarrier2(cmd_buffer, &depInfo);
}

void Swapchain::Create(int widthHint, int heightHint, Status& status) {
  // check for capabilities
  VkSurfaceCapabilitiesKHR caps;
  CHECK_RESULT(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_device, surface, &caps));

  uint32_t surfaceFormatCount;
  CHECK_RESULT(
      vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device, surface, &surfaceFormatCount, nullptr));

  VkSurfaceFormatKHR surfaceFormats[surfaceFormatCount];
  CHECK_RESULT(vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device, surface, &surfaceFormatCount,
                                                    surfaceFormats));

  uint32_t presentModeCount;
  CHECK_RESULT(vkGetPhysicalDeviceSurfacePresentModesKHR(physical_device, surface,
                                                         &presentModeCount, nullptr));

  VkPresentModeKHR presentModes[presentModeCount];
  CHECK_RESULT(vkGetPhysicalDeviceSurfacePresentModesKHR(physical_device, surface,
                                                         &presentModeCount, presentModes));

  VkExtent2D extent = caps.currentExtent;
  // use the hints
  if (extent.width == (uint32_t)-1) {
    extent.width = widthHint;
    extent.height = heightHint;
  }

  // clamp width; to protect us from broken hints
  if (extent.width < caps.minImageExtent.width) {
    extent.width = caps.minImageExtent.width;
  } else if (extent.width > caps.maxImageExtent.width) {
    extent.width = caps.maxImageExtent.width;
  }
  // clamp height
  if (extent.height < caps.minImageExtent.height) {
    extent.height = caps.minImageExtent.height;
  } else if (extent.height > caps.maxImageExtent.height) {
    extent.height = caps.maxImageExtent.height;
  }

  uint32_t image_count = caps.minImageCount;
  if (caps.maxImageCount > 0 && image_count > caps.maxImageCount) {
    // Application must settle for fewer images than desired:
    image_count = caps.maxImageCount;
  }

  VkImageUsageFlags usageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  SkASSERT((caps.supportedUsageFlags & usageFlags) == usageFlags);
  if (caps.supportedUsageFlags & VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT) {
    usageFlags |= VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
  }
  if (caps.supportedUsageFlags & VK_IMAGE_USAGE_SAMPLED_BIT) {
    usageFlags |= VK_IMAGE_USAGE_SAMPLED_BIT;
  }
  SkASSERT(caps.supportedTransforms & caps.currentTransform);

  VkCompositeAlphaFlagBitsKHR composite_alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  SkAlphaType alpha_type = kUnknown_SkAlphaType;
  {  // Decide how our window will be composited with others
    if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) {
      composite_alpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
      alpha_type = kPremul_SkAlphaType;
    } else if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR) {
      composite_alpha = VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR;
      alpha_type = kUnpremul_SkAlphaType;
    } else if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) {
      composite_alpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
      alpha_type = kUnpremul_SkAlphaType;  // typically this should be the case
    } else if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) {
      composite_alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
      alpha_type = kOpaque_SkAlphaType;
    } else {
      ERROR_ONCE << "Window surface does not define any valid supportedCompositeAlpha value";
    }
  }

  int sample_count = std::max(1, cfg_MSAASampleCount);

  // Pick our surface format.
  VkFormat surfaceFormat = VK_FORMAT_UNDEFINED;
  VkColorSpaceKHR colorSpace = VK_COLORSPACE_SRGB_NONLINEAR_KHR;
  for (uint32_t i = 0; i < surfaceFormatCount; ++i) {
    VkFormat format = surfaceFormats[i].format;
    if (format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_R8G8B8A8_UNORM) {
      surfaceFormat = format;
      colorSpace = surfaceFormats[i].colorSpace;
      break;
    }
  }
  // Fall back to the first advertised format if no preferred UNORM one exists.
  if (VK_FORMAT_UNDEFINED == surfaceFormat && surfaceFormatCount > 0) {
    surfaceFormat = surfaceFormats[0].format;
    colorSpace = surfaceFormats[0].colorSpace;
  }

  if (VK_FORMAT_UNDEFINED == surfaceFormat) {
    AppendErrorMessage(status) += "No supported surface format found";
    return;
  }

  SkColorType colorType;
  switch (surfaceFormat) {
    case VK_FORMAT_R8G8B8A8_UNORM:  // fall through
    case VK_FORMAT_R8G8B8A8_SRGB:
      colorType = kRGBA_8888_SkColorType;
      break;
    case VK_FORMAT_B8G8R8A8_UNORM:  // fall through
    case VK_FORMAT_B8G8R8A8_SRGB:
      colorType = kBGRA_8888_SkColorType;
      break;
    default:
      AppendErrorMessage(status) += "Unsupported surface format";
      return;
  }

  // If mailbox mode is available, use it, as it is the lowest-latency non-
  // tearing mode. If not, fall back to FIFO which is always available.
  VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
  bool hasImmediate = false;
  for (uint32_t i = 0; i < presentModeCount; ++i) {
    // use mailbox
    if (VK_PRESENT_MODE_MAILBOX_KHR == presentModes[i]) {
      mode = VK_PRESENT_MODE_MAILBOX_KHR;
    }
    if (VK_PRESENT_MODE_IMMEDIATE_KHR == presentModes[i]) {
      hasImmediate = true;
    }
  }
  if (cfg_DisableVsync && hasImmediate) {
    mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
  }

  VkSwapchainCreateInfoKHR swapchainCreateInfo;
  memset(&swapchainCreateInfo, 0, sizeof(VkSwapchainCreateInfoKHR));
  swapchainCreateInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
  swapchainCreateInfo.surface = surface;
  swapchainCreateInfo.minImageCount = image_count;
  swapchainCreateInfo.imageFormat = surfaceFormat;
  swapchainCreateInfo.imageColorSpace = colorSpace;
  swapchainCreateInfo.imageExtent = extent;
  swapchainCreateInfo.imageArrayLayers = 1;
  swapchainCreateInfo.imageUsage = usageFlags;

  uint32_t queueFamilies[] = {device.graphics_queue_index, device.present_queue_index};
  if (device.graphics_queue_index != device.present_queue_index) {
    swapchainCreateInfo.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
    swapchainCreateInfo.queueFamilyIndexCount = 2;
    swapchainCreateInfo.pQueueFamilyIndices = queueFamilies;
  } else {
    swapchainCreateInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    swapchainCreateInfo.queueFamilyIndexCount = 0;
    swapchainCreateInfo.pQueueFamilyIndices = nullptr;
  }

  swapchainCreateInfo.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  swapchainCreateInfo.compositeAlpha = composite_alpha;
  swapchainCreateInfo.presentMode = mode;
  swapchainCreateInfo.clipped = true;
  swapchainCreateInfo.oldSwapchain = swapchain;
  CHECK_RESULT(vkCreateSwapchainKHR(device, &swapchainCreateInfo, nullptr, &swapchain));

  // destroy the old swapchain
  if (swapchainCreateInfo.oldSwapchain != VK_NULL_HANDLE) {
    vkDeviceWaitIdle(device);
    DestroyBuffers();
    vkDestroySwapchainKHR(device, swapchainCreateInfo.oldSwapchain, nullptr);
    swapchainCreateInfo.oldSwapchain = VK_NULL_HANDLE;
  }

  sem_acquired_ring.clear();
  sem_acquired_ring.resize(image_count + 1);
  for (auto& sem : sem_acquired_ring) {
    sem.Create(status);
    if (!OK(status)) {
      return;
    }
  }
  sem_acquired_index = 0;

  images.resize(image_count);
  vkGetSwapchainImagesKHR(device, swapchain, &image_count, images.data());

  static SkSurfaceProps surface_props(0, kRGB_H_SkPixelGeometry);
  static sk_sp<SkColorSpace> color_space = SkColorSpace::MakeSRGB();

  SkISize dimensions = {(int)extent.width, (int)extent.height};
  auto texture_info = graphite::VulkanTextureInfo(
      static_cast<VkSampleCountFlagBits>(sample_count), skgpu::Mipmapped::kNo, 0, surfaceFormat,
      VK_IMAGE_TILING_OPTIMAL, usageFlags, swapchainCreateInfo.imageSharingMode,
      VK_IMAGE_ASPECT_COLOR_BIT, skgpu::VulkanYcbcrConversionInfo());

  std::vector<graphite::BackendTexture> canvas_textures;

  if (texture_info.fImageUsageFlags & VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT) {
    render_offscreen.reset();
    for (VkImage image : images) {
      auto backend_texture = graphite::BackendTextures::MakeVulkan(
          dimensions, texture_info, VK_IMAGE_LAYOUT_UNDEFINED, device.graphics_queue_index, image,
          skgpu::VulkanAlloc());
      if (!backend_texture.isValid()) {
        AppendErrorMessage(status) += "Failed wrapping swapchain image as graphite::BackendTexture";
        return;
      }
      canvas_textures.push_back(std::move(backend_texture));
    }
  } else {
    render_offscreen.emplace();
    auto surface = SkSurfaces::RenderTarget(
        graphite_recorder.get(), SkImageInfo::Make(dimensions, colorType, alpha_type, color_space));
    texture_info.fImageUsageFlags |= VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;

    const VkCommandBufferAllocateInfo command_buffer_allocate_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .pNext = nullptr,
        .commandPool = command_pool.vk_command_pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = image_count,
    };

    auto texture_info2 = graphite::TextureInfos::MakeVulkan(texture_info);

    for (int i = 0; i < std::size(render_offscreen->backbuffers); ++i) {
      auto& backbuffer = render_offscreen->backbuffers[i];
      backbuffer.texture = graphite_recorder->createBackendTexture(dimensions, texture_info2);
      if (!backbuffer.texture.isValid()) {
        AppendErrorMessage(status) += "Failed creating backend texture for offscreen rendering";
        return;
      }
      backbuffer.vk_image = graphite::BackendTextures::GetVkImage(backbuffer.texture);

      backbuffer.vk_command_buffers.resize(image_count);

      CHECK_RESULT(vkAllocateCommandBuffers(device, &command_buffer_allocate_info,
                                            backbuffer.vk_command_buffers.data()));

      backbuffer.sem_copied.Create(status);
      if (!OK(status)) {
        AppendErrorMessage(status) += "Failed to create semaphore for offscreen rendering";
        return;
      }

      const VkImageCopy image_copy = {
          .srcSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                             .mipLevel = 0,
                             .baseArrayLayer = 0,
                             .layerCount = 1},
          .srcOffset = {0, 0, 0},
          .dstSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                             .mipLevel = 0,
                             .baseArrayLayer = 0,
                             .layerCount = 1},
          .dstOffset = {0, 0, 0},
          .extent = {.width = extent.width, .height = extent.height, .depth = 1}};

      for (int j = 0; j < image_count; ++j) {
        const static VkCommandBufferBeginInfo kCommandBufferBeginInfo = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .pNext = nullptr,
            .flags = 0,
            .pInheritanceInfo = nullptr};
        auto& cmd_buffer = backbuffer.vk_command_buffers[j];
        CHECK_RESULT(vkBeginCommandBuffer(cmd_buffer, &kCommandBufferBeginInfo));

        ImageMemBarrier(cmd_buffer, images[j], surfaceFormat, VK_IMAGE_LAYOUT_UNDEFINED,
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

        vkCmdCopyImage(cmd_buffer, backbuffer.vk_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       images[j], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &image_copy);

        ImageMemBarrier(cmd_buffer, images[j], surfaceFormat, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);

        CHECK_RESULT(vkEndCommandBuffer(cmd_buffer));
      }
      canvas_textures.push_back(backbuffer.texture);
    }
    render_offscreen->current = 0;
  }

  for (auto& backend_texture : canvas_textures) {
    auto sk_surface = SkSurfaces::WrapBackendTexture(graphite_recorder.get(), backend_texture,
                                                     colorType, color_space, &surface_props,
                                                     nullptr, nullptr, "backend_texture");
    if (!sk_surface) {
      AppendErrorMessage(status) += "SkSurfaces::WrapBackendTexture failed";
      return;
    }
    canvases.push_back({.sk_surface = std::move(sk_surface), .sem_rendered = Semaphore(status)});
  }

  if (!OK(status)) {
    vkDeviceWaitIdle(device);
    DestroyBuffers();
    vkDestroySwapchainKHR(device, swapchain, nullptr);
    swapchain = VK_NULL_HANDLE;
    return;
  }
}

SkCanvas* Swapchain::AcquireCanvas() {
  sem_acquired_index = (sem_acquired_index + 1) % sem_acquired_ring.size();
  Semaphore& sem_acquired = sem_acquired_ring[sem_acquired_index];

  VkResult res = vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, sem_acquired, VK_NULL_HANDLE,
                                       &current_image_index);
  if (VK_ERROR_SURFACE_LOST_KHR == res) {
    // need to figure out how to create a new vkSurface without the
    // platformData* maybe use attach somehow? but need a Window
    return nullptr;
  }
  if (VK_ERROR_OUT_OF_DATE_KHR == res) {
    // tear swapchain down and try again
    Status status;
    Create(-1, -1, status);
    if (!OK(status)) {
      return nullptr;
    }

    res =
        vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, sem_acquired_ring[sem_acquired_index],
                              VK_NULL_HANDLE, &current_image_index);

    if (VK_SUCCESS != res) {
      return nullptr;
    }
  }

  int current_backbuffer_index = render_offscreen ? render_offscreen->current : current_image_index;

  return canvases[current_backbuffer_index].sk_surface->getCanvas();
}

void Swapchain::Present() {
  const int current_backbuffer_index =
      render_offscreen ? render_offscreen->current : current_image_index;
  auto& backbuffer = canvases[current_backbuffer_index];
  Semaphore& sem_acquired = sem_acquired_ring[sem_acquired_index];

  graphite::BackendSemaphore sk_sem_acquired = sem_acquired;
  graphite::BackendSemaphore sk_sem_rendered = backbuffer.sem_rendered;
  VkSemaphore* present_semaphore = &backbuffer.sem_rendered.vk_semaphore;

  if (auto recording = graphite_recorder->snap()) {
    graphite::InsertRecordingInfo insert_recording_info;
    insert_recording_info.fRecording = recording.get();

    skgpu::MutableTextureState target_texture_state;
    if (render_offscreen) {
      insert_recording_info.fWaitSemaphores = nullptr;
      insert_recording_info.fNumWaitSemaphores = 0;
      target_texture_state = skgpu::MutableTextureStates::MakeVulkan(
          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, device.graphics_queue_index);
    } else {
      insert_recording_info.fWaitSemaphores = &sk_sem_acquired;
      insert_recording_info.fNumWaitSemaphores = 1;
      target_texture_state = skgpu::MutableTextureStates::MakeVulkan(
          VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, device.present_queue_index);
    }
    insert_recording_info.fSignalSemaphores = &sk_sem_rendered;
    insert_recording_info.fNumSignalSemaphores = 1;
    insert_recording_info.fTargetTextureState = &target_texture_state;
    insert_recording_info.fTargetSurface = backbuffer.sk_surface.get();

    insert_recording_info.fFinishedContext = nullptr;
    insert_recording_info.fFinishedProc = nullptr;

    graphite_context->insertRecording(insert_recording_info);
    graphite_context->submit();
  }

  if (render_offscreen) {
    const VkSemaphoreSubmitInfo wait_semaphores[2] = {
        VkSemaphoreSubmitInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                              .semaphore = sem_acquired},
        VkSemaphoreSubmitInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                              .semaphore = backbuffer.sem_rendered},
    };
    auto& backbuffer = render_offscreen->backbuffers[render_offscreen->current];
    const VkCommandBufferSubmitInfo command_buffer_submit_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
        .commandBuffer = backbuffer.vk_command_buffers[current_image_index],
    };
    const VkSemaphoreSubmitInfo signal_semaphore_submit_info = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = backbuffer.sem_copied,
    };
    const VkSubmitInfo2 submit_info = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                                       .pNext = nullptr,
                                       .flags = 0,
                                       .waitSemaphoreInfoCount = 2,
                                       .pWaitSemaphoreInfos = wait_semaphores,
                                       .commandBufferInfoCount = 1,
                                       .pCommandBufferInfos = &command_buffer_submit_info,
                                       .signalSemaphoreInfoCount = 1,
                                       .pSignalSemaphoreInfos = &signal_semaphore_submit_info};

    vkQueueSubmit2(device.graphics_queue, 1, &submit_info, VK_NULL_HANDLE);
    present_semaphore = &backbuffer.sem_copied.vk_semaphore;
  }

  const VkPresentInfoKHR presentInfo = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                                        nullptr,
                                        1,
                                        present_semaphore,
                                        1,
                                        &swapchain,
                                        &current_image_index,
                                        nullptr};

  vkQueuePresentKHR(device.present_queue, &presentInfo);

  if (render_offscreen) {
    ++render_offscreen->current;
    if (render_offscreen->current >= canvases.size()) {
      render_offscreen->current = 0;
    }
  }
}
void Swapchain::WaitAndDestroy() {
  if (VK_NULL_HANDLE != swapchain) {
    vkQueueWaitIdle(device.present_queue);
    vkDeviceWaitIdle(device);
    DestroyBuffers();
    sem_acquired_ring.clear();
    render_offscreen.reset();

    vkDestroySwapchainKHR(device, swapchain, nullptr);
    swapchain = VK_NULL_HANDLE;
  }
}

constexpr int kMaxTrackedHeaps = 4;

constexpr const char* kHeapUsageDevicePlotNames[kMaxTrackedHeaps] = {
    "GPU Heap 0 usage (device)",
    "GPU Heap 1 usage (device)",
    "GPU Heap 2 usage (device)",
    "GPU Heap 3 usage (device)",
};
constexpr const char* kHeapUsageHostPlotNames[kMaxTrackedHeaps] = {
    "GPU Heap 0 usage (host)",
    "GPU Heap 1 usage (host)",
    "GPU Heap 2 usage (host)",
    "GPU Heap 3 usage (host)",
};
constexpr const char* kHeapBudgetPlotNames[kMaxTrackedHeaps] = {
    "GPU Heap 0 budget",
    "GPU Heap 1 budget",
    "GPU Heap 2 budget",
    "GPU Heap 3 budget",
};

static void ConfigureGpuMemoryPlots() {
  TracyPlotConfig("VMA allocated", tracy::PlotFormatType::Memory, false, true, 0);
  TracyPlotConfig("VMA used", tracy::PlotFormatType::Memory, false, true, 0);
  for (int i = 0; i < kMaxTrackedHeaps; ++i) {
    TracyPlotConfig(kHeapUsageDevicePlotNames[i], tracy::PlotFormatType::Memory, false, true, 0);
    TracyPlotConfig(kHeapUsageHostPlotNames[i], tracy::PlotFormatType::Memory, false, true, 0);
    TracyPlotConfig(kHeapBudgetPlotNames[i], tracy::PlotFormatType::Memory, true, false, 0);
  }
}

void ReportMemoryStats() {
  ZoneScoped;

  if (vk::memory_allocator) {
    auto [allocated, used] = vk::memory_allocator->totalAllocatedAndUsedMemory();
    TracyPlot("VMA allocated", (int64_t)allocated);
    if constexpr (kDebugVulkanMemory) {
      TracyPlot("VMA used", (int64_t)used);
    }
  }

  if constexpr (!kDebugVulkanMemory) {
    return;
  }

  if (physical_device == VK_NULL_HANDLE) {
    return;
  }

  VkPhysicalDeviceMemoryBudgetPropertiesEXT budget_props = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT,
  };
  VkPhysicalDeviceMemoryProperties2 props = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2,
      .pNext = memory_budget_available ? &budget_props : nullptr,
  };
  vkGetPhysicalDeviceMemoryProperties2(physical_device, &props);

  uint32_t heap_count = props.memoryProperties.memoryHeapCount;
  for (uint32_t i = 0; i < heap_count; ++i) {
    auto& names =
        (props.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0
            ? kHeapUsageDevicePlotNames
            : kHeapUsageHostPlotNames;
    if (memory_budget_available) {
      TracyPlot(names[i], (int64_t)budget_props.heapUsage[i]);
      TracyPlot(kHeapBudgetPlotNames[i], (int64_t)budget_props.heapBudget[i]);
    }
  }
}

bool initialized = false;
void Init(Status& status) {
  initialized = true;
  instance.Init(status);
  if (!OK(status)) {
    AppendErrorMessage(status) += "Failed to create Vulkan instance";
    return;
  }

  InitInstanceFunctions();

  surface.Init(status);
  if (!OK(status)) {
    AppendErrorMessage(status) += "Failed to create Vulkan surface";
    return;
  }

  physical_device.Init(status);
  if (!OK(status)) {
    AppendErrorMessage(status) += "Failed to create Vulkan physical device";
    return;
  }

  device.Init(status);
  if (!OK(status)) {
    AppendErrorMessage(status) += "Failed to create Vulkan device";
    return;
  }

  InitDeviceFunctions();
  InitGrContext();

  command_pool.Create(0, status);
  if (!OK(status)) {
    AppendErrorMessage(status) += "Failed to create Vulkan command pool";
    return;
  }

  upload_command_pool.Create(
      VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
      status);
  if (!OK(status)) {
    AppendErrorMessage(status) += "Failed to create Vulkan upload command pool";
    return;
  }

  swapchain.Create(-1, -1, status);
  if (!OK(status)) {
    AppendErrorMessage(status) += "Failed to create Vulkan swapchain";
    return;
  }

  ConfigureGpuMemoryPlots();
}

void Destroy() {
  if (VK_NULL_HANDLE != device) {
    swapchain.WaitAndDestroy();
    surface.Destroy();
    command_pool.Destroy();
    WaitForTextureUploads();
    upload_command_pool.Destroy();
  }

  memory_allocator.reset();
  graphite_recorder.reset();
  import_recorder.reset();
  graphite_context.reset();
  background_context.reset();

  device.Destroy();
  physical_device.Destroy();
  instance.Destroy();

  initialized = false;
}

void Resize(int width_hint, int height_hint, Status& status) {
  if (!initialized) {
    AppendErrorMessage(status) += "vk::Resize called before initialization";
    return;
  }
  swapchain.Create(width_hint, height_hint, status);
  if (!OK(status)) {
    AppendErrorMessage(status) += "Couldn't create swapchain";
    return;
  }
}

SkCanvas* AcquireCanvas() { return swapchain.AcquireCanvas(); }

void Present() { swapchain.Present(); }

namespace {
// Keeps an imported VkImage + VkDeviceMemory alive for the wrapped SkImage's
// lifetime; Skia's release proc frees them once the GPU is done sampling.
struct ImportedTexture {
  VkImage image;
  VkDeviceMemory memory;
};
void ReleaseImportedTexture(void* context) {
  auto* t = static_cast<ImportedTexture*>(context);
  vkDestroyImage(device, t->image, nullptr);
  vkFreeMemory(device, t->memory, nullptr);
  delete t;
}
struct UploadedTexture {
  VkImage image;
  skgpu::VulkanBackendMemory memory;
  sk_sp<skgpu::VulkanMemoryAllocator> allocator;
};
void ReleaseUploadedTexture(void* context) {
  auto* texture = static_cast<UploadedTexture*>(context);
  vkDestroyImage(device, texture->image, nullptr);
  texture->allocator->freeMemory(texture->memory);
  delete texture;
}
struct DeviceImage {
  VkImage image = VK_NULL_HANDLE;
  uint32_t mip_levels = 1;
};
}  // namespace

#if defined(__linux__)
static bool RangeWritable(uintptr_t start, VkDeviceSize size) {
  constexpr uint64_t kProcmapVmaWritable = 0x02;
  struct ProcmapQuery {
    uint64_t size, query_flags, query_addr, vma_start, vma_end, vma_flags, vma_page_size,
        vma_offset, inode;
    uint32_t dev_major, dev_minor, vma_name_size, build_id_size;
    uint64_t vma_name_addr, build_id_addr;
  };
  constexpr unsigned long kProcmapQuery = 3ul << 30 | sizeof(ProcmapQuery) << 16 | 'f' << 8 | 17;
  static int maps_fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
  if (maps_fd < 0 || size == 0 || start + size < start) return false;
  uint64_t addr = start;
  uint64_t end = start + size;
  while (addr < end) {
    ProcmapQuery q = {.size = sizeof(q), .query_addr = addr};
    if (ioctl(maps_fd, kProcmapQuery, &q) != 0) return false;
    if ((q.vma_flags & kProcmapVmaWritable) == 0 || q.vma_end <= addr) return false;
    addr = q.vma_end;
  }
  return true;
}
#endif

static bool ImportMemoryRange(uintptr_t start, VkDeviceSize size, ImportedBuffer& out) {
#if defined(__linux__)
  if (!RangeWritable(start, size)) return false;
#endif
  VkMemoryHostPointerPropertiesEXT host_properties = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
  if (vkGetMemoryHostPointerPropertiesEXT(device,
                                          VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                                          (void*)start, &host_properties) != VK_SUCCESS) {
    return false;
  }
  VkExternalMemoryBufferCreateInfo external_info = {
      .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
      .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
  };
  VkBufferCreateInfo buffer_info = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .pNext = &external_info,
      .size = size,
      .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
  };
  if (vkCreateBuffer(device, &buffer_info, nullptr, &out.buffer) != VK_SUCCESS) return false;
  VkMemoryRequirements requirements;
  vkGetBufferMemoryRequirements(device, out.buffer, &requirements);
  uint32_t type_bits = requirements.memoryTypeBits & host_properties.memoryTypeBits;
  if (requirements.size > size || type_bits == 0) return false;
  VkImportMemoryHostPointerInfoEXT import_info = {
      .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
      .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
      .pHostPointer = (void*)start,
  };
  VkMemoryAllocateInfo allocate_info = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .pNext = &import_info,
      .allocationSize = size,
      .memoryTypeIndex = (uint32_t)__builtin_ctz(type_bits),
  };
  return vkAllocateMemory(device, &allocate_info, nullptr, &out.memory) == VK_SUCCESS &&
         vkBindBufferMemory(device, out.buffer, out.memory, 0) == VK_SUCCESS;
}

static sk_sp<SkImage> CreateAndWrapImage(graphite::Recorder* recorder, const TextureUpload& upload,
                                         DeviceImage& out) {
  VkFormat format;
  switch (upload.color_type) {
    case kR8_unorm_SkColorType:
      format = VK_FORMAT_R8_UNORM;
      break;
    case kR8G8_unorm_SkColorType:
      format = VK_FORMAT_R8G8_UNORM;
      break;
    case kR16_unorm_SkColorType:
      format = VK_FORMAT_R16_UNORM;
      break;
    case kRGB_888x_SkColorType:
    case kRGBA_8888_SkColorType:
      format = VK_FORMAT_R8G8B8A8_UNORM;
      break;
    case kBGRA_8888_SkColorType:
      format = VK_FORMAT_B8G8R8A8_UNORM;
      break;
    case kRGBA_F16_SkColorType:
      format = VK_FORMAT_R16G16B16A16_SFLOAT;
      break;
    default:
      return nullptr;
  }
  bool mipmapped = false;
  if (upload.mipmapped) {
    constexpr VkFormatFeatureFlags kMipmapFeatures =
        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    VkFormatProperties format_properties;
    vkGetPhysicalDeviceFormatProperties(physical_device, format, &format_properties);
    mipmapped = (format_properties.optimalTilingFeatures & kMipmapFeatures) == kMipmapFeatures;
  }
  const uint32_t mip_levels =
      mipmapped ? std::bit_width((unsigned)std::max(upload.width, upload.height)) : 1;
  const VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                  (mipmapped ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0);
  VkImageCreateInfo image_info = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = format,
      .extent = {(uint32_t)upload.width, (uint32_t)upload.height, 1},
      .mipLevels = mip_levels,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
  };
  VkImage vk_image = VK_NULL_HANDLE;
  if (vkCreateImage(device, &image_info, nullptr, &vk_image) != VK_SUCCESS) return nullptr;
  skgpu::VulkanBackendMemory memory = 0;
  if (memory_allocator->allocateImageMemory(
          vk_image, skgpu::VulkanMemoryAllocator::kNone_AllocationPropertyFlag, &memory) !=
      VK_SUCCESS) {
    vkDestroyImage(device, vk_image, nullptr);
    return nullptr;
  }
  auto* texture = new UploadedTexture{vk_image, memory, memory_allocator};
  if (memory_allocator->bindImageMemory(vk_image, memory) != VK_SUCCESS) {
    ReleaseUploadedTexture(texture);
    return nullptr;
  }
  skgpu::VulkanAlloc alloc;
  memory_allocator->getAllocInfo(memory, &alloc);
  graphite::VulkanTextureInfo texture_info(
      VK_SAMPLE_COUNT_1_BIT, mipmapped ? skgpu::Mipmapped::kYes : skgpu::Mipmapped::kNo, 0, format,
      VK_IMAGE_TILING_OPTIMAL, usage, VK_SHARING_MODE_EXCLUSIVE, VK_IMAGE_ASPECT_COLOR_BIT,
      skgpu::VulkanYcbcrConversionInfo());
  auto backend_texture = graphite::BackendTextures::MakeVulkan(
      {upload.width, upload.height}, texture_info, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      device.graphics_queue_index, vk_image, alloc);
  sk_sp<SkImage> image = SkImages::WrapTexture(
      recorder, backend_texture, upload.color_type, upload.alpha_type, nullptr,
      skgpu::Origin::kTopLeft,
      mipmapped ? SkImages::GenerateMipmapsFromBase::kYes : SkImages::GenerateMipmapsFromBase::kNo,
      ReleaseUploadedTexture, texture);
  if (image) out = {.image = vk_image, .mip_levels = mip_levels};
  return image;
}

bool UploadTexturesDirect(graphite::Recorder* recorder, Span<const char> bytes,
                          Span<const TextureUpload> uploads, Span<sk_sp<SkImage>> out_images,
                          Fn<void()> on_copy_done) {
  if (!initialized || device == VK_NULL_HANDLE || recorder == nullptr) {
    if (on_copy_done) on_copy_done();
    return false;
  }
  assert(out_images.size() == uploads.size());

  ReleaseFinishedTextureUploads();

  PendingUpload pending = {.on_copy_done = std::move(on_copy_done)};
  auto Abandon = [&] {
    FinishPendingUpload(pending);
    return false;
  };

  struct Copy {
    int upload = 0;
    const TextureUpload::Region* region = nullptr;
    int range = 0;
    VkBufferImageCopy buffer_image_copy = {};
  };
  std::vector<Copy> copies;
  for (int i = 0; i < (int)uploads.size(); ++i) {
    const TextureUpload& upload = uploads[i];
    for (const TextureUpload::Region& region : upload.regions) {
      assert(upload.width > 0 && upload.width <= recorder->maxTextureSize());
      assert(upload.height > 0 && upload.height <= recorder->maxTextureSize());
      assert(region.extent_w > 0 && region.extent_h > 0 && region.row_length >= region.extent_w);
      assert(uint64_t(region.dst_x) + region.extent_w <= uint64_t(upload.width));
      assert(uint64_t(region.dst_y) + region.extent_h <= uint64_t(upload.height));
      assert(region.byte_offset <= bytes.size() &&
             region.ByteCount(SkColorTypeBytesPerPixel(upload.color_type)) <=
                 bytes.size() - region.byte_offset);
      copies.push_back({.upload = i, .region = &region});
    }
  }
  if (copies.empty() || !external_memory_host_available || min_host_pointer_alignment > 4096) {
    return Abandon();
  }

  const uintptr_t alignment = min_host_pointer_alignment;
  struct PageRange {
    uintptr_t start = 0;
    uintptr_t end = 0;
  };
  std::vector<PageRange> ranges;
  std::ranges::sort(copies, {}, [](const Copy& copy) { return copy.region->byte_offset; });
  for (Copy& copy : copies) {
    const TextureUpload::Region& region = *copy.region;
    const size_t texel_size = SkColorTypeBytesPerPixel(uploads[copy.upload].color_type);
    const uintptr_t start = (uintptr_t)bytes.data() + region.byte_offset;
    const uintptr_t start_page = start & ~(alignment - 1);
    const uintptr_t end_page =
        (start + region.ByteCount(texel_size) + alignment - 1) & ~(alignment - 1);
    if (ranges.empty() || start_page > ranges.back().end) {
      ranges.push_back({.start = start_page});
    }
    PageRange& range = ranges.back();
    range.end = std::max(range.end, end_page);
    const VkDeviceSize buffer_offset = start - range.start;
    if (buffer_offset % texel_size != 0) return Abandon();
    copy.range = ranges.size() - 1;
    copy.buffer_image_copy = {
        .bufferOffset = buffer_offset,
        .bufferRowLength = region.row_length,
        .bufferImageHeight = 0,
        .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                             .mipLevel = 0,
                             .baseArrayLayer = 0,
                             .layerCount = 1},
        .imageOffset = {(int32_t)region.dst_x, (int32_t)region.dst_y, 0},
        .imageExtent = {region.extent_w, region.extent_h, 1},
    };
  }

  for (const PageRange& range : ranges) {
    if (!ImportMemoryRange(range.start, range.end - range.start, pending.sources.emplace_back())) {
      return Abandon();
    }
  }

  {  // Command buffer and fence
    const VkCommandBufferAllocateInfo command_buffer_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = upload_command_pool.vk_command_pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    const VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    const VkCommandBufferBeginInfo begin_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    if (vkAllocateCommandBuffers(device, &command_buffer_info, &pending.command_buffer) !=
            VK_SUCCESS ||
        vkCreateFence(device, &fence_info, nullptr, &pending.fence) != VK_SUCCESS ||
        vkBeginCommandBuffer(pending.command_buffer, &begin_info) != VK_SUCCESS) {
      return Abandon();
    }
  }

  std::vector<DeviceImage> images(uploads.size());
  for (int i = 0; i < (int)uploads.size(); ++i) {
    if (uploads[i].regions.empty()) continue;
    out_images[i] = CreateAndWrapImage(recorder, uploads[i], images[i]);
    if (out_images[i]) pending.images.push_back(out_images[i]);
  }
  if (pending.images.empty()) return Abandon();

  {  // Copy the bytes into the images
    std::vector<VkImageMemoryBarrier2> barriers;
    for (const DeviceImage& image : images) {
      if (image.image == VK_NULL_HANDLE) continue;
      barriers.push_back({
          .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_NONE,
          .srcAccessMask = VK_ACCESS_2_NONE,
          .dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
          .dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
          .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = image.image,
          .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                               .baseMipLevel = 0,
                               .levelCount = image.mip_levels,
                               .baseArrayLayer = 0,
                               .layerCount = 1},
      });
    }
    const VkDependencyInfo dependency = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = (uint32_t)barriers.size(),
        .pImageMemoryBarriers = barriers.data(),
    };
    vkCmdPipelineBarrier2(pending.command_buffer, &dependency);
    for (const Copy& copy : copies) {
      VkImage target = images[copy.upload].image;
      if (target == VK_NULL_HANDLE) continue;
      vkCmdCopyBufferToImage(pending.command_buffer, pending.sources[copy.range].buffer, target,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy.buffer_image_copy);
    }
    for (VkImageMemoryBarrier2& barrier : barriers) {
      barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
      barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
      barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;
      barrier.dstAccessMask =
          VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
      barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    vkCmdPipelineBarrier2(pending.command_buffer, &dependency);
    const VkCommandBufferSubmitInfo command_buffer_submit_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
        .commandBuffer = pending.command_buffer,
    };
    const VkSubmitInfo2 submit_info = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .commandBufferInfoCount = 1,
        .pCommandBufferInfos = &command_buffer_submit_info,
    };
    if (vkEndCommandBuffer(pending.command_buffer) != VK_SUCCESS ||
        vkQueueSubmit2(device.graphics_queue, 1, &submit_info, pending.fence) != VK_SUCCESS) {
      for (sk_sp<SkImage>& image : out_images) image = nullptr;
      return Abandon();
    }
  }

  pending_uploads.push_back(std::move(pending));
  return true;
}

void WaitForTextureUploads() {
  for (PendingUpload& upload : pending_uploads) {
    vkWaitForFences(device, 1, &upload.fence, VK_TRUE, UINT64_MAX);
    FinishPendingUpload(upload);
  }
  pending_uploads.clear();
}

#if defined(_WIN32)

bool AdapterLuid(uint8_t out[8]) {
  VkPhysicalDeviceIDProperties id = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
  VkPhysicalDeviceProperties2 properties = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                                            .pNext = &id};
  vkGetPhysicalDeviceProperties2(physical_device, &properties);
  if (!id.deviceLUIDValid) return false;
  memcpy(out, id.deviceLUID, VK_LUID_SIZE);
  return true;
}

sk_sp<SkImage> ImportSharedTexture(void* shared_handle, int width, int height, Status& status) {
  if (vkGetMemoryWin32HandlePropertiesKHR == nullptr) {
    AppendErrorMessage(status) += "This graphics driver cannot import shared textures.";
    return nullptr;
  }
  constexpr VkFormat kFormat = VK_FORMAT_B8G8R8A8_UNORM;
  constexpr auto kHandleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
  constexpr VkImageUsageFlags kUsage = VK_IMAGE_USAGE_SAMPLED_BIT |
                                       VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

  VkExternalMemoryImageCreateInfo external_info = {
      .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
      .handleTypes = kHandleType,
  };
  VkImageCreateInfo image_info = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .pNext = &external_info,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = kFormat,
      .extent = {(uint32_t)width, (uint32_t)height, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = kUsage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
  };
  VkImage image = VK_NULL_HANDLE;
  if (auto res = vkCreateImage(device, &image_info, nullptr, &image); res != VK_SUCCESS) {
    AppendErrorMessage(status) += "vkCreateImage for a shared texture: " + ToStr(res);
    return nullptr;
  }

  VkImageMemoryRequirementsInfo2 requirements_info = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, .image = image};
  VkMemoryRequirements2 requirements = {.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
  vkGetImageMemoryRequirements2(device, &requirements_info, &requirements);

  VkMemoryWin32HandlePropertiesKHR handle_properties = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
  if (auto res = vkGetMemoryWin32HandlePropertiesKHR(device, kHandleType, shared_handle,
                                                     &handle_properties);
      res != VK_SUCCESS) {
    vkDestroyImage(device, image, nullptr);
    AppendErrorMessage(status) += "vkGetMemoryWin32HandleProperties: " + ToStr(res);
    return nullptr;
  }
  uint32_t type_bits =
      requirements.memoryRequirements.memoryTypeBits & handle_properties.memoryTypeBits;
  if (type_bits == 0) {
    vkDestroyImage(device, image, nullptr);
    AppendErrorMessage(status) += "No memory type can hold the shared texture.";
    return nullptr;
  }

  VkImportMemoryWin32HandleInfoKHR import_info = {
      .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR,
      .handleType = kHandleType,
      .handle = shared_handle,
  };
  VkMemoryDedicatedAllocateInfo dedicated_info = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
      .pNext = &import_info,
      .image = image,
  };
  VkMemoryAllocateInfo allocate_info = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .pNext = &dedicated_info,
      .allocationSize = requirements.memoryRequirements.size,
      .memoryTypeIndex = (uint32_t)__builtin_ctz(type_bits),
  };
  VkDeviceMemory memory = VK_NULL_HANDLE;
  if (auto res = vkAllocateMemory(device, &allocate_info, nullptr, &memory); res != VK_SUCCESS) {
    vkDestroyImage(device, image, nullptr);
    AppendErrorMessage(status) += "vkAllocateMemory for a shared texture: " + ToStr(res);
    return nullptr;
  }
  if (auto res = vkBindImageMemory(device, image, memory, 0); res != VK_SUCCESS) {
    vkFreeMemory(device, memory, nullptr);
    vkDestroyImage(device, image, nullptr);
    AppendErrorMessage(status) += "vkBindImageMemory for a shared texture: " + ToStr(res);
    return nullptr;
  }

  graphite::VulkanTextureInfo texture_info(
      VK_SAMPLE_COUNT_1_BIT, skgpu::Mipmapped::kNo, 0, kFormat, VK_IMAGE_TILING_OPTIMAL, kUsage,
      VK_SHARING_MODE_EXCLUSIVE, VK_IMAGE_ASPECT_COLOR_BIT, skgpu::VulkanYcbcrConversionInfo());
  auto backend_texture = graphite::BackendTextures::MakeVulkan(
      {width, height}, texture_info, VK_IMAGE_LAYOUT_GENERAL, device.graphics_queue_index, image,
      skgpu::VulkanAlloc());
  if (!backend_texture.isValid()) {
    vkFreeMemory(device, memory, nullptr);
    vkDestroyImage(device, image, nullptr);
    AppendErrorMessage(status) += "BackendTextures::MakeVulkan returned invalid.";
    return nullptr;
  }

  auto* context = new ImportedTexture{image, memory};
  sk_sp<SkImage> sk_image = SkImages::WrapTexture(
      import_recorder.get(), backend_texture, kPremul_SkAlphaType, SkColorSpace::MakeSRGB(),
      skgpu::Origin::kTopLeft, ReleaseImportedTexture, context);
  if (!sk_image) {
    ReleaseImportedTexture(context);
    AppendErrorMessage(status) += "SkImages::WrapTexture failed for a shared texture.";
    return nullptr;
  }
  return sk_image;
}

#endif

#if defined(__linux__)

// Zero-copy path: import the dmabuf straight into a VkImage via external memory.
// Returns null (leaving desc's original fd open) when the driver can't import
// this buffer - notably lavapipe rejects foreign GBM/virtio-gpu dmabufs with
// VK_ERROR_INVALID_EXTERNAL_HANDLE. AR24/XR24 are little-endian, i.e. B,G,R,A in
// memory => VK_FORMAT_B8G8R8A8.
static sk_sp<SkImage> ImportDmabufZeroCopy(DmabufImage& desc) {
  // Vulkan takes ownership of the fd it imports (even on failure, on some
  // drivers), so hand it a dup and keep desc's original fd for the caller, which
  // owns desc's fds and may still need the mapped-copy fallback.
  int import_fd = fcntl(desc.fds[0], F_DUPFD_CLOEXEC, 0);
  if (import_fd < 0) return nullptr;
  const VkFormat vk_format = VK_FORMAT_B8G8R8A8_UNORM;
  const uint64_t modifier =
      desc.modifier == DRM_FORMAT_MOD_INVALID ? DRM_FORMAT_MOD_LINEAR : desc.modifier;

  VkSubresourceLayout plane_layout = {.offset = desc.offsets[0], .rowPitch = desc.strides[0]};
  VkImageDrmFormatModifierExplicitCreateInfoEXT modifier_info = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT,
      .drmFormatModifier = modifier,
      .drmFormatModifierPlaneCount = 1,
      .pPlaneLayouts = &plane_layout,
  };
  VkExternalMemoryImageCreateInfo external_info = {
      .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
      .pNext = &modifier_info,
      .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
  };
  VkImageCreateInfo image_info = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .pNext = &external_info,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = vk_format,
      .extent = {(uint32_t)desc.width, (uint32_t)desc.height, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
      .usage = VK_IMAGE_USAGE_SAMPLED_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
  };
  VkImage image = VK_NULL_HANDLE;
  if (vkCreateImage(device, &image_info, nullptr, &image) != VK_SUCCESS) {
    close(import_fd);
    ERROR_ONCE << "dmabuf import: vkCreateImage failed.";
    return nullptr;
  }

  VkImageMemoryRequirementsInfo2 req_info = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, .image = image};
  VkMemoryRequirements2 req = {.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
  vkGetImageMemoryRequirements2(device, &req_info, &req);

  VkMemoryFdPropertiesKHR fd_props = {.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
  if (vkGetMemoryFdPropertiesKHR(device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, import_fd,
                                 &fd_props) != VK_SUCCESS) {
    vkDestroyImage(device, image, nullptr);
    close(import_fd);
    ERROR_ONCE << "dmabuf import: vkGetMemoryFdPropertiesKHR failed.";
    return nullptr;
  }
  uint32_t type_bits = req.memoryRequirements.memoryTypeBits & fd_props.memoryTypeBits;
  if (type_bits == 0) {
    vkDestroyImage(device, image, nullptr);
    close(import_fd);
    ERROR_ONCE << "dmabuf import: no compatible memory type.";
    return nullptr;
  }

  VkImportMemoryFdInfoKHR import_info = {
      .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
      .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
      .fd = import_fd,
  };
  VkMemoryDedicatedAllocateInfo dedicated_info = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
      .pNext = &import_info,
      .image = image,
  };
  VkMemoryAllocateInfo alloc_info = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .pNext = &dedicated_info,
      .allocationSize = req.memoryRequirements.size,
      .memoryTypeIndex = (uint32_t)__builtin_ctz(type_bits),
  };
  VkDeviceMemory memory = VK_NULL_HANDLE;
  if (VkResult res = vkAllocateMemory(device, &alloc_info, nullptr, &memory); res != VK_SUCCESS) {
    vkDestroyImage(device, image, nullptr);
    // import_fd ownership is ambiguous after a failed import, so leaking it is
    // the safe choice; it is bounded because ImportDmabuf probes zero-copy once.
    ERROR_ONCE << "dmabuf import: vkAllocateMemory failed: " << ToStr(res)
               << " imageTypeBits=" << req.memoryRequirements.memoryTypeBits
               << " fdTypeBits=" << fd_props.memoryTypeBits
               << " size=" << req.memoryRequirements.size << " dmabufStride=" << desc.strides[0];
    return nullptr;
  }
  // Vulkan now owns import_fd; it is released when `memory` is freed.
  if (vkBindImageMemory(device, image, memory, 0) != VK_SUCCESS) {
    vkFreeMemory(device, memory, nullptr);
    vkDestroyImage(device, image, nullptr);
    ERROR_ONCE << "dmabuf import: vkBindImageMemory failed.";
    return nullptr;
  }

  graphite::VulkanTextureInfo texture_info(
      VK_SAMPLE_COUNT_1_BIT, skgpu::Mipmapped::kNo, 0, vk_format,
      VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT, VK_IMAGE_USAGE_SAMPLED_BIT,
      VK_SHARING_MODE_EXCLUSIVE, VK_IMAGE_ASPECT_COLOR_BIT, skgpu::VulkanYcbcrConversionInfo());
  auto backend_texture = graphite::BackendTextures::MakeVulkan(
      {desc.width, desc.height}, texture_info, VK_IMAGE_LAYOUT_GENERAL, device.graphics_queue_index,
      image, skgpu::VulkanAlloc());
  if (!backend_texture.isValid()) {
    vkFreeMemory(device, memory, nullptr);
    vkDestroyImage(device, image, nullptr);
    ERROR_ONCE << "dmabuf import: BackendTextures::MakeVulkan returned invalid.";
    return nullptr;
  }

  auto* context = new ImportedTexture{image, memory};
  SkAlphaType alpha = desc.opaque ? kOpaque_SkAlphaType : kPremul_SkAlphaType;
  sk_sp<SkImage> sk_image =
      SkImages::WrapTexture(import_recorder.get(), backend_texture, alpha, SkColorSpace::MakeSRGB(),
                            desc.y_invert ? skgpu::Origin::kBottomLeft : skgpu::Origin::kTopLeft,
                            ReleaseImportedTexture, context);
  if (!sk_image) {
    ReleaseImportedTexture(context);  // frees image + memory
    ERROR_ONCE << "dmabuf import: SkImages::WrapTexture failed.";
    return nullptr;
  }
  static bool first_ok = true;
  if (first_ok) {
    first_ok = false;
    LOG << "dmabuf import: first frame imported zero-copy as a GPU texture.";
  }
  return sk_image;
}

// Fallback for drivers that can't import a foreign dmabuf zero-copy (lavapipe +
// a GBM/virtio-gpu buffer here): map the buffer and copy its rows into a raster
// image the renderer then uploads to a texture, like the shm path. The buffer is
// single-plane LINEAR in this case, so the mapping is the raw pixel rows.
static sk_sp<SkImage> ImportDmabufByCopy(const DmabufImage& desc) {
  size_t map_size = (size_t)desc.offsets[0] + (size_t)desc.strides[0] * desc.height;
  void* map = mmap(nullptr, map_size, PROT_READ, MAP_SHARED, desc.fds[0], 0);
  if (map == MAP_FAILED) {
    ERROR_ONCE << "dmabuf import: mmap fallback failed: " << strerror(errno);
    return nullptr;
  }
  dma_buf_sync sync = {.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ};
  ioctl(desc.fds[0], DMA_BUF_IOCTL_SYNC, &sync);
  const size_t tight = (size_t)desc.width * 4;
  sk_sp<SkData> data = SkData::MakeUninitialized(tight * desc.height);
  auto* src = (const uint8_t*)map + desc.offsets[0];
  auto* dst = (uint8_t*)data->writable_data();
  for (int row = 0; row < desc.height; ++row) {
    memcpy(dst + (size_t)row * tight, src + (size_t)row * desc.strides[0], tight);
  }
  sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
  ioctl(desc.fds[0], DMA_BUF_IOCTL_SYNC, &sync);
  munmap(map, map_size);
  static bool first_copy = true;
  if (first_copy) {
    first_copy = false;
    LOG << "dmabuf import: first frame imported by mapped copy (driver rejects zero-copy import).";
  }
  auto info = SkImageInfo::Make(desc.width, desc.height, kBGRA_8888_SkColorType,
                                desc.opaque ? kOpaque_SkAlphaType : kPremul_SkAlphaType);
  return SkImages::RasterFromData(info, data, tight);
}

sk_sp<SkImage> ImportDmabuf(DmabufImage desc) {
  // Only single-plane BGRA/BGRX is advertised, so only that is imported. desc
  // owns its plane fds and closes them when it goes out of scope.
  if (desc.plane_count != 1 || desc.fds[0] < 0) {
    ERROR_ONCE << "dmabuf import: unsupported plane layout (planes=" << desc.plane_count << ").";
    return nullptr;
  }
  // Probe the zero-copy path once: if the driver can't import a foreign dmabuf
  // (lavapipe here), stop probing and always take the mapped-copy fallback.
  static bool try_zero_copy = true;
  if (try_zero_copy) {
    if (sk_sp<SkImage> zero_copy = ImportDmabufZeroCopy(desc)) return zero_copy;
    try_zero_copy = false;
  }
  return ImportDmabufByCopy(desc);
}

#endif  // defined(__linux__)

}  // namespace automat::vk
