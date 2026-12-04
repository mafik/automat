// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

// Warning: coded with a stochastic parrot

#include "library_buffer_adapters.hpp"

#include <include/core/SkCanvas.h>
#include <include/core/SkColor.h>
#include <include/core/SkData.h>
#include <include/core/SkImage.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkM44.h>
#include <include/core/SkPaint.h>
#include <include/core/SkPath.h>
#include <include/core/SkSamplingOptions.h>
#include <include/core/SkShader.h>
#include <include/effects/SkRuntimeEffect.h>

#include <algorithm>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstring>

#include "animation.hpp"
#include "casting.hpp"
#include "deserializer.hpp"
#include "embedded.hpp"
#include "error_recovery.hpp"
#include "format.hpp"
#include "global_resources.hpp"
#include "log.hpp"
#include "math.hpp"
#include "status.hpp"
#include "textures.hpp"
#include "time.hpp"
#include "toy.hpp"
#include "units.hpp"
#include "vec.hpp"
#include "vk.hpp"

namespace automat::library {

static void SerializeName(ObjectSerializer& writer, StrView key, Span<const StrView> names,
                          int index) {
  writer.Key(key.data(), key.size());
  writer.String(names[index].data(), names[index].size());
}

static int DeserializeName(ObjectDeserializer& d, Span<const StrView> names, Status& status) {
  Str name;
  d.Get(name, status);
  for (int i = 0; i < (int)names.size(); ++i) {
    if (names[i] == name) return i;
  }
  AppendErrorMessage(status) += f("Unknown name \"{}\"", name);
  return -1;
}

constexpr size_t kMaxUploadBytes = 8 * 1024 * 1024;
constexpr float kLongerSide = 4_cm;
constexpr SkColor4f kPaperColor = "#f2efe7"_color4f;

struct TexturePlan {
  vk::TextureUpload uploads[3];
  vk::TextureUpload::Region regions[6];
  int upload_count = 0;
  int region_count = 0;

  Span<const vk::TextureUpload> Uploads() const { return {uploads, size_t(upload_count)}; }
};

static uint64_t Checksum(Span<const char> bytes, const TexturePlan& plan) {
  constexpr uint64_t kMultiplier = 0x9e3779b97f4a7c15;
  uint64_t lanes[4] = {bytes.size(), uint64_t(plan.upload_count), uint64_t(plan.region_count), 0};
  auto Mix = [&lanes](int lane, uint64_t word) {
    lanes[lane] = std::rotl((lanes[lane] ^ word) * kMultiplier, 29);
  };
  for (const vk::TextureUpload& upload : plan.Uploads()) {
    Mix(0, upload.color_type);
    Mix(1, upload.width);
    Mix(2, upload.height);
    Mix(3, upload.mipmapped);
    const size_t texel_size = SkColorTypeBytesPerPixel(upload.color_type);
    for (const vk::TextureUpload::Region& region : upload.regions) {
      Mix(0, region.row_length);
      Mix(1, region.byte_offset);
      Mix(2, uint64_t(region.dst_x) << 32 | region.dst_y);
      Mix(3, uint64_t(region.extent_w) << 32 | region.extent_h);
      const size_t row_size = size_t(region.extent_w) * texel_size;
      assert(region.byte_offset + region.ByteCount(texel_size) <= bytes.size());
      for (uint32_t y = 0; y < region.extent_h; ++y) {
        const char* row =
            bytes.data() + region.byte_offset + size_t(y) * region.row_length * texel_size;
        size_t i = 0;
        for (; i + 32 <= row_size; i += 32) {
          uint64_t words[4];
          memcpy(words, row + i, sizeof(words));
          Mix(0, words[0]);
          Mix(1, words[1]);
          Mix(2, words[2]);
          Mix(3, words[3]);
        }
        for (; i + 8 <= row_size; i += 8) {
          uint64_t word;
          memcpy(&word, row + i, sizeof(word));
          Mix(0, word);
        }
        if (i < row_size) {
          uint64_t word = 0;
          memcpy(&word, row + i, row_size - i);
          Mix(1, word);
        }
      }
    }
  }
  return lanes[0] ^ std::rotl(lanes[1], 16) ^ std::rotl(lanes[2], 32) ^ std::rotl(lanes[3], 48);
}

constexpr float kWriteFadeSpeed = 1 / time::ToSeconds(time::Duration(200ms));
constexpr time::Duration kShortestPollInterval = 20ms;
constexpr time::Duration kLongestPollInterval = 1s;

struct BufferAdapterToy : ObjectToy {
  uint64_t checksum = 0;
  bool has_upload = false;
  bool buffer_changed = true;
  bool writable = true;
  float write_alpha = 0;
  uint32_t observed_buffer_monitor = 0;
  uint32_t uploaded_object_monitor = 0;
  time::Duration poll_interval = 0ms;

