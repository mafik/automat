// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

// Warning: coded with a stochastic parrot

#include "library_adapter.hpp"

#include <include/core/SkCanvas.h>
#include <include/core/SkData.h>
#include <include/core/SkImage.h>
#include <include/core/SkPaint.h>
#include <include/core/SkPath.h>
#include <include/core/SkPixmap.h>
#include <include/core/SkSamplingOptions.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstring>

#include "animation.hpp"
#include "casting.hpp"
#include "deserializer.hpp"
#include "error_recovery.hpp"
#include "format.hpp"
#include "math.hpp"
#include "root_widget.hpp"
#include "time.hpp"
#include "toy.hpp"
#include "units.hpp"

using namespace std::chrono_literals;

namespace automat::library {

constexpr float kLongerSide = 4_cm;
constexpr float kLongestAspect = 8;
constexpr int kSmallestPreviewSide = 16;
constexpr int kLargestPreviewSide = 512;
constexpr int kMaxAdapterWidth = 1024;

constexpr time::Duration kFrame = time::Duration(1s) / 60;
constexpr time::Duration kSizeSettledAfter = 200ms;
constexpr time::Duration kLongestWait = 1s;
constexpr float kWriteFadeSpeed = 1 / time::ToSeconds(time::Duration(200ms));
constexpr int kFetchDurationsPerWait = 4;

constexpr SkColor kPaperColor = "#f2efe7"_color;
constexpr SkColor kAbsentColor = "#bab5ac"_color;
constexpr SkColor4f kReadOnlyBorderColor = "#686e7acc"_color4f;
constexpr SkColor4f kWriteBorderColor = "#e21c28"_color4f;

constexpr StrView kPixelNames[] = {"gray8",  "gray16", "rgb24", "bgr24",
                                   "rgbx32", "bgrx32", "yuv420"};

static_assert(std::endian::native == std::endian::little);

static constexpr uint32_t PixelOf(SkColor color) {
  return SkColorGetR(color) | SkColorGetG(color) << 8 | SkColorGetB(color) << 16 | 0xff000000u;
}

static uint32_t AbsentPixel(int x, int y) {
  return x % 4 == 0 && y % 4 == 0 ? PixelOf(kPaperColor) : PixelOf(kAbsentColor);
}

static SkISize PreviewSize(Rect rect, Rect pixels, bool settled) {
  float longer = std::min<float>(std::max(pixels.Width(), pixels.Height()), kLargestPreviewSide);
  int side =
      std::clamp<int>(settled ? std::floor(longer) : std::bit_ceil((unsigned)std::ceil(longer)),
                      kSmallestPreviewSide, kLargestPreviewSide);
  float ratio = std::min(rect.Width(), rect.Height()) / std::max(rect.Width(), rect.Height());
  int shorter = std::max<int>(1, settled ? std::floor(side * ratio) : std::lround(side * ratio));
  return rect.Width() >= rect.Height() ? SkISize{side, shorter} : SkISize{shorter, side};
}

static void RenderPicture(const PictureFormat& format, Span<const char> bytes, SkPixmap& pixels) {
  using enum PictureFormat::Pixel;
  constexpr int kMaxTaps = 3;
  constexpr uint32_t kWholeWeight = 256;
  constexpr uint32_t kNoColumn = UINT32_MAX;
  constexpr int kClampOffset = 1024;
  static const auto kClamped = [] {
    std::array<uint8_t, 2 * kClampOffset> clamped;
    for (int i = 0; i < 2 * kClampOffset; ++i) clamped[i] = std::clamp(i - kClampOffset, 0, 255);
    return clamped;
  }();
  assert(pixels.colorType() == kRGBA_8888_SkColorType);
  assert(format.width > 0 && format.width <= UINT32_MAX / 4 && format.height > 0 &&
         format.row_stride > 0);
  const int width = pixels.width(), height = pixels.height();
  assert(width > 0 && height > 0 && width <= kMaxAdapterWidth);

  int pixel_size = 1;
  switch (format.pixel) {
    case Gray8:
    case YUV420:
      pixel_size = 1;
      break;
    case Gray16:
      pixel_size = 2;
      break;
    case RGB24:
    case BGR24:
      pixel_size = 3;
      break;
    case RGBX32:
    case BGRX32:
      pixel_size = 4;
      break;
  }
  const bool yuv = format.pixel == YUV420;
  const bool bgr = format.pixel == BGR24 || format.pixel == BGRX32;
  const bool gray = format.pixel == Gray8 || format.pixel == Gray16;
  const int channel_count = gray || yuv ? 1 : 3;
  const int channel_bytes[3] = {format.pixel == Gray16 ? 1 : bgr ? 2 : 0, 1, bgr ? 0 : 2};
  const uint32_t columns_inside_stride =
      std::min<uint64_t>(format.width, format.row_stride / pixel_size);
  const uint32_t chroma_width = (format.width + 1) / 2;
  const uint32_t chroma_height = (format.height + 1) / 2;
  const uint32_t chroma_columns_inside_stride =
      std::min<uint64_t>(chroma_width, format.chroma_row_stride);

  struct Tap {
    uint32_t index;
    uint32_t weight;
  };
  auto AxisTaps = [](uint64_t i, uint64_t pixel_count, uint32_t source_count, uint32_t limit,
                     Tap* taps) {
    double begin = double(i) * source_count / pixel_count;
    double end = double(i + 1) * source_count / pixel_count;
    int n = 0;
    if (end - begin > 2) {
      for (int j = 0; j < 2; ++j) {
        uint32_t index = std::min<uint32_t>(source_count - 1,
                                            (uint32_t)(begin + (end - begin) * (2 * j + 1) / 4));
        if (index < limit) taps[n++] = {index, kWholeWeight / 2};
      }
      return n;
    }
    uint32_t last = std::min<uint32_t>(limit, (uint32_t)std::ceil(end));
    for (uint32_t index = (uint32_t)begin; index < last; ++index) {
      double overlap = std::min(end, index + 1.0) - std::max(begin, double(index));
      uint32_t weight = (uint32_t)std::lround(overlap * kWholeWeight);
      if (weight > 0) taps[n++] = {index, weight};
    }
    return n;
  };

  Tap column_taps[kMaxAdapterWidth][kMaxTaps];
  uint8_t column_tap_counts[kMaxAdapterWidth];
  uint32_t column_weights[kMaxAdapterWidth];
  int tap_slots = 0;
  uint32_t chroma_columns[kMaxAdapterWidth];
  for (int x = 0; x < width; ++x) {
    column_tap_counts[x] = AxisTaps(x, width, format.width, columns_inside_stride, column_taps[x]);
    column_weights[x] = 0;
    for (int k = 0; k < column_tap_counts[x]; ++k) column_weights[x] += column_taps[x][k].weight;
    tap_slots = std::max<int>(tap_slots, column_tap_counts[x]);
    for (int k = 0; k < column_tap_counts[x]; ++k) column_taps[x][k].index *= pixel_size;
    for (int k = column_tap_counts[x]; k < kMaxTaps; ++k) {
      column_taps[x][k] = {column_tap_counts[x] > 0 ? column_taps[x][0].index : 0, 0};
    }
    uint32_t chroma_column =
        std::min<uint32_t>(chroma_width - 1, (uint32_t)((x + 0.5) * format.width / width / 2));
    chroma_columns[x] = chroma_column < chroma_columns_inside_stride ? chroma_column : kNoColumn;
  }

  uint32_t sums[kMaxAdapterWidth][3];
  uint32_t weights[kMaxAdapterWidth];
  uint8_t chroma_found[kMaxAdapterWidth];
  Tap row_taps[kMaxTaps], previous_row_taps[kMaxTaps];
  int previous_row_count = -1;
  uint32_t previous_chroma_row = kNoColumn;
  for (int y = 0; y < height; ++y) {
    uint32_t* out = pixels.writable_addr32(0, y);
    int row_count = AxisTaps(y, height, format.height, format.height, row_taps);
    uint32_t chroma_row =
        std::min<uint32_t>(chroma_height - 1, (uint32_t)((y + 0.5) * format.height / height / 2));
    if (row_count == previous_row_count && (!yuv || chroma_row == previous_chroma_row) &&
        std::equal(row_taps, row_taps + row_count, previous_row_taps,
                   [](Tap a, Tap b) { return a.index == b.index && a.weight == b.weight; })) {
      std::memcpy(out, pixels.writable_addr32(0, y - 1), width * sizeof(uint32_t));
      continue;
    }
    std::copy(row_taps, row_taps + row_count, previous_row_taps);
    previous_row_count = row_count;
    previous_chroma_row = chroma_row;

    std::memset(sums, 0, sizeof(sums[0]) * width);
    std::memset(weights, 0, sizeof(weights[0]) * width);
    std::memset(chroma_found, 0, width);
    uint32_t whole_row_weight = 0;
    uint8_t whole_chroma_planes = 0;
    for (int t = 0; t < row_count; ++t) {
      uint64_t row_offset = uint64_t(row_taps[t].index) * format.row_stride;
      uint64_t row_size = uint64_t(columns_inside_stride) * pixel_size;
      uint32_t row_weight = row_taps[t].weight;
      const uint8_t* row = nullptr;
      if (row_offset < bytes.size() && row_size <= bytes.size() - row_offset) {
        row = (const uint8_t*)bytes.data() + row_offset;
      }
      if (row) {
        whole_row_weight += row_weight;
        if (channel_count == 1) {
          for (int x = 0; x < width; ++x) {
            const Tap* taps = column_taps[x];
            uint32_t sum = 0;
            for (int k = 0; k < tap_slots; ++k) {
              sum += taps[k].weight * row[taps[k].index + channel_bytes[0]];
            }
            sums[x][0] += sum * row_weight;
          }
        } else {
          for (int x = 0; x < width; ++x) {
            const Tap* taps = column_taps[x];
            uint32_t red = 0, green = 0, blue = 0;
            for (int k = 0; k < tap_slots; ++k) {
              const uint8_t* q = row + taps[k].index;
              red += taps[k].weight * q[channel_bytes[0]];
              green += taps[k].weight * q[1];
              blue += taps[k].weight * q[channel_bytes[2]];
            }
            sums[x][0] += red * row_weight;
            sums[x][1] += green * row_weight;
            sums[x][2] += blue * row_weight;
          }
        }
        continue;
      }
      for (int x = 0; x < width; ++x) {
        for (int k = 0; k < column_tap_counts[x]; ++k) {
          Tap column = column_taps[x][k];
          uint64_t offset = row_offset + column.index;
          if (offset >= bytes.size() || pixel_size > bytes.size() - offset) continue;
          const uint8_t* q = (const uint8_t*)bytes.data() + offset;
          uint32_t weight = column.weight * row_weight;
          for (int c = 0; c < channel_count; ++c) sums[x][c] += weight * q[channel_bytes[c]];
          weights[x] += weight;
        }
      }
    }
    if (yuv) {
      for (int plane = 1; plane <= 2; ++plane) {
        int64_t plane_offset = plane == 1 ? format.u_plane_offset : format.v_plane_offset;
        if (plane_offset < 0) continue;
        uint64_t row_offset =
            uint64_t(plane_offset) + uint64_t(chroma_row) * format.chroma_row_stride;
        if (chroma_columns_inside_stride == chroma_width && row_offset < bytes.size() &&
            chroma_width <= bytes.size() - row_offset) {
          const uint8_t* row = (const uint8_t*)bytes.data() + row_offset;
          for (int x = 0; x < width; ++x) sums[x][plane] = row[chroma_columns[x]];
          whole_chroma_planes |= plane;
          continue;
        }
        for (int x = 0; x < width; ++x) {
          if (chroma_columns[x] == kNoColumn) continue;
          uint64_t offset = row_offset + chroma_columns[x];
          if (offset >= bytes.size()) continue;
          sums[x][plane] = (uint8_t)bytes[offset];
          chroma_found[x] |= plane;
        }
      }
    }

    for (int x = 0; x < width; ++x) {
      if (column_tap_counts[x] == 0) {
        out[x] = PixelOf(kPaperColor);
        continue;
      }
      uint32_t weight = weights[x] + column_weights[x] * whole_row_weight;
      if (weight == 0 || (yuv && (chroma_found[x] | whole_chroma_planes) != 3)) {
        out[x] = AbsentPixel(x, y);
        continue;
      }
      double scale = 1.0 / weight;
      auto Average = [&](int channel) { return int(sums[x][channel] * scale + 0.5); };
      int r, g, b;
      if (yuv) {
        int luma = 298 * (Average(0) - 16);
        int u = int(sums[x][1]) - 128, v = int(sums[x][2]) - 128;
        r = (luma + 409 * v + 128) >> 8;
        g = (luma - 100 * u - 208 * v + 128) >> 8;
        b = (luma + 516 * u + 128) >> 8;
      } else if (gray) {
        r = g = b = Average(0);
      } else {
        r = Average(0);
        g = Average(1);
        b = Average(2);
      }
      out[x] = PixelOf(SkColorSetRGB(kClamped[r + kClampOffset], kClamped[g + kClampOffset],
                                     kClamped[b + kClampOffset]));
    }
  }
}

struct AdapterFetch {
  time::SteadyPoint next_fetch = time::SteadyPoint::min();
  time::Duration wait = kFrame;
  float write_alpha = 0;
  uint32_t observed_buffer_monitor = 0;
  uint32_t fetched_adapter_monitor = 0;
  bool buffer_changed = true;
  bool outside_window = false;
  bool parameters_changed = false;
  bool writable = true;
  SkISize size_on_screen = {0, 0};
  time::SteadyPoint size_changed = time::SteadyPoint::min();
};

struct AdapterPixels {
  sk_sp<SkData> buffers[4];
  sk_sp<SkImage> image;
};

static void WakeOnBufferChange(Toy& toy, Interface target, AdapterFetch& fetch,
                               time::Timer& timer) {
  auto buffer = dyn_cast_if_present<Buffer>(target);
  if (!buffer || !buffer.PollChanged(fetch.observed_buffer_monitor)) return;
  fetch.buffer_changed = true;
  if (!fetch.outside_window) toy.WakeAnimationAt(std::max(timer.now, fetch.next_fetch));
}

static bool TryStartFetch(Toy& toy, AdapterFetch& fetch, bool resized, time::Timer& timer,
                          ui::Widget::Tock& tock) {
  if (!SkIRect::Intersects(toy.CoverBoundsInWindowPx(),
                           toy.FindRootWidget().CoverBoundsInWindowPx())) {
    fetch.outside_window = true;
    return false;
  }
  fetch.parameters_changed = resized || toy.observed_monitor != fetch.fetched_adapter_monitor;
  if (!fetch.parameters_changed && !fetch.outside_window) {
    if (!fetch.buffer_changed) return false;
    if (timer.now < fetch.next_fetch) {
      tock.next_tick = std::min(tock.next_tick, fetch.next_fetch);
      return false;
    }
  }
  fetch.fetched_adapter_monitor = toy.observed_monitor;
  return true;
}

static void EndFetch(AdapterFetch& fetch, time::SteadyPoint start, bool changed, time::Timer& timer,
                     ui::Widget::Tock& tock) {
  time::SteadyPoint end = time::SteadyNow();
  fetch.buffer_changed = false;
  fetch.outside_window = false;
  fetch.wait = changed ? kFrame : std::min(2 * fetch.wait, kLongestWait);
  fetch.next_fetch = std::max(timer.now + (changed ? time::Duration(0) : fetch.wait),
                              end + kFetchDurationsPerWait * (end - start));
  if (changed) tock.draw = true;
  if (changed && !fetch.parameters_changed) {
    fetch.write_alpha = 1;
    tock.drawing |= true;
  }
}

static void RenderPixels(Toy& toy, AdapterFetch& fetch, AdapterPixels& pixels, Buffer buffer,
                         SkISize size, time::Timer& timer, ui::Widget::Tock& tock,
                         FnRef<void(Span<const char>, SkPixmap&)> fill) {
  bool resized = !pixels.image || pixels.image->dimensions() != size;
  if (!TryStartFetch(toy, fetch, resized, timer, tock)) return;
  time::SteadyPoint start = time::SteadyNow();
  SkImageInfo info = SkImageInfo::Make(size, kRGBA_8888_SkColorType, kOpaque_SkAlphaType);
  int free = -1;
  {  // Free pixel buffer
    size_t bytes = info.computeMinByteSize();
    auto& buffers = pixels.buffers;
    for (int i = 0; i < (int)std::size(buffers) && free < 0; ++i) {
      if (buffers[i] && buffers[i]->unique() && buffers[i]->size() == bytes) free = i;
    }
    for (int i = 0; i < (int)std::size(buffers) && free < 0; ++i) {
      if (!buffers[i] || buffers[i]->unique()) free = i;
    }
    if (free < 0) free = 0;
    if (!buffers[free] || !buffers[free]->unique() || buffers[free]->size() != bytes) {
      buffers[free] = SkData::MakeUninitialized(bytes);
    }
  }
  SkPixmap fetched(info, pixels.buffers[free]->writable_data(), info.minRowBytes());
  bool read = false;
  {
    BufferGuard guard(buffer);
    fetch.writable = guard.buffer && guard.buffer.table->writable;
    ERROR_RECOVERY_TRY {
      fill(guard.bytes, fetched);
      read = true;
    }
    ERROR_RECOVERY_CATCH(error) {}
  }
  SkPixmap shown;
  bool changed =
      read && (resized || !pixels.image->peekPixels(&shown) ||
               std::memcmp(shown.addr(), fetched.addr(), fetched.computeByteSize()) != 0);
  if (changed) {
    pixels.image = SkImages::RasterFromData(info, pixels.buffers[free], info.minRowBytes());
  }
  EndFetch(fetch, start, changed, timer, tock);
}

static SkISize ScreenPreviewSize(const ui::Widget& toy, Rect rect, AdapterFetch& fetch,
                                 time::Timer& timer, ui::Widget::Tock& tock) {
  Rect pixels = toy.local_to_window.mapRect(rect);
  SkISize size_on_screen = {int(pixels.Width()), int(pixels.Height())};
  if (size_on_screen != fetch.size_on_screen) {
    fetch.size_on_screen = size_on_screen;
    fetch.size_changed = timer.now;
  }
  time::SteadyPoint settled = fetch.size_changed + kSizeSettledAfter;
  if (timer.now < settled) tock.next_tick = std::min(tock.next_tick, settled);
  return PreviewSize(rect, pixels, timer.now >= settled);
}

static void DrawAdapterImage(SkCanvas& canvas, Rect rect, const SkImage* image,
                             SkFilterMode filter_when_smaller) {
  if (image == nullptr) {
    SkPaint paper;
    paper.setColor(kPaperColor);
    canvas.drawRect(rect, paper);
    return;
  }
  Rect on_screen = canvas.getLocalToDeviceAs3x3().mapRect(rect);
  SkSamplingOptions sampling(image->width() <= on_screen.Width() ? SkFilterMode::kNearest
                                                                 : filter_when_smaller);
  canvas.save();
  canvas.translate(rect.left, rect.top);
  canvas.scale(rect.Width() / image->width(), -rect.Height() / image->height());
  canvas.drawImage(image, 0, 0, sampling);
  canvas.restore();
}

static void DrawBorder(SkCanvas& canvas, Rect rect, const AdapterFetch& fetch) {
  float pixel = 1 / canvas.getLocalToDeviceAs3x3().getMaxScale();
  SkPaint paint;
  paint.setStyle(SkPaint::kStroke_Style);
  paint.setStrokeWidth(pixel);
  if (!fetch.writable) {
    paint.setColor4f(kReadOnlyBorderColor);
    canvas.drawRect(rect.Inset(pixel / 2), paint);
  }
  if (fetch.write_alpha > 0) {
    paint.setColor4f(kWriteBorderColor);
    paint.setAlphaf(fetch.write_alpha);
    canvas.drawRect(rect.Inset(pixel / 2), paint);
  }
}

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

struct PictureAdapterToy : ObjectToy {
  PictureFormat format;
  AdapterFetch fetch;
  AdapterPixels pixels;

