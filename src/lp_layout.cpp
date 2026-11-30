// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

// Warning: coded with a stochastic parrot

#include "lp_layout.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <numeric>

#include "random.hpp"

namespace automat {

constexpr double kRatioStep = 1.05;
constexpr double kSlopeCap = 30;
constexpr int kFirstPiece = -80;
constexpr double kPriceOfChange = 0.02;
constexpr int kMaxIterations = 300;
constexpr int kCheckInterval = 16;
constexpr double kDualCap = 1e6;
constexpr double kRelUnconstrainedStep = 1e6;
constexpr double kRelSettledStep = 5e-7;
constexpr double kRelSettledViolation = 1e-7;
constexpr double kRelSettledVelocity = 2e-4;
constexpr double kRelMinDistanceSquared = 1e-18;
constexpr double kRelDegenerateDistance = 1e-9;
constexpr int kBirthCandidates = 64;
constexpr uint32_t kCompactionThreshold = 64;
constexpr float kUnitCircleRadius = M_2_SQRTPI / 2;
constexpr Vec2 kAxes[4] = {Vec2(1, 0), Vec2(0, 1), Vec2(-1, 0), Vec2(0, -1)};

template <typename T>
static void Reorder(Vec<T>& values, Span<const uint32_t> order) {
  Vec<T> reordered;
  reordered.reserve(order.size());
  for (uint32_t i : order) reordered.push_back(values[i]);
  values.swap(reordered);
}

template <typename T>
static void MoveLastTo(Vec<T>& values, uint32_t index) {
  values[index] = values.back();
  values.pop_back();
}

static Vec2 OutwardNormal(Vec2 from, Vec2 to) {
  double ex = (double)to.x - from.x, ey = (double)to.y - from.y;
  double length = std::hypot(ex, ey);
  return Vec2(ey / length, -ex / length);
}

static Vec2 SeparatingDirectionOfBoxes(Vec2 a, Vec2 half_a, Vec2 b, Vec2 half_b) {
  double dx = (double)b.x - a.x, dy = (double)b.y - a.y;
  double gap_x = std::abs(dx) - half_a.x - half_b.x;
  double gap_y = std::abs(dy) - half_a.y - half_b.y;
  double sign_x = dx < 0 ? -1 : 1, sign_y = dy < 0 ? -1 : 1;
  if (gap_x > 0 && gap_y > 0) {
    double length = std::hypot(gap_x, gap_y);
    return Vec2(sign_x * gap_x / length, sign_y * gap_y / length);
  }
  return gap_x > gap_y ? Vec2(sign_x, 0) : Vec2(0, sign_y);
}

static Vec2 SeparatingDirectionOfPolygons(Span<const Vec2> vertices_a, Span<const Vec2> normals_a,
                                          Span<const Vec2> vertices_b, Span<const Vec2> normals_b,
                                          double min_distance_squared) {
  Vec2 best;
  double best_gap = -INFINITY;
  auto Consider = [&](Vec2 u) {
    double top = -INFINITY, low = INFINITY;
    for (Vec2 v : vertices_a) top = std::max(top, (double)u.x * v.x + (double)u.y * v.y);
    for (Vec2 v : vertices_b) low = std::min(low, (double)u.x * v.x + (double)u.y * v.y);
    if (low - top > best_gap) {
      best_gap = low - top;
      best = u;
    }
  };
  for (Vec2 normal : normals_a) Consider(normal);
  for (Vec2 normal : normals_b) Consider(-normal);
  double nearest = INFINITY, near_x = 0, near_y = 0;
  for (Vec2 p : vertices_a) {
    for (Vec2 q : vertices_b) {
      double dx = (double)q.x - p.x, dy = (double)q.y - p.y;
      if (dx * dx + dy * dy < nearest) {
        nearest = dx * dx + dy * dy;
        near_x = dx;
        near_y = dy;
      }
    }
  }
  if (nearest > min_distance_squared) {
    double length = std::sqrt(nearest);
    Consider(Vec2(near_x / length, near_y / length));
  }
  return best;
}

void LPLayout::SetCircleBoundary(Vec2 center, float radius, float min_y, float max_y) {
  assert(radius > 0);
  float bottom = std::max(min_y, center.y - radius), top = std::min(max_y, center.y + radius);
  assert(bottom < top);
  boundary_planes.clear();
  if (bottom > center.y - radius) boundary_planes.push_back({Vec2(0, -1), -bottom});
  if (top < center.y + radius) boundary_planes.push_back({Vec2(0, 1), top});
  has_circle_boundary = true;
  boundary_center = center;
  boundary_radius = radius;
  boundary_bounds = Rect(center.x - radius, bottom, center.x + radius, top);
  double r = radius;
  auto AreaBelow = [r](double t) {
    return t * std::sqrt(std::max(0.0, r * r - t * t)) +
           r * r * std::asin(std::clamp(t / r, -1.0, 1.0));
  };
  boundary_area = AreaBelow((double)top - center.y) - AreaBelow((double)bottom - center.y);
}

void LPLayout::SetRectBoundary(Rect bounds) {
  assert(bounds.right > bounds.left && bounds.top > bounds.bottom);
  boundary_planes.assign({{Vec2(-1, 0), -bounds.left},
                          {Vec2(1, 0), bounds.right},
                          {Vec2(0, -1), -bounds.bottom},
                          {Vec2(0, 1), bounds.top}});
  has_circle_boundary = false;
  boundary_bounds = bounds;
  boundary_area = ((double)bounds.right - bounds.left) * ((double)bounds.top - bounds.bottom);
}

void LPLayout::SetPolygonBoundary(Span<const Vec2> ccw_vertices) {
  Size m = ccw_vertices.size();
  assert(m >= 3);
  boundary_planes.clear();
  boundary_bounds = Rect(INFINITY, INFINITY, -INFINITY, -INFINITY);
  double area = 0;
  for (Size k = 0; k < m; ++k) {
    Vec2 v0 = ccw_vertices[k], v1 = ccw_vertices[(k + 1) % m];
    area += ((double)v0.x * v1.y - (double)v1.x * v0.y) / 2;
    Vec2 normal = OutwardNormal(v0, v1);
    boundary_planes.push_back({normal, float((double)normal.x * v0.x + (double)normal.y * v0.y)});
    boundary_bounds.left = std::min(boundary_bounds.left, v0.x);
    boundary_bounds.bottom = std::min(boundary_bounds.bottom, v0.y);
    boundary_bounds.right = std::max(boundary_bounds.right, v0.x);
    boundary_bounds.top = std::max(boundary_bounds.top, v0.y);
  }
  assert(area > 0);
  has_circle_boundary = false;
  boundary_area = area;
}

LPLayout::Handle LPLayout::AddItem(uint64_t y_order, float weight) {
  assert(weight >= 0);
  uint32_t slot_index = free_slot_head;
  if (slot_index == UINT32_MAX) {
    slot_index = slots.size();
    slots.push_back({});
  } else {
    free_slot_head = slots[slot_index].next_free;
  }
  uint32_t index = Count();
  if (index > 0 && y_order < y_orders.back()) order_dirty = true;
  Slot& slot = slots[slot_index];
  slot.dense_index = index;
  slot.next_free = UINT32_MAX;
  dense_slot.push_back(slot_index);
  stable_ids.push_back(next_stable_id++);
  y_orders.push_back(y_order);
  weights.push_back(weight);
  centers.push_back(Vec2());
  sizes.push_back(0);
  shapes.push_back({});
  pending_placement.push_back(true);
  return {.slot = slot_index, .generation = slot.generation};
}

LPLayout::Handle LPLayout::AddCircle(float radius, uint64_t y_order, float weight) {
  Handle handle = AddItem(y_order, weight);
  SetCircle(handle, radius);
  return handle;
}

LPLayout::Handle LPLayout::AddRect(Vec2 size, uint64_t y_order, float weight) {
  Handle handle = AddItem(y_order, weight);
  SetRect(handle, size);
  return handle;
}

LPLayout::Handle LPLayout::AddPolygon(Span<const Vec2> ccw_vertices, uint64_t y_order,
                                      float weight) {
  Handle handle = AddItem(y_order, weight);
  SetPolygon(handle, ccw_vertices);
  return handle;
}

void LPLayout::Remove(Handle handle) {
  assert(Contains(handle));
  uint32_t index = slots[handle.slot].dense_index;
  FreePolygonVertices(index);
  if (index != Count() - 1) order_dirty = true;
  MoveLastTo(dense_slot, index);
  MoveLastTo(stable_ids, index);
  MoveLastTo(y_orders, index);
  MoveLastTo(weights, index);
  MoveLastTo(centers, index);
  MoveLastTo(sizes, index);
  MoveLastTo(shapes, index);
  MoveLastTo(pending_placement, index);
  if (index < Count()) slots[dense_slot[index]].dense_index = index;
  Slot& slot = slots[handle.slot];
  slot.dense_index = UINT32_MAX;
  slot.generation = slot.generation == UINT32_MAX ? 1 : slot.generation + 1;
  slot.next_free = free_slot_head;
  free_slot_head = handle.slot;
}

void LPLayout::FreePolygonVertices(uint32_t index) {
  Shape& shape = shapes[index];
  if (shape.kind != ShapeKind::Polygon) return;
  dead_polygon_vertices += shape.vertex_count;
  shape.vertex_count = 0;
  if (dead_polygon_vertices <= kCompactionThreshold ||
      2 * dead_polygon_vertices <= polygon_vertices.size()) {
    return;
  }
  Vec<Vec2> vertices, normals;
  vertices.reserve(polygon_vertices.size() - dead_polygon_vertices);
  normals.reserve(polygon_vertices.size() - dead_polygon_vertices);
  for (Shape& other : shapes) {
    if (other.kind != ShapeKind::Polygon) continue;
    auto begin = other.vertex_offset, end = other.vertex_offset + other.vertex_count;
    other.vertex_offset = vertices.size();
    vertices.insert(vertices.end(), polygon_vertices.begin() + begin,
                    polygon_vertices.begin() + end);
    normals.insert(normals.end(), polygon_normals.begin() + begin, polygon_normals.begin() + end);
  }
  polygon_vertices.swap(vertices);
  polygon_normals.swap(normals);
  dead_polygon_vertices = 0;
}

void LPLayout::SetCircle(Handle handle, float radius) {
  assert(Contains(handle));
  assert(radius > 0);
  uint32_t index = slots[handle.slot].dense_index;
  FreePolygonVertices(index);
  shapes[index] = {.kind = ShapeKind::Circle,
                   .bounding_radius = kUnitCircleRadius,
                   .inv_input_sqrt_area = kUnitCircleRadius / radius};
}

void LPLayout::SetRect(Handle handle, Vec2 size) {
  assert(Contains(handle));
  assert(size.x > 0 && size.y > 0);
  uint32_t index = slots[handle.slot].dense_index;
  FreePolygonVertices(index);
  float sqrt_area = std::sqrt(size.x * size.y);
  Vec2 half_extents = size / (2 * sqrt_area);
  shapes[index] = {.kind = ShapeKind::Rect,
                   .bounding_radius = Length(half_extents),
                   .inv_input_sqrt_area = 1 / sqrt_area,
                   .half_extents = half_extents};
}

void LPLayout::SetPolygon(Handle handle, Span<const Vec2> ccw_vertices) {
  assert(Contains(handle));
  uint32_t m = ccw_vertices.size();
  assert(m >= 3);
  double area = 0, cx = 0, cy = 0;
  for (uint32_t k = 0; k < m; ++k) {
    Vec2 v0 = ccw_vertices[k], v1 = ccw_vertices[(k + 1) % m];
    double cross = (double)v0.x * v1.y - (double)v1.x * v0.y;
    area += cross;
    cx += ((double)v0.x + v1.x) * cross;
    cy += ((double)v0.y + v1.y) * cross;
  }
  area /= 2;
  assert(area > 0);
  cx /= 6 * area;
  cy /= 6 * area;
  uint32_t index = slots[handle.slot].dense_index;
  Shape& shape = shapes[index];
  if (shape.kind != ShapeKind::Polygon || shape.vertex_count != m) {
    FreePolygonVertices(index);
    shape.vertex_offset = polygon_vertices.size();
    polygon_vertices.resize(polygon_vertices.size() + m);
    polygon_normals.resize(polygon_normals.size() + m);
  }
  double inv_sqrt_area = 1 / std::sqrt(area);
  shape.kind = ShapeKind::Polygon;
  shape.bounding_radius = 0;
  shape.inv_input_sqrt_area = inv_sqrt_area;
  shape.half_extents = Vec2();
  shape.vertex_count = m;
  Vec2* vertices = &polygon_vertices[shape.vertex_offset];
  for (uint32_t k = 0; k < m; ++k) {
    vertices[k] =
        Vec2((ccw_vertices[k].x - cx) * inv_sqrt_area, (ccw_vertices[k].y - cy) * inv_sqrt_area);
    shape.bounding_radius = std::max(shape.bounding_radius, Length(vertices[k]));
  }
  for (uint32_t k = 0; k < m; ++k) {
    polygon_normals[shape.vertex_offset + k] = OutwardNormal(vertices[k], vertices[(k + 1) % m]);
  }
}

void LPLayout::SetYOrder(Handle handle, uint64_t y_order) {
  assert(Contains(handle));
  y_orders[slots[handle.slot].dense_index] = y_order;
  order_dirty = true;
}

void LPLayout::SetWeight(Handle handle, float weight) {
  assert(Contains(handle));
  assert(weight >= 0);
  weights[slots[handle.slot].dense_index] = weight;
}

void LPLayout::SetPlacement(Handle handle, Vec2 center, float scale) {
  assert(Contains(handle));
  assert(scale >= 0);
  uint32_t index = slots[handle.slot].dense_index;
  centers[index] = center;
  sizes[index] = scale / shapes[index].inv_input_sqrt_area;
  pending_placement[index] = false;
}

void LPLayout::PlacePending() {
  if (order_dirty) {
    Vec<uint32_t> order(Count());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
      return y_orders[a] != y_orders[b] ? y_orders[a] < y_orders[b] : stable_ids[a] < stable_ids[b];
    });
    Reorder(dense_slot, order);
    Reorder(stable_ids, order);
    Reorder(y_orders, order);
    Reorder(weights, order);
    Reorder(centers, order);
    Reorder(sizes, order);
    Reorder(shapes, order);
    Reorder(pending_placement, order);
    for (uint32_t i = 0; i < order.size(); ++i) slots[dense_slot[i]].dense_index = i;
    order_dirty = false;
  }
  if (std::find(pending_placement.begin(), pending_placement.end(), true) ==
      pending_placement.end()) {
    return;
  }
  assert(boundary_area > 0);
  uint32_t n = Count();
  auto IsDormant = [&](uint32_t i) { return weights[i] == 0 && sizes[i] == 0; };
  double total = 0;
  for (float weight : weights) total += weight;
  double bottom = boundary_bounds.bottom;
  double height = (double)boundary_bounds.top - boundary_bounds.bottom;
  double below = 0, low = bottom;
  for (uint32_t i = 0; i < n; ++i) {
    if (pending_placement[i]) {
      double high = bottom + height;
      for (uint32_t j = i + 1; j < n; ++j) {
        if (!pending_placement[j] && !IsDormant(j)) {
          high = centers[j].y;
          break;
        }
      }
      double y =
          total > 0 ? bottom + height * (below + weights[i] / 2) / total : bottom + height / 2;
      y = std::clamp(y, std::min(low, high), std::max(low, high));

      double left = boundary_bounds.left, right = boundary_bounds.right;
      {  // Chord of the boundary at y
        if (has_circle_boundary) {
          double dy = y - boundary_center.y;
          double half =
              std::sqrt(std::max(0.0, (double)boundary_radius * boundary_radius - dy * dy));
          left = std::max(left, boundary_center.x - half);
          right = std::min(right, boundary_center.x + half);
        }
        for (HalfPlane plane : boundary_planes) {
          if (plane.normal.x == 0) continue;
          double x = (plane.offset - plane.normal.y * y) / plane.normal.x;
          if (plane.normal.x > 0) {
            right = std::min(right, x);
          } else {
            left = std::max(left, x);
          }
        }
      }

      XorShift32 random{.state = U32(SplitMix64(stable_ids[i]).Next() | 1)};
      double best_room = -INFINITY, best_x = 0;
      for (int c = 0; c < kBirthCandidates; ++c) {
        double x = left + (right - left) * (double)random.RollFloat(0, 1);
        double room = INFINITY;
        if (has_circle_boundary) {
          room = boundary_radius - std::hypot(x - boundary_center.x, y - boundary_center.y);
        }
        for (HalfPlane plane : boundary_planes) {
          room = std::min(room, plane.offset - (plane.normal.x * x + plane.normal.y * y));
        }
        for (uint32_t j = 0; j < n; ++j) {
          if (pending_placement[j] || IsDormant(j)) continue;
          Vec2 o = centers[j];
          double s = sizes[j];
          const Shape& shape = shapes[j];
          if (std::abs(y - o.y) - s * shape.bounding_radius >= room) continue;
          double distance;
          switch (shape.kind) {
            case ShapeKind::Circle:
              distance = std::hypot(x - o.x, y - o.y) - s * kUnitCircleRadius;
              break;
            case ShapeKind::Rect: {
              double dx = std::abs(x - o.x) - s * shape.half_extents.x;
              double dy = std::abs(y - o.y) - s * shape.half_extents.y;
              distance = dx > 0 && dy > 0 ? std::hypot(dx, dy) : std::max(dx, dy);
              break;
            }
            case ShapeKind::Polygon:
              distance = std::hypot(x - o.x, y - o.y) - s * shape.bounding_radius;
              for (uint32_t k = shape.vertex_offset; k < shape.vertex_offset + shape.vertex_count;
                   ++k) {
                Vec2 v = polygon_vertices[k], normal = polygon_normals[k];
                distance = std::max(
                    distance, normal.x * (x - o.x - s * v.x) + normal.y * (y - o.y - s * v.y));
              }
              break;
          }
          room = std::min(room, distance);
        }
        if (room > best_room) {
          best_room = room;
          best_x = x;
        }
      }
      centers[i] = Vec2(best_x, y);
      sizes[i] = 0;
      pending_placement[i] = false;
    }
    if (!IsDormant(i)) low = centers[i].y;
    below += weights[i];
  }
}

