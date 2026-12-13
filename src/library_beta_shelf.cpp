// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

// Warning: coded with a stochastic parrot

#include "library_beta_shelf.hpp"

#include <include/core/SkBitmap.h>
#include <include/core/SkBlendMode.h>
#include <include/core/SkCanvas.h>
#include <include/core/SkColor.h>
#include <include/core/SkImage.h>
#include <include/core/SkMatrix.h>
#include <include/core/SkPaint.h>
#include <include/core/SkPath.h>
#include <include/core/SkPathMeasure.h>
#include <include/core/SkRSXform.h>
#include <include/core/SkShader.h>
#include <include/effects/SkImageFilters.h>
#include <include/effects/SkRuntimeEffect.h>

#include "../build/generated/krita_flask.hpp"
#include "animation.hpp"
#include "embedded.hpp"
#include "global_resources.hpp"
#include "log.hpp"
#include "math.hpp"
#include "menu.hpp"
#include "object_source.hpp"
#include "pointer.hpp"
#include "prototypes.hpp"
#include "status.hpp"
#include "units.hpp"

namespace automat::library {

constexpr float kFlaskHeight = 36_mm;
constexpr float kSilhouetteAlpha = 0.1f;
constexpr float kSilhouetteTolerance = 0.1_mm;
constexpr int kSilhouetteRoundingPasses = 2;
constexpr float kInsideSampleSpacing = 0.1_mm;
constexpr float kInsideTolerance = 0.01_mm;
constexpr float kMinGlassWall = 0.4_mm;
constexpr float kWallSdfTexel = 0.2_mm;

constexpr int kParticles = 384;
constexpr int kMaxPairs = kParticles * 16;
constexpr float kStepTime = 1 / 360.f;
constexpr Vec2 kGravity = {0, -1.2_m};
constexpr float kFollowTime = 0.04f;
constexpr float kFlaskAccelerationScale = 0.5f;
constexpr float kMaxLiquidAcceleration = 2.5_m;
constexpr float kLatticeSpacing = 0.78_mm;
constexpr float kInteractionRadius = 2_mm;
constexpr float kSurfaceDistance = 0.75_mm;
constexpr float kWallDistance = 0.4_mm;
constexpr float kParallelWallSine = 0.1f;
constexpr float kReferenceDensity = 2.12f;
constexpr float kStiffness = 40_m;
constexpr float kNearStiffness = 6_m;
constexpr float kMinPressure = -4_m;
constexpr int kRelaxationIterations = 2;
constexpr float kLinearViscosity = 20;
constexpr float kDragTime = 0.5f;
constexpr float kMaxSpeed = 0.2_m;
constexpr float kMaxDisplacement = 0.2_mm;
constexpr float kSettledSpeed = 4_mm;
constexpr float kSheenShear = 20_mm;
constexpr float kSheenRiseTime = 0.05f;
constexpr float kSheenFadeTime = 0.6f;
constexpr float kSettleTime = 3.f;

constexpr float kMaxTickTime = 1 / 30.f;
constexpr float kJumpSpeed = 2_m;
constexpr float kLevelRiseTime = 0.5f;
constexpr float kLevelFallTime = 0.1f;
constexpr Vec2 kLiquidCenter = {0, -11_mm};
constexpr float kSpriteRadius = 1.6_mm;
constexpr float kSpritePeak = 0.55f;
constexpr int kSpriteSize = 64;

static Interface Proto(StrView name) {
  auto* proto = prototypes ? prototypes->Find(name) : nullptr;
  return proto ? Interface(*proto, kMakeObject) : Interface();
}

static void FillFfmpegMenu(Interface, Interface::Table&, Menu& menu) {
  using enum ui::Dir;
  menu.Place(N, Proto("avformat"));
  menu.Place(S, Proto("avcodec"));
}

static void FillTensorFlowMenu(Interface, Interface::Table&, Menu& menu) {
  using enum ui::Dir;
  menu.Place(N, Proto("tf:tensor"));
  menu.Place(S, Proto("Square"));
}

static void FillPipelinesMenu(Interface self, Interface::Table&, Menu& menu) {
  using enum ui::Dir;
  menu.Place(NW, Proto("GStreamer"));
  menu.Place(N, Interface(self.object_ptr, &kFfmpegMenu));
  menu.Place(NE, Interface(self.object_ptr, &kTensorFlowMenu));
  menu.Place(SW, Proto("GEGL"));
  menu.Place(SE, Proto("PipeWire"));
  menu.Place(S, Proto("pipewire:node"));
}

static const SkMatrix& KritaToLocal() {
  static const SkMatrix krita_to_local = [] {
    float scale = kFlaskHeight / krita::flask::bg.height();
    return SkMatrix::Scale(scale, scale);
  }();
  return krita_to_local;
}

static Rect PictureBounds() { return KritaToLocal().mapRect(krita::flask::bg.rect); }

static const SkPath& Inside() {
  static const SkPath inside = krita::flask::Inside().makeTransform(KritaToLocal());
  return inside;
}

static Vec<Vec2> SimplifyPolygon(const Vec<Vec2>& points, float tolerance) {
  int count = points.size();
  Vec<Vec2> simplified = {points[0]};
  int anchor = 0;
  for (int end = 2; end <= count; ++end) {
    Vec2 start = points[anchor];
    Vec2 edge = points[end % count] - start;
    for (int i = anchor + 1; i < end; ++i) {
      Vec2 offset = points[i] - start;
      if (Length(offset - edge * Saturate(VectorProjection(edge, offset))) > tolerance) {
        anchor = end - 1;
        simplified.push_back(points[anchor]);
        break;
      }
    }
  }
  return simplified;
}

static float DistanceToPolygon(const Vec<Vec2>& polygon, Vec2 point) {
  float closest_squared = INFINITY;
  bool inside = false;
  Vec2 a = polygon.back();
  for (Vec2 b : polygon) {
    Vec2 edge = b - a;
    Vec2 offset = point - a;
    closest_squared = std::min(
        closest_squared, LengthSquared(offset - edge * Saturate(VectorProjection(edge, offset))));
    if ((a.y > point.y) != (b.y > point.y) && (Cross(edge, offset) > 0) == (edge.y > 0)) {
      inside = !inside;
    }
    a = b;
  }
  float distance = sqrtf(closest_squared);
  return inside ? distance : -distance;
}

static const Vec<Vec2>& Silhouette() {
  static const Vec<Vec2> silhouette = [] {
    auto& image = *krita::flask::bg.image;
    SkBitmap alpha;
    alpha.allocPixels(SkImageInfo::MakeA8(image->dimensions()));
    if (!image->readPixels(nullptr, alpha.pixmap(), 0, 0, SkImage::kDisallow_CachingHint)) {
      FATAL << "Couldn't decode the bg layer of Flask.kra";
    }
    Vec<Vec2> outline, right;
    for (int y = 0; y < alpha.height(); ++y) {
      const uint8_t* row = alpha.getAddr8(0, y);
      int begin = 0, end = alpha.width();
      while (begin < end && row[begin] < kSilhouetteAlpha * 255) ++begin;
      while (end > begin && row[end - 1] < kSilhouetteAlpha * 255) --end;
      if (begin == end) continue;
      outline.push_back(Vec2(begin, y + 0.5f));
      right.push_back(Vec2(end, y + 0.5f));
    }
    outline.insert(outline.end(), right.rbegin(), right.rend());
    SkMatrix texture_to_local = SkMatrix::Concat(KritaToLocal(), krita::flask::transform_bg);
    for (Vec2& point : outline) point = texture_to_local.mapPoint(point);
    outline = SimplifyPolygon(outline, kSilhouetteTolerance);
    for (int pass = 0; pass < kSilhouetteRoundingPasses; ++pass) {
      int count = outline.size();
      Vec<Vec2> rounded;
      for (int i = 0; i < count; ++i) {
        Vec2 a = outline[i], b = outline[(i + 1) % count];
        rounded.push_back(a * 0.75f + b * 0.25f);
        rounded.push_back(a * 0.25f + b * 0.75f);
      }
      outline = rounded;
    }
    return outline;
  }();
  return silhouette;
}

static const SkBitmap& WallSdf() {
  static const SkBitmap sdf = [] {
    Vec<Vec2> inside_polygon;
    {  // Inside polygon
      SkPathMeasure measure(Inside(), true);
      float length = measure.getLength();
      int count = ceilf(length / kInsideSampleSpacing);
      for (int i = 0; i < count; ++i) {
        SkPoint position;
        (void)measure.getPosTan(length * i / count, &position, nullptr);
        inside_polygon.push_back(position);
      }
      inside_polygon = SimplifyPolygon(inside_polygon, kInsideTolerance);
    }
    Rect bounds = PictureBounds();
    SkBitmap sdf;
    sdf.allocPixels(SkImageInfo::Make(ceilf(bounds.Width() / kWallSdfTexel),
                                      ceilf(bounds.Height() / kWallSdfTexel),
                                      kR16_float_SkColorType, kOpaque_SkAlphaType));
    for (int y = 0; y < sdf.height(); ++y) {
      auto* row = static_cast<_Float16*>(sdf.getAddr(0, y));
      for (int x = 0; x < sdf.width(); ++x) {
        Vec2 point = {bounds.left + (x + 0.5f) * kWallSdfTexel,
                      bounds.top - (y + 0.5f) * kWallSdfTexel};
        float distance = std::min(DistanceToPolygon(inside_polygon, point),
                                  DistanceToPolygon(Silhouette(), point) - kMinGlassWall);
        row[x] = (_Float16)(distance / 1_mm);
      }
    }
    sdf.setImmutable();
    return sdf;
  }();
  return sdf;
}

static float DistanceToWall(Vec2 point, Vec2& inward) {
  const SkBitmap& sdf = WallSdf();
  Rect bounds = PictureBounds();
  float u = (point.x - bounds.left) / kWallSdfTexel - 0.5f;
  float v = (bounds.top - point.y) / kWallSdfTexel - 0.5f;
  int x = std::clamp((int)floorf(u), 0, sdf.width() - 2);
  int y = std::clamp((int)floorf(v), 0, sdf.height() - 2);
  float fx = u - x, fy = v - y;
  auto* upper_row = static_cast<const _Float16*>(sdf.getAddr(x, y));
  auto* lower_row = static_cast<const _Float16*>(sdf.getAddr(x, y + 1));
  float upper_left = upper_row[0], upper_right = upper_row[1];
  float lower_left = lower_row[0], lower_right = lower_row[1];
  float upper = std::lerp(upper_left, upper_right, fx);
  float lower = std::lerp(lower_left, lower_right, fx);
  inward = Normalize(
      Vec2(std::lerp(upper_right - upper_left, lower_right - lower_left, fy), upper - lower));
  return std::lerp(upper, lower, fy) * 1_mm;
}

struct BetaShelfToy : ObjectToy {
  struct Liquid {
    Vec2 position[kParticles];
    Vec2 velocity[kParticles];
    float sheen[kParticles];
    Vec2 flask_velocity;
    float unsimulated_time;

