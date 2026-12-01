// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

#include "library_small_buffer.hpp"

#include <include/core/SkPath.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <charconv>
#include <cstring>

#include "base.hpp"
#include "buffer.hpp"
#include "format.hpp"
#include "log.hpp"
#include "object.hpp"
#include "svg.hpp"
#include "text_field.hpp"
#include "ui_button.hpp"
#include "ui_constants.hpp"
#include "ui_shape_widget.hpp"

namespace automat::library {

SmallBuffer::SmallBuffer(Buffer target) { buffer->Connect(target); }

string_view SmallBuffer::Name() const { return "Small Buffer"; }

Ptr<Object> SmallBuffer::OnClone() const {
  auto ret = MAKE_PTR(SmallBuffer, buffer->FindInterface());
  ret->type = type;
  ret->size = size;
  return ret;
}

Str SmallBuffer::text_Impl::OnGet() {
  auto target = obj->buffer->FindInterface();
  if (!target) return {};
  Str bytes;
  {
    BufferGuard guard(target);
    auto span = guard.bytes.first(std::min<Size>(guard.bytes.size(), kMaxBytes));
    bytes = Str(span.data(), std::min<Size>(obj->size, span.size()));
  }
  if (bytes.empty()) return {};
  auto type = obj->type;
  if (type == Type::Text) {
    Str text = bytes;
    while (text.ends_with('\0')) {
      text.pop_back();
    }
    return text;
  }
  uint64_t value = 0;
  memcpy(&value, bytes.data(), bytes.size());
  if (type == Type::Signed) {
    int shift = 64 - 8 * bytes.size();
    return f("{}", (int64_t)(value << shift) >> shift);
  }
  if (type == Type::Unsigned) return f("{}", value);
  if (type == Type::Hexadecimal) return f("{:x}", value);
  return f("(type={}?)", (int)type);
}

void SmallBuffer::text_Impl::OnSet(StrView text) {
  auto target = obj->buffer->FindInterface();
  if (!target) return;
  auto type = obj->type;
  {
    BufferGuard guard(target);
    if (!guard.buffer || !guard.buffer.table->writable || guard.bytes.empty()) return;
    guard.written = true;
    auto span = guard.bytes.first(std::min<Size>(guard.bytes.size(), kMaxBytes));
    Size value_bytes = std::min<Size>(obj->size, span.size());
    uint64_t unsigned_max = UINT64_MAX >> (64 - 8 * value_bytes);
    if (type == Type::Text) {
      size_t n = std::min(value_bytes, text.size());
      memcpy(span.data(), text.data(), n);
      if (n < span.size()) {
        memset(span.data() + n, 0, span.size() - n);
      }
    } else if (type == Type::Signed) {
      int64_t value = 0;
      std::from_chars(text.data(), text.data() + text.size(), value);
      int64_t max = unsigned_max >> 1;
      value = std::clamp(value, -max - 1, max);
      memcpy(span.data(), &value, span.size());
    } else if (type == Type::Unsigned) {
      uint64_t value = 0;
      std::from_chars(text.data(), text.data() + text.size(), value);
      value = std::min(value, unsigned_max);
      memcpy(span.data(), &value, span.size());
    } else if (type == Type::Hexadecimal) {
      uint64_t value = 0;
      std::from_chars(text.data(), text.data() + text.size(), value, 16);
      value = std::min(value, unsigned_max);
      memcpy(span.data(), &value, span.size());
    } else {
      ERROR << "Unsupported buffer type " << (int)type;
    }
  }
  obj->WakeToys();
}

void SmallBuffer::SerializeState(ObjectSerializer& writer) const {
  writer.Key("value_type");
  StrView name = kTypeNames[(int)type];
  writer.String(name.data(), name.size());
}

bool SmallBuffer::DeserializeKey(ObjectDeserializer& d, StrView key) {
  if (key == "value_type") {
    Status status;
    Str type_name;
    d.Get(type_name, status);
    auto found = std::find(std::begin(kTypeNames), std::end(kTypeNames), type_name);
    if (!OK(status)) {
      AppendErrorMessage(status) += "Value type must be a string";
    } else if (found == std::end(kTypeNames)) {
      AppendErrorMessage(status) += "Unknown value type";
    } else {
      type = (Type)(found - std::begin(kTypeNames));
    }
    if (!OK(status)) {
      ReportError(status.ToStr());
    }
    return true;
  }
  return false;
}

static const SkPath kTypeUnsignedPath = PathFromSVG(kTypeUnsignedSVG, SVGUnit_Millimeters);
static const SkPath kTypeSignedPath = PathFromSVG(kTypeSignedSVG, SVGUnit_Millimeters);
static const SkPath kTypeHexPath = PathFromSVG(kTypeHexSVG, SVGUnit_Millimeters);
static const SkPath kTypeTextPath = PathFromSVG(kTypeTextSVG, SVGUnit_Millimeters);

namespace {

using Type = SmallBuffer::Type;

struct TypeButton : ui::ShapeWidget {
  ui::Clickable clickable;
  // SkRRect RRect() const override {
  //   return SkRRect::MakeOval(SkRect::MakeXYWH(-4_mm, -4_mm, 8_mm, 8_mm));
  // }

