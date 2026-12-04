#pragma once
// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

// Warning: coded with a stochastic parrot

#include <cstdint>

namespace automat {

struct PictureFormat {
  enum class Pixel : uint8_t { Gray8, Gray16, RGB24, BGR24, RGBX32, BGRX32, YUV420 };

  Pixel pixel = Pixel::Gray8;
  uint32_t row_stride = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t chroma_row_stride = 0;
  int64_t u_plane_offset = 0;
  int64_t v_plane_offset = 0;

  bool operator==(const PictureFormat&) const = default;
};

struct BufferHint {
  enum class Kind : uint8_t { Data, Code, Compressed, Pointers };

  Kind kind = Kind::Data;
  uint32_t period = 0;

  bool operator==(const BufferHint&) const = default;
};

}  // namespace automat
