#pragma once
// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

#include <cstdint>

#include "buffer.hpp"
#include "int.hpp"
#include "interface.hpp"
#include "object.hpp"
#include "span.hpp"
#include "vec.hpp"

namespace automat {

struct AddressSpace : Interface {
  struct Region {
    uint64_t remote_address = 0;
    char* data = nullptr;
    Size size = 0;
    bool writable = false;
    bool executable = false;
  };

  struct Table : Interface::Table {
    static bool classof(const Interface::Table* i) { return i->kind == Interface::kAddressSpace; }

    Region (*find_lower_bound)(AddressSpace, uint64_t address) = nullptr;
    Size (*query_resident_pages)(AddressSpace, Span<char> bytes, Vec<uint8_t>& pages) = nullptr;

    constexpr Table(StrView name) : Interface::Table(Interface::kAddressSpace, name) {}

    template <typename ImplT>
    constexpr void FillFrom() {
      Interface::Table::FillFrom<ImplT>();
      find_lower_bound = [](AddressSpace self, uint64_t address) -> Region {
        return static_cast<ImplT&>(self).OnFindLowerBound(address);
      };
      query_resident_pages = [](AddressSpace self, Span<char> bytes, Vec<uint8_t>& pages) -> Size {
        return static_cast<ImplT&>(self).OnQueryResidentPages(bytes, pages);
      };
    }
  };

  struct State {};

  INTERFACE_BOUND(AddressSpace, Interface)

  template <typename ImplT>
  struct Def : Interface::DefBase {
    using Impl = ImplT;
    using Bound = AddressSpace;

    static constexpr Table MakeTable() {
      Table t(ImplT::kName);
      t.FillFrom<ImplT>();
      return t;
    }

    inline constinit static Table tbl = MakeTable();
  };
};

inline AddressSpace AddressSpaceOf(Buffer buffer) {
  if (buffer.table->address_space_idx == 0) return {};
  return buffer.object_ptr->InterfaceFromIdx<AddressSpace>(buffer.table->address_space_idx);
}

}  // namespace automat