  BufferAdapterToy(ui::Widget* parent, Object& object) : ObjectToy(parent, object) {
    observed_monitor = object.monitor.load(std::memory_order_relaxed);
  }

  virtual const Linked<Buffer>& SourceLink(Object&) const = 0;
  virtual Locked<Buffer> ShownBuffer(Object&) const = 0;
  virtual void PlanTextures(Object&, Size byte_count, TexturePlan&) = 0;
  virtual void ShowPlannedTextures(Span<sk_sp<SkImage>> textures) = 0;
  virtual Rect ContentRect() const = 0;
  virtual sk_sp<SkShader> MakeShader(Rect rect, float pixel) const = 0;

  void OnPoll(time::Timer& timer) override {
    auto object = LockOwner<Object>();
    if (!object) return;
    auto source = dyn_cast_if_present<Buffer>(SourceLink(*object).Unsafe());
    if (!source) return;
    if (source.table->monitor) {
      if (!source.PollChanged(observed_buffer_monitor)) return;
      buffer_changed = true;
      WakeAnimationAt(timer.now);
    } else if (next_tick == time::SteadyPoint::max()) {
      WakeAnimationAt(timer.now);
    }
  }

  Tock Tick(time::Timer& timer) override {
    Tock tock;
    tock.drawing |= animation::LinearApproach(0, timer.d, kWriteFadeSpeed, write_alpha);
    auto object = LockOwner<Object>();
    if (!object) return tock;
    auto source = dyn_cast_if_present<Buffer>(SourceLink(*object).Unsafe());
    const bool monitored = source && source.table->monitor;
    const bool parameters_changed = observed_monitor != uploaded_object_monitor;
    if (monitored && !buffer_changed && has_upload && !parameters_changed) return tock;
    Locked<Buffer> shown = ShownBuffer(*object);
    if (!shown) {
      if (writable) {
        writable = false;
        tock.draw = true;
      }
      return tock;
    }
    BufferGuard guard(shown);
    buffer_changed = false;
    if (bool guard_writable = guard.buffer && guard.buffer.table->writable;
        guard_writable != writable) {
      writable = guard_writable;
      tock.draw = true;
    }
    auto BackOff = [&] {
      if (!monitored) {
        poll_interval = std::clamp(2 * poll_interval, kShortestPollInterval, kLongestPollInterval);
        tock.next_tick = std::min(tock.next_tick, timer.now + poll_interval);
      }
      return tock;
    };
    TexturePlan plan;
    PlanTextures(*object, guard.bytes.size(), plan);
    uint64_t sum = 0;
    bool read = false;
    ERROR_RECOVERY_TRY {
      sum = Checksum(guard.bytes, plan);
      read = true;
    }
    ERROR_RECOVERY_CATCH(error) {}
    if (!read || (sum == checksum && has_upload && !parameters_changed)) return BackOff();
    Fn<void()> on_copy_done;
    if (guard.buffer && guard.buffer.table->unlock == nullptr) {
      on_copy_done = [buffer_object = guard.buffer.object_ptr->AcquirePtr()] {};
    }
    Vec<sk_sp<SkImage>> textures(plan.upload_count);
    if (!UploadTextures(guard.bytes, plan.Uploads(), textures, std::move(on_copy_done))) {
      return BackOff();
    }
    Rect old_rect = ContentRect();
    ShowPlannedTextures(textures);
    if (ContentRect().sk != old_rect.sk) tock |= Tock::Shape;
    if (has_upload && !parameters_changed) {
      write_alpha = 1;
      tock.drawing |= true;
    }
    checksum = sum;
    has_upload = true;
    uploaded_object_monitor = observed_monitor;
    tock.draw = true;
    if (!monitored) {
      poll_interval = 0ms;
      tock.ing |= true;
    }
    return tock;
  }

  RRect CoarseBounds() const override { return RRect::MakeSimple(ContentRect(), 0); }
  SkPath Shape() const override { return SkPath::Rect(ContentRect()); }

