#pragma once
// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

// Warning: coded with a stochastic parrot

#include <mutex>

#include "base.hpp"
#include "buffer.hpp"
#include "color.hpp"
#include "container.hpp"
#include "memory_formats.hpp"

namespace automat::library {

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
  string_view Name() const override;
  Ptr<Object> OnClone() const override;

  void SerializeState(ObjectSerializer& writer) const override;
  bool DeserializeKey(ObjectDeserializer& d, StrView key) override;

  std::unique_ptr<ObjectToy> MakeToy(ui::Widget* parent) override;
};

}  // namespace automat::library
