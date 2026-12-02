#pragma once
// SPDX-FileCopyrightText: Copyright 2025 Automat Authors
// SPDX-License-Identifier: MIT

#include <llvm/MC/MCInst.h>
#include <llvm/lib/Target/X86/X86Subtarget.h>

#include "base.hpp"
#include "buffer.hpp"
#include "library_primitive_adapter.hpp"
#include "machine_code.hpp"
#include "textures.hpp"

namespace automat::library {

constexpr float kRegisterIconWidth = 12_mm;

struct RegisterPresentation {
  PersistentImage image;
  unsigned llvm_reg;
  std::string name;
  int regs_index;  // index of this register in mc::Regs (matches Regs::operator[])
};

constexpr static int kGeneralPurposeRegisterCount = 8;

extern RegisterPresentation kRegisters[kGeneralPurposeRegisterCount];

enum class Flag {
  CF,
  OF,
  PF,
  ZF,
  SF,
};

struct Instruction : Object {
  mc::Inst mc_inst;
  WeakPtr<Object> assembler_weak;

  static ui::Font& FineFont();
  static ui::Font& HeavyFont();

  static constexpr int kNextSlot = 3;

  DEF_INTERFACE(Instruction, Command, run, "Run")
  static constexpr int NextIdx() { return kNextSlot; }
  Locked<Command> OnRun() {
    obj->Run();
    return {};
  }
  DEF_END(run);

  DEF_INTERFACE(Instruction, NextArg, next, "Next")
  void OnConnect(Interface end);
  DEF_END(next);

  DEF_INTERFACE(Instruction, Argument, assembler_arg, "Assembler")
  static constexpr auto kStyle = Argument::Style::Invisible;
  static constexpr float kAutoconnectRadius = INFINITY;
  static constexpr SkColor4f kTint = "#ff0000"_color4f;
  static Ptr<Object> MakePrototype();
  void OnCanConnect(Interface end, Status& status);
  void OnConnect(Interface end);
  Locked<Interface> OnFind();
  bool OnIsConnected();
  DEF_END(assembler_arg);

  DEF_INTERFACE(Instruction, InterfaceArgument<Command>, jump_arg, "Jump")
  void OnConnect(Interface end);
  std::unique_ptr<ui::Widget> OnMakeIcon(ui::Widget* parent);
  DEF_END(jump_arg);

  DEF_INTERFACE(Instruction, Buffer, buffer, "Buffer")
  Locked<Buffer> OnLock(Span<char>& bytes);
  void OnUnlock(bool written);
  std::atomic<uint32_t>* OnMonitor() { return &obj->monitor; }
  DEF_END(buffer);

  static constexpr int SlotOf(const Interface::Table& table) {
    return automat::SlotOf<run_tbl, assembler_arg_tbl, next_tbl, jump_arg_tbl, buffer_tbl>(table);
  }

  mutable HeapToC base_toc{5};

  Owned<PrimitiveAdapter> primitive_adapter{*this};

  Instruction();
  Instruction(const Instruction&);

  ToC* BaseToc() const override { return &base_toc; }

  void UpdateToC();

  LoopControl Interfaces(const std::function<LoopControl(Interface)>& cb) override;

  void Run();

  std::string_view Name() const override;
  Ptr<Object> OnClone() const override;

  struct Widget : Toy {
    constexpr static float kWidth = 63.5_mm;
    constexpr static float kHeight = 44.5_mm;
    constexpr static float kBorderMargin = 4_mm;
    constexpr static float kDiagonal = Sqrt(kWidth * kWidth + kHeight * kHeight);
    constexpr static Rect kRect =
        Rect::MakeAtZero<LeftX, BottomY>(Instruction::Widget::kWidth, Instruction::Widget::kHeight);

    constexpr static float kRegisterTokenWidth = kRegisterIconWidth;
    constexpr static float kRegisterIconScale = kRegisterTokenWidth / kRegisterIconWidth;
    constexpr static float kFixedFlagWidth = 6_mm;
    constexpr static float kMinTextScale = 0.9;
    constexpr static float kMaxTextScale = 1.1;

    constexpr static float kXMin =
        Instruction::Widget::kRect.left + Instruction::Widget::kBorderMargin * 2;
    constexpr static float kXMax =
        Instruction::Widget::kRect.right - Instruction::Widget::kBorderMargin * 2;
    constexpr static float kXRange = kXMax - kXMin;
    constexpr static float kXCenter = (kXMax + kXMin) / 2;
    constexpr static float kYMax =
        Instruction::Widget::kRect.top - Instruction::Widget::kBorderMargin * 2;
    constexpr static float kYMin =
        Instruction::Widget::kRect.bottom + Instruction::Widget::kBorderMargin * 2;
    constexpr static float kYRange = kYMax - kYMin;
    constexpr static float kYCenter = (kYMax + kYMin) / 2;
    constexpr static float kLineHeight = 11_mm;

    std::unique_ptr<PrimitiveAdapterToy> imm_toy;
    std::unique_ptr<ui::Widget> condition_code_widget;
    float scale = 1;
    llvm::SmallVector<Vec2, 10> token_position;
    llvm::SmallVector<float, 10> string_width_scale;

    mc::Inst inst;
    Str assembly_text;
    Str machine_text;

    struct Token {
      enum Tag : uint8_t {
        String,
        RegisterOperand,
        ImmediateOperand,
        FixedRegister,
        FixedFlag,
        ConditionCode,
        FixedCondition,
        BreakLine,
      } tag;
      union {
        const char* str;
        unsigned reg;
        unsigned imm;
        unsigned fixed_reg;
        Flag flag;
        llvm::X86::CondCode fixed_cond;
      };
    };

    std::span<const Token> tokens;

    Widget(ui::Widget* parent, Object&);

    std::string_view Name() const override { return "Instruction Widget"; }
    SkPath Shape() const override;
    void OnPoll(time::Timer&) override;
    Tock Tick(time::Timer&) override;
    void Draw(SkCanvas&) const override;
    Vec2AndDir ArgStart(const Interface::Table&) override;
  };

  Str ToAsmStr() const;

  NestedWeakPtr<const mc::Inst> ToMC() {
    return NestedWeakPtr<const mc::Inst>(AcquireWeakPtr<ReferenceCounted>(), &mc_inst);
  }

  std::unique_ptr<Toy> MakeToy(ui::Widget* parent) override;

  void SerializeState(ObjectSerializer& writer) const override;
  bool DeserializeKey(ObjectDeserializer& d, StrView key) override;
};

}  // namespace automat::library