  void Draw(SkCanvas& canvas) const override {
    constexpr SkColor4f kReadOnlyBorderColor = "#686e7acc"_color4f;
    constexpr SkColor4f kWriteBorderColor = "#e21c28"_color4f;
    Rect rect = ContentRect();
    float pixel = 1 / canvas.getLocalToDeviceAs3x3().getMaxScale();
    SkPaint paint;
    sk_sp<SkShader> shader = has_upload ? MakeShader(rect, pixel) : nullptr;
    if (shader) {
      paint.setShader(std::move(shader));
    } else {
      paint.setColor4f(kPaperColor);
    }
    canvas.drawRect(rect, paint);
    SkPaint border;
    border.setStyle(SkPaint::kStroke_Style);
    border.setStrokeWidth(pixel);
    if (!writable) {
      border.setColor4f(kReadOnlyBorderColor);
      canvas.drawRect(rect.Inset(pixel / 2), border);
    }
    if (write_alpha > 0) {
      border.setColor4f(kWriteBorderColor);
      border.setAlphaf(write_alpha);
      canvas.drawRect(rect.Inset(pixel / 2), border);
    }
  }
};

constexpr StrView kKindNames[] = {"data", "code", "compressed", "pointers"};

BufferSlice::BufferSlice(Buffer target, AddressRange range, BufferHint hint)
    : range(range), hint(hint) {
  source->Connect(target);
}

void BufferSlice::SetRange(AddressRange new_range) {
  {
    auto lock = std::lock_guard(mutex);
    range = new_range;
  }
  WakeToys();
}

AddressRange BufferSlice::GetRange() const {
  auto lock = std::lock_guard(mutex);
  return range;
}

void BufferSlice::SetHint(BufferHint new_hint) {
  {
    auto lock = std::lock_guard(mutex);
    hint = new_hint;
  }
  WakeToys();
}

BufferHint BufferSlice::GetHint() const {
  auto lock = std::lock_guard(mutex);
  return hint;
}

void BufferSlice::source_Impl::OnCanConnect(Interface end, Status& status) {
  InterfaceArgument<Buffer>::Table::DefaultCanConnect(*this, end, status);
  if (!OK(status)) return;
  for (Interface target = end; target.table_ptr == &BufferSlice::buffer_tbl;) {
    auto& slice = static_cast<BufferSlice&>(*target.object_ptr);
    if (&slice == &*obj) {
      AppendErrorMessage(status) += "A Buffer Slice cannot slice itself";
      return;
    }
    target = slice.source.target.Unsafe();
  }
}

Locked<Buffer> BufferSlice::buffer_Impl::OnLock(Span<char>& bytes) {
  auto target = obj->source->FindInterface();
  if (!target) return {};
  Locked<Buffer> locked = target.table->lock(target, bytes);
  if (!locked) return {};
  AddressRange range = obj->GetRange();
  Size begin = std::min<Size>(range.begin, bytes.size());
  Size end = std::clamp<Size>(range.end, begin, bytes.size());
  bytes = bytes.subspan(begin, end - begin);
  return locked;
}

Ptr<Object> BufferSlice::OnClone() const {
  auto lock = std::lock_guard(mutex);
  return MAKE_PTR(BufferSlice, source->FindInterface(), range, hint);
}

void BufferSlice::SerializeState(ObjectSerializer& writer) const {
  auto lock = std::lock_guard(mutex);
  writer.Key("range");
  writer.StartArray();
  writer.Uint64(range.begin);
  writer.Uint64(range.end);
  writer.EndArray();
  SerializeName(writer, "kind", kKindNames, (int)hint.kind);
  writer.Key("period");
  writer.Uint(hint.period);
}

bool BufferSlice::DeserializeKey(ObjectDeserializer& d, StrView key) {
  Status status;
  if (key == "range") {
    AddressRange loaded = {0, UINT64_MAX};
    uint64_t* ends[] = {&loaded.begin, &loaded.end};
    for (int i : ArrayView(d, status)) {
      if (i < 2) {
        d.Get(*ends[i], status);
      } else {
        d.Skip();
      }
    }
    if (OK(status)) SetRange(loaded);
  } else if (key == "kind") {
    int index = DeserializeName(d, kKindNames, status);
    if (index >= 0) {
      auto lock = std::lock_guard(mutex);
      hint.kind = (BufferHint::Kind)index;
    }
  } else if (key == "period") {
    uint64_t period = 0;
    d.Get(period, status);
    if (OK(status) && period > UINT32_MAX) {
      AppendErrorMessage(status) += f("Period {} is larger than {}", period, UINT32_MAX);
    }
    if (OK(status)) {
      auto lock = std::lock_guard(mutex);
      hint.period = period;
    }
  } else {
    return false;
  }
  if (!OK(status)) ReportError(status.ToStr());
  return true;
}

constexpr int kTablePaletteRow = 4;
constexpr int kPaletteRows = 5;

static_assert(std::endian::native == std::endian::little);

static uint32_t PixelOf(SkColor color) {
  return SkColorGetR(color) | SkColorGetG(color) << 8 | SkColorGetB(color) << 16 | 0xff000000u;
}

struct ByteColors {
  uint32_t pixels[256];
};

static SkColor MixInk(SkColor ground, SkColor ink, float density) {
  auto Mix = [&](unsigned a, unsigned b) {
    return (unsigned)std::lround(float(a) + (float(b) - float(a)) * density);
  };
  return SkColorSetRGB(Mix(SkColorGetR(ground), SkColorGetR(ink)),
                       Mix(SkColorGetG(ground), SkColorGetG(ink)),
                       Mix(SkColorGetB(ground), SkColorGetB(ink)));
}

static float Density(int value, float floor) {
  return value == 0 ? 0 : floor + (1 - floor) * value / 255.f;
}

static ByteColors MakeDistinctColors(const SkColor (&colors)[256]) {
  ByteColors result;
  for (int value = 0; value < 256; ++value) {
    SkColor color = colors[value];
    for (int step = 1; step < 4096; ++step) {
      if (!std::ranges::contains(result.pixels, result.pixels + value, PixelOf(color))) break;
      int k = (step + 1) / 2 * (step & 1 ? 1 : -1);
      int channel = (std::abs(k) - 1) % 3;
      int delta = (std::abs(k) + 2) / 3 * (k > 0 ? 1 : -1);
      int rgb[3] = {(int)SkColorGetR(colors[value]), (int)SkColorGetG(colors[value]),
                    (int)SkColorGetB(colors[value])};
      rgb[2 - channel] += delta;
      if (rgb[2 - channel] < 0 || rgb[2 - channel] > 255) continue;
      color = SkColorSetRGB(rgb[0], rgb[1], rgb[2]);
    }
    result.pixels[value] = PixelOf(color);
  }
  return result;
}

static ByteColors MakeRamp(SkColor ground, SkColor ink, float floor) {
  SkColor colors[256];
  for (int value = 0; value < 256; ++value) {
    colors[value] = MixInk(ground, ink, Density(value, floor));
  }
  return MakeDistinctColors(colors);
}

struct SliceLayout {
  bool table = false;
  int records_per_row = 1;
  int record_texels = 1;
  int band_rows = 0;
  int bands = 1;
  int last_row_texels = 0;
  int palette_row = 0;
};

static SliceLayout PlanSlice(Size byte_count, BufferHint hint, uint64_t max_dimension,
                             TexturePlan& plan) {
  SliceLayout layout;
  plan.upload_count = 1;
  layout.table = hint.period > 0;
  layout.palette_row =
      layout.table && hint.kind == BufferHint::Kind::Data ? kTablePaletteRow : (int)hint.kind;
  if (byte_count == 0 || max_dimension == 0) return layout;
  uint64_t row_bytes;
  if (!layout.table) {
    uint64_t shown_bytes = std::min<uint64_t>(byte_count, kMaxUploadBytes);
    row_bytes = std::min(std::bit_floor(uint64_t(std::sqrt(2.0 * shown_bytes))),
                         std::bit_floor(max_dimension));
    layout.record_texels = row_bytes;
  } else if (hint.period > max_dimension) {
    row_bytes = hint.period;
    layout.record_texels = max_dimension;
  } else {
    uint64_t records = std::max<uint64_t>(1, (32 + hint.period - 1) / hint.period);
    records = std::min(
        {records, max_dimension / hint.period, std::max<uint64_t>(1, byte_count / hint.period)});
    row_bytes = records * hint.period;
    layout.records_per_row = records;
    layout.record_texels = hint.period;
  }
  const uint64_t width = std::min(row_bytes, max_dimension);
  const uint64_t total_rows = (byte_count + row_bytes - 1) / row_bytes;
  const uint64_t last_row_texels = std::min(byte_count - (total_rows - 1) * row_bytes, width);
  const uint64_t budget_rows = std::min(max_dimension, kMaxUploadBytes / width);
  layout.last_row_texels = last_row_texels;
  uint64_t height = 0;
  auto AddBand = [&](uint64_t first_row, uint64_t rows) {
    uint64_t full_rows =
        first_row + rows == total_rows && last_row_texels < width ? rows - 1 : rows;
    if (full_rows > 0) {
      plan.regions[plan.region_count++] = {
          .byte_offset = first_row * row_bytes,
          .row_length = (uint32_t)row_bytes,
          .dst_y = (uint32_t)height,
          .extent_w = (uint32_t)width,
          .extent_h = (uint32_t)full_rows,
      };
    }
    if (full_rows < rows) {
      plan.regions[plan.region_count++] = {
          .byte_offset = (first_row + full_rows) * row_bytes,
          .row_length = (uint32_t)row_bytes,
          .dst_y = (uint32_t)(height + full_rows),
          .extent_w = (uint32_t)last_row_texels,
          .extent_h = 1,
      };
    }
    height += rows;
  };
  if (total_rows <= budget_rows) {
    layout.band_rows = total_rows;
    AddBand(0, total_rows);
  } else {
    layout.bands = 3;
    layout.band_rows = budget_rows / 3;
    AddBand(0, layout.band_rows);
    AddBand((total_rows - layout.band_rows) / 2, layout.band_rows);
    AddBand(total_rows - layout.band_rows, layout.band_rows);
  }
  plan.uploads[0] = {.color_type = kR8_unorm_SkColorType,
                     .width = (int)width,
                     .height = (int)height,
                     .regions = {plan.regions, size_t(plan.region_count)}};
  return layout;
}

constexpr Rect kSliceRect = Rect::MakeCenterZero(kLongerSide, kLongerSide);

struct BufferSliceToy : BufferAdapterToy {
  SliceLayout layout;
  SliceLayout planned;
  sk_sp<SkImage> texture;