animation::Progress LPLayout::Step(float delta_time, StepStats* stats) {
  assert(delta_time >= 0);
  assert(boundary_area > 0);
  assert(max_move_speed > 0 && max_resize_speed > 0);
  bool placed_any = std::find(pending_placement.begin(), pending_placement.end(), true) !=
                    pending_placement.end();
  PlacePending();
  uint32_t n = Count();
  auto IsDormant = [&](uint32_t i) { return weights[i] == 0 && sizes[i] == 0; };
  bool any_shrinking = false;
  for (uint32_t i = 0; i < n; ++i) any_shrinking |= weights[i] == 0 && sizes[i] > 0;
  if (delta_time == 0) {
    if (stats) *stats = {};
    return {.value_changed = placed_any, .settled = !placed_any && !any_shrinking};
  }
  double move_limit = (double)max_move_speed * delta_time;
  double resize_limit = (double)max_resize_speed * delta_time;
  double step_limit[3] = {move_limit, move_limit, resize_limit};
  double diagonal_move = std::hypot(move_limit, move_limit);
  double canvas_scale = std::sqrt(boundary_area);

  auto Support = [&](uint32_t i, Vec2 u) -> double {
    const Shape& shape = shapes[i];
    switch (shape.kind) {
      case ShapeKind::Circle:
        return kUnitCircleRadius;
      case ShapeKind::Rect:
        return std::abs(u.x) * shape.half_extents.x + std::abs(u.y) * shape.half_extents.y;
      case ShapeKind::Polygon:
        break;
    }
    double h = -INFINITY;
    for (uint32_t k = shape.vertex_offset; k < shape.vertex_offset + shape.vertex_count; ++k) {
      h = std::max(h, (double)u.x * polygon_vertices[k].x + (double)u.y * polygon_vertices[k].y);
    }
    return h;
  };

  double mean_target = 1;
  {  // Target sizes
    target_sizes.resize(n);
    double total = 0, sum = 0;
    int active = 0;
    for (float weight : weights) total += weight;
    for (uint32_t i = 0; i < n; ++i) {
      if (weights[i] == 0) continue;
      target_sizes[i] = std::sqrt(boundary_area * weights[i] / total);
      sum += target_sizes[i];
      ++active;
    }
    if (active > 0) mean_target = sum / active;
  }

  world_vertices.resize(polygon_vertices.size());
  for (uint32_t i = 0; i < n; ++i) {
    const Shape& shape = shapes[i];
    if (shape.kind != ShapeKind::Polygon) continue;
    for (uint32_t k = shape.vertex_offset; k < shape.vertex_offset + shape.vertex_count; ++k) {
      world_vertices[k] = centers[i] + polygon_vertices[k] * sizes[i];
    }
  }

  constraints.clear();
  constraint_keys.clear();
  auto AddConstraint = [&](ConstraintKey key, Constraint constraint) {
    constraint_keys.push_back(key);
    constraints.push_back(constraint);
  };

  {  // Pair constraints
    bounding_circles.clear();
    for (uint32_t i = 0; i < n; ++i) {
      if (IsDormant(i)) continue;
      double radius = (sizes[i] + resize_limit) * shapes[i].bounding_radius + diagonal_move;
      bounding_circles.push_back({.center = centers[i], .radius = (float)radius, .index = i});
    }
    double min_distance_squared = kRelMinDistanceSquared * boundary_area;
    Vec2 corners_a[4], corners_b[4];
    auto Vertices = [&](uint32_t i, Vec2(&corners)[4]) -> Span<const Vec2> {
      const Shape& shape = shapes[i];
      switch (shape.kind) {
        case ShapeKind::Circle:
          return Span<const Vec2>(&centers[i], 1);
        case ShapeKind::Rect: {
          Vec2 c = centers[i], h = shape.half_extents * sizes[i];
          corners[0] = Vec2(c.x - h.x, c.y - h.y);
          corners[1] = Vec2(c.x + h.x, c.y - h.y);
          corners[2] = Vec2(c.x + h.x, c.y + h.y);
          corners[3] = Vec2(c.x - h.x, c.y + h.y);
          return corners;
        }
        case ShapeKind::Polygon:
          break;
      }
      return Span<const Vec2>(&world_vertices[shape.vertex_offset], shape.vertex_count);
    };
    auto Normals = [&](uint32_t i) -> Span<const Vec2> {
      const Shape& shape = shapes[i];
      switch (shape.kind) {
        case ShapeKind::Circle:
          return {};
        case ShapeKind::Rect:
          return kAxes;
        case ShapeKind::Polygon:
          break;
      }
      return Span<const Vec2>(&polygon_normals[shape.vertex_offset], shape.vertex_count);
    };
    auto BoxHalfExtents = [&](uint32_t i) {
      return shapes[i].kind == ShapeKind::Rect ? shapes[i].half_extents * sizes[i] : Vec2();
    };
    for (Size p = 0; p < bounding_circles.size(); ++p) {
      BoundingCircle circle_a = bounding_circles[p];
      for (Size q = p + 1; q < bounding_circles.size(); ++q) {
        BoundingCircle circle_b = bounding_circles[q];
        double dx = (double)circle_b.center.x - circle_a.center.x;
        double dy = (double)circle_b.center.y - circle_a.center.y;
        double contact = (double)circle_a.radius + circle_b.radius;
        if (dx * dx + dy * dy > contact * contact) continue;
        uint32_t a = circle_a.index, b = circle_b.index;
        Vec2 u = shapes[a].kind != ShapeKind::Polygon && shapes[b].kind != ShapeKind::Polygon
                     ? SeparatingDirectionOfBoxes(centers[a], BoxHalfExtents(a), centers[b],
                                                  BoxHalfExtents(b))
                     : SeparatingDirectionOfPolygons(Vertices(a, corners_a), Normals(a),
                                                     Vertices(b, corners_b), Normals(b),
                                                     min_distance_squared);
        double ha = Support(a, u), hb = Support(b, -u);
        double gap = u.x * dx + u.y * dy - sizes[a] * ha - sizes[b] * hb;
        if (gap > 2 * (std::abs(u.x) + std::abs(u.y)) * move_limit + resize_limit * (ha + hb)) {
          continue;
        }
        AddConstraint(
            {stable_ids[a], stable_ids[b], ConstraintKind::Pair},
            {.limit = gap, .first = a, .second = b, .coef = {u.x, u.y, ha, -u.x, -u.y, hb}});
      }
    }
  }

  {  // Boundary constraints
    double radius = boundary_radius;
    for (uint32_t i = 0; i < n; ++i) {
      if (IsDormant(i)) continue;
      Vec2 p = centers[i];
      double s = sizes[i];
      for (uint32_t k = 0; k < boundary_planes.size(); ++k) {
        Vec2 normal = boundary_planes[k].normal;
        double h = Support(i, normal);
        double room =
            boundary_planes[k].offset - ((double)normal.x * p.x + (double)normal.y * p.y) - s * h;
        if (room > (std::abs(normal.x) + std::abs(normal.y)) * move_limit + resize_limit * h) {
          continue;
        }
        AddConstraint({stable_ids[i], k, ConstraintKind::BoundaryPlane},
                      {.limit = room, .first = i, .second = i, .coef = {normal.x, normal.y, h}});
      }
      if (!has_circle_boundary) continue;
      const Shape& shape = shapes[i];
      double cx = (double)p.x - boundary_center.x, cy = (double)p.y - boundary_center.y;
      double distance = std::hypot(cx, cy);
      if (distance + (s + resize_limit) * shape.bounding_radius + diagonal_move < radius) continue;
      if (shape.kind == ShapeKind::Circle) {
        bool centered = distance <= kRelDegenerateDistance * radius;
        double ux = centered ? 1 : cx / distance, uy = centered ? 0 : cy / distance;
        double directions[4][2] = {{ux, uy}, {-ux, -uy}, {-uy, ux}, {uy, -ux}};
        for (uint32_t k = 0; k < 4; ++k) {
          auto [nx, ny] = directions[k];
          double room = radius - (nx * cx + ny * cy) - s * kUnitCircleRadius;
          if (room >
              (std::abs(nx) + std::abs(ny)) * move_limit + resize_limit * kUnitCircleRadius) {
            continue;
          }
          AddConstraint(
              {stable_ids[i], k, ConstraintKind::BoundaryCircle},
              {.limit = room, .first = i, .second = i, .coef = {nx, ny, kUnitCircleRadius}});
        }
        continue;
      }
      auto AddVertexConstraint = [&](Vec2 v, uint32_t k) {
        double wx = cx + s * v.x, wy = cy + s * v.y;
        double d = std::hypot(wx, wy);
        double ux, uy, limit;
        if (d > kRelDegenerateDistance * radius) {
          ux = wx / d;
          uy = wy / d;
          limit = radius - d;
        } else {
          double length = std::hypot(v.x, v.y);
          ux = v.x / length;
          uy = v.y / length;
          limit = radius - (ux * wx + uy * wy);
        }
        double h = ux * v.x + uy * v.y;
        if (limit > (std::abs(ux) + std::abs(uy)) * move_limit + std::abs(h) * resize_limit) return;
        AddConstraint({stable_ids[i], k, ConstraintKind::BoundaryCircle},
                      {.limit = limit, .first = i, .second = i, .coef = {ux, uy, h}});
      };
      if (shape.kind == ShapeKind::Rect) {
        Vec2 h = shape.half_extents;
        AddVertexConstraint(Vec2(-h.x, -h.y), 0);
        AddVertexConstraint(Vec2(h.x, -h.y), 1);
        AddVertexConstraint(Vec2(h.x, h.y), 2);
        AddVertexConstraint(Vec2(-h.x, h.y), 3);
      } else {
        for (uint32_t k = 0; k < shape.vertex_count; ++k) {
          AddVertexConstraint(polygon_vertices[shape.vertex_offset + k], k);
        }
      }
    }
  }

  {  // Order constraints
    uint32_t below = UINT32_MAX;
    for (uint32_t i = 0; i < n; ++i) {
      if (IsDormant(i)) continue;
      if (below != UINT32_MAX) {
        double rise = (double)centers[i].y - centers[below].y;
        if (rise <= 2 * move_limit) {
          AddConstraint({stable_ids[below], stable_ids[i], ConstraintKind::Order},
                        {.limit = rise, .first = below, .second = i, .coef = {0, 1, 0, 0, -1, 0}});
        }
      }
      below = i;
    }
  }

  Size constraint_count = constraints.size();
  duals.resize(constraint_count);
  for (Size r = 0; r < constraint_count; ++r) {
    auto kept = std::lower_bound(
        kept_duals.begin(), kept_duals.end(), constraint_keys[r],
        [](const KeptDual& kept, const ConstraintKey& key) { return kept.key < key; });
    duals[r] = kept != kept_duals.end() && kept->key == constraint_keys[r] ? kept->value : 0;
  }

  Size variables = 3 * n;
  changes.resize(variables);
  extrapolated_changes.resize(variables);
  lower_bounds.resize(variables);
  upper_bounds.resize(variables);
  {  // Bounds and the pieces of the objective
    first_piece.resize(n + 1);
    piece_begins.clear();
    piece_slopes.clear();
    double chord = std::log(kRatioStep) / (kRatioStep - 1);
    auto AddPiece = [&](double begin, double end, double gain) {
      if (begin < 0 && end > 0) {
        piece_begins.push_back(begin);
        piece_slopes.push_back(-kPriceOfChange - gain);
        piece_begins.push_back(0);
        piece_slopes.push_back(kPriceOfChange - gain);
        return;
      }
      piece_begins.push_back(begin);
      piece_slopes.push_back((end <= 0 ? -kPriceOfChange : kPriceOfChange) - gain);
    };
    for (uint32_t i = 0; i < n; ++i) {
      uint32_t v = 3 * i;
      double s = sizes[i];
      first_piece[i] = piece_begins.size();
      bool dormant = IsDormant(i);
      double move = dormant ? 0 : move_limit;
      double shrink = std::min(resize_limit, s);
      lower_bounds[v] = lower_bounds[v + 1] = -move;
      upper_bounds[v] = upper_bounds[v + 1] = move;
      lower_bounds[v + 2] = -shrink;
      upper_bounds[v + 2] = weights[i] > 0 ? resize_limit : -shrink;
      changes[v] = changes[v + 1] = 0;
      changes[v + 2] = std::min(0.0, upper_bounds[v + 2]);
      if (weights[i] == 0) continue;
      double g = target_sizes[i];
      double weight = g / mean_target;
      auto Gain = [&](int k) {
        return weight * std::min(kSlopeCap, chord * std::pow(kRatioStep, -k));
      };
      double low = lower_bounds[v + 2], high = upper_bounds[v + 2];
      double first_end = g * std::pow(kRatioStep, kFirstPiece) - s;
      if (low < first_end) AddPiece(low, std::min(high, first_end), Gain(kFirstPiece - 1));
      int k = kFirstPiece;
      if (s + low > 0) {
        k = std::max(k, (int)std::floor(std::log((s + low) / g) / std::log(kRatioStep)) - 1);
      }
      for (;; ++k) {
        double begin = std::max(low, g * std::pow(kRatioStep, k) - s);
        if (begin >= high) break;
        double end = std::min(high, g * std::pow(kRatioStep, k + 1) - s);
        if (end > begin) AddPiece(begin, end, Gain(k));
      }
    }
    first_piece[n] = piece_begins.size();
  }

  auto Variable = [](const Constraint& c, int e) {
    return e < 3 ? 3 * c.first + e : 3 * c.second + e - 3;
  };
  {  // Step sizes and the forces of the kept duals
    primal_steps.assign(variables, 0);
    dual_steps.resize(constraint_count);
    dual_forces.assign(variables, 0);
    for (Size r = 0; r < constraint_count; ++r) {
      const Constraint& c = constraints[r];
      double weighted = 0;
      for (int e = 0; e < 6; ++e) {
        primal_steps[Variable(c, e)] += std::abs(c.coef[e]);
        dual_forces[Variable(c, e)] += c.coef[e] * duals[r];
        weighted += std::abs(c.coef[e]) * step_limit[e % 3];
      }
      dual_steps[r] = weighted > 0 ? 1 / weighted : 0;
    }
    for (Size v = 0; v < variables; ++v) {
      primal_steps[v] = primal_steps[v] > 0 ? step_limit[v % 3] / primal_steps[v]
                                            : kRelUnconstrainedStep * step_limit[v % 3];
    }
  }

  int iterations = 0;
  {  // Primal-dual iteration
    double settled_step = kRelSettledStep * std::max(move_limit, resize_limit);
    double settled_violation = kRelSettledViolation * canvas_scale;
    while (iterations < kMaxIterations) {
      ++iterations;
      double moved = 0;
      for (uint32_t i = 0; i < n; ++i) {
        uint32_t v = 3 * i;
        for (int axis = 0; axis < 2; ++axis, ++v) {
          double w = changes[v] - primal_steps[v] * dual_forces[v];
          double threshold = primal_steps[v] * kPriceOfChange;
          double next = w > threshold ? w - threshold : w < -threshold ? w + threshold : 0;
          next = std::clamp(next, lower_bounds[v], upper_bounds[v]);
          moved = std::max(moved, std::abs(next - changes[v]));
          extrapolated_changes[v] = 2 * next - changes[v];
          changes[v] = next;
        }
        double w = changes[v] - primal_steps[v] * dual_forces[v];
        double next = upper_bounds[v];
        for (uint32_t j = first_piece[i], end = first_piece[i + 1]; j < end; ++j) {
          double point = w - primal_steps[v] * piece_slopes[j];
          if (point <= piece_begins[j]) {
            next = piece_begins[j];
            break;
          }
          if (point <= (j + 1 < end ? piece_begins[j + 1] : upper_bounds[v])) {
            next = point;
            break;
          }
        }
        moved = std::max(moved, std::abs(next - changes[v]));
        extrapolated_changes[v] = 2 * next - changes[v];
        changes[v] = next;
      }

      double max_excess = 0;
      for (Size r = 0; r < constraint_count; ++r) {
        const Constraint& c = constraints[r];
        const double* first = &extrapolated_changes[3 * c.first];
        const double* second = &extrapolated_changes[3 * c.second];
        double excess = c.coef[0] * first[0] + c.coef[1] * first[1] + c.coef[2] * first[2] +
                        c.coef[3] * second[0] + c.coef[4] * second[1] + c.coef[5] * second[2] -
                        c.limit;
        max_excess = std::max(max_excess, excess);
        double dual = std::clamp(duals[r] + dual_steps[r] * excess, 0.0, kDualCap);
        double change = dual - duals[r];
        if (change == 0) continue;
        duals[r] = dual;
        double* first_force = &dual_forces[3 * c.first];
        double* second_force = &dual_forces[3 * c.second];
        for (int k = 0; k < 3; ++k) {
          first_force[k] += c.coef[k] * change;
          second_force[k] += c.coef[3 + k] * change;
        }
      }
      if (iterations % kCheckInterval == 0 && moved < settled_step &&
          max_excess < settled_violation) {
        break;
      }
    }
  }

  kept_duals.clear();
  for (Size r = 0; r < constraint_count; ++r) {
    if (duals[r] > 0) kept_duals.push_back({constraint_keys[r], duals[r]});
  }
  std::sort(kept_duals.begin(), kept_duals.end(),
            [](const KeptDual& a, const KeptDual& b) { return a.key < b.key; });

  float max_change_x = 0, max_change_y = 0, max_change_size = 0;
  for (uint32_t i = 0; i < n; ++i) {
    Vec2 center = centers[i];
    float size = sizes[i];
    centers[i] = Vec2(center.x + changes[3 * i], center.y + changes[3 * i + 1]);
    sizes[i] = std::max(0.0, size + changes[3 * i + 2]);
    max_change_x = std::max(max_change_x, std::abs(centers[i].x - center.x));
    max_change_y = std::max(max_change_y, std::abs(centers[i].y - center.y));
    max_change_size = std::max(max_change_size, std::abs(sizes[i] - size));
  }
  float max_change = std::max({max_change_x, max_change_y, max_change_size});

  if (stats) {
    double max_violation = 0;
    for (const Constraint& c : constraints) {
      double excess = -c.limit;
      for (int e = 0; e < 6; ++e) excess += c.coef[e] * changes[Variable(c, e)];
      max_violation = std::max(max_violation, excess);
    }
    *stats = {.max_velocity = Vec2(max_change_x, max_change_y) / delta_time,
              .max_resize_speed = max_change_size / delta_time,
              .max_violation = (float)max_violation,
              .iterations = iterations};
  }
  return {
      .value_changed = placed_any || max_change > 0,
      .settled = !any_shrinking && max_change < kRelSettledVelocity * canvas_scale * delta_time};
}

