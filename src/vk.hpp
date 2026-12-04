#pragma once
// SPDX-FileCopyrightText: Copyright 2024 Automat Authors
// SPDX-License-Identifier: MIT

// Vulkan interface.

#include <include/core/SkAlphaType.h>
#include <include/core/SkCanvas.h>
#include <include/core/SkColorType.h>
#include <include/core/SkRefCnt.h>
#include <include/gpu/graphite/BackendSemaphore.h>
#include <include/gpu/graphite/Context.h>
#include <include/gpu/vk/VulkanMemoryAllocator.h>
#include <vulkan/vulkan_core.h>

#include <cstddef>
#include <cstdint>

#include "fn.hpp"
#include "span.hpp"
#include "status.hpp"

#if defined(__linux__)
#include "dmabuf.hpp"
#endif

class SkImage;

namespace automat::vk {

constexpr int cfg_MSAASampleCount = 1;
constexpr bool cfg_DisableVsync = true;
constexpr bool kDebugVulkanMemory = false;

extern bool initialized;
extern std::unique_ptr<skgpu::graphite::Context> graphite_context, background_context;

void Init(Status&);
void Destroy();

void Resize(int width_hint, int height_hint, Status&);

SkCanvas* AcquireCanvas();
void Present();

struct TextureUpload {
  struct Region {
    size_t byte_offset = 0;
    uint32_t row_length = 0;
    uint32_t dst_x = 0;
    uint32_t dst_y = 0;
    uint32_t extent_w = 0;
    uint32_t extent_h = 0;

    size_t ByteCount(size_t texel_size) const {
      return (size_t(extent_h - 1) * row_length + extent_w) * texel_size;
    }
  };

  SkColorType color_type = kR8_unorm_SkColorType;
  SkAlphaType alpha_type = kOpaque_SkAlphaType;
  int width = 0;
  int height = 0;
  bool mipmapped = false;
  Span<const Region> regions;
};

// Uploads strided/multi-region bytes via VK_EXT_external_memory_host without Skia's staging copy.
bool UploadTexturesDirect(skgpu::graphite::Recorder* recorder, Span<const char> bytes,
                          Span<const TextureUpload> uploads, Span<sk_sp<SkImage>> out_images,
                          Fn<void()> on_copy_done);

// Releases finished texture upload buffers and runs their completion callbacks.
void ReleaseFinishedTextureUploads();

// Blocks until all pending UploadTexturesDirect copies finish on the GPU.
void WaitForTextureUploads();

#if defined(__linux__)
// Imports a client dmabuf as a GPU-backed image. Tries a zero-copy Vulkan
// external-memory import and falls back to a mapped upload for drivers that
// cannot import the buffer directly. Takes desc by value and closes its plane
// fds when done. Runs on the compositor thread, which exclusively owns the
// import recorder. Returns null on failure.
sk_sp<SkImage> ImportDmabuf(DmabufImage desc);
#endif

#if defined(_WIN32)
// The adapter Vulkan picked, so the Direct3D device that feeds it shared
// textures can be created on the same one. False when the driver has no LUID.
bool AdapterLuid(uint8_t out[8]);

// Imports a shared Direct3D 11 texture as a GPU-backed image. The handle is
// not consumed - the caller closes it once this returns. Runs on the capture
// thread, which exclusively owns the import recorder. Returns null on failure.
sk_sp<SkImage> ImportSharedTexture(void* shared_handle, int width, int height, Status&);
#endif

// Reports basic memory stats through Tracy plots.
// Enable kDebugVulkanMemory for even more plots.
void ReportMemoryStats();

// RAII wrapper for VkSemaphore.
struct Semaphore {
  VkSemaphore vk_semaphore = VK_NULL_HANDLE;

  void Create(Status&);
  void Destroy();

  // Constructs a null semaphore.
  Semaphore() = default;

  // Constructs & initializes a semaphore.
  Semaphore(Status&);

  // No copies
  Semaphore(const Semaphore&) = delete;
  Semaphore& operator=(const Semaphore&) = delete;

  // Moving is allowed
  Semaphore(Semaphore&& other) : vk_semaphore(other.vk_semaphore) {
    other.vk_semaphore = VK_NULL_HANDLE;
  }
  Semaphore& operator=(Semaphore&& other);

  ~Semaphore();

  operator bool() { return vk_semaphore != VK_NULL_HANDLE; }
  operator VkSemaphore() { return vk_semaphore; }
  operator skgpu::graphite::BackendSemaphore();
};

struct Fence {
  VkFence vk_fence = VK_NULL_HANDLE;

  void Create(Status&);
  void Destroy();

  Fence() = default;
  Fence(const Fence&) = delete;
  Fence& operator=(const Fence&) = delete;
  ~Fence();

  void Submit();
  void Wait();
};

}  // namespace automat::vk