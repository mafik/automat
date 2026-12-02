#pragma once
// SPDX-FileCopyrightText: Copyright 2025 Automat Authors
// SPDX-License-Identifier: MIT

#include <llvm/MC/MCCodeEmitter.h>
#include <llvm/MC/MCContext.h>
#include <llvm/MC/MCInstPrinter.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Target/TargetMachine.h>

#include "animation.hpp"
#include "buffer.hpp"
#include "command.hpp"
#include "library_instruction.hpp"
#include "library_primitive_adapter.hpp"
#include "machine_code.hpp"
#include "object.hpp"
#include "shared_or_weak.hpp"
#include "status.hpp"

namespace automat::library {

constexpr size_t kMachineCodeSize = 1024 * 4;

struct DeleteWithMunmap {
  void operator()(void* ptr) const;
};

struct Regs;
struct Register;
struct Assembler;
struct AssemblerWidget;
struct RegisterIndexKnobWidget;

struct RegisterWidget : public ObjectToy {
  constexpr static Rect kBaseRect = Rect::MakeAtZero<CenterX, CenterY>(3_cm, 3_cm);
  constexpr static Rect kBoundingRect = [] {
    auto rect = kBaseRect;
    rect.top += 11_mm;   // space for the register icon
    rect.right += 1_cm;  // space for byte values
    return rect;
  }();
  constexpr static float kCellHeight = kBaseRect.Height() / 8;
  constexpr static float kCellWidth = kBaseRect.Width() / 8;
  constexpr static float kHexMargin = 0.5_mm;
  constexpr static float kBendR = kCellWidth / 4;

  PrimitiveAdapterToy primitive_adapter_toy;
  std::unique_ptr<RegisterIndexKnobWidget> register_index_knob;

  animation::Kinetic<float> wrap_position_offset;
  animation::Kinetic<float> size_offset;
  mutable SkPath cached_shape;

  // Cached during Tick:
  int register_index = 0;
  uint64_t reg_value = 0;

  RegisterWidget(Widget* parent, Register&);
  ~RegisterWidget();
  Ptr<Register> LockRegister() const { return LockObject<Register>(); }
  std::string_view Name() const override;
  RRect MarbleShape() const;
  RRect SpearShaft() const;
  SkPath SpearTip() const;
  SkPath Shape() const override;
  Rect Checkerboard() const;
  SkPath FlagFront() const;
  SkPath FlagBack() const;
  float HexWidth() const;
  void OnPoll(time::Timer&) override;
  Tock Tick(time::Timer&) override;
  void Draw(SkCanvas&) const override;
  void ConnectionPositions(Vec<Vec2AndDir>& out_positions) const override;
};

struct AssemblerWidget : ObjectToy {
  std::array<unique_ptr<RegisterWidget>, kGeneralPurposeRegisterCount> reg_widgets;

  AssemblerWidget(Widget* parent, Assembler&);
  std::string_view Name() const override;
  SkPath Shape() const override;
  void OnPoll(time::Timer&) override;
  Tock Tick(time::Timer&) override;
  void Draw(SkCanvas&) const override;
  void FillMenu(ui::Pointer&, Menu&) override;
};

struct Register : Object {
  using Toy = RegisterWidget;
  int register_index;  // index into kRegisters
  int wrap_position = 8;
  int size = 64;

  DEF_INTERFACE(Register, ObjectArgument<Assembler>, assembler_arg, "Reg's Assembler")
  static constexpr auto kStyle = Argument::Style::Spotlight;
  static constexpr float kAutoconnectRadius = INFINITY;
  static constexpr SkColor4f kTint = "#ff0000"_color4f;
  DEF_END(assembler_arg);

  DEF_INTERFACE(Register, Scalar, index, "Index")
  static constexpr ui::Cursor kCursor = ui::Cursor::AllScroll;
  double OnGet() { return obj->register_index; }
  void OnSet(double value) {
    obj->register_index = value;
    obj->WakeToys();
  }
  std::unique_ptr<Action> OnActivate(ui::Pointer&, automat::Toy*);
  DEF_END(index);

  DEF_INTERFACE(Register, Buffer, buffer, "Buffer")
  Locked<Buffer> OnLock(Span<char>& bytes);
  std::atomic<uint32_t>* OnMonitor() { return &obj->monitor; }
  DEF_END(buffer);

  Owned<PrimitiveAdapter> primitive_adapter{*this};

  Register(WeakPtr<Assembler> assembler_weak, int register_index);

  Ptr<Object> OnClone() const override;

  unique_ptr<ObjectToy> MakeToy(ui::Widget* parent) override {
    return make_unique<RegisterWidget>(parent, *this);
  }

  INTERFACES(assembler_arg_tbl, index_tbl, buffer_tbl);
  void SetText(std::string_view text) override;

  void SerializeState(ObjectSerializer& writer) const override;
  bool DeserializeKey(ObjectDeserializer& d, StrView key) override;
};

extern constinit Interface::Table kRegistersMenu;

// Combines functions of Assembler and Thread.
// Assembler part takes care of emitting machine code to an executable memory region.
// Thread part maintains register state across executions.
struct Assembler : Object {
  using PrologueFn = uintptr_t (*)(void*);
  using Toy = AssemblerWidget;

  DEF_INTERFACE(Assembler, OnOff, running, "Running")
  bool IsOn() const { return obj->mc_controller && obj->mc_controller->IsRunning(); }
  static constexpr int TurnOnIdx() { return SlotOf(run_tbl); }
  static constexpr int TurnOffIdx() { return SlotOf(cancel_tbl); }
  DEF_END(running);

  DEF_INTERFACE(Assembler, Command, run, "Run")
  void OnRun() {}
  DEF_END(run);

  DEF_INTERFACE(Assembler, Command, cancel, "Cancel")
  void OnRun() {
    if (obj->suspended) return;
    Status status;
    obj->mc_controller->Cancel(status);
    if (!OK(status)) {
      ERROR << "Failed to cancel Assembler: " << status;
    }
  }
  DEF_END(cancel);

  DEF_INTERFACE(Assembler, Buffer, buffer, "Register values")
  Locked<Buffer> OnLock(Span<char>& bytes);
  void OnUnlock(bool written);
  DEF_END(buffer);

  Ptr<Object> OnClone() const override;
  INTERFACES(running_tbl, run_tbl, cancel_tbl, buffer_tbl, kRegistersMenu);

  Assembler();

  void ExitCallback(mc::CodePoint code_point);

  std::unique_ptr<mc::Controller> mc_controller;
  time::SteadyPoint last_state_refresh = {};
  mc::Controller::State state;
  std::array<Ptr<Register>, kGeneralPurposeRegisterCount> regs;
  std::vector<WeakPtr<Instruction>> instructions_weak;
  std::vector<WeakPtr<Register>> external_regs;

  void UpdateMachineCode();

  void RunMachineCode(library::Instruction* entry_point);

  unique_ptr<ObjectToy> MakeToy(ui::Widget* parent) override {
    return make_unique<AssemblerWidget>(parent, *this);
  }

  void SerializeState(ObjectSerializer& writer) const override;
  bool DeserializeKey(ObjectDeserializer& d, StrView key) override;
};

// Convenience function for updating the code with a vector of automat::library::Instruction.
//
// The main purpose is to allow Controller to store the instruction pointers without
// having to know about the automat::Instruction type. This is achieved using the _aliasing_
// feature of Ptr. The Ptr used by the controller points to mc_inst field of
// automat::Instruction, while owning the whole object.
void UpdateCode(mc::Controller& controller, std::vector<Ptr<Instruction>>&& instructions,
                Status& status);

}  // namespace automat::library
