// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

#include "container.hpp"

#include <ankerl/unordered_dense.h>

#include <algorithm>

#include "argument.hpp"

namespace automat {

// TODO: figure out a better approach
static bool WouldCreateOwnershipCycle(Object& owner, Object& child) {
  Vec<Object*> visited;
  SmallVec<Ptr<Object>, 4> pending;
  pending.push_back(owner.AcquirePtr());
  while (!pending.empty()) {
    Ptr<Object> current = pending.pop_back_val();
    if (current.Get() == &child) return true;
    if (visited.Contains(current.Get())) continue;
    visited.push_back(current.Get());
    for (auto& parent : current->Owners()) pending.push_back(std::move(parent));
  }
  return false;
}

LoopControl Container::Table::DefaultEach(Container self, FnRef<LoopControl(Object&)> cb) {
  SmallVec<Ptr<Object>, 4> items;
  {
    auto lock = std::lock_guard(self.state->mutex);
    for (auto& item : self.state->items) items.push_back(item.ptr);
  }
  for (auto& item : items) {
    RETURN_ON_BREAK(cb(*item));
  }
  return LoopControl::Continue;
}

bool Container::Table::DefaultInsert(Container self, Ptr<Object> child) {
  if (!child || WouldCreateOwnershipCycle(*self.object_ptr, *child)) return false;
  {
    auto lock = std::lock_guard(self.state->mutex);
    auto& items = self.state->items;
    if (std::ranges::contains(items, child.Get(), &Owned<Object>::Get)) return false;
    items.emplace_back(*self.object_ptr, std::move(child));
  }
  self.object_ptr->WakeToys();
  return true;
}

Ptr<Object> Container::Table::DefaultExtract(Container self, Object& child) {
  Ptr<Object> extracted;
  {
    auto lock = std::lock_guard(self.state->mutex);
    auto& items = self.state->items;
    auto it = std::ranges::find(items, &child, &Owned<Object>::Get);
    if (it == items.end()) return nullptr;
    extracted = it->Release();
    items.erase(it);
  }
  self.object_ptr->WakeToys();
  return extracted;
}

Ptr<Object> Object::Clone() const {
  bool has_default_container = std::ranges::any_of(*BaseToc(), [](Interface::Table* table) {
    auto* container = dyn_cast_if_present<Container::Table>(table);
    return container && container->has_default_state;
  });
  if (!has_default_container) return OnClone();

  Ptr<Object> clone = OnClone();
  if (!clone) return nullptr;
  ankerl::unordered_dense::map<const Object*, Ptr<Object>> clones;
  clones.emplace(this, clone);

  Vec<const Object*> queue = {this};
  for (size_t i = 0; i < queue.size(); ++i) {
    const Object& original = *queue[i];
    Object& copy = *clones.at(&original);
    for (auto* table : *original.BaseToc()) {
      Container from = dyn_cast<Container>(Interface(const_cast<Object*>(&original), table));
      if (!from || !from.table->has_default_state) continue;
      Container to(&copy, from.table);
      from.Each([&](Object& child) {
        auto it = clones.find(&child);
        if (it == clones.end()) {
          it = clones.emplace(&child, child.OnClone()).first;
          queue.push_back(&child);
        }
        to.Insert(it->second);
        return LoopControl::Continue;
      });
    }
  }

  for (auto& [original, copy] : clones) {
    for (auto* table : *original->BaseToc()) {
      Argument original_arg = dyn_cast<Argument>(Interface(const_cast<Object*>(original), table));
      if (!original_arg || !original_arg.IsConnected()) continue;
      auto end = original_arg.Find();
      if (end.object_ptr == nullptr) continue;
      Argument copy_arg(copy.Get(), original_arg.table);
      if (auto it = clones.find(end.object_ptr); it != clones.end()) {
        copy_arg.Connect(Interface(it->second.Get(), end.table_ptr));
      } else if (original != this && !copy_arg.IsConnected()) {
        copy_arg.Connect(end);
      }
    }
  }
  return clone;
}

}  // namespace automat