  BufferSliceToy(ui::Widget* parent, BufferSlice& slice) : BufferAdapterToy(parent, slice) {}

  const Linked<Buffer>& SourceLink(Object& object) const override {
    return static_cast<BufferSlice&>(object).source.target;
  }

  Locked<Buffer> ShownBuffer(Object& object) const override {
    return AcquireLocked(static_cast<BufferSlice&>(object).buffer.Bind());
  }

  void PlanTextures(Object& object, Size byte_count, TexturePlan& plan) override {
    uint64_t max_dimension = vk::graphite_context ? vk::graphite_context->maxTextureSize() : 0;
    planned =
        PlanSlice(byte_count, static_cast<BufferSlice&>(object).GetHint(), max_dimension, plan);
  }

  void ShowPlannedTextures(Span<sk_sp<SkImage>> textures) override {
    layout = planned;
    texture = std::move(textures[0]);
  }

  Rect ContentRect() const override { return kSliceRect; }

  sk_sp<SkShader> MakeShader(Rect rect, float pixel) const override {
    if (!texture) return nullptr;
    static const sk_sp<SkImage> palette = [] {
      using enum BufferHint::Kind;
      constexpr SkColor kTableGroundColor = "#d4e8ca"_color;
      constexpr SkColor kTableInkColor = "#32343a"_color;
      constexpr SkColor kDataGroundColor = "#dad6d0"_color;
      constexpr SkColor kDataInkColor = "#585046"_color;
      constexpr SkColor kDataTextInkColor = "#485064"_color;
      constexpr SkColor kCodeGroundColor = "#e2e6ee"_color;
      constexpr SkColor kCodeInkColor = "#969eb0"_color;
      constexpr SkColor kOpcodeGroundColor = "#d4def4"_color;
      constexpr SkColor kOpcodeInkColor = "#7086ba"_color;
      constexpr SkColor kCompressedGroundColor = "#ecdcc2"_color;
      constexpr SkColor kCompressedInkColor = "#a88460"_color;
      constexpr SkColor kPointerInkColor = "#006b5a"_color;
      constexpr float kInkFloor = 0.14f;
      constexpr uint8_t kCommonOpcodes[] = {0x48, 0x49, 0x4c, 0x4d, 0x41, 0x89, 0x8b,
                                            0x8d, 0x0f, 0xe8, 0xe9, 0xeb, 0xc3, 0x74,
                                            0x75, 0x83, 0x84, 0x85, 0xc7};
      ByteColors rows[kPaletteRows];
      SkColor colors[256];
      for (int value = 0; value < 256; ++value) {
        bool printable = value >= 32 && value < 127;
        colors[value] = MixInk(kDataGroundColor, printable ? kDataTextInkColor : kDataInkColor,
                               Density(value, kInkFloor));
      }
      rows[(int)Data] = MakeDistinctColors(colors);
      for (int value = 0; value < 256; ++value) {
        colors[value] = std::ranges::contains(kCommonOpcodes, value)
                            ? MixInk(kOpcodeGroundColor, kOpcodeInkColor, value / 255.f)
                            : MixInk(kCodeGroundColor, kCodeInkColor, value / 255.f);
      }
      rows[(int)Code] = MakeDistinctColors(colors);
      rows[(int)Compressed] = MakeRamp(kCompressedGroundColor, kCompressedInkColor, 0);
      rows[(int)Pointers] = MakeRamp(kDataGroundColor, kPointerInkColor, kInkFloor);
      rows[kTablePaletteRow] = MakeRamp(kTableGroundColor, kTableInkColor, kInkFloor);
      SkImageInfo info =
          SkImageInfo::Make(256, kPaletteRows, kRGBA_8888_SkColorType, kOpaque_SkAlphaType);
      return SkImages::RasterFromData(info, SkData::MakeWithCopy(rows, sizeof(rows)),
                                      sizeof(rows[0]));
    }();
    Status status;
    static auto effect = resources::CompileShader(embedded::assets_buffer_slice_sksl, status);
    if (!OK(status)) FATAL << status;
    constexpr float kRecordGap = 1;
    constexpr float kGroupGap = 3;
    constexpr int kMaxGroups = 64;
    constexpr SkColor4f kSeparatorColor = "#b0aca3"_color4f;
    const int width = texture->width();
    const int height = texture->height();
    const float width_px = rect.Width() / pixel;
    const float height_px = rect.Height() / pixel;
    int groups = 1;
    float record_gap = 0;
    if (layout.table) {
      float best_cell = 0;
      for (int g = 1; g <= std::min(height, kMaxGroups); ++g) {
        float cell_width =
            (width_px - (g - 1) * kGroupGap - g * (layout.records_per_row - 1) * kRecordGap) /
            (g * width);
        if (cell_width < 1) break;
        float cell = std::min(cell_width, height_px / std::ceil(float(height) / g));
        if (cell > best_cell) {
          best_cell = cell;
          groups = g;
          record_gap = kRecordGap;
        }
      }
    }
    SkRuntimeEffectBuilder builder(effect);
    builder.child("bytes") = texture->makeRawShader(SkSamplingOptions(SkFilterMode::kNearest));
    builder.child("palette") = palette->makeRawShader(SkSamplingOptions(SkFilterMode::kNearest));
    builder.uniform("rect") = SkV4{rect.left, rect.top, rect.Width(), rect.Height()};
    builder.uniform("pixel") = pixel;
    builder.uniform("size") = SkV2{(float)width, (float)height};
    builder.uniform("records_per_row") = (float)layout.records_per_row;
    builder.uniform("record_texels") = (float)layout.record_texels;
    builder.uniform("groups") = (float)groups;
    builder.uniform("record_gap") = record_gap;
    builder.uniform("group_gap") = kGroupGap;
    builder.uniform("band_rows") = (float)layout.band_rows;
    builder.uniform("bands") = (float)layout.bands;
    builder.uniform("last_row_texels") = (float)layout.last_row_texels;
    builder.uniform("palette_row") = (float)layout.palette_row;
    builder.uniform("paper_color") = kPaperColor;
    builder.uniform("separator_color") = kSeparatorColor;
    return builder.makeShader();
  }