bool LPLayout::Contains(Handle handle) const {
  return handle.slot < slots.size() && slots[handle.slot].generation == handle.generation &&
         slots[handle.slot].dense_index != UINT32_MAX;
}

LPLayout::Placement LPLayout::GetPlacement(Handle handle) const {
  assert(Contains(handle));
  uint32_t index = slots[handle.slot].dense_index;
  return {.center = centers[index], .scale = sizes[index] * shapes[index].inv_input_sqrt_area};
}

uint64_t LPLayout::GetYOrder(Handle handle) const {
  assert(Contains(handle));
  return y_orders[slots[handle.slot].dense_index];
}

float LPLayout::GetWeight(Handle handle) const {
  assert(Contains(handle));
  return weights[slots[handle.slot].dense_index];
}

void LPLayout::ScaleAll(float factor) {
  assert(factor > 0);
  for (Size i = 0; i < Count(); ++i) {
    if (pending_placement[i]) continue;
    centers[i] *= factor;
    sizes[i] *= factor;
  }
}

Size LPLayout::Count() const { return dense_slot.size(); }

LPLayout::Handle LPLayout::HandleAt(Size sorted_index) const {
  uint32_t slot = dense_slot[sorted_index];
  return {.slot = slot, .generation = slots[slot].generation};
}

}  // namespace automat
