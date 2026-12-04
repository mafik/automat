#pragma once
// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

#include <atomic>
#include <cstdint>

#include "interface.hpp"
#include "span.hpp"

namespace automat {

// Allows Objects to expose some region of their memory & notify others about their changes.
struct Buffer : Interface {
  struct Table : Interface::Table {
    static bool classof(const Interface::Table* i) { return i->kind == Interface::kBuffer; }

    // Sets the `bytes` span & returns the Buffer which *actually* owns these bytes.
    // Meant to be used through `BufferGuard`.
    Locked<Buffer> (*lock)(Buffer, Span<char>& bytes) = [](Buffer, Span<char>&) {
      return Locked<Buffer>();
    };
    void (*unlock)(Buffer, bool written) = nullptr;
    bool writable = true;  // polite advice
    // (optional) Counter incremented after every update.
    // Meant to be used through `PollChanged`.
    std::atomic<uint32_t>* (*monitor)(Buffer) = nullptr;
    int changed_idx = 0;  // (optional) Command called after update
    int address_space_idx = 0;

    constexpr Table(StrView name) : Interface::Table(Interface::kBuffer, name) {}

    template <typename ImplT>
    constexpr void FillFrom() {
      Interface::Table::FillFrom<ImplT>();
      if constexpr (requires(ImplT& i, Span<char>& bytes) { i.OnLock(bytes); })
        lock = [](Buffer self, Span<char>& bytes) -> Locked<Buffer> {
          return static_cast<ImplT&>(self).OnLock(bytes);
        };
      if constexpr (requires(ImplT& i, bool written) { i.OnUnlock(written); })
        unlock = [](Buffer self, bool written) { static_cast<ImplT&>(self).OnUnlock(written); };
      if constexpr (requires { ImplT::kWritable; }) writable = ImplT::kWritable;
      if constexpr (requires(ImplT& i) { i.OnMonitor(); })
        monitor = [](Buffer self) -> std::atomic<uint32_t>* {
          return static_cast<ImplT&>(self).OnMonitor();
        };
      if constexpr (requires { ImplT::ChangedIdx(); }) changed_idx = ImplT::ChangedIdx();
      if constexpr (requires { ImplT::AddressSpaceIdx(); })
        address_space_idx = ImplT::AddressSpaceIdx();
    }
  };

  struct State {};

  INTERFACE_BOUND(Buffer, Interface)

  bool PollChanged(uint32_t& seen) const {
    if (table->monitor == nullptr) return true;
    uint32_t current = table->monitor(*this)->load(std::memory_order_relaxed);
    if (current == seen) return false;
    seen = current;
    return true;
  }

  template <typename ImplT>
  struct Def : Interface::DefBase {
    using Impl = ImplT;
    using Bound = Buffer;

    static constexpr Table MakeTable() {
      Table t(ImplT::kName);
      t.FillFrom<ImplT>();
      return t;
    }

    inline constinit static Table tbl = MakeTable();
  };
};

struct BufferGuard {
  Span<char> bytes;
  Locked<Buffer> buffer;
  bool written = false;

  explicit BufferGuard(Buffer target) : buffer(target.table->lock(target, bytes)) {}
  BufferGuard(const BufferGuard&) = delete;
  ~BufferGuard() {
    if (buffer && buffer.table->unlock) buffer.table->unlock(buffer, written);
  }
};

}  // namespace automat