  Vec2AndDir ArgStart(const Interface::Table& arg) override {
    if (&arg == &BufferSlice::source_tbl) {
      return Vec2AndDir{.pos = kSliceRect.LeftCenter(), .dir = 180_deg};
    }
    return ObjectToy::ArgStart(arg);
  }
};

std::unique_ptr<ObjectToy> BufferSlice::MakeToy(ui::Widget* parent) {
  return std::make_unique<BufferSliceToy>(parent, *this);
}

constexpr StrView kPixelNames[] = {"gray8",  "gray16", "rgb24", "bgr24",
                                   "rgbx32", "bgrx32", "yuv420"};

PictureAdapter::PictureAdapter(Buffer target, PictureFormat format) : format(format) {
  buffer->Connect(target);
}

string_view PictureAdapter::Name() const { return "Picture Adapter"; }

Ptr<Object> PictureAdapter::OnClone() const {
  auto lock = std::lock_guard(mutex);
  return MAKE_PTR(PictureAdapter, buffer->FindInterface(), format);
}

void PictureAdapter::SerializeState(ObjectSerializer& writer) const {
  auto lock = std::lock_guard(mutex);
  SerializeName(writer, "pixel", kPixelNames, (int)format.pixel);
  writer.Key("row_stride");
  writer.Uint(format.row_stride);
  writer.Key("width");
  writer.Uint(format.width);
  writer.Key("height");
  writer.Uint(format.height);
  writer.Key("chroma_row_stride");
  writer.Uint(format.chroma_row_stride);
  writer.Key("u_plane_offset");
  writer.Int64(format.u_plane_offset);
  writer.Key("v_plane_offset");
  writer.Int64(format.v_plane_offset);
}

bool PictureAdapter::DeserializeKey(ObjectDeserializer& d, StrView key) {
  auto lock = std::lock_guard(mutex);
  Status status;
  uint64_t number = 0;
  if (key == "pixel") {
    int index = DeserializeName(d, kPixelNames, status);
    if (index >= 0) format.pixel = (PictureFormat::Pixel)index;
  } else if (key == "row_stride") {
    d.Get(number, status);
    format.row_stride = number;
  } else if (key == "width") {
    d.Get(number, status);
    format.width = number;
  } else if (key == "height") {
    d.Get(number, status);
    format.height = number;
  } else if (key == "chroma_row_stride") {
    d.Get(number, status);
    format.chroma_row_stride = number;
  } else if (key == "u_plane_offset") {
    d.Get(format.u_plane_offset, status);
  } else if (key == "v_plane_offset") {
    d.Get(format.v_plane_offset, status);
  } else {
    return false;
  }
  if (!OK(status)) ReportError(status.ToStr());
  return true;
}

struct PictureLayout {
  PictureFormat format;
  int texels_per_pixel = 1;
  SkV3 channel_texels = {0, 1, 2};
  bool gray = false;
  SkV3 windows[3] = {};
};

static SkV3 AddPlane(TexturePlan& plan, int plane, uint64_t offset, uint64_t row_stride,
                     uint64_t columns, uint64_t pixel_size, uint64_t row_limit, Size byte_count) {
  const uint64_t bytes = offset < byte_count ? byte_count - offset : 0;
  const uint64_t row_bytes = columns * pixel_size;
  uint64_t rows =
      bytes >= row_bytes ? std::min((bytes - row_bytes) / row_stride + 1, row_limit) : 0;
  uint64_t last_row_columns = columns;
  if (rows < row_limit && rows * row_stride + pixel_size <= bytes) {
    last_row_columns = (bytes - rows * row_stride) / pixel_size;
    ++rows;
  }
  if (rows > 0) {
    vk::TextureUpload& upload = plan.uploads[plane];
    const uint64_t texel_size = SkColorTypeBytesPerPixel(upload.color_type);
    const uint64_t texels_per_pixel = pixel_size / texel_size;
    const uint64_t full_rows = last_row_columns < columns ? rows - 1 : rows;
    const uint32_t row_length = row_stride / texel_size;
    const int first_region = plan.region_count;
    upload.width = columns * texels_per_pixel;
    upload.height = rows;
    if (full_rows > 0) {
      plan.regions[plan.region_count++] = {
          .byte_offset = offset,
          .row_length = row_length,
          .extent_w = (uint32_t)upload.width,
          .extent_h = (uint32_t)full_rows,
      };
    }
    if (full_rows < rows) {
      plan.regions[plan.region_count++] = {
          .byte_offset = offset + full_rows * row_stride,
          .row_length = row_length,
          .dst_y = (uint32_t)full_rows,
          .extent_w = (uint32_t)(last_row_columns * texels_per_pixel),
          .extent_h = 1,
      };
    }
    upload.regions = {plan.regions + first_region, size_t(plan.region_count - first_region)};
  }
  return {(float)columns, (float)rows, (float)last_row_columns};
}

static PictureLayout PlanPicture(const PictureFormat& format, Size byte_count,
                                 uint64_t max_dimension, TexturePlan& plan) {
  using enum PictureFormat::Pixel;
  PictureLayout layout;
  layout.format = format;
  plan.upload_count = 3;
  if (format.width == 0 || format.height == 0 || format.row_stride == 0 || max_dimension == 0) {
    return layout;
  }
  vk::TextureUpload& picture = plan.uploads[0];
  uint64_t pixel_size = 1;
  switch (format.pixel) {
    case Gray8:
      layout.gray = true;
      picture.mipmapped = true;
      break;
    case YUV420:
      layout.gray = true;
      break;
    case Gray16:
      pixel_size = 2;
      if (format.row_stride % 2 == 0) {
        picture.color_type = kR16_unorm_SkColorType;
        layout.gray = true;
      } else {
        layout.texels_per_pixel = 2;
        layout.channel_texels = {1, 1, 1};
      }
      break;
    case RGB24:
    case BGR24:
      pixel_size = 3;
      layout.texels_per_pixel = 3;
      if (format.pixel == BGR24) layout.channel_texels = {2, 1, 0};
      break;
    case RGBX32:
    case BGRX32:
      pixel_size = 4;
      if (format.row_stride % 4 == 0) {
        picture.color_type =
            format.pixel == RGBX32 ? kRGB_888x_SkColorType : kBGRA_8888_SkColorType;
        picture.mipmapped = true;
      } else {
        layout.texels_per_pixel = 4;
        if (format.pixel == BGRX32) layout.channel_texels = {2, 1, 0};
      }
      break;
  }
  const uint64_t columns = std::min<uint64_t>(
      {format.width, format.row_stride / pixel_size, max_dimension / layout.texels_per_pixel});
  if (columns == 0) return layout;
  const uint64_t row_limit =
      std::min<uint64_t>({format.height, max_dimension, kMaxUploadBytes / (columns * pixel_size)});
  layout.windows[0] =
      AddPlane(plan, 0, 0, format.row_stride, columns, pixel_size, row_limit, byte_count);
  if (format.pixel != YUV420) return layout;
  const uint64_t chroma_columns =
      std::min<uint64_t>({(format.width + 1) / 2, format.chroma_row_stride, (columns + 1) / 2});
  if (chroma_columns == 0) return layout;
  const uint64_t chroma_row_limit =
      std::min<uint64_t>({(format.height + 1) / 2, (uint64_t(picture.height) + 1) / 2,
                          max_dimension, kMaxUploadBytes / chroma_columns});
  const int64_t plane_offsets[2] = {format.u_plane_offset, format.v_plane_offset};
  for (int plane = 1; plane <= 2; ++plane) {
    if (plane_offsets[plane - 1] < 0) continue;
    layout.windows[plane] =
        AddPlane(plan, plane, plane_offsets[plane - 1], format.chroma_row_stride, chroma_columns, 1,
                 chroma_row_limit, byte_count);
  }
  return layout;
}

struct PictureAdapterToy : BufferAdapterToy {
  PictureLayout layout;
  PictureLayout planned;
  sk_sp<SkImage> planes[3];

