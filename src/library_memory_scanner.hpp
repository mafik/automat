#pragma once
// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

#include <memory>

#include "argument.hpp"
#include "base.hpp"
#include "buffer.hpp"
#include "color.hpp"
#include "container.hpp"
#include "object.hpp"
#include "time.hpp"

namespace automat::library {

struct MemoryScanner : Object {
  static constexpr Size kProbeBudget = 4096;
  static constexpr int kMaxResults = 96;
  static constexpr time::Duration kCacheTTL = 20s;

  struct State;

  struct Results : ReferenceCounted {
    Vec<Ptr<Object>> adapters;
  };

  DEF_INTERFACE(MemoryScanner, InterfaceArgument<Buffer>, memory, "Memory")
  static constexpr auto kStyle = Argument::Style::Cable;
  static constexpr bool kVisibleWhenDisconnected = true;
  static constexpr SkColor4f kTint = "#216778"_color4f;
  DEF_END(memory);

  DEF_INTERFACE(MemoryScanner, Command, scan, "Scan")
  void OnRun();
  DEF_END(scan);

  DEF_INTERFACE(MemoryScanner, Container, results, "Results")
  LoopControl OnEach(FnRef<LoopControl(Object&)> cb) const;
  Ptr<Object> OnExtract(Object& child);
  DEF_END(results);

  INTERFACES(memory_tbl, scan_tbl, results_tbl);

  std::unique_ptr<State> state;

  MemoryScanner();
  ~MemoryScanner() override;

  StrView Name() const override { return "Memory Scanner"; }
  Ptr<Object> OnClone() const override;

  Ptr<const Results> PollResults(time::SteadyPoint min_freshness = time::kZeroSteady);
};

}  // namespace automat::library
