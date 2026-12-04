// SPDX-FileCopyrightText: Copyright 2024 Automat Authors
// SPDX-License-Identifier: MIT
#include "textures.hpp"

#include <include/core/SkData.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkMatrix.h>
#include <include/core/SkShader.h>
#include <include/gpu/graphite/Image.h>
#include <include/gpu/graphite/Recording.h>

#include <algorithm>
#include <cstring>
#include <tracy/Tracy.hpp>

#include "concurrentqueue.hpp"
#include "crt.hpp"
#include "embedded.hpp"
#include "error_recovery.hpp"
#include "log.hpp"
#include "math.hpp"
#include "thread_name.hpp"
#include "time.hpp"
#include "units.hpp"
#include "virtual_fs.hpp"
#include "vk.hpp"

namespace automat {

sk_sp<SkImage> DecodeStaticImage(StrView content) {
  auto data = SkData::MakeWithoutCopy(content.data(), content.size());
  return SkImages::DeferredFromEncodedData(data);
}

sk_sp<SkImage> DecodeTemporaryImage(StrView content) {
  auto data = SkData::MakeWithCopy(content.data(), content.size());
  return SkImages::DeferredFromEncodedData(data);
}

static Vec<PersistentImage*>& AllPersistentImages() {
  static Vec<PersistentImage*> persistent_images;
  return persistent_images;
}

static void RegisterPersistentImage(PersistentImage& img) {
  AllPersistentImages().emplace_back(&img);
}

void PersistentImage::ReleaseAll() {
  for (auto* img : AllPersistentImages()) {
    img->shader.reset();
    img->image.reset();
    img->paint.reset();
  }
}

PersistentImage::PersistentImage(sk_sp<SkImage> image, MakeArgs args) : image(image) {
  float scale;

  if (args.matrix.has_value()) {
    matrix = *args.matrix;
    scale = matrix.getScaleX();
  } else {
    float width, height;
    if (args.scale) {
      scale = args.scale;
      width = image->width() * scale;
      height = image->height() * scale;
    } else if (args.width) {
      scale = args.width / image->width();
      width = args.width;
      height = image->height() * scale;
    } else if (args.height) {
      scale = args.height / image->height();
      width = image->width() * scale;
      height = args.height;
    } else {
      scale = 0.0254f /* meters / inch */ / 300.f /* pixels / inch */;
      width = image->width() * scale;
      height = image->height() * scale;
    }
    matrix = SkMatrix::Scale(scale, -scale).postTranslate(0, height);
  }
  shader = args.raw_shader
               ? image->makeRawShader(args.tile_x, args.tile_y, args.sampling_options, matrix)
               : image->makeShader(args.tile_x, args.tile_y, args.sampling_options, matrix);
  paint.setShader(*shader);
  // TODO: there is a bug here - the image is loaded lazily, so its width & height are not available
  // yet.
  // This should be fixed by going through all the places where PersistentImages are used and making
  // sure to pass the dimensions.
  rect = matrix.mapRect(SkRect::MakeIWH(image->width(), image->height()));
  AllPersistentImages().push_back(this);
}

void PersistentImage::PreloadAll() {
  ZoneScoped;
  std::vector<crt::ChimeraThread> workers;
  struct Task {
    PersistentImage* persistent_image;
    AutomatImageProvider::CacheEntry* cache_entry;
  };
  moodycamel::ConcurrentQueue<Task> tasks;
  for (auto* texture : AllPersistentImages()) {
    if (!(*texture->image)->isTextureBacked()) {
      tasks.enqueue({texture, &image_provider->cache[(*texture->image)->uniqueID()]});
    }
  }

  std::vector<std::unique_ptr<skgpu::graphite::Recording>> recordings;
  recordings.resize(std::thread::hardware_concurrency());
  for (int i = std::thread::hardware_concurrency() - 1; i >= 0; --i) {
    auto WorkFunc = [i, &recordings, &tasks, recorder = vk::graphite_context->makeRecorder()]() {
      if (i) {
        SetThreadName("PersistentImagePreloader", 1);
      }
      Task task;
      while (tasks.try_dequeue(task)) {
        ZoneScopedN("TextureFromImage");
        auto props = SkImage::RequiredProperties{.fMipmapped = true};
        task.cache_entry->image =
            SkImages::TextureFromImage(recorder.get(), task.persistent_image->image->get(), props);
      }
      recordings[i] = recorder->snap();
    };
    // Start some extra threads, but also use the current thread to do some processing
    if (i) {
      workers.push_back(crt::StartChimeraThread(std::move(WorkFunc)));
    } else {
      WorkFunc();
    }
  }
  {
    ZoneScopedN("wait for workers");
    workers.clear();
  }
  {
    ZoneScopedN("insertRecording");
    for (int i = 0; i < recordings.size(); ++i) {
      auto insert_recording = skgpu::graphite::InsertRecordingInfo{
          .fRecording = recordings[i].get(),
      };
      vk::graphite_context->insertRecording(insert_recording);
    }
  }
  {
    ZoneScopedN("submit");
    vk::graphite_context->submit();
    // vk::graphite_context->submit(skgpu::graphite::SyncToCpu::kYes);
  }
}

PersistentImage PersistentImage::MakeFromAsset(fs::VFile& asset, MakeArgs args) {
  Status status;
  sk_sp<SkImage> image;
  fs::real.Map(asset.path, [&](StrView content) { image = DecodeTemporaryImage(content); }, status);
  if (!OK(status)) {
    image = DecodeStaticImage(asset.content);
  }
  return PersistentImage(std::move(image), args);
}

int PersistentImage::widthPx() { return (*image)->width(); }
int PersistentImage::heightPx() { return (*image)->height(); }

float PersistentImage::width() { return widthPx() * scale(); }
float PersistentImage::height() { return heightPx() * scale(); }

void PersistentImage::draw(SkCanvas& canvas) {
  if (!image) {
    ERROR << "Attempt to draw an uninitialized PersistentImage";
    return;
  }
  rect = matrix.mapRect(SkRect::MakeIWH((*image)->width(), (*image)->height()));
  canvas.drawRect(rect, paint);
}

sk_sp<AutomatImageProvider> image_provider;

sk_sp<SkImage> AutomatImageProvider::findOrCreate(skgpu::graphite::Recorder* recorder,
                                                  const SkImage* image,
                                                  SkImage::RequiredProperties props) {
  auto guard = std::lock_guard(mutex);
  ZoneScopedN("AutomatImageProvider::findOrCreate");
  auto it = cache.find(image->uniqueID());
  if (it == cache.end()) {
    std::string msg = "Creating image " + std::to_string(image->uniqueID());
    TracyMessage(msg.c_str(), msg.size());
    auto texture = SkImages::TextureFromImage(upload_recorder, image, props);
    has_uploads = true;
    auto [it2, _] = cache.emplace(image->uniqueID(), texture);
    it = it2;
  }
  it->second.last_used = last_tick;
  return it->second.image;
}

void AutomatImageProvider::TickCache() {
  size_t total_size = 0;
  for (auto& [id, entry] : cache) {
    total_size += entry.image->textureSize();
  }
  if (total_size > 1024 * 1024 * 1024) {
    std::vector<uint32_t> unused_ids_by_age;
    for (auto& [id, entry] : cache) {
      if (entry.last_used < last_tick) {
        unused_ids_by_age.push_back(id);
      }
    }
    std::sort(unused_ids_by_age.begin(), unused_ids_by_age.end(),
              [&](uint32_t a, uint32_t b) { return cache[a].last_used > cache[b].last_used; });
    while (!unused_ids_by_age.empty() && total_size > 1024 * 1024 * 1024) {
      auto id = unused_ids_by_age.back();
      unused_ids_by_age.pop_back();
      total_size -= cache[id].image->textureSize();
      cache.erase(id);
    }
  }
  last_tick = time::SteadyNow();
}

bool UploadTextures(Span<const char> bytes, Span<const vk::TextureUpload> uploads,
                    Span<sk_sp<SkImage>> out_images, Fn<void()> on_copy_done) {
  if (!image_provider || !image_provider->upload_recorder) {
    if (on_copy_done) on_copy_done();
    return false;
  }
  const bool wait_for_copy = on_copy_done == nullptr;
  bool submitted = false;
  {
    auto lock = std::lock_guard(image_provider->mutex);
    submitted = vk::UploadTexturesDirect(image_provider->upload_recorder, bytes, uploads,
                                         out_images, std::move(on_copy_done));
    for (const sk_sp<SkImage>& image : out_images) {
      if (image && image->hasMipmaps()) image_provider->has_uploads = true;
    }
  }
  if (submitted && wait_for_copy) vk::WaitForTextureUploads();
  for (int i = 0; i < (int)uploads.size(); ++i) {
    const vk::TextureUpload& upload = uploads[i];
    if (out_images[i] || upload.regions.empty()) continue;
    const size_t texel_size = SkColorTypeBytesPerPixel(upload.color_type);
    const size_t row_bytes = size_t(upload.width) * texel_size;
    sk_sp<SkData> pixels = SkData::MakeUninitialized(row_bytes * upload.height);
    bool copied = false;
    ERROR_RECOVERY_TRY {
      auto* dst = (char*)pixels->writable_data();
      for (const vk::TextureUpload::Region& region : upload.regions) {
        for (uint32_t y = 0; y < region.extent_h; ++y) {
          char* row = dst + (region.dst_y + y) * row_bytes + region.dst_x * texel_size;
          memcpy(row,
                 bytes.data() + region.byte_offset + size_t(y) * region.row_length * texel_size,
                 region.extent_w * texel_size);
          if (upload.color_type == kRGB_888x_SkColorType) {
            for (uint32_t x = 0; x < region.extent_w; ++x) row[4 * x + 3] = (char)0xff;
          }
        }
      }
      copied = true;
    }
    ERROR_RECOVERY_CATCH(error) {}
    if (!copied) continue;
    SkColorType raster_type =
        upload.color_type == kRGB_888x_SkColorType ? kRGBA_8888_SkColorType : upload.color_type;
    sk_sp<SkImage> raster = SkImages::RasterFromData(
        SkImageInfo::Make(upload.width, upload.height, raster_type, kOpaque_SkAlphaType),
        std::move(pixels), row_bytes);
    auto lock = std::lock_guard(image_provider->mutex);
    image_provider->has_uploads = true;
    out_images[i] = SkImages::TextureFromImage(image_provider->upload_recorder, raster,
                                               {.fMipmapped = upload.mipmapped});
  }
  for (int i = 0; i < (int)uploads.size(); ++i) {
    if (!uploads[i].regions.empty() && out_images[i] == nullptr) return false;
  }
  return true;
}

namespace textures {

PersistentImage& PointingHandColor() {
  static auto pointing_hand_color =
      PersistentImage::MakeFromAsset(embedded::assets_pointing_hand_color_webp, {.height = 8.8_mm});
  return pointing_hand_color;
}

PersistentImage& PressingHandColor() {
  static auto pressing_hand_color =
      PersistentImage::MakeFromAsset(embedded::assets_pressing_hand_color_webp, {.height = 8.8_mm});
  return pressing_hand_color;
}

PersistentImage& RosewoodColor() {
  static auto rosewood_color = PersistentImage::MakeFromAsset(
      embedded::assets_rosewood_color_webp,
      {.tile_x = SkTileMode::kRepeat, .tile_y = SkTileMode::kRepeat});
  return rosewood_color;
}

}  // namespace textures

}  // namespace automat
