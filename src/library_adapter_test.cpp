// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

// Warning: coded with a stochastic parrot

#include "library_adapter.hpp"

#include <rapidjson/stringbuffer.h>

#include "buffer.hpp"
#include "deserializer.hpp"
#include "gtest.hpp"
#include "library_buffer_slice.hpp"
#include "object.hpp"
#include "status.hpp"

using namespace automat;
using library::BufferSlice;
using library::PictureAdapter;

namespace {

struct PlainBuffer : Object {
  Span<char> bytes;

  DEF_INTERFACE(PlainBuffer, Buffer, buffer, "Buffer")
  Locked<Buffer> OnLock(Span<char>& bytes) {
    bytes = obj->bytes;
    return AcquireLocked(obj->buffer.Bind());
  }
  DEF_END(buffer);

  INTERFACES(buffer_tbl);

  PlainBuffer(Span<char> bytes) : bytes(bytes) {}

  Ptr<Object> OnClone() const override { return MAKE_PTR(PlainBuffer, bytes); }
};

TEST(AdapterTest, CloneWithHiddenSlice) {
  char bytes[] = "0123456789";
  auto source = MAKE_PTR(PlainBuffer, Span<char>(bytes, 10));
  auto slice = MAKE_PTR(BufferSlice, source->buffer.Bind(), AddressRange{2, 6});
  auto adapter = MAKE_PTR(PictureAdapter, slice->buffer.Bind(), PictureFormat{});
  adapter->contents->Insert(slice);
  {
    BufferGuard guard(adapter->buffer->FindInterface());
    EXPECT_EQ(Str(guard.bytes.data(), guard.bytes.size()), "2345");
  }

  Ptr<Object> copy = adapter->Clone();
  auto& adapter_copy = dynamic_cast<PictureAdapter&>(*copy);
  Object* slice_copy = nullptr;
  adapter_copy.contents->Each([&](Object& item) {
    slice_copy = &item;
    return LoopControl::Continue;
  });
  ASSERT_NE(slice_copy, nullptr);
  EXPECT_NE(slice_copy, slice.Get());
  EXPECT_EQ(adapter_copy.buffer->FindInterface().object_ptr, slice_copy);
  BufferGuard guard(adapter_copy.buffer->FindInterface());
  EXPECT_EQ(Str(guard.bytes.data(), guard.bytes.size()), "2345");
}

TEST(AdapterTest, SerializeFormat) {
  PictureFormat format = {.pixel = PictureFormat::Pixel::YUV420,
                          .row_stride = 1920,
                          .width = 1920,
                          .height = 1080,
                          .chroma_row_stride = 960,
                          .u_plane_offset = 1920 * 1080,
                          .v_plane_offset = 1920 * 1080 + 960 * 540};
  auto adapter = MAKE_PTR(PictureAdapter, Buffer{}, format);
  rapidjson::StringBuffer json;
  ObjectSerializer writer(json);
  writer.StartObject();
  adapter->SerializeState(writer);
  writer.EndObject();

  auto loaded = MAKE_PTR(PictureAdapter, Buffer{}, PictureFormat{});
  rapidjson::StringStream stream(json.GetString());
  ObjectDeserializer d(stream);
  Status status;
  for (auto& key : ObjectView(d, status)) {
    EXPECT_TRUE(loaded->DeserializeKey(d, key));
  }
  EXPECT_TRUE(OK(status)) << status.ToStr();
  EXPECT_EQ(loaded->format, format);
}

}  // namespace
