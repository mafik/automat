// SPDX-FileCopyrightText: Copyright 2025 Automat Authors
// SPDX-License-Identifier: MIT
#include "library_instruction_library.hpp"

#include <include/core/SkBlurTypes.h>
#include <include/core/SkColor.h>
#include <include/core/SkPathBuilder.h>
#include <include/core/SkPathIter.h>
#include <include/core/SkPathMeasure.h>
#include <include/core/SkPathUtils.h>
#include <include/pathops/SkPathOps.h>
#include <llvm/MC/MCInstBuilder.h>
#include <llvm/MC/MCInstrInfo.h>
#include <llvm/MC/MCRegisterInfo.h>
#include <llvm/lib/Target/X86/MCTargetDesc/X86MCTargetDesc.h>
#include <llvm/lib/Target/X86/X86Subtarget.h>

#include <automat/x86.hpp>
#include <cmath>
#include <ranges>

#include "animation.hpp"
#include "automat.hpp"
#include "embedded.hpp"
#include "font.hpp"
#include "library_instruction.hpp"
#include "llvm_asm.hpp"
#include "math.hpp"
#include "object_source.hpp"
#include "root_widget.hpp"
#include "textures.hpp"
#include "time.hpp"

using namespace std;
using namespace llvm;

namespace automat::library {

InstructionLibrary::InstructionLibrary() { Filter(); }

void InstructionLibrary::Filter() {
  instructions.clear();
  auto& mc_instr_info = *LLVM_Assembler::Get().mc_instr_info;
  auto& mc_inst_printer = *LLVM_Assembler::Get().mc_inst_printer;
  auto& mc_subtarget_info = *LLVM_Assembler::Get().mc_subtarget_info;
  auto& mc_reg_info = *LLVM_Assembler::Get().mc_reg_info;
  auto& mc_asm_info = *LLVM_Assembler::Get().mc_asm_info;

  std::vector<bool> visited(mc_instr_info.getNumOpcodes(), false);

  auto AddOpcode = [&](int i) {
    if (visited[i]) return;
    visited[i] = true;

    MCInstBuilder builder(i);
    const MCInstrDesc& op = mc_instr_info.get(i);

    auto operands = op.operands();

    deque<unsigned> read_from_queue = {read_from.begin(), read_from.end()};  // register index 0..5
    deque<unsigned> write_to_queue = {write_to.begin(), write_to.end()};     // register index 0..5

    auto implicit_defs = op.implicit_defs();
    for (auto& def : implicit_defs) {
      for (int write_to_i = 0; write_to_i < write_to_queue.size(); ++write_to_i) {
        auto reg_ours = write_to_queue[write_to_i];
        auto reg_llvm = kRegisters[reg_ours].llvm_reg;

        if (reg_llvm == def || mc_reg_info.isSuperRegister(def, reg_llvm)) {
          write_to_queue.erase(write_to_queue.begin() + write_to_i);
          break;
        }
      }
    }
    for (auto& use : op.implicit_uses()) {
      for (int read_from_i = 0; read_from_i < read_from_queue.size(); ++read_from_i) {
        auto reg_ours = read_from_queue[read_from_i];
        auto reg_llvm = kRegisters[reg_ours].llvm_reg;

        if (reg_llvm == use || mc_reg_info.isSuperRegister(use, reg_llvm)) {
          read_from_queue.erase(read_from_queue.begin() + read_from_i);
          break;
        }
      }
    }

    for (int operand_i = 0; operand_i < operands.size(); ++operand_i) {
      auto& operand = operands[operand_i];
      if (operand.OperandType == MCOI::OPERAND_REGISTER) {
        deque<unsigned>* queue = (operand_i == 0) ? &write_to_queue : &read_from_queue;

        unsigned reg_llvm;

        if (auto tied_to = op.getOperandConstraint(operand_i, MCOI::OperandConstraint::TIED_TO);
            tied_to != -1) {
          assert(tied_to < operand_i);
          MCOperand& tied_operand = ((MCInst&)builder).getOperand(tied_to);
          reg_llvm = tied_operand.getReg();
        } else if (queue->empty()) {
          const MCRegisterClass& reg_class = mc_reg_info.getRegClass(operand.RegClass);
          auto reg_class_name = mc_reg_info.getRegClassName(&reg_class);
          reg_llvm = reg_class.getRegister(0);
        } else {
          auto super_reg = kRegisters[queue->front()].llvm_reg;
          const MCRegisterClass& reg_class = mc_reg_info.getRegClass(operand.RegClass);
          reg_llvm = reg_class.getRegister(0);
          for (auto reg : reg_class) {
            if (reg == super_reg || mc_reg_info.isSuperRegister(reg, super_reg)) {
              reg_llvm = reg;
              queue->pop_front();
              break;
            }
          }
        }
        builder.addReg(reg_llvm);
      } else if (operand.OperandType == MCOI::OPERAND_IMMEDIATE) {
        builder.addImm(0);
      } else if (operand.OperandType == MCOI::OPERAND_MEMORY) {
        // TODO: memory...
      } else if (operand.OperandType == MCOI::OPERAND_PCREL) {
        builder.addImm(0);
      } else if (operand.OperandType == X86::OPERAND_COND_CODE) {
        builder.addImm(X86::CondCode::COND_NE);
      } else {
        assert(false);
      }
      if (operand.isBranchTarget()) {
      }
    }

    if (!read_from_queue.empty() || !write_to_queue.empty()) {
      return;
    }

    MCInst& inst = builder;
    instructions.push_back(inst);
  };

  auto AddGroup = [&](const x86::Group& group) {
    for (auto& opcode : group.opcodes) {
      AddOpcode(opcode);
    }
  };

  auto AddCategory = [&](const x86::Category& category) {
    if (selected_group == -1) {
      for (auto& group : category.groups) {
        AddGroup(group);
      }
    } else {
      AddGroup(category.groups[selected_group]);
    }
  };

  if (selected_category == -1) {
    for (auto& category : x86::kCategories) {
      AddCategory(category);
    }
  } else {
    AddCategory(x86::kCategories[selected_category]);
  }
}

string_view InstructionLibrary::Name() const { return "Instruction Library"; }

Ptr<Object> InstructionLibrary::OnClone() const { return MAKE_PTR(InstructionLibrary); }

constexpr float kRoseFanDegrees = 180;
constexpr float kStartDist = 0;  // distance from the center, at which stalk starts
constexpr float kCornerDist = Instruction::Widget::kDiagonal / 2;
constexpr float kRoseDist = 8_cm;
constexpr static Rect kFrontInstructionRect =
    Instruction::Widget::kRect.MoveBy(-Instruction::Widget::kRect.Size() / 2);
constexpr static Rect kBackInstructionRect =
    Rect::MakeAtZero(Instruction::Widget::kHeight, Instruction::Widget::kWidth);

void InstructionLibrary::Widget::ConnectionPositions(Vec<Vec2AndDir>& out_positions) const {
  float corner_y = (kFrontInstructionRect.top + kBackInstructionRect.top) / 2;
  out_positions.push_back({.pos = {kBackInstructionRect.right, corner_y}, .dir = 180_deg});
  out_positions.push_back({.pos = {kBackInstructionRect.left, -corner_y}, .dir = 0_deg});
}

static SkPathMeasure CategoryPathMeasure(int i, int n) {
  float branch_dir =
      kRoseFanDegrees * M_PI / 180 * i / (n - 1) + (180 - kRoseFanDegrees) * M_PI / 180 / 2;

  SinCos branch_dir_sin_cos = SinCos::FromRadians(branch_dir);

  float angle_off_vertical = branch_dir - M_PI / 2;

  constexpr int kSegmentCount = 2;
  SkPathBuilder stem_builder;
  Vec2 segment_start = Vec2::Polar(branch_dir_sin_cos, kStartDist);
  float segment_start_angle_offset = 0;
  constexpr float kSegmentLength = (kRoseDist - kStartDist) / kSegmentCount;
  constexpr float kControlPointDistance = kSegmentLength / 2;
  stem_builder.moveTo(segment_start);
  for (int segment = 0; segment < kSegmentCount; ++segment) {
    float segment_end_dist = kStartDist + kSegmentLength * (segment + 1);
    Vec2 segment_end = Vec2::Polar(branch_dir_sin_cos, segment_end_dist);
    float segment_end_angle_offset =
        (fmodf(i * 1.7156420f + segment * 1.92345678f + 0.2f, 1.f) - 0.5) * 1.5 *
        0.5;  // Pseudo-random

    if (segment == kSegmentCount - 1) {
      segment_end_angle_offset = angle_off_vertical / 3;
    }

    Vec2 cp1 = segment_start +
               Vec2::Polar(branch_dir_sin_cos + SinCos::FromRadians(segment_start_angle_offset),
                           kControlPointDistance);
    Vec2 cp2 = segment_end -
               Vec2::Polar(branch_dir_sin_cos + SinCos::FromRadians(segment_end_angle_offset),
                           kControlPointDistance);
    stem_builder.cubicTo(cp1, cp2, segment_end);
    segment_start = segment_end;
    segment_start_angle_offset = segment_end_angle_offset;
  }

  return SkPathMeasure(stem_builder.detach(), false, 1000);
}

struct StalkMetrics {
  const float kMaximumStalkLength;
  const float kMinimumStalkLength;  // Length of the stalk in its shortest state
  const float kStalkLengthRange;
  const float kStalkTipDistance;