  TypeButton(ui::Widget* parent, SkPath path) : ShapeWidget(parent, path), clickable(*this) {}

  void PointerHover(ui::Pointer& p) override { clickable.PointerHover(p); }
  void PointerUnhover(ui::Pointer& p) override { clickable.PointerUnhover(p); }
  Tock Tick(time::Timer& t) override { return clickable.Tick(t); }
  Interface FindOption(ui::Pointer&, ui::ActionTrigger trigger) override {
    if (trigger != ui::PointerButton::Left) return {};
    auto small_buffer = static_cast<SmallBufferToy&>(*parent).LockOwner<SmallBuffer>();
    return small_buffer ? small_buffer->cycle_type.Bind() : Interface();
  }
};

}  // namespace

struct SmallBufferToy::TextField : ui::TextFieldBase {
  TextField(SmallBufferToy& toy, SmallBuffer& small_buffer)
      : TextFieldBase(&toy, small_buffer, SmallBuffer::text_tbl) {}
  SkPath Shape() const override;
  void Draw(SkCanvas&) const override;
  int IndexFromPosition(float x) const override;
  Vec2 PositionFromIndex(int index) const override;
};

std::unique_ptr<ObjectToy> SmallBuffer::MakeToy(ui::Widget* parent) {
  return std::make_unique<SmallBufferToy>(parent, *this);
}

SmallBufferToy::SmallBufferToy(ui::Widget* parent, SmallBuffer& small_buffer)
    : ObjectToy(parent, small_buffer),
      text_field(new TextField(*this, small_buffer)),
      type_button(new TypeButton(this, kTypeTextPath)),
      size(small_buffer.size) {
  layers.OrderInside(type_button.get());
  layers.OrderInside(text_field.get());
}

SmallBufferToy::~SmallBufferToy() = default;

ui::Font& SmallBufferToy::GetFont(Type type) {
  if (type == Type::TypeCount) {
    return ui::GetFont();
  }
  constexpr float kFontSize = 4_mm;
  switch (type) {
    case Type::Text:
      static auto text_font = ui::Font::MakeV2(ui::Font::GetGrenzeRegular(), kFontSize);
      return *text_font;
    case Type::Signed:
      static auto signed_font = ui::Font::MakeV2(ui::Font::GetComputerModernRoman(), kFontSize);
      return *signed_font;
    case Type::Unsigned:
      static auto number_font = ui::Font::MakeV2(ui::Font::GetComputerModernConcrete(), kFontSize);
      return *number_font;
    case Type::Hexadecimal:
      static auto hex_font = ui::Font::MakeV2(ui::Font::GetHeavyData(), kFontSize);
      return *hex_font;
    default:
      return *text_font;
  }
}

static float MaxTextHeight() {
  static const float max_text_height = [] {
    float max_text_height = 0;
    for (int i = 0; i < (int)Type::TypeCount; i++) {
      max_text_height = std::max(max_text_height, SmallBufferToy::GetFont((Type)i).letter_height);
    }
    return max_text_height;
  }();
  return max_text_height;
}

float SmallBufferToy::VerticalMargin() {
  static const float vertical_margin = MaxTextHeight() + ui::kMargin * 2 < ui::kMinimalTouchableSize
                                           ? (ui::kMinimalTouchableSize - MaxTextHeight()) / 2
                                           : ui::kMargin;
  return vertical_margin;
}

float SmallBufferToy::Height() {
  static const float height =
      std::max(MaxTextHeight() + ui::kMargin * 2, ui::kMinimalTouchableSize);
  return height;
}

float SmallBufferToy::Width(Size bytes) {
  static const auto widths = [] {
    std::array<float, SmallBuffer::kMaxBytes + 1> widths;
    for (Size bytes = 0; bytes <= SmallBuffer::kMaxBytes; bytes++) {
      float width = ui::kMinimalTouchableSize;
      for (int type_i = 0; type_i < (int)Type::TypeCount; type_i++) {
        auto type = (Type)type_i;
        std::string sample_text = "";
        switch (type) {
          case Type::Text:
            sample_text = std::string(bytes, 'W');
            break;
          case Type::Signed:
          case Type::Unsigned: {
            uint64_t value = 0;
            for (int i = 0; i < bytes; i++) {
              value = (value << 8) | 0xff;
            }
            sample_text = std::to_string(value);
          } break;
          case Type::Hexadecimal: {
            for (int i = 0; i < bytes; i++) {
              sample_text += f("{:02x}", (uint8_t)0xff);
            }
            break;
          }
          default:
            break;
        }
        width = std::max(width, GetFont(type).MeasureText(sample_text));
      }
      float button_size = MaxTextHeight();
      width += ui::kMargin + button_size;
      width += ui::kMargin * 2;
      widths[bytes] = width;
    }
    return widths;
  }();
  assert(bytes <= SmallBuffer::kMaxBytes);
  return widths[bytes];
}

void SmallBufferToy::OnPoll(time::Timer& timer) {
  text_field->Poll(timer);
  if (buffer_monitor == nullptr) return;
  uint32_t current = buffer_monitor->load(std::memory_order_relaxed);
  if (current == observed_buffer_monitor) return;
  observed_buffer_monitor = current;
  WakeAnimationAt(timer.last);
}

ui::Tock SmallBufferToy::Tick(time::Timer&) {
  Tock tock;
  text_field->WakeAnimation();
  Size new_size = 0;
  if (auto small_buffer = LockOwner<SmallBuffer>()) {
    if (small_buffer->buffer.target != shown_buffer) {
      shown_buffer = small_buffer->buffer.target;
      auto buffer = shown_buffer.Lock();
      buffer_monitor = buffer && buffer.table->monitor ? buffer.table->monitor(buffer) : nullptr;
    }
    auto new_type = small_buffer->type;
    if (type != new_type) {
      type = new_type;
      text_field->RedrawThisFrame();
      auto& shape_widget = static_cast<TypeButton&>(*type_button);
      switch (new_type) {
        case Type::Unsigned:
          shape_widget.path = kTypeUnsignedPath;
          break;
        case Type::Signed:
          shape_widget.path = kTypeSignedPath;
          break;
        case Type::Hexadecimal:
          shape_widget.path = kTypeHexPath;
          break;
        case Type::Text:
          shape_widget.path = kTypeTextPath;
          break;
        default:
          break;
      }
      shape_widget.WakeAnimation();
    }
    new_size = small_buffer->size;
  }
  if (new_size != size) {
    size = new_size;
    text_field->shape_invalid = true;
    tock |= Tock::Shape;
  }

  auto shape = Shape();
  auto bounds = shape.getBounds();

  type_button->local_to_parent =
      SkM44::Translate(bounds.right() - 4_mm, bounds.centerY()).preScale(0.666, 0.666);
  if (shown_buffer && buffer_monitor == nullptr) tock |= Tock::Ing;
  return tock;
}

void SmallBufferToy::Draw(SkCanvas& canvas) const {
  SkPaint background_paint;
  background_paint.setColor(SK_ColorWHITE);
  auto shape = Shape();
  canvas.drawPath(shape, background_paint);
  BakeChildren(canvas);
}

RRect SmallBufferToy::CoarseBounds() const {
  return RRect::MakeSimple(
      Rect::MakeAtZero<::LeftX, ::BottomY>(Width(size), Height()).MoveBy({0, -VerticalMargin()}),
      Height() / 2);
}

SkPath SmallBufferToy::Shape() const { return SkPath::RRect(CoarseBounds().sk); }

Vec2AndDir SmallBufferToy::ArgStart(const Interface::Table& arg) {
  if (&arg == &SmallBuffer::buffer_tbl) {
    return Vec2AndDir{.pos = CoarseBounds().rect.LeftCenter(), .dir = 180_deg};
  }
  return ObjectToy::ArgStart(arg);
}

SkPath SmallBufferToy::TextField::Shape() const {
  return static_cast<SmallBufferToy&>(*parent).Shape();
}

void SmallBufferToy::TextField::Draw(SkCanvas& canvas) const {
  auto& toy = static_cast<SmallBufferToy&>(*parent);
  SkPaint text_paint;
  text_paint.setColor(SK_ColorBLACK);
  auto& font = GetFont(toy.type);
  canvas.translate(ui::kMargin, 0);
  font.DrawText(canvas, text, text_paint);
}

static constexpr Vec2 kTextPos = {ui::kMargin, 0};

int SmallBufferToy::TextField::IndexFromPosition(float local_x) const {
  auto& toy = static_cast<SmallBufferToy&>(*parent);
  return GetFont(toy.type).IndexFromPosition(text, local_x - kTextPos.x);
}
Vec2 SmallBufferToy::TextField::PositionFromIndex(int index) const {
  auto& toy = static_cast<SmallBufferToy&>(*parent);
  return kTextPos + Vec2(GetFont(toy.type).PositionFromIndex(text, index), 0);
}

}  // namespace automat::library