    animation::Progress Simulate(float delta_time, Vec2 target_flask_velocity);
    float Level() const;
  };

  static const Liquid& SettledLiquid();

  Liquid liquid = SettledLiquid();
  Vec2 window_position;
  float level_weight = 1;
  float level = liquid.Level();

  BetaShelfToy(ui::Widget* parent, Object& obj) : ObjectToy(parent, obj) {}

  StrView Name() const override { return "BetaShelfToy"; }

  SkPath Shape() const override {
    static const SkPath shape = SkPath::Polygon({&Silhouette()[0].sk, Silhouette().size()}, true);
    return shape;
  }

  RRect CoarseBounds() const override { return RRect::MakeSimple(PictureBounds(), 0); }

  Optional<Rect> DrawBounds() const override { return PictureBounds(); }

  void TransformUpdated(time::Timer& timer) override { WakeAnimationAt(timer.last); }

  Tock Tick(time::Timer& timer) override {
    Tock tock;
    Vec2 position = local_to_window.mapPoint(kLiquidCenter);
    for (auto& anchor : texture_anchors) {
      auto* pointer = anchor.pointer.Get();
      if (!pointer) continue;
      position += pointer->pointer_position - Vec2(local_to_window.mapPoint(anchor.pos)) +
                  Vec2(local_to_window.mapVector(anchor.warp_by));
      tock.ing |= true;
    }
    if (last_tick == time::SteadyPoint::min()) {
      window_position = position;
      return tock;
    }
    float d = std::min<float>(timer.d, kMaxTickTime);
    SkMatrix window_to_local;
    (void)local_to_window.invert(&window_to_local);
    Vec2 displacement = window_to_local.mapVector(position - window_position);
    Vec2 flask_velocity = timer.d <= 0 || Length(displacement) > kJumpSpeed * d
                              ? liquid.flask_velocity
                              : displacement / (float)timer.d;
    tock.ing |= position != window_position;
    window_position = position;
    bool calm = Length(flask_velocity - liquid.flask_velocity) < kSettledSpeed;
    if (level_weight == 1 && calm) return tock;
    auto progress = liquid.Simulate(d, flask_velocity);
    if (!progress.settled) {
      tock.drawing |= animation::LinearApproach(0, d, 1 / kLevelFallTime, level_weight);
    } else if (calm) {
      level = liquid.Level();
      tock.drawing |= animation::LinearApproach(1, d, 1 / kLevelRiseTime, level_weight);
    }
    if (level_weight < 1) {
      tock |= Tock::Drawing;
    } else {
      std::fill_n(liquid.sheen, kParticles, 0);
    }
    return tock;
  }

