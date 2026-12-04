// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

// Warning: coded with a stochastic parrot

#include "buffer.hpp"

#include <rapidjson/stringbuffer.h>

#include "base.hpp"
#include "command.hpp"
#include "deserializer.hpp"
#include "gtest.hpp"
#include "library_buffer_adapters.hpp"
#include "object.hpp"
#include "sync.hpp"

using namespace automat;
using library::BufferSlice;

namespace {

struct CountingBuffer : Object {
  char bytes[16] = {};
  Str calls;

  DEF_INTERFACE(CountingBuffer, Buffer, buffer, "Buffer")
  Locked<Buffer> OnLock(Span<char>& bytes) {
    obj->calls += "lock ";
    bytes = obj->bytes;
    return AcquireLocked(obj->buffer.Bind());
  }
  void OnUnlock(bool written) { obj->calls += written ? "unlock(written) " : "unlock "; }
  std::atomic<uint32_t>* OnMonitor() { return &obj->monitor; }
  DEF_END(buffer);

  INTERFACES(buffer_tbl);

  Ptr<Object> OnClone() const override { return MAKE_PTR(CountingBuffer); }
};

struct SilentBuffer : Object {
  DEF_INTERFACE(SilentBuffer, Buffer, buffer, "Buffer")
  DEF_END(buffer);

  INTERFACES(buffer_tbl);

  Ptr<Object> OnClone() const override { return MAKE_PTR(SilentBuffer); }
};

struct EmptyBuffer : Object {
  Str calls;

  DEF_INTERFACE(EmptyBuffer, Buffer, buffer, "Buffer")
  Locked<Buffer> OnLock(Span<char>&) {
    obj->calls += "lock ";
    return AcquireLocked(obj->buffer.Bind());
  }
  void OnUnlock(bool written) { obj->calls += written ? "unlock(written) " : "unlock "; }
  DEF_END(buffer);

  INTERFACES(buffer_tbl);

  Ptr<Object> OnClone() const override { return MAKE_PTR(EmptyBuffer); }
};

struct NotifyingBuffer : Object {
  char bytes[4] = {};
  int notifications = 0;

  DEF_INTERFACE(NotifyingBuffer, Buffer, buffer, "Buffer")
  static constexpr int ChangedIdx() { return SlotOf(changed_tbl); }
  Locked<Buffer> OnLock(Span<char>& bytes) {
    bytes = obj->bytes;
    return AcquireLocked(obj->buffer.Bind());
  }
  void OnUnlock(bool written) {
    if (written) RunLoop(AcquireLocked(obj->changed.Bind()));
  }
  DEF_END(buffer);

  DEF_INTERFACE(NotifyingBuffer, Command, changed, "Changed")
  void OnRun() { ++obj->notifications; }
  DEF_END(changed);

  INTERFACES(buffer_tbl, changed_tbl);

  Ptr<Object> OnClone() const override { return MAKE_PTR(NotifyingBuffer); }
};

struct Observer : Object {
  int runs = 0;

  DEF_INTERFACE(Observer, Command, run, "Run")
  void OnRun() { ++obj->runs; }
  DEF_END(run);

  INTERFACES(run_tbl);

  Ptr<Object> OnClone() const override { return MAKE_PTR(Observer); }
};

struct ReadOnlyBuffer : Object {
  char bytes[8] = {};

  DEF_INTERFACE(ReadOnlyBuffer, Buffer, buffer, "Buffer")
  static constexpr bool kWritable = false;
  Locked<Buffer> OnLock(Span<char>& bytes) {
    bytes = obj->bytes;
    return AcquireLocked(obj->buffer.Bind());
  }
  DEF_END(buffer);

  INTERFACES(buffer_tbl);

  Ptr<Object> OnClone() const override { return MAKE_PTR(ReadOnlyBuffer); }
};

struct PassingBuffer : Object {
  Ptr<CountingBuffer> target;
  Str calls;

  DEF_INTERFACE(PassingBuffer, Buffer, buffer, "Buffer")
  Locked<Buffer> OnLock(Span<char>& bytes) {
    obj->calls += "lock ";
    if (!obj->target) return {};
    Buffer target = obj->target->buffer.Bind();
    auto locked = target.table->lock(target, bytes);
    bytes = bytes.subspan(4, 2);
    return locked;
  }
  void OnUnlock(bool written) { obj->calls += written ? "unlock(written) " : "unlock "; }
  DEF_END(buffer);

  INTERFACES(buffer_tbl);