  StalkMetrics(SkPathMeasure& path_measure, float growth)
      : kMaximumStalkLength(path_measure.getLength()),
        kMinimumStalkLength((kCornerDist - kStartDist) / (kRoseDist - kStartDist) *
                            kMaximumStalkLength),
        kStalkLengthRange(kMaximumStalkLength - kMinimumStalkLength),
        kStalkTipDistance(kMinimumStalkLength + kStalkLengthRange * growth) {}
};

static pair<Vec2, float> RosePosition(SkPathMeasure& path_measure, float growth) {
  StalkMetrics stalk_metrics(path_measure, growth);

  Vec2 rose_pos;
  Vec2 rose_tangent;
  (void)path_measure.getPosTan(stalk_metrics.kStalkTipDistance, &rose_pos.sk, &rose_tangent.sk);

  float final_rose_dir = atan(rose_tangent);

  return {rose_pos, final_rose_dir};
}

const float kThrowEndDistance = kCornerDist * 1;  // 10_cm;
constexpr int kMaxInstructions = 10;
constexpr float kCategoryLetterSize = 3_mm;
constexpr bool kDebugRoseDrawing = false;
constexpr bool kDebugAnimation = false;

static int VisibleInstructions(InstructionLibrary& library) {
  return std::min<int>(library.instructions.size(), kMaxInstructions);
}

// Return a value from 0 (i=0) to -90 (i=visible_instructions-1) following a nice curve.
static float CardAngleDeg(float i, int visible_instructions, float helix_tween) {
  float t = i / std::max<int>(1, visible_instructions - 1);
  float ret = CosineInterpolate(90, -90, 0.5 + t / 2);  // curve when helix is not hovered
  float ret2 = lerp(0, -90, t);                         // linear curve when helix is hovered
  return lerp(ret, ret2, helix_tween * 0.7f);           // blend between the two curves
}

static void UpdateFilterCounters(InstructionLibrary& library, InstructionLibrary::Widget& widget);

static InstructionLibrary::Widget::Filters LibraryFilters(const InstructionLibrary& library) {
  return {library.read_from, library.write_to, library.selected_category, library.selected_group};
}

ui::Tock InstructionLibrary::Widget::Tick(time::Timer& timer) {
  Tock tock;

  for (int i = 0; i < kGeneralPurposeRegisterCount; ++i) {
    tock.drawing |= animation::LinearApproach(read_from[i].hovered, timer.d, 10,
                                              read_from[i].hovered_animation);
    tock.drawing |=
        animation::LinearApproach(write_to[i].hovered, timer.d, 10, write_to[i].hovered_animation);

    tock.drawing |=
        animation::LinearApproach(read_from[i].pressed, timer.d, 5, read_from[i].pressed_animation);
    tock.drawing |=
        animation::LinearApproach(write_to[i].pressed, timer.d, 5, write_to[i].pressed_animation);
  }

  auto object_Ptr = LockOwner<Object>();
  if (!object_Ptr) return Tock::Draw;

  auto* library = dynamic_cast<InstructionLibrary*>(object_Ptr.get());
  if (!library) return Tock::Draw;

  lock_guard lock(library->mutex);
  auto filters = LibraryFilters(*library);
  if (filters != counted_filters) {
    UpdateFilterCounters(*library, *this);
    if (filters.group >= 0 && filters.group != counted_filters.group) {
      category_states[filters.category].leaves[filters.group].shake.velocity = 150;
    }
    counted_filters = std::move(filters);
  }
  auto& instructions = library->instructions;

  // Animate everything to match the state of `library`.
  auto& root = FindRootWidget();

  int n = VisibleInstructions(*library);

  bool small_deck = instructions.size() <= kMaxInstructions;

  int insert_index = 0;

  for (auto& card : instruction_helix) {
    card.library_index = -1;
  }

  float helix_tween_target = (helix_hovered && isnan(new_cards_dir_deg)) ? 1 : 0;
  tock.drawing |= helix_hover_tween.SineTowards(helix_tween_target, timer.d, 0.5);

  for (int i = 0; i < n; ++i) {
    llvm::MCInst& inst = library->instructions[i];
    // Ensure that instruction_helix contains a card with the given `inst`.
    bool found = false;
    for (int j = 0; j < instruction_helix.size(); ++j) {
      auto& card = instruction_helix[j];
      if (card.instruction->mc_inst.getOpcode() == inst.getOpcode()) {
        if (isnan(card.throw_direction_deg) || (j == i)) {
          // Only update the rotation if the card is not being animated
          card.angle = CardAngleDeg(i + rotation_offset_t, n, helix_hover_tween);
        }
        card.library_index = i;
        card.instruction->mc_inst = inst;
        card.instruction->UpdateToC();
        found = true;
        // New cards should be inserted after the card that matches InstructionLibrary deck.
        insert_index = j + 1;
        break;
      }
    }
    if (!found) {
      auto instruction = MAKE_PTR(Instruction);
      instruction->mc_inst = inst;
      instruction->UpdateToC();
      auto widget = make_unique<Instruction::Widget>(this, *instruction);
      auto it = instruction_helix.insert(instruction_helix.begin() + insert_index,
                                         InstructionCard{std::move(widget), instruction});
      it->angle = CardAngleDeg(i + rotation_offset_t, n, helix_hover_tween);
      it->library_index = i;
      if (insert_index == 0) {
        if (isnan(new_cards_dir_deg)) {
          it->throw_direction_deg = rng.RollFloat(-180, 180);
        } else {
          it->throw_direction_deg = new_cards_dir_deg;
        }
        it->throw_t = 0.5;
      }
      insert_index++;
    }
  }

  // TODO: This makes category switching boring.
  // Consider animations based on card target states (index up, index down, remove, add)
  while (!instruction_helix.empty() && instruction_helix.back().library_index == -1) {
    instruction_helix.pop_back();
  }

  for (int j = 0; j < instruction_helix.size(); ++j) {
    auto& card = instruction_helix[j];
    if (card.library_index >= 0) {
      if (isnan(card.throw_direction_deg)) {
        card.throw_t = 0;
      } else {
        if (j < card.library_index) {
          // We should move the card deeper into the deck (reordered)
          tock.drawing |=
              animation::LinearApproach(1, timer.d, kDebugAnimation ? 1 : 5, card.throw_t);
        } else {
          // Card is moving back to the deck
          tock.drawing |=
              animation::LinearApproach(0, timer.d, kDebugAnimation ? 1 : 5, card.throw_t);
          if (card.throw_t == 0) {
            card.throw_direction_deg = NAN;
          }
        }
      }
    } else {
      if (isnan(card.throw_direction_deg)) {
        card.throw_direction_deg = rng.RollFloat(-180, 180);
      }
      tock.drawing |= animation::LinearApproach(1, timer.d, kDebugAnimation ? 1 : 5, card.throw_t);
      if (card.throw_t >= 1) {
        // Delete the card
        instruction_helix.erase(instruction_helix.begin() + j);
        --j;
        continue;
      }
    }
  }

  // Adjust z-order of cards that move their position in the deck
  for (int j = 0; j < instruction_helix.size(); ++j) {
    auto& card = instruction_helix[j];
    if (isnan(card.throw_direction_deg)) {
      continue;  // skip cards which are not being animated
    }
    bool move_down = card.library_index > j && card.throw_t > 0.5;
    bool move_up = card.library_index >= 0 && card.library_index < j && card.throw_t < 0.5;
    if (move_down || move_up) {
      auto card_copy = std::move(instruction_helix[j]);
      instruction_helix.erase(instruction_helix.begin() + j);
      card_copy.angle =
          CardAngleDeg(card_copy.library_index + rotation_offset_t, n, helix_hover_tween);
      instruction_helix.insert(instruction_helix.begin() + card_copy.library_index,
                               std::move(card_copy));
      if (move_down) {
        --j;
      }
    }
  }

  tock.drawing |= rotation_offset_t.SineTowards(rotation_offset_t_target, timer.d, 0.2);

  for (int i = 0; i < category_states.size(); ++i) {
    auto& category = x86::kCategories[i];
    auto& category_state = category_states[i];
    auto path_measure = CategoryPathMeasure(i, category_states.size());
    StalkMetrics stalk_metrics(path_measure, category_state.growth);

    float target_length = 0;
    if (i == library->selected_category) {
      target_length = 1;
    }
    tock.shaping |= category_state.growth.SineTowards(target_length, timer.d, 1);
    tock.drawing |= category_state.shake.SpringTowards(0, timer.d, 0.2, 0.5);

    for (int j = 0; j < category.groups.size(); ++j) {
      auto& leaf_state = category_state.leaves[j];

      float group_distance = stalk_metrics.kMinimumStalkLength + stalk_metrics.kStalkLengthRange *
                                                                     (j + 0.5) /
                                                                     (category.groups.size() + 1.5);
      float target_growth = 0;
      float animation_period_seconds = 0.1;
      float target_hue_rotate = 0;
      if (group_distance < stalk_metrics.kStalkTipDistance) {
        animation_period_seconds = 0.5;
        target_growth = 1;
        if (library->selected_group == j) {
          target_growth = 1.1;
          target_hue_rotate = -0.15;
        }
      }
      tock.shaping |=
          leaf_state.growth.SineTowards(target_growth, timer.d, animation_period_seconds);
      tock.drawing |=
          animation::LinearApproach(target_hue_rotate, timer.d, 0.3, leaf_state.hue_rotate);
      tock.drawing |= leaf_state.shake.SpringTowards(0, timer.d, 0.1, 0.5);
      Vec2 leaf_base_position;
      Vec2 stalk_tangent;
      (void)path_measure.getPosTan(group_distance, &leaf_base_position.sk, &stalk_tangent.sk);
      SinCos leaf_dir = SinCos::FromVec2(stalk_tangent, 1);
      leaf_dir = leaf_dir + (j % 2 ? 60_deg : -60_deg);

      leaf_state.position = leaf_base_position + Vec2::Polar(leaf_dir, 1_cm * leaf_state.growth);
      leaf_state.radius = 5_mm * leaf_state.growth;
    }

    auto [rose_pos, final_rose_dir] = RosePosition(path_measure, category_state.growth);
    category_state.position = rose_pos + Vec2::Polar(final_rose_dir, 8_mm);
    category_state.radius = 5_mm + 5_mm * category_state.growth;
  }

  for (auto& card : instruction_helix) {
    SkMatrix transform;
    float rotation_deg = card.angle;
    float throw_t = 0;
    if (!isnan(card.throw_direction_deg)) {
      throw_t = card.throw_t;
      float throw_distance = sin(throw_t * M_PI) * kThrowEndDistance;
      Vec2 throw_vec = Vec2::Polar(SinCos::FromDegrees(card.throw_direction_deg), throw_distance);
      transform.preTranslate(throw_vec.x, throw_vec.y);
      rotation_deg = CosineInterpolate(rotation_deg, -90, throw_t);
      float scale = std::cos(throw_t * M_PI);
      transform.preRotate(card.throw_direction_deg);
      transform.preScale(scale, 1);
      transform.preRotate(-card.throw_direction_deg);
    }
    transform.preRotate(rotation_deg);
    transform.preTranslate(-Instruction::Widget::kWidth / 2, -Instruction::Widget::kHeight / 2);
    card.widget->local_to_parent = SkM44(transform);
  }

  for (auto& card : instruction_helix) {
    if (card.throw_t < 0.5) layers.OrderAbove(card.widget.get());
  }
  for (auto& card : std::ranges::reverse_view(instruction_helix)) {
    if (card.throw_t >= 0.5) layers.OrderAbove(card.widget.get());
  }

  if (tock.shape) rose_zone->WakeAnimation();
  return tock;
}

PersistentImage rose0 = PersistentImage::MakeFromAsset(embedded::assets_rose_0_webp,
                                                       PersistentImage::MakeArgs{.width = 3_cm});

PersistentImage rose1 = PersistentImage::MakeFromAsset(embedded::assets_rose_1_webp,
                                                       PersistentImage::MakeArgs{.width = 3_cm});

PersistentImage rose2 = PersistentImage::MakeFromAsset(embedded::assets_rose_2_webp,
                                                       PersistentImage::MakeArgs{.width = 3_cm});

PersistentImage rose3 = PersistentImage::MakeFromAsset(embedded::assets_rose_3_webp,
                                                       PersistentImage::MakeArgs{.width = 3_cm});

PersistentImage rose4 = PersistentImage::MakeFromAsset(embedded::assets_rose_4_webp,
                                                       PersistentImage::MakeArgs{.width = 3_cm});

PersistentImage rose5 = PersistentImage::MakeFromAsset(embedded::assets_rose_5_webp,
                                                       PersistentImage::MakeArgs{.width = 3_cm});

PersistentImage rose6 = PersistentImage::MakeFromAsset(embedded::assets_rose_6_webp,
                                                       PersistentImage::MakeArgs{.width = 3_cm});

PersistentImage* rose_images[] = {&rose0, &rose1, &rose2, &rose3, &rose4, &rose5, &rose6};

constexpr float kSmallRoseRadius = 6_mm;
constexpr float kLargeRoseRadius = 12_mm;

PersistentImage stalk = PersistentImage::MakeFromAsset(embedded::assets_stalk_png,
                                                       PersistentImage::MakeArgs{.width = 1_cm});

PersistentImage leaf = PersistentImage::MakeFromAsset(embedded::assets_leaf_webp,
                                                      PersistentImage::MakeArgs{.width = 1.2_cm});

PersistentImage venus = PersistentImage::MakeFromAsset(
    embedded::assets_venus_webp, PersistentImage::MakeArgs{.height = Instruction::Widget::kHeight});

static ui::Font& HeavyFont() {
  static auto font = ui::Font::MakeV2(ui::Font::GetGrenzeSemiBold(), kCategoryLetterSize);
  return *font;
}

static ui::Font& RegularFont() {
  static auto font = ui::Font::MakeV2(ui::Font::GetGrenzeRegular(), kCategoryLetterSize);
  return *font;
}

static ui::Font& LightFont() {
  static auto font = ui::Font::MakeV2(ui::Font::GetGrenzeLight(), kCategoryLetterSize);
  return *font;
}

auto read_icon = PersistentImage::MakeFromAsset(embedded::assets_reg_read_webp,
                                                PersistentImage::MakeArgs{.width = 9_mm});

auto write_icon = PersistentImage::MakeFromAsset(embedded::assets_reg_write_webp,
                                                 PersistentImage::MakeArgs{.width = 9_mm});

constexpr float kTableCellSize = 8_mm;
constexpr float kTableRadius = 2_mm;
constexpr float kTableMarginTop = -kCornerDist - kTableCellSize;
constexpr int kTableCols = 1 + size(kRegisters);
constexpr int kTableRows = 2;
constexpr Rect kRegisterTableRect =
    Rect::MakeAtZero<CenterX, TopY>(kTableCols * kTableCellSize, kTableRows* kTableCellSize)
        .MoveBy({0, kTableMarginTop});

void InstructionLibrary::Widget::Draw(SkCanvas& canvas) const {
  SkPaint text_shadow_paint;
  // It's scaled down by Font::DrawText so it's really in ~pixels
  text_shadow_paint.setMaskFilter(SkMaskFilter::MakeBlur(kOuter_SkBlurStyle, 0.5));
  text_shadow_paint.setColor("#000000"_color);

  SkPaint text_fill_paint;
  text_fill_paint.setStyle(SkPaint::Style::kFill_Style);
  text_fill_paint.setColor("#ffffff"_color);

  SkPaint debug_paint;
  debug_paint.setStyle(SkPaint::Style::kStroke_Style);
  debug_paint.setColor("#ff0000"_color);

  ui::Font font = LightFont();
  constexpr int kCategoryCount = std::size(x86::kCategories);
  // For each category draw a rose:
  // 1. Cubic curve with control points along a line from the center to the edge.
  // 2. Pseudo-random offsets to tangents to make the curve more interesting.
  // 3. Leaves drawn alternatively along the curve, at offset to the current tangent.
  // 4. Rose drawn at the end of the curve.
  for (int i = 0; i < kCategoryCount; ++i) {
    // Number between 0 and 1 that indicates how much the rose has grown.
    float growth = category_states[i].growth;

    auto& category = x86::kCategories[i];
    float branch_dir = kRoseFanDegrees * M_PI / 180 * i / (kCategoryCount - 1) +
                       (180 - kRoseFanDegrees) * M_PI / 180 / 2;

    SinCos branch_dir_sin_cos = SinCos::FromRadians(branch_dir);

    SkPathMeasure path_measure = CategoryPathMeasure(i, kCategoryCount);
    StalkMetrics stalk_metrics(path_measure, growth);

    float step_length = 1_cm;
    float step_width = 1_cm;

    float top_width = 5_mm + 2_mm * growth;
    float bottom_width = 9_mm + 2_mm * growth;

    // Draw the stalk
    for (float distance = stalk_metrics.kStalkTipDistance; distance > 0; distance -= step_length) {
      Vec2 start_position;
      Vec2 start_tangent;
      Vec2 end_position;
      Vec2 end_tangent;
      (void)path_measure.getPosTan(distance, &start_position.sk, &start_tangent.sk);
      float end_distance = max<float>(0, distance - step_length);
      (void)path_measure.getPosTan(end_distance, &end_position.sk, &end_tangent.sk);

      Vec2 start_normal = Rotate90DegreesClockwise(start_tangent);
      Vec2 end_normal = Rotate90DegreesClockwise(end_tangent);

      float start_width =
          lerp(top_width, bottom_width,
               (stalk_metrics.kStalkTipDistance - distance) / stalk_metrics.kStalkLengthRange);
      float end_width =
          lerp(top_width, bottom_width,
               (stalk_metrics.kStalkTipDistance - end_distance) / stalk_metrics.kStalkLengthRange);

      Vec2 cubics[12];

      Vec2 top_left = start_position - start_normal * start_width / 2;
      Vec2 top_right = start_position + start_normal * start_width / 2;
      Vec2 bottom_right = end_position + end_normal * end_width / 2;
      Vec2 bottom_left = end_position - end_normal * end_width / 2;

      float left_dist = Length(top_left - bottom_left);
      float right_dist = Length(top_right - bottom_right);

      cubics[0] = top_left;  // top left
      cubics[1] = top_left + start_normal * start_width / 3;
      cubics[2] = top_right - start_normal * start_width / 3;
      cubics[3] = top_right;  // top right
      cubics[4] = top_right - start_tangent * right_dist / 3;
      cubics[5] = bottom_right + end_tangent * right_dist / 3;
      cubics[6] = bottom_right;  // bottom right
      cubics[7] = bottom_right - end_normal * end_width / 3;
      cubics[8] = bottom_left + end_normal * end_width / 3;
      cubics[9] = bottom_left;  // bottom left
      cubics[10] = bottom_left + end_tangent * left_dist / 3;
      cubics[11] = top_left - start_tangent * left_dist / 3;

      SkPoint texCoords[4] = {
          {0, 0},
          {1_cm, 0},
          {1_cm, 1_cm},
          {0, 1_cm},
      };

      canvas.drawPatch(&cubics[0].sk, nullptr, texCoords, SkBlendMode::kSrcOver, stalk.paint);
    }

    auto& category_state = category_states[i];

    // Draw leaves along the stalk
    int group_count = category.groups.size();

    for (int j = 0; j < group_count; ++j) {
      auto& leaf_state = category_state.leaves[j];
      float group_distance = stalk_metrics.kMinimumStalkLength +
                             stalk_metrics.kStalkLengthRange * (j + 0.5) / (group_count + 1.5);
      if (group_distance >= stalk_metrics.kStalkTipDistance) {
        continue;
      }
      Vec2 leaf_base_position;
      Vec2 stalk_tangent;
      (void)path_measure.getPosTan(group_distance, &leaf_base_position.sk, &stalk_tangent.sk);
      SinCos leaf_dir = SinCos::FromVec2(stalk_tangent, 1);
      leaf_dir = leaf_dir + (j % 2 ? 60_deg : -60_deg);

      // Stamp the leaf texture
      canvas.save();
      canvas.translate(leaf_base_position.x, leaf_base_position.y);
      canvas.rotate(leaf_dir.ToDegrees());
      if (j % 2) {
        canvas.scale(1, -1);
      }
      canvas.rotate(-62 + leaf_state.shake);
      canvas.scale(leaf_state.growth, leaf_state.growth);
      if (leaf_state.hue_rotate) {
        float hsla_matrix[20] = {1, 0, 0, 0, leaf_state.hue_rotate, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0,
                                 0, 0, 1, 0};
        leaf.paint.setColorFilter(SkColorFilters::HSLAMatrix(hsla_matrix));
      } else {
        leaf.paint.setColorFilter(nullptr);
      }
      leaf.draw(canvas);
      canvas.restore();

      auto& group = category.groups[j];

      float group_name_width = font.MeasureText(group.shortcut);
      // Draw text
      canvas.save();
      canvas.translate(leaf_state.position.x - group_name_width / 2,
                       leaf_state.position.y - kCategoryLetterSize / 2);
      font.DrawText(canvas, group.shortcut, text_shadow_paint);
      font.DrawText(canvas, group.shortcut, text_fill_paint);
      canvas.restore();

      if constexpr (kDebugRoseDrawing) {
        canvas.drawLine(leaf_base_position, leaf_base_position + Vec2::Polar(leaf_dir, 1_cm),
                        debug_paint);
        canvas.drawCircle(leaf_state.position, leaf_state.radius, debug_paint);
      }
    }

    // Draw rose
    auto [rose_pos, final_rose_dir] = RosePosition(path_measure, growth);

    auto& rose = *rose_images[1 + (int)round(growth * (size(rose_images) - 1 - 2))];

    canvas.save();
    canvas.translate(rose_pos.x, rose_pos.y);
    canvas.translate(-rose.width() / 2, rose.height() / 2);
    canvas.rotate(final_rose_dir * 180 / M_PI - 90, rose.width() / 2, -rose.height() / 2);
    canvas.scale(rose.scale(), -rose.scale());
    canvas.translate(5, -65);
    canvas.rotate(category_state.shake, 128, 128 + 64);
    canvas.drawImage(*rose.image, 0, 0);
    canvas.restore();

    auto category_name = category.name;
    float category_name_width = font.MeasureText(category_name);

    Vec2 category_name_position = rose_pos + Vec2::Polar(final_rose_dir, 8_mm);

    canvas.save();
    canvas.translate(category_name_position.x - category_name_width / 2,
                     category_name_position.y - kCategoryLetterSize / 2);
    font.DrawText(canvas, category_name, text_shadow_paint);
    font.DrawText(canvas, category_name, text_fill_paint);
    canvas.restore();

    float category_radius = 5_mm + 5_mm * growth;

    if constexpr (kDebugRoseDrawing) {
      canvas.drawCircle(category_name_position, category_radius, debug_paint);
    }
  }

  {  // Venus
    canvas.save();
    canvas.translate(-venus.width() / 2 - 0.7_cm, -venus.height() / 2);
    venus.draw(canvas);
    canvas.restore();
  }

  {  // Draw Register Table
    auto register_table_rr = SkRRect::MakeRectXY(kRegisterTableRect.sk, kTableRadius, kTableRadius);

    SkPaint register_table_paint;
    register_table_paint.setColor("#e4e4e4"_color);

    canvas.drawRRect(register_table_rr, register_table_paint);

    canvas.save();
    canvas.clipRRect(register_table_rr);
    SkPaint hovered_paint;
    hovered_paint.setColor(SK_ColorWHITE);
    SkPaint pressed_paint;
    pressed_paint.setColor("#003052"_color);
    pressed_paint.setStyle(SkPaint::Style::kStroke_Style);
    pressed_paint.setStrokeWidth(0.2_mm);
    pressed_paint.setAntiAlias(true);
    for (int i = 0; i < kGeneralPurposeRegisterCount; ++i) {
      if (read_from[i].hovered_animation > 0 || read_from[i].pressed_animation > 0) {
        Rect rect_read = Rect::MakeAtZero<LeftX, TopY>(kTableCellSize, kTableCellSize)
                             .MoveBy({kRegisterTableRect.left + kTableCellSize * (i + 1),
                                      kRegisterTableRect.top});

        if (read_from[i].hovered_animation > 0) {
          hovered_paint.setAlphaf(read_from[i].hovered_animation);
          canvas.drawRect(rect_read.sk, hovered_paint);
        }
        if (read_from[i].pressed_animation > 0) {
          rect_read = rect_read.Outset(-0.25_mm);
          canvas.drawArc(rect_read.sk, 90, -360 * read_from[i].pressed_animation, false,
                         pressed_paint);
        }
      }
      if (write_to[i].hovered_animation > 0 || write_to[i].pressed_animation > 0) {
        Rect rect_write = Rect::MakeAtZero<LeftX, BottomY>(kTableCellSize, kTableCellSize)
                              .MoveBy({kRegisterTableRect.left + kTableCellSize * (i + 1),
                                       kRegisterTableRect.bottom});
        if (write_to[i].hovered_animation > 0) {
          hovered_paint.setAlphaf(write_to[i].hovered_animation);
          canvas.drawRect(rect_write.sk, hovered_paint);
        }
        if (write_to[i].pressed_animation > 0) {
          rect_write = rect_write.Outset(-0.25_mm);
          canvas.drawArc(rect_write.sk, 90, -360 * write_to[i].pressed_animation, false,
                         pressed_paint);
        }
      }
    }
    canvas.restore();

    SkPaint line_paint;
    line_paint.setColor("#000000"_color);
    line_paint.setAntiAlias(true);
    line_paint.setStyle(SkPaint::kStroke_Style);
    line_paint.setStrokeWidth(0.1_mm);

    // Horizontal line
    canvas.drawLine(kRegisterTableRect.LeftCenter(), kRegisterTableRect.RightCenter(), line_paint);

    // Vertical lines
    Vec2 top = kRegisterTableRect.TopLeftCorner();
    Vec2 bottom = kRegisterTableRect.BottomLeftCorner();
    for (int i = 1; i < kTableCols; ++i) {
      top.x += kTableCellSize;
      bottom.x += kTableCellSize;
      canvas.drawLine(top, bottom, line_paint);
    }

    // Register icons
    canvas.save();
    canvas.translate(kRegisterTableRect.left, kRegisterTableRect.top);
    canvas.translate(kTableCellSize / 2, kTableCellSize / 2);
    canvas.translate(-kRegisterIconWidth / 2, -kRegisterIconWidth / 2);
    canvas.translate(kTableCellSize, 0.5_mm);
    for (int i = 0; i < size(kRegisters); ++i) {
      auto& register_presentation = kRegisters[i];
      register_presentation.image.draw(canvas);
      canvas.translate(kTableCellSize, 0);
    }
    canvas.restore();

    canvas.save();
    canvas.translate(kRegisterTableRect.left, kRegisterTableRect.top);
    canvas.translate(kTableCellSize / 2 - read_icon.width() / 2,
                     kTableCellSize / 2 - read_icon.height() / 2);
    canvas.translate(0, -kTableCellSize);
    read_icon.draw(canvas);
    canvas.translate(0, -kTableCellSize);
    write_icon.draw(canvas);
    canvas.restore();

    SkPaint table_text_paint;
    table_text_paint.setColor("#003052"_color);
    table_text_paint.setStyle(SkPaint::Style::kFill_Style);

    for (int i = 0; i < size(kRegisters); ++i) {
      canvas.save();
      float w = font.MeasureText(std::to_string(read_from[i].count));
      canvas.translate(kRegisterTableRect.left + kTableCellSize * (i + 1.5f) - w / 2,
                       kRegisterTableRect.top - kTableCellSize * 0.5f - kCategoryLetterSize / 2);
      font.DrawText(canvas, std::to_string(read_from[i].count), table_text_paint);
      canvas.restore();

      canvas.save();
      float w2 = font.MeasureText(std::to_string(write_to[i].count));
      canvas.translate(kRegisterTableRect.left + kTableCellSize * (i + 1.5f) - w2 / 2,
                       kRegisterTableRect.top - kTableCellSize * 1.5f - kCategoryLetterSize / 2);
      font.DrawText(canvas, std::to_string(write_to[i].count), table_text_paint);
      canvas.restore();
    }
  }

  BakeChildren(canvas);
}

static SkPath OuterContour(const SkPath& path) {
  optional<SkPathContourIter::Rec> outer;
  float outer_area = 0;
  SkPathContourIter contours(path.points(), path.verbs(), path.conicWeights());
  while (auto contour = contours.next()) {
    float area = Rect(SkRect::BoundsOrEmpty(contour->fPoints)).Area();
    if (area > outer_area) {
      outer = contour;
      outer_area = area;
    }
  }
  if (!outer) return SkPath();
  return SkPath::Raw(outer->fPoints, outer->fVerbs, outer->fConics, SkPathFillType::kWinding);
}

SkPath InstructionLibrary::Widget::Shape() const {
  constexpr int kCategoryCount = std::size(x86::kCategories);
  Vec2 rose_centers[kCategoryCount];
  SkPathBuilder stalks;
  for (int i = 0; i < kCategoryCount; ++i) {
    float growth = category_states[i].growth;
    SkPathMeasure path_measure = CategoryPathMeasure(i, kCategoryCount);
    StalkMetrics stalk_metrics(path_measure, growth);
    auto [rose_pos, final_rose_dir] = RosePosition(path_measure, growth);
    rose_centers[i] = rose_pos + Vec2::Polar(final_rose_dir, 8_mm);
    path_measure.getSegment(0, stalk_metrics.kStalkTipDistance, &stalks, true);
    stalks.lineTo(rose_centers[i]);
  }
  SkPaint stalk_paint;
  stalk_paint.setStyle(SkPaint::kStroke_Style);
  stalk_paint.setStrokeWidth(2_mm);

  SkOpBuilder builder;
  builder.add(skpathutils::FillPathWithPaint(stalks.detach(), stalk_paint), kUnion_SkPathOp);
  builder.add(SkPath::Circle(0, 0, kCornerDist), kUnion_SkPathOp);
  Rect register_table_and_icons = kRegisterTableRect;
  register_table_and_icons.top += kRegisterIconWidth;
  builder.add(SkPath::Rect(register_table_and_icons), kUnion_SkPathOp);
  for (int i = 0; i < kCategoryCount; ++i) {
    auto& category_state = category_states[i];
    float growth = category_state.growth;
    builder.add(SkPath::Circle(rose_centers[i].x, rose_centers[i].y,
                               lerp(kSmallRoseRadius, kLargeRoseRadius, growth)),
                kUnion_SkPathOp);
    float label_width = LightFont().MeasureText(x86::kCategories[i].name);
    builder.add(SkPath::Rect(Rect::MakeCenter(rose_centers[i], label_width, kCategoryLetterSize)),
                kUnion_SkPathOp);
    for (auto& leaf_state : category_state.leaves) {
      if (leaf_state.growth > 0) {
        builder.add(
            SkPath::Circle(leaf_state.position.x, leaf_state.position.y, 1_cm * leaf_state.growth),
            kUnion_SkPathOp);
      }
    }
  }
  if (auto resolved = builder.resolve()) return OuterContour(*resolved);
  return shape;
}

struct RegisterFilterButton {
  int reg;  // 0..kGeneralPurposeRegisterCount
  bool read;
};

std::optional<RegisterFilterButton> FindRegisterFilterButton(Vec2 contact_point) {
  Rect register_table_rect = kRegisterTableRect;
  register_table_rect.left += kTableCellSize;
  if (register_table_rect.Contains(contact_point)) {
    auto table_point = contact_point - register_table_rect.BottomLeftCorner();
    int reg = table_point.x / kTableCellSize;
    int read = table_point.y / kTableCellSize;
    return RegisterFilterButton{reg, (bool)read};
  }
  return std::nullopt;
}

void InstructionLibrary::Widget::PointerMove(ui::Pointer& p, Vec2 position) {
  Vec2 local_position = TransformDown(*this).mapPoint(position);

  bool new_read_from[kGeneralPurposeRegisterCount] = {};
  bool new_write_to[kGeneralPurposeRegisterCount] = {};

  if (auto reg_btn = FindRegisterFilterButton(local_position)) {
    (reg_btn->read ? new_read_from : new_write_to)[reg_btn->reg] = true;
  }

  for (int i = 0; i < kGeneralPurposeRegisterCount; ++i) {
    if (new_read_from[i] != read_from[i].hovered) {
      read_from[i].hovered = new_read_from[i];
      WakeAnimation();
    }
    if (new_write_to[i] != write_to[i].hovered) {
      write_to[i].hovered = new_write_to[i];
      WakeAnimation();
    }
  }

  bool new_wobble_cards = Length(local_position) < kCornerDist;
  if (kFrontInstructionRect.Contains(local_position)) {
    new_wobble_cards = false;
  }
  if (helix_hovered != new_wobble_cards) {
    helix_hovered = new_wobble_cards;
    WakeAnimation();
  }

  for (int i = 0; i < category_states.size(); ++i) {
    auto& category_state = category_states[i];

    float category_distance = Length(category_state.position - local_position);
    bool category_hovered = category_distance < category_state.radius;
    if (category_hovered && !category_state.hovered) {
      if (category_state.shake.velocity >= 0) {
        category_state.shake.velocity += 80;
      } else {
        category_state.shake.velocity -= 80;
      }
      WakeAnimation();
    }
    category_state.hovered = category_hovered;

    for (int j = 0; j < category_state.leaves.size(); ++j) {
      auto& leaf_state = category_state.leaves[j];
      bool hovered = Length(leaf_state.position - local_position) < leaf_state.radius;

      if (hovered && !leaf_state.hovered) {
        if (leaf_state.shake.velocity >= 0) {
          leaf_state.shake.velocity += 80;
        } else {
          leaf_state.shake.velocity -= 80;
        }
        WakeAnimation();
      }

      leaf_state.hovered = hovered;
    }
  }
}

void InstructionLibrary::Widget::PointerEnter(ui::Pointer& p) {
  if (iconified > 0.5f) return;
  StartWatching(p);
}

void InstructionLibrary::Widget::PointerLeave(ui::Pointer& p) {
  StopWatching(p);
  bool changed = false;

  if (helix_hovered) {
    helix_hovered = false;
    changed = true;
  }

  for (int i = 0; i < kGeneralPurposeRegisterCount; ++i) {
    if (read_from[i].hovered) {
      read_from[i].hovered = false;
      changed = true;
    }
    if (write_to[i].hovered) {
      write_to[i].hovered = false;
      changed = true;
    }
  }
  if (changed) {
    WakeAnimation();
  }
}

struct ScrollDeckAction : Action {
  SinCos angle;
  MortalPtr<InstructionLibrary::Widget> widget;
  Ptr<Object> object;

