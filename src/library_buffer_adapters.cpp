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
#include <src/core/SkUTF.h>

#include <algorithm>
#include <bit>
#include <cassert>
#include <climits>
#include <cmath>
#include <cstring>

#include "address_space.hpp"
#include "animation.hpp"
#include "casting.hpp"
#include "deserializer.hpp"
#include "embedded.hpp"
#include "error_recovery.hpp"
#include "font.hpp"
#include "format.hpp"
#include "global_resources.hpp"
#include "log.hpp"
#include "math.hpp"
#include "status.hpp"
#include "textures.hpp"
#include "time.hpp"
#include "toy.hpp"
#include "units.hpp"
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
constexpr SkColor4f kAbsentColor = "#bab5ac"_color4f;
constexpr SkColor4f kSeparatorColor = "#b0aca3"_color4f;

struct TexturePlan {
  Span<const char> upload_bytes;
  vk::TextureUpload uploads[3];
  vk::TextureUpload::Region regions[6];
  int upload_count = 0;
  int region_count = 0;

  Span<const vk::TextureUpload> Uploads() const { return {uploads, size_t(upload_count)}; }
};

static uint64_t Checksum(const TexturePlan& plan) {
  constexpr uint64_t kMultiplier = 0x9e3779b97f4a7c15;
  Span<const char> bytes = plan.upload_bytes;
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

static uint64_t MaxTextureSize() {
  return vk::graphite_context ? vk::graphite_context->maxTextureSize() : 0;
}

struct BufferUpload {
  uint64_t checksum = 0;
  bool has_upload = false;
  bool buffer_changed = true;
  bool writable = true;
  float write_alpha = 0;
  uint32_t observed_buffer_monitor = 0;
  uint32_t uploaded_object_monitor = 0;
  time::Duration poll_interval = 0ms;

  struct Snapshot {
    Span<const char> bytes;
    Ptr<Object> owner;
    uint32_t object_monitor = 0;
    bool monitored = false;
    bool parameters_changed = false;
    bool ready = false;
    explicit operator bool() const { return ready; }
  };

  void Poll(ui::Widget& toy, const Linked<Buffer>& source_link, time::Timer& timer) {
    auto source = dyn_cast_if_present<Buffer>(source_link.Unsafe());
    if (!source) return;
    if (source.table->monitor) {
      if (!source.PollChanged(observed_buffer_monitor)) return;
      buffer_changed = true;
      toy.WakeAnimationAt(timer.now);
    } else if (toy.next_tick == time::SteadyPoint::max()) {
      toy.WakeAnimationAt(timer.now);
    }
  }

  void TickFade(time::Timer& timer, ui::Tock& tock) {
    tock.drawing |= animation::LinearApproach(0, timer.d, kWriteFadeSpeed, write_alpha);
  }

  Snapshot Acquire(const Linked<Buffer>& source_link, Locked<Buffer> shown, uint32_t object_monitor,
                   ui::Tock& tock) {
    Snapshot src;
    src.object_monitor = object_monitor;
    auto source = dyn_cast_if_present<Buffer>(source_link.Unsafe());
    src.monitored = source && source.table->monitor;
    src.parameters_changed = object_monitor != uploaded_object_monitor;
    if (src.monitored && !buffer_changed && has_upload && !src.parameters_changed) return src;
    if (!shown) {
      if (writable) {
        writable = false;
        tock.draw = true;
      }
      return src;
    }
    {
      BufferGuard guard(shown);
      src.bytes = guard.bytes;
      if (guard.buffer) src.owner = guard.buffer.object_ptr->AcquirePtr();
      if (bool guard_writable = guard.buffer && guard.buffer.table->writable;
          guard_writable != writable) {
        writable = guard_writable;
        tock.draw = true;
      }
    }
    buffer_changed = false;
    src.ready = true;
    return src;
  }

  void BackOff(const Snapshot& src, time::Timer& timer, ui::Tock& tock) {
    if (src.monitored) return;
    poll_interval = std::clamp(2 * poll_interval, kShortestPollInterval, kLongestPollInterval);
    tock.next_tick = std::min(tock.next_tick, timer.now + poll_interval);
  }

  void Commit(const Snapshot& src, ui::Tock& tock) {
    if (has_upload && !src.parameters_changed) {
      write_alpha = 1;
      tock.drawing |= true;
    }
    has_upload = true;
    uploaded_object_monitor = src.object_monitor;
    tock.draw = true;
    if (!src.monitored) {
      poll_interval = 0ms;
      tock.ing |= true;
    }
  }

  bool Upload(Snapshot& src, const TexturePlan& plan, Span<sk_sp<SkImage>> out_textures,
              time::Timer& timer, ui::Tock& tock, Fn<void()> prepare = {}) {
    uint64_t sum = 0;
    bool unchanged = false;
    bool read = false;
    ERROR_RECOVERY_TRY {
      sum = Checksum(plan);
      unchanged = sum == checksum && has_upload && !src.parameters_changed;
      if (!unchanged && prepare) prepare();
      read = true;
    }
    ERROR_RECOVERY_CATCH(error) {}
    if (!read || unchanged) {
      BackOff(src, timer, tock);
      return false;
    }
    Fn<void()> on_copy_done;
    if (src.owner) on_copy_done = [owner = std::move(src.owner)] {};
    if (!UploadTextures(plan.upload_bytes, plan.Uploads(), out_textures, std::move(on_copy_done))) {
      BackOff(src, timer, tock);
      return false;
    }
    checksum = sum;
    Commit(src, tock);
    return true;
  }

  void DrawBorder(SkCanvas& canvas, Rect rect, float pixel) const {
    constexpr SkColor4f kReadOnlyBorderColor = "#686e7acc"_color4f;
    constexpr SkColor4f kWriteBorderColor = "#e21c28"_color4f;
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
  if (AddressSpace space = AddressSpaceOf(target)) {
    AddressSpace::Region run = space.table->find_lower_bound(space, range.begin);
    bytes = {};
    if (run.size == 0 || run.data == nullptr) return locked;
    uint64_t begin = std::max(range.begin, run.remote_address);
    uint64_t end = std::min(range.end, run.remote_address + run.size);
    if (begin < end) bytes = Span<char>(run.data + (begin - run.remote_address), end - begin);
    return locked;
  }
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
  int range_rows = 0;
  int ranges = 1;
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
  auto AddRange = [&](uint64_t first_row, uint64_t rows) {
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
    layout.range_rows = total_rows;
    AddRange(0, total_rows);
  } else {
    layout.ranges = 3;
    layout.range_rows = budget_rows / 3;
    const uint64_t range_start = 0;
    const uint64_t range_middle = (total_rows - layout.range_rows) / 2;
    const uint64_t range_end = total_rows - layout.range_rows;
    AddRange(range_start, layout.range_rows);
    AddRange(range_middle, layout.range_rows);
    AddRange(range_end, layout.range_rows);
  }
  plan.uploads[0] = {.color_type = kR8_unorm_SkColorType,
                     .width = (int)width,
                     .height = (int)height,
                     .regions = {plan.regions, size_t(plan.region_count)}};
  return layout;
}

constexpr Rect kSliceRect = Rect::MakeCenterZero(kLongerSide, kLongerSide);

struct BufferSliceToy : ObjectToy {
  BufferUpload upload;
  SliceLayout layout;
  sk_sp<SkImage> texture;

  BufferSliceToy(ui::Widget* parent, BufferSlice& slice) : ObjectToy(parent, slice) {
    observed_monitor = slice.monitor.load(std::memory_order_relaxed);
  }

  void OnPoll(time::Timer& timer) override {
    if (auto slice = LockOwner<BufferSlice>()) upload.Poll(*this, slice->source.target, timer);
  }

  Tock Tick(time::Timer& timer) override {
    Tock tock;
    upload.TickFade(timer, tock);
    auto slice = LockOwner<BufferSlice>();
    if (!slice) return tock;
    auto src = upload.Acquire(slice->source.target, AcquireLocked(slice->buffer.Bind()),
                              observed_monitor, tock);
    if (!src) return tock;
    TexturePlan plan = {.upload_bytes = src.bytes};
    SliceLayout next = PlanSlice(src.bytes.size(), slice->GetHint(), MaxTextureSize(), plan);
    sk_sp<SkImage> next_texture;
    if (upload.Upload(src, plan, {&next_texture, 1}, timer, tock)) {
      layout = next;
      texture = std::move(next_texture);
    }
    return tock;
  }

  RRect CoarseBounds() const override { return RRect::MakeSimple(kSliceRect, 0); }
  SkPath Shape() const override { return SkPath::Rect(kSliceRect); }

  void Draw(SkCanvas& canvas) const override {
    Rect rect = kSliceRect;
    float pixel = 1 / canvas.getLocalToDeviceAs3x3().getMaxScale();
    if (!texture) {
      canvas.drawRect(rect, SkPaint(kPaperColor));
    } else {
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
      builder.uniform("range_rows") = (float)layout.range_rows;
      builder.uniform("ranges") = (float)layout.ranges;
      builder.uniform("last_row_texels") = (float)layout.last_row_texels;
      builder.uniform("palette_row") = (float)layout.palette_row;
      builder.uniform("paper_color") = kPaperColor;
      builder.uniform("separator_color") = kSeparatorColor;
      SkPaint paint;
      paint.setShader(builder.makeShader());
      canvas.drawRect(rect, paint);
    }
    upload.DrawBorder(canvas, rect, pixel);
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

static PictureLayout PlanPicture(const PictureFormat& format, Span<const char> bytes,
                                 uint64_t max_dimension, TexturePlan& plan) {
  using enum PictureFormat::Pixel;
  PictureLayout layout;
  layout.format = format;
  plan.upload_count = 3;
  if (format.width == 0 || format.height == 0 || format.row_stride == 0 || max_dimension == 0) {
    return layout;
  }
  const uintptr_t base = (uintptr_t)bytes.data();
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
      if (format.row_stride % 2 == 0 && base % 2 == 0) {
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
      if (format.row_stride % 4 == 0 && base % 4 == 0) {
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
      AddPlane(plan, 0, 0, format.row_stride, columns, pixel_size, row_limit, bytes.size());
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
                 chroma_row_limit, bytes.size());
  }
  return layout;
}

static Rect PictureRect(const PictureFormat& format) {
  constexpr float kLongestAspect = 8;
  float aspect = format.width > 0 && format.height > 0 ? float(format.width) / format.height : 1;
  aspect = std::clamp(aspect, 1 / kLongestAspect, kLongestAspect);
  return aspect >= 1 ? Rect::MakeCenterZero(kLongerSide, kLongerSide / aspect)
                     : Rect::MakeCenterZero(kLongerSide * aspect, kLongerSide);
}

struct PictureAdapterToy : ObjectToy {
  BufferUpload upload;
  PictureLayout layout;
  sk_sp<SkImage> planes[3];

  PictureAdapterToy(ui::Widget* parent, PictureAdapter& adapter) : ObjectToy(parent, adapter) {
    observed_monitor = adapter.monitor.load(std::memory_order_relaxed);
  }

  void OnPoll(time::Timer& timer) override {
    if (auto adapter = LockOwner<PictureAdapter>()) {
      upload.Poll(*this, adapter->buffer.target, timer);
    }
  }

  Tock Tick(time::Timer& timer) override {
    Tock tock;
    upload.TickFade(timer, tock);
    auto adapter = LockOwner<PictureAdapter>();
    if (!adapter) return tock;
    auto src = upload.Acquire(adapter->buffer.target, adapter->buffer->FindInterface(),
                              observed_monitor, tock);
    if (!src) return tock;
    PictureFormat format;
    {
      auto lock = std::lock_guard(adapter->mutex);
      format = adapter->format;
    }
    TexturePlan plan = {.upload_bytes = src.bytes};
    PictureLayout next = PlanPicture(format, src.bytes, MaxTextureSize(), plan);
    sk_sp<SkImage> next_planes[3];
    if (upload.Upload(src, plan, next_planes, timer, tock)) {
      if (PictureRect(next.format).sk != PictureRect(layout.format).sk) tock |= Tock::Shape;
      layout = next;
      std::ranges::move(next_planes, planes);
    }
    return tock;
  }

  RRect CoarseBounds() const override { return RRect::MakeSimple(PictureRect(layout.format), 0); }
  SkPath Shape() const override { return SkPath::Rect(PictureRect(layout.format)); }

  void Draw(SkCanvas& canvas) const override {
    Rect rect = PictureRect(layout.format);
    float pixel = 1 / canvas.getLocalToDeviceAs3x3().getMaxScale();
    if (layout.format.width == 0 || layout.format.height == 0) {
      canvas.drawRect(rect, SkPaint(kPaperColor));
    } else {
      Status status;
      static auto effect = resources::CompileShader(embedded::assets_picture_adapter_sksl, status);
      if (!OK(status)) FATAL << status;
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
      builder.uniform("picture_size") =
          SkV2{(float)layout.format.width, (float)layout.format.height};
      builder.uniform("window") = layout.windows[0];
      builder.uniform("u_window") = layout.windows[1];
      builder.uniform("v_window") = layout.windows[2];
      builder.uniform("texels_per_pixel") = (float)layout.texels_per_pixel;
      builder.uniform("channel_texels") = layout.channel_texels;
      builder.uniform("gray") = layout.gray ? 1.f : 0.f;
      builder.uniform("yuv") = layout.format.pixel == PictureFormat::Pixel::YUV420 ? 1.f : 0.f;
      builder.uniform("paper_color") = kPaperColor;
      builder.uniform("absent_color") = kAbsentColor;
      SkPaint paint;
      paint.setShader(builder.makeShader());
      canvas.drawRect(rect, paint);
    }
    upload.DrawBorder(canvas, rect, pixel);
  }
};

std::unique_ptr<ObjectToy> PictureAdapter::MakeToy(ui::Widget* parent) {
  return std::make_unique<PictureAdapterToy>(parent, *this);
}

constexpr StrView kSampleKindNames[] = {"int16", "int32", "int64", "float32", "float64"};

SamplesAdapter::SamplesAdapter(Buffer target, SamplesFormat format) : format(format) {
  buffer->Connect(target);
}

Ptr<Object> SamplesAdapter::OnClone() const {
  auto lock = std::lock_guard(mutex);
  return MAKE_PTR(SamplesAdapter, buffer->FindInterface(), format);
}

void SamplesAdapter::SerializeState(ObjectSerializer& writer) const {
  auto lock = std::lock_guard(mutex);
  SerializeName(writer, "kind", kSampleKindNames, (int)format.kind);
  writer.Key("channels");
  writer.Uint(format.channels);
}

bool SamplesAdapter::DeserializeKey(ObjectDeserializer& d, StrView key) {
  auto lock = std::lock_guard(mutex);
  Status status;
  if (key == "kind") {
    int index = DeserializeName(d, kSampleKindNames, status);
    if (index >= 0) format.kind = (SamplesFormat::Kind)index;
  } else if (key == "channels") {
    uint64_t channels = 0;
    d.Get(channels, status);
    if (OK(status) && channels > UINT8_MAX) {
      AppendErrorMessage(status) += f("Channel count {} is larger than {}", channels, UINT8_MAX);
    }
    if (OK(status)) format.channels = channels;
  } else {
    return false;
  }
  if (!OK(status)) ReportError(status.ToStr());
  return true;
}

constexpr int kMaxVisibleChannels = 8;

struct SamplesLayout {
  SamplesFormat format;
  uint64_t texels_per_sample = 1;
  uint64_t frames_per_row = 0;
  uint64_t range_frames = 0;
  uint64_t range_row_stride = 0;
  uint64_t range_offsets[3] = {};
  int ranges = 1;
  int byte_shift = 0;
  int limit_exp[kMaxVisibleChannels] = {};
};

static SamplesLayout PlanSamples(const SamplesFormat& format, Span<const char> bytes,
                                 uint64_t max_dimension, TexturePlan& plan) {
  SamplesLayout layout;
  layout.format = format;
  plan.upload_count = 1;
  const uint64_t sample_size = SampleSize(format.kind);
  const uint64_t frame_size = sample_size * format.channels;
  const SkColorType color_type =
      sample_size == 2 ? kR8G8_unorm_SkColorType : kRGBA_8888_SkColorType;
  const uint64_t texel_size = SkColorTypeBytesPerPixel(color_type);
  layout.texels_per_sample = sample_size / texel_size;
  const uint64_t frame_texels = layout.texels_per_sample * format.channels;
  if (frame_size == 0 || bytes.size() < frame_size || max_dimension < frame_texels) return layout;
  const uintptr_t base = (uintptr_t)bytes.data();
  const uint64_t lead = base % texel_size;
  const uint64_t extra = lead > 0 ? 1 : 0;
  const uint64_t total_frames = bytes.size() / frame_size;
  layout.frames_per_row = std::min(std::bit_floor(max_dimension / frame_texels), total_frames);
  const uint64_t row_texels = layout.frames_per_row * frame_texels;
  const uint64_t row_bytes = layout.frames_per_row * frame_size;
  const uint64_t total_texels = total_frames * frame_texels + extra;
  const uint64_t total_rows = (total_texels + row_texels - 1) / row_texels;
  const uint64_t budget_rows = std::min(max_dimension, kMaxUploadBytes / row_bytes);
  uint64_t height;
  if (total_rows <= budget_rows) {
    const uint64_t full_rows = total_texels / row_texels;
    const uint64_t tail_texels = total_texels % row_texels;
    if (full_rows > 0) {
      plan.regions[plan.region_count++] = {
          .row_length = (uint32_t)row_texels,
          .extent_w = (uint32_t)row_texels,
          .extent_h = (uint32_t)full_rows,
      };
    }
    if (tail_texels > 0) {
      plan.regions[plan.region_count++] = {
          .byte_offset = full_rows * row_bytes,
          .row_length = (uint32_t)row_texels,
          .dst_y = (uint32_t)full_rows,
          .extent_w = (uint32_t)tail_texels,
          .extent_h = 1,
      };
    }
    layout.range_frames = total_frames;
    layout.range_row_stride = total_rows;
    height = total_rows;
  } else {
    const uint64_t range_rows = budget_rows / 3 > extra ? budget_rows / 3 - extra : 0;
    if (range_rows == 0) return layout;
    const uint64_t range_stride = range_rows + extra;
    layout.ranges = 3;
    layout.range_frames = range_rows * layout.frames_per_row;
    layout.range_row_stride = range_stride;
    const uint64_t range_start = 0;
    const uint64_t range_middle = (total_frames - layout.range_frames) / 2;
    const uint64_t range_end = total_frames - layout.range_frames;
    const uint64_t first_frames[3] = {range_start, range_middle, range_end};
    for (int range = 0; range < 3; ++range) {
      layout.range_offsets[range] = first_frames[range] * frame_size;
      plan.regions[plan.region_count++] = {
          .byte_offset = layout.range_offsets[range],
          .row_length = (uint32_t)row_texels,
          .dst_y = (uint32_t)(range * range_stride),
          .extent_w = (uint32_t)row_texels,
          .extent_h = (uint32_t)range_rows,
      };
      if (extra > 0) {
        plan.regions[plan.region_count++] = {
            .byte_offset = layout.range_offsets[range] + layout.range_frames * frame_size,
            .row_length = (uint32_t)row_texels,
            .dst_y = (uint32_t)(range * range_stride + range_rows),
            .extent_w = 1,
            .extent_h = 1,
        };
      }
    }
    height = 3 * range_stride;
  }
  layout.byte_shift = lead;
  plan.upload_bytes =
      Span<const char>((const char*)(base - lead), total_frames * frame_size + extra * texel_size);
  plan.uploads[0] = {.color_type = color_type,
                     .alpha_type = sample_size == 2 ? kOpaque_SkAlphaType : kUnpremul_SkAlphaType,
                     .width = (int)row_texels,
                     .height = (int)height,
                     .regions = {plan.regions, size_t(plan.region_count)}};
  return layout;
}

static void ScanChannelScales(Span<const char> bytes, SamplesLayout& layout) {
  using enum SamplesFormat::Kind;
  constexpr uint64_t kScannedFrames = 8192;
  const SamplesFormat& format = layout.format;
  const Size sample_size = SampleSize(format.kind);
  const Size frame_size = sample_size * format.channels;
  const int channels = std::min<int>(format.channels, kMaxVisibleChannels);
  const uint64_t frames = layout.ranges * layout.range_frames;
  const uint64_t scanned = std::min(frames, kScannedFrames);
  double peak[kMaxVisibleChannels] = {};
  for (uint64_t i = 0; i < scanned; ++i) {
    const uint64_t frame = i * frames / scanned;
    const uint64_t range = frame / layout.range_frames;
    const char* frame_bytes = bytes.data() + layout.range_offsets[range] +
                              (frame - range * layout.range_frames) * frame_size;
    for (int channel = 0; channel < channels; ++channel) {
      const char* p = frame_bytes + channel * sample_size;
      auto Read = [p](auto v) {
        memcpy(&v, p, sizeof(v));
        return (double)v;
      };
      double sample = 0;
      switch (format.kind) {
        case Int16:
          sample = Read(int16_t{});
          break;
        case Int32:
          sample = Read(int32_t{});
          break;
        case Int64:
          sample = Read(int64_t{});
          break;
        case Float32:
          sample = Read(float{});
          break;
        case Float64:
          sample = Read(double{});
          break;
      }
      if (std::isfinite(sample)) peak[channel] = std::max(peak[channel], std::abs(sample));
    }
  }
  for (int channel = 0; channel < channels; ++channel) {
    int exponent = 0;
    double mantissa = std::frexp(peak[channel], &exponent);
    layout.limit_exp[channel] = peak[channel] == 0 ? 0 : mantissa == 0.5 ? exponent - 1 : exponent;
  }
}

constexpr Rect kSamplesRect = Rect::MakeCenterZero(kLongerSide, kLongerSide / 4);

struct SamplesAdapterToy : ObjectToy {
  BufferUpload upload;
  SamplesLayout layout;
  sk_sp<SkImage> texture;

  SamplesAdapterToy(ui::Widget* parent, SamplesAdapter& adapter) : ObjectToy(parent, adapter) {
    observed_monitor = adapter.monitor.load(std::memory_order_relaxed);
  }

  void OnPoll(time::Timer& timer) override {
    if (auto adapter = LockOwner<SamplesAdapter>()) {
      upload.Poll(*this, adapter->buffer.target, timer);
    }
  }

  Tock Tick(time::Timer& timer) override {
    Tock tock;
    upload.TickFade(timer, tock);
    auto adapter = LockOwner<SamplesAdapter>();
    if (!adapter) return tock;
    auto src = upload.Acquire(adapter->buffer.target, adapter->buffer->FindInterface(),
                              observed_monitor, tock);
    if (!src) return tock;
    SamplesFormat format;
    {
      auto lock = std::lock_guard(adapter->mutex);
      format = adapter->format;
    }
    TexturePlan plan = {.upload_bytes = src.bytes};
    SamplesLayout next = PlanSamples(format, src.bytes, MaxTextureSize(), plan);
    sk_sp<SkImage> next_texture;
    if (upload.Upload(src, plan, {&next_texture, 1}, timer, tock,
                      [&] { ScanChannelScales(src.bytes, next); })) {
      layout = next;
      texture = std::move(next_texture);
    }
    return tock;
  }

  RRect CoarseBounds() const override { return RRect::MakeSimple(kSamplesRect, 0); }
  SkPath Shape() const override { return SkPath::Rect(kSamplesRect); }

  void Draw(SkCanvas& canvas) const override {
    Rect rect = kSamplesRect;
    float pixel = 1 / canvas.getLocalToDeviceAs3x3().getMaxScale();
    const SamplesFormat& format = layout.format;
    const int width_px = rect.Width() / pixel;
    const int height_px = rect.Height() / pixel;
    const int visible_channels =
        std::min({int(format.channels), height_px / 2, kMaxVisibleChannels});
    canvas.drawRect(rect, SkPaint(kPaperColor));
    if (texture && visible_channels > 0) {
      Status status;
      static auto effect = resources::CompileShader(embedded::assets_samples_adapter_sksl, status);
      if (!OK(status)) FATAL << status;
      constexpr SkColor4f kPlotGroundColor = "#f0f5ff"_color4f;
      constexpr SkColor4f kZeroLineColor = "#b0c2de"_color4f;
      constexpr SkColor4f kPlotLowestColor = "#3a1c80"_color4f;
      constexpr SkColor4f kPlotBelowZeroColor = "#9e80d6"_color4f;
      constexpr SkColor4f kPlotAboveZeroColor = "#609ce4"_color4f;
      constexpr SkColor4f kPlotHighestColor = "#0e1a50"_color4f;
      constexpr SkColor4f kBeyondRangeColor = "#966c42"_color4f;
      const uint64_t frame_texels = layout.texels_per_sample * format.channels;
      const int ranges = layout.ranges;
      auto raw_shader = texture->makeRawShader(SkSamplingOptions(SkFilterMode::kNearest));
      SkRuntimeEffectBuilder builder(effect);
      builder.child("bytes") = raw_shader;
      builder.uniform("pixel") = pixel;
      builder.uniform("kind") = (float)format.kind;
      builder.uniform("frame_texels") = (float)frame_texels;
      builder.uniform("frames_per_row") = (float)layout.frames_per_row;
      builder.uniform("byte_shift") = (float)layout.byte_shift;
      builder.uniform("frame_count") = (float)layout.range_frames;
      builder.uniform("paper_color") = kPaperColor;
      builder.uniform("absent_color") = kAbsentColor;
      builder.uniform("plot_ground_color") = kPlotGroundColor;
      builder.uniform("zero_line_color") = kZeroLineColor;
      builder.uniform("plot_lowest_color") = kPlotLowestColor;
      builder.uniform("plot_below_zero_color") = kPlotBelowZeroColor;
      builder.uniform("plot_above_zero_color") = kPlotAboveZeroColor;
      builder.uniform("plot_highest_color") = kPlotHighestColor;
      builder.uniform("beyond_range_color") = kBeyondRangeColor;
      SkPaint paint;
      for (int channel = 0; channel < visible_channels; ++channel) {
        const float top = rect.top - pixel * (channel * (height_px + 1) / visible_channels);
        const float bottom =
            channel + 1 == visible_channels
                ? rect.bottom
                : rect.top - pixel * ((channel + 1) * (height_px + 1) / visible_channels - 1);
        builder.uniform("channel_texel") = (float)(channel * layout.texels_per_sample);
        builder.uniform("limit_exp") = (float)layout.limit_exp[channel];
        for (int range = 0; range < ranges; ++range) {
          const float left = rect.left + pixel * (range * (width_px + 1) / ranges);
          const float right = range + 1 == ranges
                                  ? rect.right
                                  : rect.left + pixel * ((range + 1) * (width_px + 1) / ranges - 1);
          const Rect cell_rect(left, bottom, right, top);
          builder.uniform("rect") =
              SkV4{cell_rect.left, cell_rect.top, cell_rect.Width(), cell_rect.Height()};
          builder.uniform("first_row") = (float)(range * layout.range_row_stride);
          paint.setShader(builder.makeShader());
          canvas.drawRect(cell_rect, paint);
        }
      }
      for (int range = 1; range < ranges; ++range) {
        const float left = rect.left + pixel * (range * (width_px + 1) / ranges - 1);
        canvas.drawRect(Rect(left, rect.bottom, left + pixel, rect.top), SkPaint(kSeparatorColor));
      }
    }
    upload.DrawBorder(canvas, rect, pixel);
  }
};

std::unique_ptr<ObjectToy> SamplesAdapter::MakeToy(ui::Widget* parent) {
  return std::make_unique<SamplesAdapterToy>(parent, *this);
}

constexpr StrView kEncodingNames[] = {"utf8", "latin1", "utf16le", "utf16be"};

TextAdapter::TextAdapter(Buffer target, TextFormat format) : format(format) {
  buffer->Connect(target);
}

Ptr<Object> TextAdapter::OnClone() const {
  auto lock = std::lock_guard(mutex);
  return MAKE_PTR(TextAdapter, buffer->FindInterface(), format);
}

void TextAdapter::SerializeState(ObjectSerializer& writer) const {
  auto lock = std::lock_guard(mutex);
  SerializeName(writer, "encoding", kEncodingNames, (int)format.encoding);
}

bool TextAdapter::DeserializeKey(ObjectDeserializer& d, StrView key) {
  if (key != "encoding") return false;
  Status status;
  int index = DeserializeName(d, kEncodingNames, status);
  if (index >= 0) {
    auto lock = std::lock_guard(mutex);
    format.encoding = (TextFormat::Encoding)index;
  }
  if (!OK(status)) ReportError(status.ToStr());
  return true;
}

constexpr int kTextLinesPerRange = 3;
constexpr int kTextLines = 3 * kTextLinesPerRange;

struct TextLayout {
  int ranges = 0;
  int line_counts[3] = {};
  Str lines[kTextLines];

  bool operator==(const TextLayout&) const = default;
};

static int NextCodePoint(TextFormat::Encoding encoding, const U8*& p, const U8* end) {
  using enum TextFormat::Encoding;
  switch (encoding) {
    case UTF8: {
      const char* q = (const char*)p;
      SkUnichar c = SkUTF::NextUTF8(&q, (const char*)end);
      if (c < 0 || c > 0x10ffff) {
        ++p;
        return -1;
      }
      p = (const U8*)q;
      return c;
    }
    case Latin1:
      return *p++;
    case UTF16LE:
    case UTF16BE: {
      uint16_t units[2];
      int n = 0;
      for (; n < 2 && end - p >= 2 * (n + 1); ++n) {
        memcpy(&units[n], p + 2 * n, 2);
        if (encoding == UTF16BE) units[n] = std::byteswap(units[n]);
      }
      const uint16_t* q = units;
      SkUnichar c = SkUTF::NextUTF16(&q, units + n);
      p += c < 0 ? 2 : 2 * (q - units);
      return c;
    }
  }
  return -1;
}

static TextLayout DecodeText(TextFormat format, Span<const char> bytes) {
  using enum TextFormat::Encoding;
  constexpr Size kMaxRangeScanBytes = 4096;
  constexpr Size kMaxPartialLineBytes = 256;
  constexpr int kTextWrapColumns = 36;
  constexpr char kControlMark[] = "\xc2\xb7";
  TextLayout layout;
  if (bytes.empty()) return layout;
  const TextFormat::Encoding encoding = format.encoding;
  const Size unit = encoding == UTF16LE || encoding == UTF16BE ? 2 : 1;
  const U8* begin = (const U8*)bytes.data();
  const U8* end = begin + bytes.size();
  Str line;
  auto DecodeLines = [&](const U8*& p, const U8* scan_end, Span<Str> ring, int limit) {
    int count = 0;
    int columns = 0;
    bool printable = false;
    auto EndLine = [&] {
      if (printable) std::swap(ring[count++ % ring.size()], line);
      line.clear();
      columns = 0;
      printable = false;
    };
    while (count < limit && Size(scan_end - p) >= unit) {
      const int code_point = NextCodePoint(encoding, p, scan_end);
      if (code_point == '\n' || code_point == 0) {
        EndLine();
        continue;
      }
      if (code_point == '\r') continue;
      if (code_point == '\t') {
        line += "  ";
        columns += 2;
      } else if (code_point < 0x20 || (code_point >= 0x7f && code_point < 0xa0)) {
        line += kControlMark;
        ++columns;
      } else {
        char utf8[SkUTF::kMaxBytesInUTF8Sequence];
        line.append(utf8, SkUTF::ToUTF8(code_point, utf8));
        ++columns;
        printable |= code_point != ' ';
      }
      if (columns >= kTextWrapColumns) EndLine();
    }
    if (count < limit) EndLine();
    return count;
  };
  auto SkipPartialLine = [&](const U8* p) {
    const U8* search_end = p + std::min<Size>(end - p, kMaxPartialLineBytes);
    for (const U8* q = p; Size(search_end - q) >= unit;) {
      const int code_point = NextCodePoint(encoding, q, search_end);
      if (code_point == '\n' || code_point == 0) return q;
    }
    if (encoding == UTF8) {
      while (p < end && (*p & 0xc0) == 0x80) ++p;
    }
    return p;
  };
  const U8* p = begin;
  int count =
      DecodeLines(p, begin + std::min(bytes.size(), kMaxRangeScanBytes), layout.lines, kTextLines);
  if (Size(end - p) < unit) {
    layout.ranges = 1;
    layout.line_counts[0] = count;
    return layout;
  }
  layout.ranges = 3;
  layout.line_counts[0] = std::min(count, kTextLinesPerRange);
  for (int i = kTextLinesPerRange; i < kTextLines; ++i) layout.lines[i].clear();
  const Size middle = bytes.size() / 2 & ~(unit - 1);
  p = SkipPartialLine(begin + middle);
  layout.line_counts[1] =
      DecodeLines(p, begin + std::min(bytes.size(), middle + kMaxRangeScanBytes),
                  {layout.lines + kTextLinesPerRange, kTextLinesPerRange}, kTextLinesPerRange);
  const Size tail =
      (bytes.size() > kMaxRangeScanBytes ? bytes.size() - kMaxRangeScanBytes : 0) & ~(unit - 1);
  p = tail > 0 ? SkipPartialLine(begin + tail) : begin;
  Span<Str> end_lines(layout.lines + 2 * kTextLinesPerRange, kTextLinesPerRange);
  count = DecodeLines(p, end, end_lines, INT_MAX);
  layout.line_counts[2] = std::min(count, kTextLinesPerRange);
  if (count > kTextLinesPerRange) {
    std::rotate(end_lines.begin(), end_lines.begin() + count % kTextLinesPerRange, end_lines.end());
  }
  return layout;
}

constexpr float kTextLetterSize = 1.6_mm;
constexpr float kTextLinePitch = 2.1_mm;
constexpr Rect kTextRect = Rect::MakeCenterZero(kLongerSide, kLongerSide * 9 / 16);

static ui::Font& TextFont() {
  static auto font = ui::Font::MakeV2(ui::Font::GetNotoSans(), kTextLetterSize);
  return *font;
}

struct TextAdapterToy : ObjectToy {
  BufferUpload upload;
  TextLayout layout;

  TextAdapterToy(ui::Widget* parent, TextAdapter& adapter) : ObjectToy(parent, adapter) {
    observed_monitor = adapter.monitor.load(std::memory_order_relaxed);
  }

  void OnPoll(time::Timer& timer) override {
    if (auto adapter = LockOwner<TextAdapter>()) {
      upload.Poll(*this, adapter->buffer.target, timer);
    }
  }

  Tock Tick(time::Timer& timer) override {
    Tock tock;
    upload.TickFade(timer, tock);
    auto adapter = LockOwner<TextAdapter>();
    if (!adapter) return tock;
    auto src = upload.Acquire(adapter->buffer.target, adapter->buffer->FindInterface(),
                              observed_monitor, tock);
    if (!src) return tock;
    TextFormat format;
    {
      auto lock = std::lock_guard(adapter->mutex);
      format = adapter->format;
    }
    TextLayout next;
    bool read = false;
    ERROR_RECOVERY_TRY {
      next = DecodeText(format, src.bytes);
      read = true;
    }
    ERROR_RECOVERY_CATCH(error) {}
    if (!read || (upload.has_upload && !src.parameters_changed && next == layout)) {
      upload.BackOff(src, timer, tock);
    } else {
      layout = std::move(next);
      upload.Commit(src, tock);
    }
    return tock;
  }

  RRect CoarseBounds() const override { return RRect::MakeSimple(kTextRect, 0); }
  SkPath Shape() const override { return SkPath::Rect(kTextRect); }

  void Draw(SkCanvas& canvas) const override {
    Rect rect = kTextRect;
    float pixel = 1 / canvas.getLocalToDeviceAs3x3().getMaxScale();
    if (layout.ranges == 0) {
      canvas.drawRect(rect, SkPaint(kPaperColor));
    } else {
      constexpr SkColor4f kTextGroundColor = "#f8e7a5"_color4f;
      constexpr SkColor kTextInkColor = "#1e1c26"_color;
      constexpr float kTextMargin = 0.8_mm;
      canvas.drawRect(rect, SkPaint(kTextGroundColor));
      ui::Font& font = TextFont();
      SkPaint ink;
      ink.setColor(kTextInkColor);
      const int lines_per_range = layout.ranges == 1 ? kTextLines : kTextLinesPerRange;
      const float range_height = rect.Height() / layout.ranges;
      const float block_height =
          (lines_per_range - 1) * kTextLinePitch + kTextLetterSize + font.descent;
      canvas.save();
      canvas.clipRect(rect);
      for (int range = 0; range < layout.ranges; ++range) {
        const float first_baseline =
            rect.top - range * range_height - (range_height - block_height) / 2 - kTextLetterSize;
        for (int i = 0; i < layout.line_counts[range]; ++i) {
          canvas.save();
          canvas.translate(rect.left + kTextMargin, first_baseline - i * kTextLinePitch);
          font.DrawText(canvas, layout.lines[range * lines_per_range + i], ink);
          canvas.restore();
        }
      }
      for (int range = 1; range < layout.ranges; ++range) {
        const float y = rect.top - range * range_height;
        canvas.drawRect(Rect(rect.left, y - pixel / 2, rect.right, y + pixel / 2),
                        SkPaint(kSeparatorColor));
      }
      canvas.restore();
    }
    upload.DrawBorder(canvas, rect, pixel);
  }
};

std::unique_ptr<ObjectToy> TextAdapter::MakeToy(ui::Widget* parent) {
  return std::make_unique<TextAdapterToy>(parent, *this);
}

}  // namespace automat::library
