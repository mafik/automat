// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

#include "library_primitive_adapter.hpp"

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

PrimitiveAdapter::PrimitiveAdapter(Buffer target) { buffer->Connect(target); }

string_view PrimitiveAdapter::Name() const { return "Primitive Adapter"; }

Ptr<Object> PrimitiveAdapter::OnClone() const {
  auto ret = MAKE_PTR(PrimitiveAdapter, buffer->FindInterface());
  ret->type = type;
  ret->size = size;
  return ret;
}

Str PrimitiveAdapter::text_Impl::OnGet() {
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

void PrimitiveAdapter::text_Impl::OnSet(StrView text) {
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

void PrimitiveAdapter::SerializeState(ObjectSerializer& writer) const {
  writer.Key("value_type");
  StrView name = kTypeNames[(int)type];
  writer.String(name.data(), name.size());
}

bool PrimitiveAdapter::DeserializeKey(ObjectDeserializer& d, StrView key) {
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

using Type = PrimitiveAdapter::Type;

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
    auto primitive_adapter =
        static_cast<PrimitiveAdapterToy&>(*parent).LockOwner<PrimitiveAdapter>();
    return primitive_adapter ? primitive_adapter->cycle_type.Bind() : Interface();
  }
};

}  // namespace

struct PrimitiveAdapterToy::TextField : ui::TextFieldBase {
  TextField(PrimitiveAdapterToy& toy, PrimitiveAdapter& primitive_adapter)
      : TextFieldBase(&toy, primitive_adapter, PrimitiveAdapter::text_tbl) {}
  SkPath Shape() const override;
  void Draw(SkCanvas&) const override;
  int IndexFromPosition(float x) const override;
  Vec2 PositionFromIndex(int index) const override;
};

std::unique_ptr<ObjectToy> PrimitiveAdapter::MakeToy(ui::Widget* parent) {
  return std::make_unique<PrimitiveAdapterToy>(parent, *this);
}

PrimitiveAdapterToy::PrimitiveAdapterToy(ui::Widget* parent, PrimitiveAdapter& primitive_adapter)
    : ObjectToy(parent, primitive_adapter),
      text_field(new TextField(*this, primitive_adapter)),
      type_button(new TypeButton(this, kTypeTextPath)),
      size(primitive_adapter.size) {
  layers.OrderInside(type_button.get());
  layers.OrderInside(text_field.get());
}

PrimitiveAdapterToy::~PrimitiveAdapterToy() = default;

ui::Font& PrimitiveAdapterToy::GetFont(Type type) {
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
      max_text_height =
          std::max(max_text_height, PrimitiveAdapterToy::GetFont((Type)i).letter_height);
    }
    return max_text_height;
  }();
  return max_text_height;
}

float PrimitiveAdapterToy::VerticalMargin() {
  static const float vertical_margin = MaxTextHeight() + ui::kMargin * 2 < ui::kMinimalTouchableSize
                                           ? (ui::kMinimalTouchableSize - MaxTextHeight()) / 2
                                           : ui::kMargin;
  return vertical_margin;
}

float PrimitiveAdapterToy::Height() {
  static const float height =
      std::max(MaxTextHeight() + ui::kMargin * 2, ui::kMinimalTouchableSize);
  return height;
}

float PrimitiveAdapterToy::Width(Size bytes) {
  static const auto widths = [] {
    std::array<float, PrimitiveAdapter::kMaxBytes + 1> widths;
    for (Size bytes = 0; bytes <= PrimitiveAdapter::kMaxBytes; bytes++) {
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
  assert(bytes <= PrimitiveAdapter::kMaxBytes);
  return widths[bytes];
}

void PrimitiveAdapterToy::OnPoll(time::Timer& timer) {
  text_field->Poll(timer);
  if (buffer_monitor == nullptr) return;
  uint32_t current = buffer_monitor->load(std::memory_order_relaxed);
  if (current == observed_buffer_monitor) return;
  observed_buffer_monitor = current;
  WakeAnimationAt(timer.last);
}

ui::Tock PrimitiveAdapterToy::Tick(time::Timer&) {
  Tock tock;
  text_field->WakeAnimation();
  Size new_size = 0;
  if (auto primitive_adapter = LockOwner<PrimitiveAdapter>()) {
    if (primitive_adapter->buffer.target != shown_buffer) {
      shown_buffer = primitive_adapter->buffer.target;
      auto buffer = shown_buffer.Lock();
      buffer_monitor = buffer && buffer.table->monitor ? buffer.table->monitor(buffer) : nullptr;
    }
    auto new_type = primitive_adapter->type;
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
    new_size = primitive_adapter->size;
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

void PrimitiveAdapterToy::Draw(SkCanvas& canvas) const {
  SkPaint background_paint;
  background_paint.setColor(SK_ColorWHITE);
  auto shape = Shape();
  canvas.drawPath(shape, background_paint);
  BakeChildren(canvas);
}

RRect PrimitiveAdapterToy::CoarseBounds() const {
  return RRect::MakeSimple(
      Rect::MakeAtZero<::LeftX, ::BottomY>(Width(size), Height()).MoveBy({0, -VerticalMargin()}),
      Height() / 2);
}

SkPath PrimitiveAdapterToy::Shape() const { return SkPath::RRect(CoarseBounds().sk); }

Vec2AndDir PrimitiveAdapterToy::ArgStart(const Interface::Table& arg) {
  if (&arg == &PrimitiveAdapter::buffer_tbl) {
    return Vec2AndDir{.pos = CoarseBounds().rect.LeftCenter(), .dir = 180_deg};
  }
  return ObjectToy::ArgStart(arg);
}

SkPath PrimitiveAdapterToy::TextField::Shape() const {
  return static_cast<PrimitiveAdapterToy&>(*parent).Shape();
}

void PrimitiveAdapterToy::TextField::Draw(SkCanvas& canvas) const {
  auto& toy = static_cast<PrimitiveAdapterToy&>(*parent);
  SkPaint text_paint;
  text_paint.setColor(SK_ColorBLACK);
  auto& font = GetFont(toy.type);
  canvas.translate(ui::kMargin, 0);
  font.DrawText(canvas, text, text_paint);
}

static constexpr Vec2 kTextPos = {ui::kMargin, 0};

int PrimitiveAdapterToy::TextField::IndexFromPosition(float local_x) const {
  auto& toy = static_cast<PrimitiveAdapterToy&>(*parent);
  return GetFont(toy.type).IndexFromPosition(text, local_x - kTextPos.x);
}
Vec2 PrimitiveAdapterToy::TextField::PositionFromIndex(int index) const {
  auto& toy = static_cast<PrimitiveAdapterToy&>(*parent);
  return kTextPos + Vec2(GetFont(toy.type).PositionFromIndex(text, index), 0);
}

}  // namespace automat::library