  void Draw(SkCanvas& canvas) const override {
    {  // Liquid
      Status status;
      static auto effect = resources::CompileShader(embedded::assets_flask_liquid_sksl, status);
      if (!OK(status)) FATAL << status;
      static const sk_sp<SkShader> wall_sdf = [] {
        Rect bounds = PictureBounds();
        SkMatrix texel_to_local =
            SkMatrix::Scale(kWallSdfTexel, -kWallSdfTexel).postTranslate(bounds.left, bounds.top);
        return SkImages::RasterFromBitmap(WallSdf())->makeRawShader(
            SkTileMode::kClamp, SkTileMode::kClamp, SkSamplingOptions(SkFilterMode::kLinear),
            texel_to_local);
      }();
      SkMatrix local_to_device = canvas.getLocalToDeviceAs3x3();
      SkMatrix device_to_local;
      (void)local_to_device.invert(&device_to_local);
      Rect bounds_px = local_to_device.mapRect(Inside().getBounds());
      SkRuntimeEffectBuilder builder(effect);
      builder.uniform("iDeviceToLocal") = device_to_local;
      builder.uniform("iLevel") = level;
      builder.uniform("iLevelWeight") = level_weight;
      builder.uniform("iSpriteRadius") = kSpriteRadius;
      builder.uniform("iInsideBottom") = Rect(Inside().getBounds()).bottom;
      builder.child("iWallSdf") = wall_sdf;
      SkPaint paint;
      paint.setImageFilter(SkImageFilters::RuntimeShader(builder, "iParticles", nullptr));
      canvas.save();
      canvas.resetMatrix();
      canvas.saveLayer(SkCanvas::SaveLayerRec(&bounds_px.sk, &paint, SkCanvas::kF16ColorType));
      if (level_weight < 1) {
        static const sk_sp<SkImage> sprite = [] {
          SkBitmap bitmap;
          bitmap.allocN32Pixels(kSpriteSize, kSpriteSize);
          for (int y = 0; y < kSpriteSize; ++y) {
            for (int x = 0; x < kSpriteSize; ++x) {
              Vec2 offset = Vec2(x + 0.5f, y + 0.5f) / (kSpriteSize / 2.f) - Vec2(1, 1);
              float falloff = std::max(1 - LengthSquared(offset), 0.f);
              float alpha = kSpritePeak * falloff * falloff * falloff;
              *bitmap.getAddr32(x, y) = SkPreMultiplyARGB(roundf(alpha * 255), 255, 255, 255);
            }
          }
          bitmap.setImmutable();
          return SkImages::RasterFromBitmap(bitmap);
        }();
        float scale = local_to_device.mapRadius(kSpriteRadius) / (kSpriteSize / 2.f);
        SkRSXform transforms[kParticles];
        SkRect sprite_rects[kParticles];
        SkColor colors[kParticles];
        for (int i = 0; i < kParticles; ++i) {
          Vec2 center = local_to_device.mapPoint(liquid.position[i]);
          transforms[i] = SkRSXform::Make(scale, 0, center.x - scale * kSpriteSize / 2,
                                          center.y - scale * kSpriteSize / 2);
          sprite_rects[i] = SkRect::MakeWH(kSpriteSize, kSpriteSize);
          colors[i] = SkColorSetARGB(255, roundf(liquid.sheen[i] * 255), 0, 0);
        }
        canvas.drawAtlas(sprite.get(), transforms, sprite_rects, colors, SkBlendMode::kModulate,
                         SkSamplingOptions(SkFilterMode::kLinear), &bounds_px.sk, nullptr);
      }
      canvas.restore();
      canvas.restore();
    }

    canvas.save();
    canvas.concat(KritaToLocal());
    krita::flask::bg.draw(canvas);
    canvas.restore();
  }

