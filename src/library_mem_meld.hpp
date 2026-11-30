#pragma once
// SPDX-FileCopyrightText: Copyright 2024 Automat Authors
// SPDX-License-Identifier: MIT

#include <thread>

#include "address_space.hpp"
#include "argument.hpp"
#include "base.hpp"
#include "buffer.hpp"
#include "crop_tool.hpp"
#include "library_process.hpp"
#include "mem_meld.hpp"
#include "memory_landmarks.hpp"
#include "once.hpp"

namespace automat::library {

struct MemMeld : Object {
  automat::MemMeld mem_meld;
  // This object was made so that its lifetime matches mem_meld.Attach()-Detach(). This feels wrong.
  // TODO: this object should probably be restartable (through On/Off interface)
  Once start_once;

  DEF_INTERFACE(MemMeld, ObjectArgument<Process>, process, "Process")
  static constexpr bool kVisibleWhenDisconnected = false;
  void OnConnect(Interface end);
  std::unique_ptr<ArgumentToy> OnMakeToy(ui::Widget* parent);
  void OnDestroyToy(std::unique_ptr<automat::Toy> toy);
  DEF_END(process);

  DEF_INTERFACE(MemMeld, Command, start, "Start")
  void OnRun() { obj->Start(); }
  DEF_END(start);

  struct Cropped;

  DEF_INTERFACE(MemMeld, Croppable, croppable, "Crop")
  Ptr<Object> MakeCropped(float hue);
  DEF_END(croppable);

  DEF_INTERFACE(MemMeld, Buffer, buffer, "Buffer")
  static constexpr int AddressSpaceIdx() { return SlotOf(address_space_tbl); }
  Locked<Buffer> OnLock(Span<char>& bytes) {
    bytes = obj->mem_meld.Local();
    return AcquireLocked(obj->buffer.Bind());
  }
  DEF_END(buffer);

  DEF_INTERFACE(MemMeld, AddressSpace, address_space, "Address space")
  Region OnFindLowerBound(uint64_t address);
  Size OnQueryResidentPages(Span<char> bytes, Vec<uint8_t>& pages);
  DEF_END(address_space);

  INTERFACES(process_tbl, start_tbl, croppable_tbl, buffer_tbl, address_space_tbl);

  MemMeld() = default;
  MemMeld(const MemMeld&);
  ~MemMeld() override;
  string_view Name() const override { return "MemMeld"sv; }
  // TODO: allow for non-copy-able objects?
  Ptr<Object> Clone() const override { return MAKE_PTR(MemMeld, *this); }
  std::unique_ptr<Toy> MakeToy(ui::Widget* parent) override;
  static std::unique_ptr<Toy> MakeDeadToy(ui::Widget* parent);

  void Start();

  // HELPER THREAD: MemMeld::Attach cannot use epoll because it's slower than raw wait().
  // Benchmarks show a +10% difference in speed.
  std::jthread attach_thread;
};

struct MemMeld::Cropped : Object {
  mutable std::mutex mutex;
  AddressRange range = {0, UINT64_MAX};
  float hue = RandomCropHue();

  DEF_INTERFACE(Cropped, Scissors, scissors, "Scissors")
  void OnCanConnect(Interface end, Status&);
  std::unique_ptr<ArgumentToy> OnMakeToy(ui::Widget* parent);
  DEF_END(scissors);

  DEF_INTERFACE(Cropped, Croppable, croppable, "Crop")
  Ptr<Object> MakeCropped(float hue);
  DEF_END(croppable);

  DEF_INTERFACE(Cropped, Buffer, buffer, "Buffer")
  static constexpr int AddressSpaceIdx() { return SlotOf(address_space_tbl); }
  Locked<Buffer> OnLock(Span<char>& bytes);
  DEF_END(buffer);

  DEF_INTERFACE(Cropped, AddressSpace, address_space, "Address space")
  Region OnFindLowerBound(uint64_t address);
  Size OnQueryResidentPages(Span<char> bytes, Vec<uint8_t>& pages);
  DEF_END(address_space);

  INTERFACES(scissors_tbl, croppable_tbl, buffer_tbl, address_space_tbl);

  StrView Name() const override { return "Cropped MemMeld"; }
  Ptr<Object> Clone() const override;
  std::unique_ptr<ObjectToy> MakeToy(ui::Widget* parent) override;
  void SerializeState(ObjectSerializer&) const override;
  bool DeserializeKey(ObjectDeserializer&, StrView key) override;
};

}  // namespace automat::library
