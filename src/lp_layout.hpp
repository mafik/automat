#pragma once
// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

#include <cmath>
#include <compare>
#include <cstdint>

#include "animation.hpp"
#include "math.hpp"
#include "span.hpp"
#include "vec.hpp"

namespace automat {

struct LPLayout {
  struct Handle {
    uint32_t slot = UINT32_MAX;
    uint32_t generation = 0;
    bool operator==(const Handle&) const = default;
    explicit operator bool() const { return slot != UINT32_MAX; }
  };

  struct Placement {
    Vec2 center;
    float scale;
  };

  struct StepStats {
    Vec2 max_velocity;
    float max_resize_speed = 0;
    float max_violation = 0;
    int iterations = 0;
  };

  float max_move_speed = 0;
  float max_resize_speed = 0;

  void SetCircleBoundary(Vec2 center, float radius, float min_y = -INFINITY,
                         float max_y = INFINITY);
  void SetRectBoundary(Rect bounds);
  void SetPolygonBoundary(Span<const Vec2> ccw_vertices);

  Handle AddCircle(float radius, uint64_t y_order, float weight = 1);
  Handle AddRect(Vec2 size, uint64_t y_order, float weight = 1);
  Handle AddPolygon(Span<const Vec2> ccw_vertices, uint64_t y_order, float weight = 1);
  void Remove(Handle);

  void SetCircle(Handle, float radius);
  void SetRect(Handle, Vec2 size);
  void SetPolygon(Handle, Span<const Vec2> ccw_vertices);
  void SetYOrder(Handle, uint64_t y_order);
  void SetWeight(Handle, float weight);
  void SetPlacement(Handle, Vec2 center, float scale);

  void PlacePending();
  animation::Progress Step(float delta_time, StepStats* stats = nullptr);

  bool Contains(Handle) const;
  Placement GetPlacement(Handle) const;
  uint64_t GetYOrder(Handle) const;
  float GetWeight(Handle) const;

  void ScaleAll(float factor);
  Size Count() const;
  Handle HandleAt(Size sorted_index) const;

 private:
  enum class ShapeKind : uint8_t { Circle, Rect, Polygon };

  struct Shape {
    ShapeKind kind = ShapeKind::Circle;
    float bounding_radius = 0;
    float inv_input_sqrt_area = 0;
    Vec2 half_extents;
    uint32_t vertex_offset = 0;
    uint32_t vertex_count = 0;
  };

  struct Slot {
    uint32_t dense_index = UINT32_MAX;
    uint32_t generation = 1;
    uint32_t next_free = UINT32_MAX;
  };

  struct HalfPlane {
    Vec2 normal;
    float offset;
  };

  struct BoundingCircle {
    Vec2 center;
    float radius;
    uint32_t index;
  };

  enum class ConstraintKind : uint32_t { Pair, BoundaryPlane, BoundaryCircle, Order };

  struct ConstraintKey {
    uint32_t first;
    uint32_t second;
    ConstraintKind kind;
    auto operator<=>(const ConstraintKey&) const = default;
  };

  struct Constraint {
    double limit;
    uint32_t first;
    uint32_t second;
    double coef[6];
  };

  struct KeptDual {
    ConstraintKey key;
    double value;
  };

  Handle AddItem(uint64_t y_order, float weight);
  void FreePolygonVertices(uint32_t index);

  Vec<Slot> slots;
  uint32_t free_slot_head = UINT32_MAX;
  uint32_t next_stable_id = 0;
  bool order_dirty = false;

  Vec<uint32_t> dense_slot;
  Vec<uint32_t> stable_ids;
  Vec<uint64_t> y_orders;
  Vec<float> weights;
  Vec<Vec2> centers;
  Vec<float> sizes;
  Vec<Shape> shapes;
  Vec<uint8_t> pending_placement;

  Vec<Vec2> polygon_vertices;
  Vec<Vec2> polygon_normals;
  uint32_t dead_polygon_vertices = 0;

  Vec<HalfPlane> boundary_planes;
  bool has_circle_boundary = false;
  Vec2 boundary_center;
  float boundary_radius = 0;
  Rect boundary_bounds;
  double boundary_area = 0;

  Vec<KeptDual> kept_duals;
  Vec<Constraint> constraints;
  Vec<ConstraintKey> constraint_keys;
  Vec<double> duals;
  Vec<double> dual_steps;
  Vec<double> dual_forces;
  Vec<double> changes;
  Vec<double> extrapolated_changes;
  Vec<double> lower_bounds;
  Vec<double> upper_bounds;
  Vec<double> primal_steps;
  Vec<uint32_t> first_piece;
  Vec<double> piece_begins;
  Vec<double> piece_slopes;
  Vec<double> target_sizes;
  Vec<Vec2> world_vertices;
  Vec<BoundingCircle> bounding_circles;
};

}  // namespace automat