  InstructionLibrary& library;

  ScrollDeckAction(ui::Pointer& pointer, InstructionLibrary::Widget& widget, Ptr<Object> object)
      : Action(pointer),
        widget(&widget),
        object(object),
        library(dynamic_cast<InstructionLibrary&>(*object)) {
    auto pos = pointer.PositionWithin(widget);
    angle = SinCos::FromVec2(pos);
    widget.new_cards_dir_deg = (angle + 180_deg).ToDegrees();
    widget.WakeAnimation();
  }
  ~ScrollDeckAction() override {
    widget->rotation_offset_t_target = 0;
    widget->new_cards_dir_deg = NAN;
    widget->WakeAnimation();
  }
  void Update() override {
    auto pos = pointer.PositionWithin(*widget);
    auto new_angle = SinCos::FromVec2(pos);
    auto diff = new_angle - angle;

    auto diff_deg = diff.ToDegrees();
    lock_guard lock(library.mutex);
    int n = VisibleInstructions(library);
    float card0_deg = CardAngleDeg(0, n, widget->helix_hover_tween);
    float card1_deg = CardAngleDeg(1, n, widget->helix_hover_tween);
    float step_deg = card0_deg - card1_deg;
    if (abs(diff_deg) > step_deg / 2) {
      bool twist_left = diff_deg > 0;
      angle = angle + SinCos::FromDegrees(twist_left ? step_deg : -step_deg);
      diff = new_angle - angle;
      diff_deg = diff.ToDegrees();

      if (twist_left) {
        auto& mc_inst = library.instructions.front();
        for (int j = 0; j < widget->instruction_helix.size(); ++j) {
          auto& card = widget->instruction_helix[j];
          if (card.instruction->mc_inst.getOpcode() == mc_inst.getOpcode()) {
            card.throw_direction_deg = (new_angle + 180_deg).ToDegrees();
            break;
          }
        }
        library.instructions.push_back(library.instructions.front());
        library.instructions.pop_front();
      } else {
        auto& mc_inst = library.instructions.back();
        for (int j = 0; j < widget->instruction_helix.size(); ++j) {
          auto& card = widget->instruction_helix[j];
          if (card.instruction->mc_inst.getOpcode() == mc_inst.getOpcode()) {
            card.throw_direction_deg = (new_angle + 180_deg).ToDegrees();
            card.throw_t = 1;
            break;
          }
        }
        widget->new_cards_dir_deg = (new_angle + 180_deg).ToDegrees();
        library.instructions.push_front(library.instructions.back());
        library.instructions.pop_back();
      }
    }
    widget->rotation_offset_t = widget->rotation_offset_t_target = -diff_deg / step_deg;
    widget->WakeAnimation();
  }
};

static void UpdateFilterCounters(InstructionLibrary& library, InstructionLibrary::Widget& widget) {
  for (int i = 0; i < kGeneralPurposeRegisterCount; ++i) {
    widget.read_from[i].pressed = false;
    widget.write_to[i].pressed = false;
  }
  for (auto reg : library.read_from) {
    widget.read_from[reg].pressed = true;
  }
  for (auto reg : library.write_to) {
    widget.write_to[reg].pressed = true;
  }
  auto read_from_backup = library.read_from;
  auto write_to_backup = library.write_to;

  // Toggle each "read_from" filter, count instructions, and then restore.
  for (int i = 0; i < kGeneralPurposeRegisterCount; ++i) {
    // Toggle the filter value.
    if (widget.read_from[i].pressed) {
      // Remove i from library.read_from
      library.read_from.erase(std::remove(library.read_from.begin(), library.read_from.end(), i),
                              library.read_from.end());
    } else {
      library.read_from.push_back(i);
    }
    library.Filter();
    // Record count for the toggled state.
    widget.read_from[i].count = library.instructions.size();
    // Restore the original state.
    library.read_from = read_from_backup;
  }

  // Toggle each "write_to" filter, count instructions, and then restore.
  for (int i = 0; i < kGeneralPurposeRegisterCount; ++i) {
    if (widget.write_to[i].pressed) {
      library.write_to.erase(std::remove(library.write_to.begin(), library.write_to.end(), i),
                             library.write_to.end());
    } else {
      library.write_to.push_back(i);
    }
    library.Filter();
    widget.write_to[i].count = library.instructions.size();
    library.write_to = write_to_backup;
  }

  // Finally, restore the filter results by applying the original state.
  library.Filter();
}

void InstructionLibrary::scroll_Impl::OnRun() {
  auto lock = std::lock_guard(obj->mutex);
  if (obj->instructions.empty()) return;
  obj->instructions.push_back(obj->instructions.front());
  obj->instructions.pop_front();
  obj->WakeToys();
}

std::unique_ptr<Action> InstructionLibrary::scroll_Impl::OnActivate(ui::Pointer& pointer,
                                                                    automat::Toy* toy) {
  auto* widget = dynamic_cast<InstructionLibrary::Widget*>(toy);
  return widget ? std::make_unique<ScrollDeckAction>(pointer, *widget, obj->AcquirePtr()) : nullptr;
}

Ptr<Object> InstructionLibrary::pick_Impl::OnTake() {
  auto lock = std::lock_guard(obj->mutex);
  if (obj->instructions.empty()) return nullptr;
  auto instruction = MAKE_PTR(Instruction);
  instruction->mc_inst = obj->instructions.front();
  instruction->UpdateToC();
  return instruction;
}

std::unique_ptr<Action> InstructionLibrary::pick_Impl::OnActivate(ui::Pointer& pointer,
                                                                  automat::Toy* toy) {
  auto* widget = dynamic_cast<InstructionLibrary::Widget*>(toy);
  if (widget == nullptr) return nullptr;
  auto object = OnTake();
  if (object == nullptr) return nullptr;
  auto card = object->MakeToy(widget);
  card->local_to_parent.setTranslate(kFrontInstructionRect.left, kFrontInstructionRect.bottom);
  return DragNew(pointer, std::move(object), std::move(card));
}

struct RegisterFilterTable : Command::Table {
  int reg;
  bool read;
  Str label;
  RegisterFilterTable(int reg, bool read)
      : Command::Table(""),
        reg(reg),
        read(read),
        label((read ? "Read " : "Write ") + kRegisters[reg].name) {
    name = label;
    cursor = ui::Cursor::Pointer;
    on_run = [](Command self, Command::Table& true_self) -> Locked<Command> {
      auto& table = static_cast<RegisterFilterTable&>(true_self);
      auto& library = static_cast<InstructionLibrary&>(*self.object_ptr);
      auto lock = std::lock_guard(library.mutex);
      auto& queue = table.read ? library.read_from : library.write_to;
      if (auto it = std::find(queue.begin(), queue.end(), table.reg); it != queue.end()) {
        queue.erase(it);
      } else {
        queue.push_back(table.reg);
      }
      library.Filter();
      library.WakeToys();
      return {};
    };
  }
};

static RegisterFilterTable& RegisterFilter(int reg, bool read) {
  static std::unique_ptr<RegisterFilterTable> tables[2][kGeneralPurposeRegisterCount];
  auto& table = tables[read][reg];
  if (!table) table = std::make_unique<RegisterFilterTable>(reg, read);
  return *table;
}

struct CategoryTable : Command::Table {
  int category;
  int group;  // -1 selects the whole category
  CategoryTable(int category, int group)
      : Command::Table(group < 0 ? x86::kCategories[category].name
                                 : x86::kCategories[category].groups[group].name),
        category(category),
        group(group) {
    cursor = ui::Cursor::Pointer;
    on_run = [](Command self, Command::Table& true_self) -> Locked<Command> {
      auto& table = static_cast<CategoryTable&>(true_self);
      auto& library = static_cast<InstructionLibrary&>(*self.object_ptr);
      auto lock = std::lock_guard(library.mutex);
      if (table.group < 0) {
        library.selected_category =
            library.selected_category == table.category ? -1 : table.category;
        library.selected_group = -1;
      } else {
        library.selected_category = table.category;
        library.selected_group = library.selected_group == table.group ? -1 : table.group;
      }
      library.Filter();
      library.WakeToys();
      return {};
    };
  }
};

static CategoryTable& CategoryFilter(int category, int group) {
  static std::vector<std::vector<std::unique_ptr<CategoryTable>>> tables(
      std::size(x86::kCategories));
  auto& row = tables[category];
  if (row.empty()) row.resize(x86::kCategories[category].groups.size() + 1);
  auto& table = row[group + 1];
  if (!table) table = std::make_unique<CategoryTable>(category, group);
  return *table;
}

struct LibraryZone : ui::ActionZone {
  using ActionZone::ActionZone;
  InstructionLibrary::Widget& Face() const {
    return static_cast<InstructionLibrary::Widget&>(*parent);
  }
  Ptr<InstructionLibrary> LockLibrary() const { return Face().LockObject<InstructionLibrary>(); }
};

struct DeckZone : LibraryZone {
  using LibraryZone::LibraryZone;
  SkPath Shape() const override { return SkPath::Circle(0, 0, kCornerDist); }
  Interface FindOption(ui::Pointer&, ui::ActionTrigger trigger) override {
    if (trigger != ui::PointerButton::Left) return {};
    auto library = LockLibrary();
    return library ? library->scroll.Bind() : Interface();
  }
};

struct FrontCardZone : LibraryZone {
  using LibraryZone::LibraryZone;
  SkPath Shape() const override { return SkPath::Rect(kFrontInstructionRect); }
  Interface FindOption(ui::Pointer&, ui::ActionTrigger trigger) override {
    if (trigger != ui::PointerButton::Left || Face().instruction_helix.empty()) return {};
    auto library = LockLibrary();
    return library ? library->pick.Bind() : Interface();
  }
};

struct RegisterZone : LibraryZone {
  using LibraryZone::LibraryZone;
  SkPath Shape() const override {
    Rect rect = kRegisterTableRect;
    rect.left += kTableCellSize;
    return SkPath::Rect(rect);
  }
  Interface FindOption(ui::Pointer& pointer, ui::ActionTrigger trigger) override {
    if (trigger != ui::PointerButton::Left) return {};
    auto button = FindRegisterFilterButton(pointer.PositionWithin(*this));
    if (!button) return {};
    auto library = LockLibrary();
    return library ? Interface(*library, RegisterFilter(button->reg, button->read)) : Interface();
  }
};

struct RoseZone : LibraryZone {
  using LibraryZone::LibraryZone;
  Tock Tick(time::Timer&) override { return Tock::Shape; }
  SkPath Shape() const override {
    SkPathBuilder builder;
    for (auto& category : Face().category_states) {
      builder.addCircle(category.position.x, category.position.y, category.radius);
      for (auto& leaf : category.leaves) {
        builder.addCircle(leaf.position.x, leaf.position.y, leaf.radius);
      }
    }
    return builder.detach();
  }
  Interface FindOption(ui::Pointer& pointer, ui::ActionTrigger trigger) override {
    if (trigger != ui::PointerButton::Left) return {};
    Vec2 pos = pointer.PositionWithin(*this);
    auto& categories = Face().category_states;
    for (int i = 0; i < categories.size(); ++i) {
      auto& category = categories[i];
      int group = -2;
      if (Length(category.position - pos) < category.radius) group = -1;
      for (int j = 0; group < -1 && j < category.leaves.size(); ++j) {
        if (Length(category.leaves[j].position - pos) < category.leaves[j].radius) group = j;
      }
      if (group < -1) continue;
      auto library = LockLibrary();
      return library ? Interface(*library, CategoryFilter(i, group)) : Interface();
    }
    return {};
  }
};

InstructionLibrary::Widget::Widget(ui::Widget* parent, Object& object)
    : ObjectToy(parent, object),
      deck_zone(new DeckZone(this)),
      front_card_zone(new FrontCardZone(this)),
      register_zone(new RegisterZone(this)),
      rose_zone(new RoseZone(this)) {
  for (int i = 0; i < std::size(x86::kCategories); ++i) {
    category_states.push_back(CategoryState{.growth = 0});
    for (int j = 0; j < x86::kCategories[i].groups.size(); ++j) {
      category_states.back().leaves.push_back(CategoryState::LeafState{.growth = 0});
    }
  }
  if (auto library = LockObject<InstructionLibrary>()) {
    auto lock = std::lock_guard(library->mutex);
    UpdateFilterCounters(*library, *this);
    counted_filters = LibraryFilters(*library);
  }
}

}  // namespace automat::library