  PictureAdapterToy(ui::Widget* parent, PictureAdapter& adapter)
      : BufferAdapterToy(parent, adapter) {}

  const Linked<Buffer>& SourceLink(Object& object) const override {
    return static_cast<PictureAdapter&>(object).buffer.target;
  }

  Locked<Buffer> ShownBuffer(Object& object) const override {
    return static_cast<PictureAdapter&>(object).buffer->FindInterface();
  }

  void PlanTextures(Object& object, Size byte_count, TexturePlan& plan) override {
    auto& adapter = static_cast<PictureAdapter&>(object);
    PictureFormat format;
    {
      auto lock = std::lock_guard(adapter.mutex);
      format = adapter.format;
    }
    uint64_t max_dimension = vk::graphite_context ? vk::graphite_context->maxTextureSize() : 0;
    planned = PlanPicture(format, byte_count, max_dimension, plan);
  }

  void ShowPlannedTextures(Span<sk_sp<SkImage>> textures) override {
    layout = planned;
    for (int i = 0; i < (int)std::size(planes); ++i) planes[i] = std::move(textures[i]);
  }

  Rect ContentRect() const override {
    constexpr float kLongestAspect = 8;
    const PictureFormat& format = layout.format;
    float aspect = format.width > 0 && format.height > 0 ? float(format.width) / format.height : 1;
    aspect = std::clamp(aspect, 1 / kLongestAspect, kLongestAspect);
    return aspect >= 1 ? Rect::MakeCenterZero(kLongerSide, kLongerSide / aspect)
                       : Rect::MakeCenterZero(kLongerSide * aspect, kLongerSide);
  }

