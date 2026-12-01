#pragma once
// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

#include <atomic>
#include <cstdint>
#include <memory>

#include "base.hpp"
#include "buffer.hpp"
#include "color.hpp"
#include "font.hpp"
#include "int.hpp"
#include "interface.hpp"
#include "math.hpp"
#include "object.hpp"

namespace automat::library {

struct SmallBuffer : Object {
  enum class Type : uint8_t {
    Text,
    Unsigned,
    Signed,
    Hexadecimal,
    TypeCount,
  };

  static constexpr StrView kTypeNames[] = {"text", "unsigned", "signed", "hexadecimal"};
  static constexpr int kMaxBytes = 8;

  Type type = Type::Hexadecimal;
  int size = kMaxBytes;

  DEF_INTERFACE(SmallBuffer, InterfaceArgument<Buffer>, buffer, "Buffer")
  static constexpr auto kStyle = Argument::Style::RoutedCable;
  static constexpr bool kVisibleWhenDisconnected = false;
  static constexpr SkColor4f kTint = "#216778"_color4f;
  DEF_END(buffer);

  DEF_INTERFACE(SmallBuffer, Text, text, "Value")
  Str OnGet();
  void OnSet(StrView);
  DEF_END(text);

  DEF_INTERFACE(SmallBuffer, Command, cycle_type, "Cycle type")
  void OnRun() {
    obj->type = (Type)(((int)obj->type + 1) % (int)Type::TypeCount);
    obj->WakeToys();
  }
  DEF_END(cycle_type);

  INTERFACES(buffer_tbl, text_tbl, cycle_type_tbl);

  SmallBuffer(Buffer);
  string_view Name() const override;
  Ptr<Object> OnClone() const override;

  void SerializeState(ObjectSerializer& writer) const override;
  bool DeserializeKey(ObjectDeserializer& d, StrView key) override;

  std::unique_ptr<Toy> MakeToy(ui::Widget* parent) override;
};

// Can be used to edit a short string of bytes as a decimal number / hexadecimal number / short
// UTF-8 string.
struct SmallBufferToy : ObjectToy {
  static ui::Font& GetFont(SmallBuffer::Type);
  static float VerticalMargin();
  static float Height();
  static float Width(Size bytes);

  struct TextField;
  std::unique_ptr<TextField> text_field;
  std::unique_ptr<ui::Widget> type_button;
  SmallBuffer::Type type = SmallBuffer::Type::TypeCount;  // guard value, forces redraw
  Size size = 0;
  Linked<Buffer> shown_buffer;
  const std::atomic<uint32_t>* buffer_monitor = nullptr;
  uint32_t observed_buffer_monitor = 0;

  SmallBufferToy(ui::Widget* parent, SmallBuffer&);
  ~SmallBufferToy();

  RRect CoarseBounds() const override;
  SkPath Shape() const override;
  void OnPoll(time::Timer&) override;
  Tock Tick(time::Timer&) override;
  void Draw(SkCanvas&) const override;
  Vec2AndDir ArgStart(const Interface::Table&) override;
};

}  // namespace automat::library
