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
#include "memory_landmarks.hpp"
#include "object.hpp"

namespace automat::library {

struct BufferSlice : Object {
  mutable std::mutex mutex;
  AddressRange range = {0, UINT64_MAX};

  DEF_INTERFACE(BufferSlice, InterfaceArgument<Buffer>, source, "Source")
  static constexpr auto kStyle = Argument::Style::Cable;
  static constexpr bool kVisibleWhenDisconnected = true;
  static constexpr SkColor4f kTint = "#216778"_color4f;
  void OnCanConnect(Interface end, Status& status);
  DEF_END(source);

  DEF_INTERFACE(BufferSlice, Buffer, buffer, "Buffer")
  Locked<Buffer> OnLock(Span<char>& bytes);
  DEF_END(buffer);

  INTERFACES(source_tbl, buffer_tbl);

  BufferSlice() = default;
  BufferSlice(Buffer target, AddressRange range);

  void SetRange(AddressRange new_range);
  AddressRange GetRange() const;

  StrView Name() const override { return "Buffer Slice"; }
  Ptr<Object> OnClone() const override;
  void SerializeState(ObjectSerializer&) const override;
  bool DeserializeKey(ObjectDeserializer&, StrView key) override;
  std::unique_ptr<ObjectToy> MakeToy(ui::Widget* parent) override;
};

}  // namespace automat::library