  PictureAdapterToy(ui::Widget* parent, PictureAdapter& adapter) : ObjectToy(parent, adapter) {}

  Rect PictureRect() const {
    float aspect = format.width > 0 && format.height > 0 ? float(format.width) / format.height : 1;
    aspect = std::clamp(aspect, 1 / kLongestAspect, kLongestAspect);
    return aspect >= 1 ? Rect::MakeCenterZero(kLongerSide, kLongerSide / aspect)
                       : Rect::MakeCenterZero(kLongerSide * aspect, kLongerSide);
  }

  void OnPoll(time::Timer& timer) override {
    auto adapter = LockOwner<PictureAdapter>();
    if (!adapter) return;
    WakeOnBufferChange(*this, adapter->buffer.target.Unsafe(), fetch, timer);
  }

  void TransformUpdated(time::Timer& timer) override { WakeAnimationAt(timer.now); }

  Tock Tick(time::Timer& timer) override {
    Tock tock;
    tock.drawing |= animation::LinearApproach(0, timer.d, kWriteFadeSpeed, fetch.write_alpha);
    auto adapter = LockOwner<PictureAdapter>();
    if (!adapter) return tock;
    PictureFormat new_format;
    {
      auto lock = std::lock_guard(adapter->mutex);
      new_format = adapter->format;
    }
    if (new_format != format) {
      format = new_format;
      tock |= Tock::Shape;
    }
    auto buffer = adapter->buffer->FindInterface();
    if (!buffer || format.width == 0 || format.height == 0 || format.row_stride == 0) return tock;
    SkISize size = ScreenPreviewSize(*this, PictureRect(), fetch, timer, tock);
    size = {std::min<int>(size.width(), format.width), std::min<int>(size.height(), format.height)};
    RenderPixels(*this, fetch, pixels, buffer, size, timer, tock,
                 [&](Span<const char> bytes, SkPixmap& out) { RenderPicture(format, bytes, out); });
    return tock;
  }

  RRect CoarseBounds() const override { return RRect::MakeSimple(PictureRect(), 0); }
  SkPath Shape() const override { return SkPath::Rect(PictureRect()); }

  void Draw(SkCanvas& canvas) const override {
    DrawAdapterImage(canvas, PictureRect(), pixels.image.get(), SkFilterMode::kLinear);
    DrawBorder(canvas, PictureRect(), fetch);
  }
};

std::unique_ptr<ObjectToy> PictureAdapter::MakeToy(ui::Widget* parent) {
  return std::make_unique<PictureAdapterToy>(parent, *this);
}

}  // namespace automat::library
