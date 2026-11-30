#pragma once
// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

#include "animation.hpp"
#include "argument.hpp"
#include "object.hpp"
#include "optional.hpp"
#include "pointer.hpp"

namespace automat {

struct Croppable : Interface {
  struct Table : Interface::Table {
    static bool classof(const Interface::Table* i) { return i->kind == Interface::kCroppable; }

    Ptr<Object> (*make_cropped)(Croppable) = nullptr;

    static std::unique_ptr<Action> DefaultActivate(Span<Interface>, ui::Pointer&, Toy*);
    static std::unique_ptr<ui::Widget> DefaultMakeIcon(Interface, ui::Widget* parent);

    constexpr Table(StrView name) : Interface::Table(Interface::kCroppable, name) {}
  };

  struct State {};

  INTERFACE_BOUND(Croppable, Interface)

  template <typename ImplT>
  struct Def : State, Interface::DefBase {
    using Impl = ImplT;
    using Bound = Croppable;

    static constexpr Table MakeTable() {
      Table t(ImplT::kName);
      t.FillFrom<ImplT>();
      if constexpr (requires(ImplT& i) { i.MakeCropped(); }) {
        t.make_cropped = [](Croppable self) -> Ptr<Object> {
          return static_cast<ImplT&>(self).MakeCropped();
        };
        t.activate = &Table::DefaultActivate;
        t.make_icon = &Table::DefaultMakeIcon;
      }
      return t;
    }

    inline constinit static Table tbl = MakeTable();
  };
};

float RandomCropHue();

struct Scissors : InterfaceArgument<Croppable, Interface::kScissors> {
  using BaseArg = InterfaceArgument<Croppable, Interface::kScissors>;

  struct Table : BaseArg::Table {
    static bool classof(const Interface::Table* i) { return i->kind == Interface::kScissors; }

    static std::unique_ptr<Action> DefaultActivate(Span<Interface>, ui::Pointer&, automat::Toy*);

    constexpr Table(StrView name) : BaseArg::Table(name) {
      cursor = ui::Cursor::Grab;
      activate = &DefaultActivate;
    }
  };

  struct State : BaseArg::State {
    float hue = RandomCropHue();
    State() = default;
    State(const State& other) : BaseArg::State(other) {}
  };

  INTERFACE_BOUND(Scissors, BaseArg)

  template <typename ImplT>
  struct Def : State, Interface::DefBase {
    using Impl = ImplT;
    using Bound = Scissors;

    bool OnIsConnected() { return !this->target.IsExpired(); }

    static constexpr Table MakeTable() {
      Table t(ImplT::kName);
      t.template FillFrom<ImplT>();
      return t;
    }

    inline constinit static Table tbl = MakeTable();
  };
};

struct CropScissors : ArgumentToy {
  struct Group {
    Linked<Croppable> croppable;
    Vec<std::unique_ptr<ui::Widget>> gizmos;
    Vec2 center;
    Vec2 size;
    animation::Kinetic<Vec2> center_deflection;
    animation::Kinetic<Vec2> size_deflection;
    animation::Kinetic<float> unfolding;
    Vec2 extent;

    Group() = default;
    Group(Group&&) noexcept = default;
    Group& operator=(Group&&) noexcept = default;

    Vec2 DrawnCenter() const { return center + center_deflection.value; }
    Vec2 DrawnSize() const { return (size + size_deflection.value) * Vec2(1, unfolding.value); }
    Tock Unfold(Vec2 target_center, Vec2 target_size, time::Timer&);
    Tock Fold(time::Timer&);
  };

  MortalPtr<ui::Pointer> pointer;
  struct Box {
    Vec2 center;
    SinCos turn;
    float scale;
    Vec2 size;

    SkMatrix ToScissors() const {
      return SkMatrix::Translate(center.x, center.y)
          .preConcat(turn.ToMatrix())
          .preScale(scale, scale);
    }
  };
  Optional<Box> box;
  Vec<Group> groups;

  MortalPtr<ObjectToy> cropped_toy;
  float hue;
  const ui::Widget* base_source = nullptr;
  Vec2 pivot;
  SinCos turn;
  float scale = 1;
  float elevation = 0;
  float halves_distance = 0;
  animation::Kinetic<Vec2> pivot_deflection;
  animation::Kinetic<SinCos> turn_deflection;
  animation::Kinetic<float> scale_deflection;
  animation::Kinetic<float> opening;
  animation::Kinetic<float> halves_distance_deflection;
  animation::Kinetic<float> elevation_deflection;
  uint32_t observed_target_monitors = 0;

  CropScissors(ui::Widget* parent, Scissors scissors);

  Group* FindGroup(const Linked<Croppable>& croppable);
  Group& FindOrMakeGroup(const Linked<Croppable>& croppable);
  SkMatrix BoxToScissors() const;

  virtual void OpenCrop(Object& cropped, automat::Toy& croppable_toy, Vec2 point) = 0;
  virtual void MoveCrop(Croppable target, Object& cropped, automat::Toy& croppable_toy,
                        Vec2 point) = 0;
  virtual Tock UnfoldGroup(Croppable target, Object& cropped, automat::Toy& croppable_toy,
                           time::Timer&) = 0;
  virtual Tock FoldGroup(Group&, time::Timer&) = 0;

  SkPath Shape() const override;
  Optional<Rect> DrawBounds() const override;
  Interface FindOption(ui::Pointer&, ui::ActionTrigger) override;
  void FillMenu(ui::Pointer&, Menu&) override;
  void OnReparent(ui::Widget& new_parent, SkM44& fix) override;
  void OnPoll(time::Timer&) override;
  Tock Tick(time::Timer&) override;
  void Draw(SkCanvas&) const override;
};

struct CroppedToy : ObjectToy {
  std::unique_ptr<Toy> inner;
  float hue;
  uint32_t observed_target_monitors = 0;

  CroppedToy(ui::Widget* parent, Object& cropped);

  virtual void UpdateInner() {}

  bool CenteredAtZero() const override { return true; }
  SkPath Shape() const override;
  Optional<Rect> DrawBounds() const override;
  bool AllowChildPointerEvents(ui::Widget& child) const override;
  void FillMenu(ui::Pointer&, Menu&) override;
  void OnPoll(time::Timer&) override;
  Tock Tick(time::Timer&) override;
  void Draw(SkCanvas&) const override;
};

struct CropBox : ui::Widget {
  Vec2 size;

  CropBox(ui::Widget* parent);

  SkPath Shape() const override { return SkPath(); }
  Optional<Rect> DrawBounds() const override;
  Tock Tick(time::Timer&) override { return Tock::Draw; }
  void Draw(SkCanvas&) const override;
};

struct CropHandle : ui::Widget {
  Vec2 origin;
  float scale = 0;
  SkPath outline;
  Interface::Table* option = nullptr;

  CropHandle(ui::Widget* parent);

  static SkPath Corner(Vec2 outward);
  static SkPath End(Vec2 outward);

  SkPath Shape() const override;
  Optional<Rect> DrawBounds() const override;
  Interface FindOption(ui::Pointer&, ui::ActionTrigger) override;
  Tock Tick(time::Timer&) override { return Tock::Shape; }
  void Draw(SkCanvas&) const override;
};

}  // namespace automat
