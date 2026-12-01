// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

// Warning: coded with a stochastic parrot

#include "library_buffer_slice.hpp"

#include <include/core/SkCanvas.h>
#include <include/core/SkColor.h>
#include <include/core/SkPaint.h>
#include <include/core/SkPath.h>

#include <algorithm>

#include "deserializer.hpp"
#include "font.hpp"
#include "format.hpp"
#include "math.hpp"
#include "status.hpp"
#include "ui_constants.hpp"

namespace automat::library {

BufferSlice::BufferSlice(Buffer target, AddressRange range) : range(range) {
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
  auto copy = MAKE_PTR(BufferSlice);
  copy->range = GetRange();
  return copy;
}

void BufferSlice::SerializeState(ObjectSerializer& writer) const {
  AddressRange saved = GetRange();
  writer.Key("range");
  writer.StartArray();
  writer.Uint64(saved.begin);
  writer.Uint64(saved.end);
  writer.EndArray();
}

bool BufferSlice::DeserializeKey(ObjectDeserializer& d, StrView key) {
  if (key != "range") return false;
  AddressRange loaded = {0, UINT64_MAX};
  uint64_t* ends[] = {&loaded.begin, &loaded.end};
  Status status;
  for (int i : ArrayView(d, status)) {
    if (i < 2) {
      d.Get(*ends[i], status);
    } else {
      d.Skip();
    }
  }
  if (!OK(status)) {
    ReportError(status.ToStr());
    return true;
  }
  SetRange(loaded);
  return true;
}

static Str RangeText(AddressRange range) {
  if (range.end == UINT64_MAX) return f("[{:#x}, end)", range.begin);
  return f("[{:#x}, {:#x})", range.begin, range.end);
}

struct BufferSliceToy : ObjectToy {
  Str name;
  Str range_text;

  BufferSliceToy(ui::Widget* parent, BufferSlice& slice)
      : ObjectToy(parent, slice), name(slice.Name()), range_text(RangeText(slice.GetRange())) {}

  RRect CoarseBounds() const override {
    auto& font = ui::GetFont();
    float line_height = font.letter_height + font.descent;
    float width = std::max(font.MeasureText(name), font.MeasureText(range_text)) + 2 * ui::kMargin;
    float height = 2 * line_height + 3 * ui::kMargin;
    return RRect::MakeSimple(Rect::MakeCornerZero(width, height), ui::kMargin);
  }

  SkPath Shape() const override { return SkPath::RRect(CoarseBounds().sk); }

  Tock Tick(time::Timer&) override {
    auto slice = LockOwner<BufferSlice>();
    if (!slice) return {};
    Str text = RangeText(slice->GetRange());
    if (text == range_text) return {};
    range_text = std::move(text);
    return Tock::Shape;
  }

  void Draw(SkCanvas& canvas) const override {
    RRect bounds = CoarseBounds();
    SkPaint background;
    background.setColor(SK_ColorWHITE);
    canvas.drawRRect(bounds.sk, background);
    float border_width = ui::kBorderWidth / 2;
    SkPaint border;
    border.setStroke(true);
    border.setStrokeWidth(border_width);
    border.setColor4f(BufferSlice::source_tbl.tint);
    canvas.drawRRect(bounds.Outset(-border_width / 2).sk, border);
    SkPaint text_paint;
    text_paint.setColor(SK_ColorBLACK);
    auto& font = ui::GetFont();
    float line_height = font.letter_height + font.descent;
    canvas.save();
    canvas.translate(ui::kMargin, ui::kMargin + font.descent);
    font.DrawText(canvas, range_text, text_paint);
    canvas.translate(0, line_height + ui::kMargin);
    font.DrawText(canvas, name, text_paint);
    canvas.restore();
  }

  Vec2AndDir ArgStart(const Interface::Table& arg) override {
    if (&arg == &BufferSlice::source_tbl) {
      return Vec2AndDir{.pos = CoarseBounds().rect.LeftCenter(), .dir = 180_deg};
    }
    return ObjectToy::ArgStart(arg);
  }
};

std::unique_ptr<ObjectToy> BufferSlice::MakeToy(ui::Widget* parent) {
  return std::make_unique<BufferSliceToy>(parent, *this);
}

}  // namespace automat::library
