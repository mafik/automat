#pragma once
// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

// Warning: coded with a stochastic parrot

#include <cstdint>
#include <memory>
#include <mutex>

#include "argument.hpp"
#include "base.hpp"
#include "buffer.hpp"
#include "color.hpp"
#include "container.hpp"
#include "memory_formats.hpp"
#include "memory_landmarks.hpp"
#include "object.hpp"

namespace automat::library {

struct BufferSlice : Object {
  mutable std::mutex mutex;
  AddressRange range = {0, UINT64_MAX};
  BufferHint hint;

  DEF_INTERFACE(BufferSlice, InterfaceArgument<Buffer>, source, "Source")
  static constexpr auto kStyle = Argument::Style::Cable;
  static constexpr bool kVisibleWhenDisconnected = true;
  static constexpr SkColor4f kTint = "#216778"_color4f;
  void OnCanConnect(Interface end, Status& status);
  DEF_END(source);

  DEF_INTERFACE(BufferSlice, Buffer, buffer, "Buffer")
  Locked<Buffer> OnLock(Span<char>& bytes);
  DEF_END(buffer);

  DEF_INTERFACE(BufferSlice, Container, contents, "Contents")
  DEF_END(contents);

  INTERFACES(source_tbl, buffer_tbl, contents_tbl);

  BufferSlice() = default;
  BufferSlice(Buffer target, AddressRange range, BufferHint hint = {});

  void SetRange(AddressRange new_range);
  AddressRange GetRange() const;

  void SetHint(BufferHint new_hint);
  BufferHint GetHint() const;

  StrView Name() const override { return "Buffer Slice"; }
  Ptr<Object> OnClone() const override;
  void SerializeState(ObjectSerializer&) const override;
  bool DeserializeKey(ObjectDeserializer&, StrView key) override;
  std::unique_ptr<ObjectToy> MakeToy(ui::Widget* parent) override;
};

struct PictureAdapter : Object {
  DEF_INTERFACE(PictureAdapter, InterfaceArgument<Buffer>, buffer, "Buffer")
  static constexpr auto kStyle = Argument::Style::Cable;
  static constexpr bool kVisibleWhenDisconnected = true;
  static constexpr SkColor4f kTint = "#216778"_color4f;
  DEF_END(buffer);

  DEF_INTERFACE(PictureAdapter, Container, contents, "Contents")
  DEF_END(contents);

  INTERFACES(buffer_tbl, contents_tbl);

  mutable std::mutex mutex;
  PictureFormat format;

  PictureAdapter(Buffer, PictureFormat);
  StrView Name() const override { return "Picture Adapter"; }
  Ptr<Object> OnClone() const override;

  void SerializeState(ObjectSerializer& writer) const override;
  bool DeserializeKey(ObjectDeserializer& d, StrView key) override;

  std::unique_ptr<ObjectToy> MakeToy(ui::Widget* parent) override;
};

struct SamplesAdapter : Object {
  DEF_INTERFACE(SamplesAdapter, InterfaceArgument<Buffer>, buffer, "Buffer")
  static constexpr auto kStyle = Argument::Style::Cable;
  static constexpr bool kVisibleWhenDisconnected = true;
  static constexpr SkColor4f kTint = "#216778"_color4f;
  DEF_END(buffer);

  DEF_INTERFACE(SamplesAdapter, Container, contents, "Contents")
  DEF_END(contents);

  INTERFACES(buffer_tbl, contents_tbl);

  mutable std::mutex mutex;
  SamplesFormat format;

  SamplesAdapter(Buffer, SamplesFormat);
  StrView Name() const override { return "Samples Adapter"; }
  Ptr<Object> OnClone() const override;

  void SerializeState(ObjectSerializer& writer) const override;
  bool DeserializeKey(ObjectDeserializer& d, StrView key) override;

  std::unique_ptr<ObjectToy> MakeToy(ui::Widget* parent) override;
};

struct TextAdapter : Object {
  DEF_INTERFACE(TextAdapter, InterfaceArgument<Buffer>, buffer, "Buffer")
  static constexpr auto kStyle = Argument::Style::Cable;
  static constexpr bool kVisibleWhenDisconnected = true;
  static constexpr SkColor4f kTint = "#216778"_color4f;
  DEF_END(buffer);

  DEF_INTERFACE(TextAdapter, Container, contents, "Contents")
  DEF_END(contents);

  INTERFACES(buffer_tbl, contents_tbl);

  mutable std::mutex mutex;
  TextFormat format;

  TextAdapter(Buffer, TextFormat);
  StrView Name() const override { return "Text Adapter"; }
  Ptr<Object> OnClone() const override;

  void SerializeState(ObjectSerializer& writer) const override;
  bool DeserializeKey(ObjectDeserializer& d, StrView key) override;

  std::unique_ptr<ObjectToy> MakeToy(ui::Widget* parent) override;
};

}  // namespace automat::library