  void FillMenu(ui::Pointer& pointer, Menu& menu) override {
    using enum ui::Dir;
    ObjectToy::FillMenu(pointer, menu);
    auto shelf = LockOwner();
    if (!shelf) return;
    menu.Place(W, Proto("Program Launcher"));
    menu.Place(NW, Proto("App Window"));
    menu.Place(SW, Proto("File"));
    menu.Place(E, Proto("Memory Scanner"));
    menu.Place(N, Interface(*shelf, kPipelinesMenu));
  }
};

const BetaShelfToy::Liquid& BetaShelfToy::SettledLiquid() {
  static const Liquid settled = [] {
    Rect bounds = Inside().getBounds();
    Liquid liquid = {};
    int count = 0;
    for (int row = 0; count < kParticles; ++row) {
      float y = bounds.bottom + kWallDistance + row * kLatticeSpacing * sqrtf(3) / 2;
      for (float x = bounds.left + (row % 2) * kLatticeSpacing / 2;
           x < bounds.right && count < kParticles; x += kLatticeSpacing) {
        Vec2 inward;
        if (DistanceToWall({x, y}, inward) < kWallDistance) continue;
        liquid.position[count] = {x, y};
        ++count;
      }
    }
    liquid.Simulate(kSettleTime, {});
    return liquid;
  }();
  return settled;
}

animation::Progress BetaShelfToy::Liquid::Simulate(float delta_time, Vec2 target_flask_velocity) {
  unsimulated_time += delta_time;
  bool moved = false;
  float drag = expf(-kStepTime / kDragTime);
  float sheen_rise = -expm1f(-kStepTime / kSheenRiseTime);
  float sheen_fade = expf(-kStepTime / kSheenFadeTime);
  while (unsimulated_time >= kStepTime) {
    unsimulated_time -= kStepTime;
    moved = true;
    Vec2 previous[kParticles];
    {  // Movement
      Vec2 previous_flask_velocity = flask_velocity;
      animation::ExponentialApproach(target_flask_velocity.x, kStepTime, kFollowTime,
                                     flask_velocity.x);
      animation::ExponentialApproach(target_flask_velocity.y, kStepTime, kFollowTime,
                                     flask_velocity.y);
      Vec2 flask_acceleration = (flask_velocity - previous_flask_velocity) / kStepTime;
      Vec2 acceleration =
          kGravity -
          flask_acceleration *
              (kFlaskAccelerationScale /
               (1 + kFlaskAccelerationScale * Length(flask_acceleration) / kMaxLiquidAcceleration));
      for (int i = 0; i < kParticles; ++i) {
        velocity[i] = LimitLength((velocity[i] + acceleration * kStepTime) * drag, kMaxSpeed);
        previous[i] = position[i];
        position[i] += velocity[i] * kStepTime;
      }
    }
    static_assert(kParticles <= 1 << 16);
    uint16_t pairs[kMaxPairs][2];
    int pair_count = 0;
    {  // Pairs
      constexpr int kColumns = (int)(kFlaskHeight / kInteractionRadius) + 1;
      constexpr int kRows = kColumns;
      Rect bounds = Inside().getBounds();
      int cell[kParticles];
      int cell_end[kColumns * kRows] = {};
      for (int i = 0; i < kParticles; ++i) {
        int column =
            std::clamp((int)((position[i].x - bounds.left) / kInteractionRadius), 0, kColumns - 1);
        int row =
            std::clamp((int)((position[i].y - bounds.bottom) / kInteractionRadius), 0, kRows - 1);
        cell[i] = row * kColumns + column;
        ++cell_end[cell[i]];
      }
      for (int c = 1; c < kColumns * kRows; ++c) cell_end[c] += cell_end[c - 1];
      uint16_t sorted[kParticles];
      int fill[kColumns * kRows];
      for (int c = 0; c < kColumns * kRows; ++c) fill[c] = c ? cell_end[c - 1] : 0;
      for (int i = 0; i < kParticles; ++i) sorted[fill[cell[i]]++] = i;
      for (int i = 0; i < kParticles; ++i) {
        int column = cell[i] % kColumns, row = cell[i] / kColumns;
        for (int r = row; r <= std::min(row + 1, kRows - 1); ++r) {
          int first = r * kColumns + std::max(column - (r > row), 0);
          int last = r * kColumns + std::min(column + 1, kColumns - 1);
          for (int k = first ? cell_end[first - 1] : 0; k < cell_end[last]; ++k) {
            int j = sorted[k];
            if ((cell[j] == cell[i] && j <= i) || pair_count == kMaxPairs) continue;
            if (LengthSquared(position[j] - position[i]) <
                kInteractionRadius * kInteractionRadius) {
              pairs[pair_count][0] = i;
              pairs[pair_count][1] = j;
              ++pair_count;
            }
          }
        }
      }
    }
    {  // Double density relaxation
      for (int iteration = 0; iteration < kRelaxationIterations; ++iteration) {
        float density[kParticles] = {};
        float near_density[kParticles] = {};
        float distance[kMaxPairs];
        for (int p = 0; p < pair_count; ++p) {
          int i = pairs[p][0], j = pairs[p][1];
          distance[p] = Length(position[j] - position[i]);
          float q = distance[p] / kInteractionRadius;
          if (q >= 1) continue;
          float w = (1 - q) * (1 - q);
          density[i] += w;
          density[j] += w;
          near_density[i] += w * (1 - q);
          near_density[j] += w * (1 - q);
        }
        float pressure[kParticles], near_pressure[kParticles];
        for (int i = 0; i < kParticles; ++i) {
          pressure[i] = std::max(kStiffness * (density[i] - kReferenceDensity), kMinPressure);
          near_pressure[i] = kNearStiffness * near_density[i];
        }
        Vec2 displacement[kParticles] = {};
        for (int p = 0; p < pair_count; ++p) {
          int i = pairs[p][0], j = pairs[p][1];
          float q = distance[p] / kInteractionRadius;
          if (q >= 1 || distance[p] == 0) continue;
          float push = kStepTime * kStepTime *
                       ((pressure[i] + pressure[j]) * (1 - q) +
                        (near_pressure[i] + near_pressure[j]) * (1 - q) * (1 - q)) /
                       2;
          Vec2 half = (position[j] - position[i]) * (push / distance[p] / 2);
          displacement[i] -= half;
          displacement[j] += half;
        }
        for (int i = 0; i < kParticles; ++i) {
          position[i] += LimitLength(displacement[i], kMaxDisplacement);
        }
      }
    }
    {  // Walls
      for (int i = 0; i < kParticles; ++i) {
        Vec2 first_inward;
        float distance = DistanceToWall(position[i], first_inward);
        if (distance >= kWallDistance) continue;
        position[i] += first_inward * (kWallDistance - distance);
        Vec2 second_inward;
        distance = DistanceToWall(position[i], second_inward);
        if (distance >= kWallDistance) continue;
        float inward_sine = Cross(first_inward, second_inward);
        if (fabsf(inward_sine) < kParallelWallSine) {
          position[i] += second_inward * (kWallDistance - distance);
          continue;
        }
        float first_line_offset = Dot(first_inward, position[i]);
        float second_line_offset = Dot(second_inward, position[i]) + kWallDistance - distance;
        position[i] =
            Vec2(first_line_offset * second_inward.y - second_line_offset * first_inward.y,
                 second_line_offset * first_inward.x - first_line_offset * second_inward.x) /
            inward_sine;
      }
    }
    float shear[kParticles] = {};
    float weight[kParticles] = {};
    {  // Viscosity
      for (int i = 0; i < kParticles; ++i) velocity[i] = (position[i] - previous[i]) / kStepTime;
      Vec2 change[kParticles] = {};
      for (int p = 0; p < pair_count; ++p) {
        int i = pairs[p][0], j = pairs[p][1];
        Vec2 offset = position[j] - position[i];
        float distance = Length(offset);
        float q = distance / kInteractionRadius;
        if (q >= 1 || distance == 0) continue;
        Vec2 relative = velocity[i] - velocity[j];
        shear[i] += (1 - q) * LengthSquared(relative);
        shear[j] += (1 - q) * LengthSquared(relative);
        weight[i] += 1 - q;
        weight[j] += 1 - q;
        float approach = std::max(Dot(relative, offset) / distance, 0.f);
        Vec2 impulse =
            offset * (kStepTime * (1 - q) * kLinearViscosity * approach / (2 * distance));
        change[i] -= impulse;
        change[j] += impulse;
      }
      for (int i = 0; i < kParticles; ++i) velocity[i] += change[i];
    }
    {  // Sheen
      for (int i = 0; i < kParticles; ++i) {
        float target =
            weight[i] > 0 ? std::min(1.f, shear[i] / weight[i] / (kSheenShear * kSheenShear)) : 0;
        if (target > sheen[i]) {
          sheen[i] += (target - sheen[i]) * sheen_rise;
        } else {
          sheen[i] *= sheen_fade;
        }
      }
    }
  }
  float max_speed_squared = 0;
  for (int i = 0; i < kParticles; ++i) {
    max_speed_squared = std::max(max_speed_squared, LengthSquared(velocity[i]));
  }
  return {.value_changed = moved, .settled = max_speed_squared < kSettledSpeed * kSettledSpeed};
}

float BetaShelfToy::Liquid::Level() const {
  constexpr int kTopParticles = 24;
  float top[kTopParticles];
  for (int k = 0; k < kTopParticles; ++k) top[k] = -INFINITY;
  for (int i = 0; i < kParticles; ++i) {
    float y = position[i].y;
    for (int k = 0; k < kTopParticles; ++k) {
      if (y > top[k]) std::swap(y, top[k]);
    }
  }
  float sum = 0;
  for (int k = 0; k < kTopParticles; ++k) sum += top[k];
  return sum / kTopParticles + kSurfaceDistance;
}

constinit Interface::Table kFfmpegMenu = MenuTable("FFmpeg", &FillFfmpegMenu);
constinit Interface::Table kTensorFlowMenu = MenuTable("TensorFlow", &FillTensorFlowMenu);
constinit Interface::Table kPipelinesMenu = MenuTable("Pipelines", &FillPipelinesMenu);

std::unique_ptr<ObjectToy> BetaShelf::MakeToy(ui::Widget* parent) {
  return std::make_unique<BetaShelfToy>(parent, *this);
}

}  // namespace automat::library