  sk_sp<SkShader> MakeShader(Rect rect, float pixel) const override {
    if (layout.format.width == 0 || layout.format.height == 0) return nullptr;
    Status status;
    static auto effect = resources::CompileShader(embedded::assets_picture_adapter_sksl, status);
    if (!OK(status)) FATAL << status;
    constexpr SkColor4f kAbsentColor = "#bab5ac"_color4f;
    bool zoomed_out = rect.Width() / pixel < layout.format.width;
    auto PlaneShader = [&](const sk_sp<SkImage>& plane) {
      if (!plane) return SkShaders::Color(SK_ColorBLACK);
      if (zoomed_out && layout.texels_per_pixel == 1) {
        return plane->makeRawShader(
            SkSamplingOptions(SkFilterMode::kLinear,
                              plane->hasMipmaps() ? SkMipmapMode::kLinear : SkMipmapMode::kNone));
      }
      return plane->makeRawShader(SkSamplingOptions(SkFilterMode::kNearest));
    };
    SkRuntimeEffectBuilder builder(effect);
    builder.child("picture") = PlaneShader(planes[0]);
    builder.child("u_tex") = PlaneShader(planes[1]);
    builder.child("v_tex") = PlaneShader(planes[2]);
    builder.uniform("rect") = SkV4{rect.left, rect.top, rect.Width(), rect.Height()};
    builder.uniform("pixel") = pixel;
    builder.uniform("picture_size") = SkV2{(float)layout.format.width, (float)layout.format.height};
    builder.uniform("window") = layout.windows[0];
    builder.uniform("u_window") = layout.windows[1];
    builder.uniform("v_window") = layout.windows[2];
    builder.uniform("texels_per_pixel") = (float)layout.texels_per_pixel;
    builder.uniform("channel_texels") = layout.channel_texels;
    builder.uniform("gray") = layout.gray ? 1.f : 0.f;
    builder.uniform("yuv") = layout.format.pixel == PictureFormat::Pixel::YUV420 ? 1.f : 0.f;
    builder.uniform("paper_color") = kPaperColor;
    builder.uniform("absent_color") = kAbsentColor;
    return builder.makeShader();
  }
};

std::unique_ptr<ObjectToy> PictureAdapter::MakeToy(ui::Widget* parent) {
  return std::make_unique<PictureAdapterToy>(parent, *this);
}

}  // namespace automat::library
