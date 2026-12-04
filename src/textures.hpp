#pragma once
// SPDX-FileCopyrightText: Copyright 2024 Automat Authors
// SPDX-License-Identifier: MIT

#include <include/core/SkCanvas.h>
#include <include/core/SkImage.h>
#include <include/core/SkPaint.h>
#include <include/core/SkSamplingOptions.h>
#include <include/core/SkShader.h>
#include <include/core/SkTileMode.h>
#include <include/gpu/graphite/ImageProvider.h>

#include <mutex>

#include "fn.hpp"
#include "math.hpp"
#include "span.hpp"
#include "time.hpp"
#include "virtual_fs.hpp"

namespace automat::vk {
struct TextureUpload;
}  // namespace automat::vk

namespace automat {

constexpr static SkSamplingOptions kDefaultSamplingOptions =
    SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear);

constexpr static SkSamplingOptions kFastSamplingOptions =
    SkSamplingOptions(SkFilterMode::kNearest, SkMipmapMode::kNone);

constexpr static SkSamplingOptions kNearestMipmapSamplingOptions =
    SkSamplingOptions(SkFilterMode::kNearest, SkMipmapMode::kLinear);

// Solves the SkImage destruction problem by releasing the image at Automat's shutdown.
struct PersistentImage {
  std::optional<sk_sp<SkImage>> image;
  std::optional<sk_sp<SkShader>> shader;
  SkPaint paint;
  SkMatrix matrix;
  Rect rect;

  // Defines how the Image will be mapped to local coordinate space.
  //
  // Automat uses metric coordinates while images use pixels.
  //
  // Specify at most one of [width, height, scale, matrix]. The other values will be calculated
  // automatically. When no values are specified, the image will be displayed at 300 DPI.
  //
  // If matrix is specified, it takes precedence over width/height/scale.
  struct MakeArgs {
    float width = 0;
    float height = 0;
    float scale = 0;
    std::optional<SkMatrix> matrix;
    SkTileMode tile_x = SkTileMode::kClamp;
    SkTileMode tile_y = SkTileMode::kClamp;
    bool raw_shader = false;  // raw shaders don't apply gamma correction
    SkSamplingOptions sampling_options = kDefaultSamplingOptions;
  };

  PersistentImage(sk_sp<SkImage> image, MakeArgs args);

  PersistentImage(const PersistentImage&) = delete;
  const PersistentImage& operator=(const PersistentImage&) = delete;

  int widthPx();
  int heightPx();

  float width();
  float height();

  float scale() { return matrix.getScaleX(); }

  constexpr static MakeArgs kDefaultArgs = {.width = 0,
                                            .height = 0,
                                            .scale = 0,
                                            .matrix = std::nullopt,
                                            .tile_x = SkTileMode::kClamp,
                                            .tile_y = SkTileMode::kClamp,
                                            .raw_shader = false,
                                            .sampling_options = kDefaultSamplingOptions};

  static PersistentImage MakeFromAsset(fs::VFile& asset, MakeArgs = kDefaultArgs);

  void draw(SkCanvas&);

  // Normally AutomatImageProvider will decode the compressed textures on demand, but there is a bug
  // if some texture is used twice in the same frame by different recorders. The first recorder to
  // draw an image will preload it correctly but all the others will not work - at least before the
  // first one calls submit.
  //
  // Preloading is a workaround for that issue. It also makes the texture loading more predictable
  // by shifting the decoding overhead before the start of the first frame.
  //
  // One day, when Automat has thousands of textures and preloading all of them at startup is a
  // problem, this will have to be revisited.
  static void PreloadAll();

  // Release all of the preloaded images.
  static void ReleaseAll();
};

// Load an image from static (never deallocated) memory
sk_sp<SkImage> DecodeImage(fs::VFile& asset);

// Load an image from an ephemeral (may be deallocated) memory
//
// It makes a copy of the image content for later decoding
sk_sp<SkImage> DecodeTemporaryImage(StrView content);

// Caching strategy:
// - If an image was used during the last frame, keep it in the cache
// - Clear the cache until it's below 1GB
// - Start removing images from the oldest ones
struct AutomatImageProvider : public skgpu::graphite::ImageProvider {
  struct CacheEntry {
    sk_sp<SkImage> image;
    time::SteadyPoint last_used;
  };
  std::unordered_map<uint32_t, CacheEntry> cache;
  time::SteadyPoint last_tick = time::kZeroSteady;
  std::recursive_mutex mutex;
  skgpu::graphite::Recorder* upload_recorder = nullptr;
  bool has_uploads = false;

  sk_sp<SkImage> findOrCreate(skgpu::graphite::Recorder* recorder, const SkImage* image,
                              SkImage::RequiredProperties) override;

  // Called at the end of each frame to clear unused textures.
  void TickCache();
};

extern sk_sp<AutomatImageProvider> image_provider;

// Uploads byte regions via vk::UploadTexturesDirect, falling back to fault-safe Skia staging.
bool UploadTextures(Span<const char> bytes, Span<const vk::TextureUpload> uploads,
                    Span<sk_sp<SkImage>> out_images, Fn<void()> on_copy_done);

namespace textures {

PersistentImage& PointingHandColor();
PersistentImage& PressingHandColor();
PersistentImage& RosewoodColor();

}  // namespace textures

}  // namespace automat
