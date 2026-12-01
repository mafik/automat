#pragma once
// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

#include <mutex>
#include <type_traits>

#include "control_flow.hpp"
#include "fn_ref.hpp"
#include "interface.hpp"
#include "object.hpp"
#include "ptr.hpp"
#include "vec.hpp"

namespace automat {

struct Container : Interface {
  struct State {
    mutable std::mutex mutex;
    Vec<Owned<Object>> items;

    State() = default;
    State(const State&) {}
  };

  struct EmptyState {};

  struct Table : Interface::Table {
    static bool classof(const Interface::Table* i) { return i->kind == Interface::kContainer; }

    LoopControl (*each)(Container, FnRef<LoopControl(Object&)>) = nullptr;
    bool (*insert)(Container, Ptr<Object>) = nullptr;
    Ptr<Object> (*extract)(Container, Object&) = nullptr;
    bool has_default_state = false;

    static LoopControl DefaultEach(Container, FnRef<LoopControl(Object&)>);
    static bool DefaultInsert(Container, Ptr<Object>);
    static Ptr<Object> DefaultExtract(Container, Object&);

    constexpr Table(StrView name) : Interface::Table(Interface::kContainer, name) {}

    template <typename ImplT>
    static constexpr bool kHasCustom =
        (requires { &ImplT::OnEach; }) || (requires { &ImplT::OnInsert; }) ||
        (requires { &ImplT::OnExtract; });

    template <typename ImplT>
    constexpr void FillFrom() {
      Interface::Table::FillFrom<ImplT>();
      has_default_state = !kHasCustom<ImplT>;
      if constexpr (!kHasCustom<ImplT>) {
        each = &DefaultEach;
        insert = &DefaultInsert;
        extract = &DefaultExtract;
      }
      if constexpr (requires { &ImplT::OnEach; })
        each = [](Container self, FnRef<LoopControl(Object&)> cb) -> LoopControl {
          return static_cast<ImplT&>(self).OnEach(cb);
        };
      if constexpr (requires { &ImplT::OnInsert; })
        insert = [](Container self, Ptr<Object> child) -> bool {
          return static_cast<ImplT&>(self).OnInsert(std::move(child));
        };
      if constexpr (requires { &ImplT::OnExtract; })
        extract = [](Container self, Object& child) -> Ptr<Object> {
          return static_cast<ImplT&>(self).OnExtract(child);
        };
    }
  };

  INTERFACE_BOUND(Container, Interface)

  LoopControl Each(FnRef<LoopControl(Object&)> cb) const {
    if (table->each == nullptr) return LoopControl::Continue;
    return table->each(*this, cb);
  }

  bool Insert(Ptr<Object> child) const {
    return CanInsert() && table->insert(*this, std::move(child));
  }

  Ptr<Object> Extract(Object& child) const {
    if (table->extract == nullptr) return nullptr;
    return table->extract(*this, child);
  }

  bool CanInsert() const { return table->insert != nullptr; }

  template <typename ImplT>
  struct Def : std::conditional_t<Table::kHasCustom<ImplT>, EmptyState, State>, Interface::DefBase {
    using Impl = ImplT;
    using Bound = Container;

    static constexpr Table MakeTable() {
      Table t(ImplT::kName);
      t.FillFrom<ImplT>();
      return t;
    }

    inline constinit static Table tbl = MakeTable();
  };
};

}  // namespace automat