  Ptr<Object> OnClone() const override { return MAKE_PTR(PassingBuffer); }
};

TEST(BufferTest, GuardLocksAndUnlocksWithoutWrite) {
  auto object = MAKE_PTR(CountingBuffer);
  {
    BufferGuard guard(object->buffer.Bind());
    EXPECT_EQ(object->calls, "lock ");
    EXPECT_EQ(guard.buffer.object_ptr, object.Get());
    EXPECT_EQ(guard.bytes.data(), object->bytes);
    EXPECT_EQ(guard.bytes.size(), sizeof(object->bytes));
  }
  EXPECT_EQ(object->calls, "lock unlock ");
}

TEST(BufferTest, GuardUnlocksWithWrittenAfterAWrite) {
  auto object = MAKE_PTR(CountingBuffer);
  {
    BufferGuard guard(object->buffer.Bind());
    ASSERT_EQ(guard.bytes.size(), sizeof(object->bytes));
    guard.bytes[3] = 42;
    guard.written = true;
    EXPECT_EQ(object->calls, "lock ");
  }
  EXPECT_EQ(object->calls, "lock unlock(written) ");
  EXPECT_EQ(object->bytes[3], 42);
}

TEST(BufferTest, GuardsInSequenceLockAndUnlockInOrder) {
  auto object = MAKE_PTR(CountingBuffer);
  {
    BufferGuard guard(object->buffer.Bind());
  }
  {
    BufferGuard guard(object->buffer.Bind());
    guard.written = true;
  }
  {
    BufferGuard guard(object->buffer.Bind());
  }
  EXPECT_EQ(object->calls, "lock unlock lock unlock(written) lock unlock ");
}

TEST(BufferTest, GuardShowsWhetherTheLockedBufferIsWritable) {
  auto read_only = MAKE_PTR(ReadOnlyBuffer);
  EXPECT_FALSE(ReadOnlyBuffer::buffer_tbl.writable);
  {
    BufferGuard guard(read_only->buffer.Bind());
    EXPECT_EQ(guard.bytes.size(), sizeof(read_only->bytes));
    EXPECT_FALSE(guard.buffer.table->writable);
  }
  auto writable = MAKE_PTR(CountingBuffer);
  BufferGuard guard(writable->buffer.Bind());
  EXPECT_TRUE(guard.buffer.table->writable);
}

TEST(BufferTest, ProviderWithoutLockGivesAnEmptyGuard) {
  auto object = MAKE_PTR(SilentBuffer);
  BufferGuard guard(object->buffer.Bind());
  EXPECT_FALSE(guard.buffer);
  EXPECT_TRUE(guard.bytes.empty());
}

TEST(BufferTest, ProviderWithEmptyBytesIsStillUnlocked) {
  auto object = MAKE_PTR(EmptyBuffer);
  {
    BufferGuard guard(object->buffer.Bind());
    EXPECT_TRUE(guard.buffer);
    EXPECT_TRUE(guard.bytes.empty());
  }
  EXPECT_EQ(object->calls, "lock unlock ");
}

TEST(BufferTest, LockPassedOnIsUnlockedOnTheOtherBuffer) {
  auto passing = MAKE_PTR(PassingBuffer);
  passing->target = MAKE_PTR(CountingBuffer);
  auto& target = *passing->target;
  {
    BufferGuard guard(passing->buffer.Bind());
    EXPECT_EQ(guard.buffer.object_ptr, &target);
    EXPECT_EQ(guard.bytes.data(), target.bytes + 4);
    EXPECT_EQ(guard.bytes.size(), 2);
    guard.bytes[0] = 7;
    guard.written = true;
  }
  EXPECT_EQ(passing->calls, "lock ");
  EXPECT_EQ(target.calls, "lock unlock(written) ");
  EXPECT_EQ(target.bytes[4], 7);
}

TEST(BufferTest, LockPassedOnToNothingGivesAnEmptyGuard) {
  auto passing = MAKE_PTR(PassingBuffer);
  {
    BufferGuard guard(passing->buffer.Bind());
    EXPECT_FALSE(guard.buffer);
    EXPECT_TRUE(guard.bytes.empty());
  }
  EXPECT_EQ(passing->calls, "lock ");
}

TEST(BufferTest, PollChangedWithoutMonitorOrCommandIsAlwaysTrue) {
  auto object = MAKE_PTR(SilentBuffer);
  Buffer buffer = object->buffer.Bind();
  uint32_t seen = 0;
  EXPECT_TRUE(buffer.PollChanged(seen));
  EXPECT_TRUE(buffer.PollChanged(seen));
}

TEST(BufferTest, PollChangedWithMonitorIsTrueOncePerBump) {
  auto object = MAKE_PTR(CountingBuffer);
  Buffer buffer = object->buffer.Bind();
  uint32_t seen = 0;
  EXPECT_FALSE(buffer.PollChanged(seen));
  object->WakeToys();
  EXPECT_TRUE(buffer.PollChanged(seen));
  EXPECT_FALSE(buffer.PollChanged(seen));
  object->WakeToys();
  object->WakeToys();
  EXPECT_TRUE(buffer.PollChanged(seen));
  EXPECT_FALSE(buffer.PollChanged(seen));
}

TEST(BufferTest, PollChangedWithCommandWithoutMonitorIsAlwaysTrue) {
  auto object = MAKE_PTR(NotifyingBuffer);
  EXPECT_EQ(NotifyingBuffer::buffer_tbl.changed_idx,
            NotifyingBuffer::SlotOf(NotifyingBuffer::changed_tbl));
  Buffer buffer = object->buffer.Bind();
  uint32_t seen = 0;
  EXPECT_TRUE(buffer.PollChanged(seen));
  object->WakeToys();
  EXPECT_TRUE(buffer.PollChanged(seen));
}

TEST(BufferTest, WrittenGuardNotifiesTheSyncedObserverOneWay) {
  auto provider = MAKE_PTR(NotifyingBuffer);
  auto observer = MAKE_PTR(Observer);
  Buffer buffer = provider->buffer.Bind();
  auto gear = MAKE_PTR(Gear);
  gear->AddSource(buffer.object_ptr->InterfaceFromIdx<Command>(buffer.table->changed_idx));
  gear->AddSink(observer->run.Bind());

  {
    BufferGuard guard(buffer);
    guard.bytes[0] = 1;
    guard.written = true;
  }
  EXPECT_EQ(provider->notifications, 1);
  EXPECT_EQ(observer->runs, 1);

  {
    BufferGuard guard(buffer);
  }
  EXPECT_EQ(provider->notifications, 1);
  EXPECT_EQ(observer->runs, 1);

  RunLoop(AcquireLocked(observer->run.Bind()));
  EXPECT_EQ(provider->notifications, 1);
  EXPECT_EQ(observer->runs, 2);
}

TEST(BufferSliceTest, ReadAndWrite) {
  auto source = MAKE_PTR(CountingBuffer);
  auto slice = MAKE_PTR(BufferSlice, source->buffer.Bind(), AddressRange{4, 10});
  {
    BufferGuard guard(slice->buffer.Bind());
    EXPECT_EQ(guard.buffer.object_ptr, source.Get());
    EXPECT_EQ(guard.bytes.data(), source->bytes + 4);
    EXPECT_EQ(guard.bytes.size(), 6);
  }
  {
    BufferGuard guard(slice->buffer.Bind());
    EXPECT_TRUE(guard.buffer.table->writable);
    ASSERT_EQ(guard.bytes.size(), 6);
    guard.bytes[1] = 42;
    guard.written = true;
  }
  EXPECT_EQ(source->bytes[5], 42);
  EXPECT_EQ(source->calls, "lock unlock lock unlock(written) ");

  auto read_only = MAKE_PTR(ReadOnlyBuffer);
  auto read_only_slice = MAKE_PTR(BufferSlice, read_only->buffer.Bind(), AddressRange{2, 4});
  BufferGuard guard(read_only_slice->buffer.Bind());
  EXPECT_FALSE(guard.buffer.table->writable);
  EXPECT_EQ(guard.bytes.data(), read_only->bytes + 2);
  EXPECT_EQ(guard.bytes.size(), 2);
}

TEST(BufferSliceTest, ClampsOutOfBoundsRange) {
  auto source = MAKE_PTR(CountingBuffer);
  auto slice = MAKE_PTR(BufferSlice, source->buffer.Bind(), AddressRange{12, 100});
  {
    BufferGuard guard(slice->buffer.Bind());
    EXPECT_EQ(guard.bytes.data(), source->bytes + 12);
    EXPECT_EQ(guard.bytes.size(), 4);
  }
  for (AddressRange range : {AddressRange{20, 30}, AddressRange{8, 8}, AddressRange{10, 5}}) {
    slice->SetRange(range);
    BufferGuard guard(slice->buffer.Bind());
    EXPECT_EQ(guard.buffer.object_ptr, source.Get());
    EXPECT_TRUE(guard.bytes.empty());
  }
  EXPECT_EQ(source->calls, "lock unlock lock unlock lock unlock lock unlock ");
}

TEST(BufferSliceTest, ChainedSlices) {
  auto source = MAKE_PTR(CountingBuffer);
  auto outer = MAKE_PTR(BufferSlice, source->buffer.Bind(), AddressRange{4, 14});
  auto inner = MAKE_PTR(BufferSlice, outer->buffer.Bind(), AddressRange{2, 5});
  {
    BufferGuard guard(inner->buffer.Bind());
    EXPECT_EQ(guard.buffer.object_ptr, source.Get());
    EXPECT_EQ(guard.bytes.data(), source->bytes + 6);
    ASSERT_EQ(guard.bytes.size(), 3);
    guard.bytes[0] = 7;
    guard.written = true;
  }
  EXPECT_EQ(source->bytes[6], 7);
  EXPECT_EQ(source->calls, "lock unlock(written) ");
}

TEST(BufferSliceTest, DisconnectedSource) {
  auto disconnected = MAKE_PTR(BufferSlice);
  {
    BufferGuard guard(disconnected->buffer.Bind());
    EXPECT_FALSE(guard.buffer);
    EXPECT_TRUE(guard.bytes.empty());
  }
  auto silent = MAKE_PTR(SilentBuffer);
  auto slice = MAKE_PTR(BufferSlice, silent->buffer.Bind(), AddressRange{0, 4});
  BufferGuard guard(slice->buffer.Bind());
  EXPECT_FALSE(guard.buffer);
  EXPECT_TRUE(guard.bytes.empty());
}

TEST(BufferSliceTest, RejectsCycles) {
  auto first = MAKE_PTR(BufferSlice);
  auto second = MAKE_PTR(BufferSlice);
  EXPECT_FALSE(first->source.Bind().CanConnect(first->buffer.Bind()));
  EXPECT_TRUE(second->source.Bind().CanConnect(first->buffer.Bind()));
  second->source->Connect(first->buffer.Bind());
  EXPECT_FALSE(first->source.Bind().CanConnect(second->buffer.Bind()));
}

TEST(BufferSliceTest, SetRange) {
  auto source = MAKE_PTR(CountingBuffer);
  auto slice = MAKE_PTR(BufferSlice, source->buffer.Bind(), AddressRange{0, 4});
  uint32_t monitor = slice->monitor.load();
  slice->SetRange({8, 12});
  EXPECT_NE(slice->monitor.load(), monitor);
  EXPECT_EQ(slice->GetRange().begin, 8);
  EXPECT_EQ(slice->GetRange().end, 12);
  BufferGuard guard(slice->buffer.Bind());
  EXPECT_EQ(guard.bytes.data(), source->bytes + 8);
  EXPECT_EQ(guard.bytes.size(), 4);
}

TEST(BufferSliceTest, CloneAndSerialize) {
  auto source = MAKE_PTR(CountingBuffer);
  BufferHint hint = {.kind = BufferHint::Kind::Pointers, .period = 24};
  auto slice =
      MAKE_PTR(BufferSlice, source->buffer.Bind(), AddressRange{0x10, UINT64_MAX - 15}, hint);
  Ptr<Object> copy = slice->Clone();
  auto& slice_copy = dynamic_cast<BufferSlice&>(*copy);
  EXPECT_EQ(slice_copy.GetRange().begin, 0x10);
  EXPECT_EQ(slice_copy.GetRange().end, UINT64_MAX - 15);
  EXPECT_EQ(slice_copy.GetHint().kind, BufferHint::Kind::Pointers);
  EXPECT_EQ(slice_copy.GetHint().period, 24);
  EXPECT_EQ(slice_copy.source->FindInterface().object_ptr, source.Get());

  rapidjson::StringBuffer json;
  ObjectSerializer writer(json);
  writer.StartObject();
  slice->SerializeState(writer);
  writer.EndObject();
  auto loaded = MAKE_PTR(BufferSlice);
  rapidjson::StringStream stream(json.GetString());
  ObjectDeserializer d(stream);
  Status status;
  for (auto& key : ObjectView(d, status)) {
    EXPECT_TRUE(loaded->DeserializeKey(d, key));
  }
  EXPECT_TRUE(OK(status)) << status.ToStr();
  EXPECT_EQ(loaded->GetRange().begin, 0x10);
  EXPECT_EQ(loaded->GetRange().end, UINT64_MAX - 15);
  EXPECT_EQ(loaded->GetHint().kind, BufferHint::Kind::Pointers);
  EXPECT_EQ(loaded->GetHint().period, 24);
}

}  // namespace
