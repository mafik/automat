// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

// Warning: coded with a stochastic parrot

#include "lp_layout.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "gtest.hpp"
#include "random.hpp"
#include "sincos.hpp"
#include "units.hpp"

using namespace automat;

constexpr float kFrame = 1 / 60.f;
constexpr float kDiscRadius = 8.5_cm;

enum class Kind { Circle, Rect, Polygon };
enum class Mix { Mixed, Rects };

struct Item {
  Kind kind = Kind::Circle;
  float radius = 0;
  Vec2 size;
  Vec<Vec2> vertices;
  uint64_t y_order = 0;
  float weight = 1;
  LPLayout::Handle handle;
};

struct Boundary {
  bool has_circle = false;
  Vec2 center;
  float radius = 0;
  Vec<Vec2> normals;
  Vec<float> offsets;
  double area = 0;
};

struct Scene {
  LPLayout layout;
  Vec<Item> items;
  Boundary boundary;
  float length = 1000;
};

static double PolygonArea(Span<const Vec2> vertices) {
  double area = 0;
  for (Size k = 0; k < vertices.size(); ++k) {
    Vec2 a = vertices[k], b = vertices[(k + 1) % vertices.size()];
    area += ((double)a.x * b.y - (double)b.x * a.y) / 2;
  }
  return area;
}

static Vec2 PolygonCentroid(Span<const Vec2> vertices) {
  double cx = 0, cy = 0;
  for (Size k = 0; k < vertices.size(); ++k) {
    Vec2 a = vertices[k], b = vertices[(k + 1) % vertices.size()];
    double cross = (double)a.x * b.y - (double)b.x * a.y;
    cx += ((double)a.x + b.x) * cross;
    cy += ((double)a.y + b.y) * cross;
  }
  double area = PolygonArea(vertices);
  return Vec2(cx / (6 * area), cy / (6 * area));
}

static Vec<Vec2> ConvexHull(Vec<Vec2> points) {
  std::sort(points.begin(), points.end(),
            [](Vec2 a, Vec2 b) { return a.x < b.x || (a.x == b.x && a.y < b.y); });
  Vec<Vec2> hull;
  for (int pass = 0; pass < 2; ++pass) {
    Size start = hull.size();
    for (Size k = 0; k < points.size(); ++k) {
      Vec2 p = points[pass == 0 ? k : points.size() - 1 - k];
      while (hull.size() >= start + 2 &&
             Cross(hull[hull.size() - 1] - hull[hull.size() - 2], p - hull[hull.size() - 2]) <= 0) {
        hull.pop_back();
      }
      hull.push_back(p);
    }
    hull.pop_back();
  }
  return hull;
}

static Vec<Vec2> MakeRandomConvexPolygon(XorShift32& random, float size) {
  for (;;) {
    int count = 5 + random.Roll() % 5;
    float stretch = std::exp((random.RollFloat(0, 1) - 0.5f) * 1.4f);
    Vec2 turn = Vec2::Polar(SinCos::FromDegrees(random.RollFloat(0, 180)), 1);
    Vec<Vec2> points;
    for (int k = 0; k < count; ++k) {
      Vec2 p = Vec2::Polar(SinCos::FromDegrees(random.RollFloat(0, 360)),
                           0.55f + 0.45f * random.RollFloat(0, 1));
      p.x *= stretch;
      points.push_back((turn * p.x + Rotate90DegreesCounterClockwise(turn) * p.y + Vec2(3, -2)) *
                       size);
    }
    Vec<Vec2> hull = ConvexHull(points);
    if (hull.size() < 3) continue;
    Vec2 centroid = PolygonCentroid(hull);
    float bound = 0;
    for (Vec2 v : hull) bound = std::max(bound, Length(v - centroid));
    if (bound / std::sqrt(PolygonArea(hull)) < 1.1) return hull;
  }
}

static Item MakeItem(XorShift32& random, Kind kind, float length) {
  float unit = length / 20;
  Item item{.kind = kind};
  switch (kind) {
    case Kind::Circle:
      item.radius = unit * random.RollFloat(0.5f, 1.5f);
      break;
    case Kind::Rect: {
      float aspect = std::exp(random.RollFloat(-1, 1) * std::log(3.f));
      item.size =
          Vec2(std::sqrt(aspect), 1 / std::sqrt(aspect)) * unit * random.RollFloat(0.5f, 1.5f);
      break;
    }
    case Kind::Polygon:
      item.vertices = MakeRandomConvexPolygon(random, unit);
      break;
  }
  return item;
}

static Item MakeRandomItem(XorShift32& random, float length, Mix mix) {
  Kind kind = mix == Mix::Rects ? Kind::Rect : Kind(random.Roll() % 3);
  return MakeItem(random, kind, length);
}

static void AddItem(Scene& scene, Item item) {
  switch (item.kind) {
    case Kind::Circle:
      item.handle = scene.layout.AddCircle(item.radius, item.y_order, item.weight);
      break;
    case Kind::Rect:
      item.handle = scene.layout.AddRect(item.size, item.y_order, item.weight);
      break;
    case Kind::Polygon:
      item.handle = scene.layout.AddPolygon(item.vertices, item.y_order, item.weight);
      break;
  }
  scene.items.push_back(std::move(item));
}

static void AddRandomItems(Scene& scene, int count, U32 seed, Mix mix = Mix::Mixed) {
  XorShift32 random{.state = seed};
  for (int i = 0; i < count; ++i) {
    Item item = MakeRandomItem(random, scene.length, mix);
    item.y_order = (uint64_t)random.Roll() << 4;
    item.weight = 1.f / (i + 1);
    AddItem(scene, std::move(item));
  }
}

static Scene MakeScene(float length) {
  Scene scene;
  scene.length = length;
  scene.layout.max_move_speed = 0.12f * length;
  scene.layout.max_resize_speed = 0.06f * length;
  return scene;
}

static void SetRectBoundary(Scene& scene, Rect bounds) {
  scene.layout.SetRectBoundary(bounds);
  scene.boundary = {.normals = {Vec2(-1, 0), Vec2(1, 0), Vec2(0, -1), Vec2(0, 1)},
                    .offsets = {-bounds.left, bounds.right, -bounds.bottom, bounds.top},
                    .area = ((double)bounds.right - bounds.left) * (bounds.top - bounds.bottom)};
}

static void SetSquareBoundary(Scene& scene) {
  float half = scene.length / 2;
  SetRectBoundary(scene, Rect(-half, -half, half, half));
}

static void SetDiscBoundary(Scene& scene, float radius, float cut) {
  double area = kPi * (double)radius * radius;
  scene.boundary = {.has_circle = true, .center = Vec2(), .radius = radius};
  if (cut < 1) {
    scene.layout.SetCircleBoundary(Vec2(), radius, -cut * radius, cut * radius);
    scene.boundary.normals = {Vec2(0, -1), Vec2(0, 1)};
    scene.boundary.offsets = {cut * radius, cut * radius};
    double height = cut * radius;
    area -= 2 * ((double)radius * radius * std::acos(cut) -
                 height * std::sqrt((double)radius * radius - height * height));
  } else {
    scene.layout.SetCircleBoundary(Vec2(), radius);
  }
  scene.boundary.area = area;
}

static void SetPolygonBoundary(Scene& scene, Span<const Vec2> vertices) {
  scene.layout.SetPolygonBoundary(vertices);
  scene.boundary = {.area = PolygonArea(vertices)};
  for (Size k = 0; k < vertices.size(); ++k) {
    Vec2 edge = vertices[(k + 1) % vertices.size()] - vertices[k];
    Vec2 normal = Vec2(edge.y, -edge.x) / Length(edge);
    scene.boundary.normals.push_back(normal);
    scene.boundary.offsets.push_back(Dot(normal, vertices[k]));
  }
}

static Vec<Vec2> MakeCutDisc(float radius, int edges, float cut) {
  Vec<Vec2> points;
  for (int k = 0; k < edges; ++k) {
    Vec2 a = Vec2::Polar(SinCos::FromDegrees(360.f * k / edges), radius);
    Vec2 b = Vec2::Polar(SinCos::FromDegrees(360.f * (k + 1) / edges), radius);
    if (std::abs(a.y) <= cut * radius) points.push_back(a);
    for (float line : {cut * radius, -cut * radius}) {
      if ((a.y - line) * (b.y - line) < 0)
        points.push_back(a + (b - a) * ((line - a.y) / (b.y - a.y)));
    }
  }
  return points;
}

static Scene MakeBirthScene(int count, U32 seed, float length = 1000, Mix mix = Mix::Mixed) {
  Scene scene = MakeScene(length);
  SetSquareBoundary(scene);
  AddRandomItems(scene, count, seed, mix);
  return scene;
}

static Scene MakeDiscScene(int count, U32 seed, float cut, Mix mix = Mix::Mixed) {
  Scene scene = MakeScene(2 * kDiscRadius);
  SetDiscBoundary(scene, kDiscRadius, cut);
  AddRandomItems(scene, count, seed, mix);
  return scene;
}

static double InputArea(const Item& item) {
  switch (item.kind) {
    case Kind::Circle:
      return kPi * (double)item.radius * item.radius;
    case Kind::Rect:
      return (double)item.size.x * item.size.y;
    case Kind::Polygon:
      return PolygonArea(item.vertices);
  }
  return 0;
}

static double Area(const Scene& scene, const Item& item) {
  float scale = scene.layout.GetPlacement(item.handle).scale;
  return InputArea(item) * scale * scale;
}

static Vec<Vec2> Outline(const Scene& scene, const Item& item) {
  LPLayout::Placement placement = scene.layout.GetPlacement(item.handle);
  Vec<Vec2> outline;
  if (item.kind == Kind::Rect) {
    Vec2 h = item.size * placement.scale / 2;
    for (Vec2 corner : {Vec2(-h.x, -h.y), Vec2(h.x, -h.y), Vec2(h.x, h.y), Vec2(-h.x, h.y)}) {
      outline.push_back(placement.center + corner);
    }
  } else if (item.kind == Kind::Polygon) {
    Vec2 centroid = PolygonCentroid(item.vertices);
    for (Vec2 v : item.vertices)
      outline.push_back(placement.center + (v - centroid) * placement.scale);
  }
  return outline;
}

static float Bottom(const Scene& scene, const Item& item) {
  LPLayout::Placement placement = scene.layout.GetPlacement(item.handle);
  if (item.kind == Kind::Circle) return placement.center.y - item.radius * placement.scale;
  float bottom = INFINITY;
  for (Vec2 v : Outline(scene, item)) bottom = std::min(bottom, v.y);
  return bottom;
}

static float SignedDistance(Vec2 point, Span<const Vec2> polygon) {
  float inside = -INFINITY, outside = INFINITY;
  for (Size k = 0; k < polygon.size(); ++k) {
    Vec2 a = polygon[k], edge = polygon[(k + 1) % polygon.size()] - a;
    Vec2 normal = Vec2(edge.y, -edge.x) / Length(edge);
    inside = std::max(inside, Dot(normal, point - a));
    float t = std::clamp(Dot(point - a, edge) / Dot(edge, edge), 0.f, 1.f);
    outside = std::min(outside, Length(point - (a + edge * t)));
  }
  return inside > 0 ? outside : inside;
}

static float SeparationOfPolygons(Span<const Vec2> a, Span<const Vec2> b) {
  float gap = -INFINITY;
  auto TestEdges = [&](Span<const Vec2> from, Span<const Vec2> to) {
    for (Size k = 0; k < from.size(); ++k) {
      Vec2 edge = from[(k + 1) % from.size()] - from[k];
      Vec2 normal = Vec2(edge.y, -edge.x) / Length(edge);
      float top = -INFINITY, low = INFINITY;
      for (Vec2 v : from) top = std::max(top, Dot(normal, v));
      for (Vec2 v : to) low = std::min(low, Dot(normal, v));
      gap = std::max(gap, low - top);
    }
  };
  TestEdges(a, b);
  TestEdges(b, a);
  return gap;
}

static float Gap(const Scene& scene, const Item& a, const Item& b) {
  LPLayout::Placement pa = scene.layout.GetPlacement(a.handle);
  LPLayout::Placement pb = scene.layout.GetPlacement(b.handle);
  if (a.kind == Kind::Circle && b.kind == Kind::Circle) {
    return Length(pb.center - pa.center) - a.radius * pa.scale - b.radius * pb.scale;
  }
  if (a.kind == Kind::Circle)
    return SignedDistance(pa.center, Outline(scene, b)) - a.radius * pa.scale;
  if (b.kind == Kind::Circle)
    return SignedDistance(pb.center, Outline(scene, a)) - b.radius * pb.scale;
  return SeparationOfPolygons(Outline(scene, a), Outline(scene, b));
}

static float Outside(const Scene& scene, const Item& item) {
  const Boundary& boundary = scene.boundary;
  LPLayout::Placement placement = scene.layout.GetPlacement(item.handle);
  float worst = -INFINITY;
  auto TestPoint = [&](Vec2 point, float radius) {
    if (boundary.has_circle) {
      worst = std::max(worst, Length(point - boundary.center) + radius - boundary.radius);
    }
    for (Size k = 0; k < boundary.normals.size(); ++k) {
      worst = std::max(worst, Dot(boundary.normals[k], point) + radius - boundary.offsets[k]);
    }
  };
  if (item.kind == Kind::Circle) {
    TestPoint(placement.center, item.radius * placement.scale);
  } else {
    for (Vec2 v : Outline(scene, item)) TestPoint(v, 0);
  }
  return worst;
}

static bool Shown(const Scene& scene, const Item& item) {
  return scene.layout.GetPlacement(item.handle).scale > 0;
}

static float WorstOverlap(const Scene& scene) {
  float worst = 0;
  for (Size i = 0; i < scene.items.size(); ++i) {
    if (!Shown(scene, scene.items[i])) continue;
    for (Size j = i + 1; j < scene.items.size(); ++j) {
      if (!Shown(scene, scene.items[j])) continue;
      worst = std::max(worst, -Gap(scene, scene.items[i], scene.items[j]));
    }
  }
  return worst;
}

static float WorstOutside(const Scene& scene) {
  float worst = 0;
  for (const Item& item : scene.items) {
    if (Shown(scene, item)) worst = std::max(worst, Outside(scene, item));
  }
  return worst;
}

static float WorstOrder(const Scene& scene) {
  Vec<const Item*> sorted;
  for (const Item& item : scene.items) {
    if (Shown(scene, item) || item.weight > 0) sorted.push_back(&item);
  }
  std::stable_sort(sorted.begin(), sorted.end(),
                   [](const Item* a, const Item* b) { return a->y_order < b->y_order; });
  float worst = 0;
  for (Size k = 1; k < sorted.size(); ++k) {
    worst = std::max(worst, scene.layout.GetPlacement(sorted[k - 1]->handle).center.y -
                                scene.layout.GetPlacement(sorted[k]->handle).center.y);
  }
  return worst;
}

static float CoveredShare(const Scene& scene) {
  double area = 0;
  for (const Item& item : scene.items) area += Area(scene, item);
  return area / scene.boundary.area;
}

static int StepsToSettle(Scene& scene, float delta_time, float most_seconds = 60) {
  int most_steps = most_seconds / delta_time;
  for (int step = 1; step <= most_steps; ++step) {
    if (scene.layout.Step(delta_time).settled) return step;
  }
  return -1;
}

static Vec<LPLayout::Placement> Placements(const Scene& scene) {
  Vec<LPLayout::Placement> placements;
  for (const Item& item : scene.items) placements.push_back(scene.layout.GetPlacement(item.handle));
  return placements;
}

static float StepSpeedExcess(Scene& scene, float delta_time) {
  Vec<LPLayout::Placement> before = Placements(scene);
  LPLayout::StepStats stats;
  scene.layout.Step(delta_time, &stats);
  float move = scene.layout.max_move_speed * delta_time;
  float resize = scene.layout.max_resize_speed * delta_time;
  float change_x = 0, change_y = 0, change_size = 0;
  for (Size k = 0; k < scene.items.size(); ++k) {
    LPLayout::Placement after = scene.layout.GetPlacement(scene.items[k].handle);
    float sqrt_area = std::sqrt(InputArea(scene.items[k]));
    change_x = std::max(change_x, std::abs(after.center.x - before[k].center.x));
    change_y = std::max(change_y, std::abs(after.center.y - before[k].center.y));
    change_size = std::max(change_size, std::abs(after.scale - before[k].scale) * sqrt_area);
  }
  float tolerance = 1e-6f * scene.length;
  EXPECT_NEAR(stats.max_velocity.x * delta_time, change_x, tolerance);
  EXPECT_NEAR(stats.max_velocity.y * delta_time, change_y, tolerance);
  EXPECT_NEAR(stats.max_resize_speed * delta_time, change_size, tolerance);
  return std::max({change_x - move, change_y - move, change_size - resize,
                   (stats.max_velocity.x - scene.layout.max_move_speed) * delta_time,
                   (stats.max_velocity.y - scene.layout.max_move_speed) * delta_time,
                   (stats.max_resize_speed - scene.layout.max_resize_speed) * delta_time});
}

static float Drift(Scene& scene, float delta_time, float seconds) {
  Vec<LPLayout::Placement> before = Placements(scene);
  for (int step = 0; step < seconds / delta_time; ++step) scene.layout.Step(delta_time);
  Vec<LPLayout::Placement> after = Placements(scene);
  float drift = 0;
  for (Size k = 0; k < after.size(); ++k) {
    float sqrt_area = std::sqrt(InputArea(scene.items[k]));
    drift = std::max({drift, Length(after[k].center - before[k].center),
                      std::abs(after[k].scale - before[k].scale) * sqrt_area});
  }
  return drift;
}

static Vec<float> PlacementsInUnitsOfLength(const Scene& scene) {
  Vec<float> values;
  for (const Item& item : scene.items) {
    LPLayout::Placement placement = scene.layout.GetPlacement(item.handle);
    values.push_back(placement.center.x / scene.length);
    values.push_back(placement.center.y / scene.length);
    values.push_back(placement.scale);
  }
  return values;
}

static float LargestDifference(Span<const float> a, Span<const float> b) {
  float difference = 0;
  for (Size k = 0; k < a.size(); ++k) difference = std::max(difference, std::abs(a[k] - b[k]));
  return difference;
}

TEST(LPLayout, LayoutIsTheSameInEveryUnitOfLength) {
  Vec<Vec<float>> exact;
  for (float length : {1.f / 16, 1.f, 1024.f}) {
    Scene scene = MakeBirthScene(24, 7, length);
    EXPECT_GE(StepsToSettle(scene, kFrame), 0) << length;
    exact.push_back(PlacementsInUnitsOfLength(scene));
  }
  float exact_difference =
      std::max(LargestDifference(exact[1], exact[0]), LargestDifference(exact[2], exact[0]));
  EXPECT_LT(exact_difference, 1e-6f);

  Vec<Vec<float>> metric;
  Vec<float> covered;
  for (float length : {0.1_m, 1_m, 1000.f}) {
    Scene scene = MakeBirthScene(24, 7, length);
    EXPECT_GE(StepsToSettle(scene, kFrame), 0) << length;
    EXPECT_LE(WorstOverlap(scene), 1e-5f * length) << length;
    EXPECT_LE(WorstOutside(scene), 1e-5f * length) << length;
    EXPECT_LE(WorstOrder(scene), 1e-5f * length) << length;
    covered.push_back(CoveredShare(scene));
    metric.push_back(PlacementsInUnitsOfLength(scene));
  }
  EXPECT_NEAR(covered[1], covered[0], 0.01f);
  EXPECT_NEAR(covered[2], covered[0], 0.01f);
  float metric_difference =
      std::max(LargestDifference(metric[1], metric[0]), LargestDifference(metric[2], metric[0]));
  EXPECT_LT(metric_difference, 1e-2f);
  printf("units of length: %.2g between powers of two, %.2g between metric units\n",
         exact_difference, metric_difference);
}

TEST(LPLayout, ItemsAddedTogetherStartAtTheMiddleOfTheirShareOfTheHeight) {
  Scene scene = MakeBirthScene(60, 13);
  LPLayout& layout = scene.layout;
  layout.PlacePending();
  ASSERT_EQ(layout.Count(), 60u);
  double total = 0;
  for (const Item& item : scene.items) total += item.weight;
  double below = 0, distance = 0;
  bool x_differ = false;
  for (Size i = 0; i < layout.Count(); ++i) {
    LPLayout::Handle handle = layout.HandleAt(i);
    LPLayout::Placement placement = layout.GetPlacement(handle);
    EXPECT_EQ(placement.scale, 0);
    if (i > 0) {
      LPLayout::Handle previous = layout.HandleAt(i - 1);
      EXPECT_LE(layout.GetYOrder(previous), layout.GetYOrder(handle));
      EXPECT_LE(layout.GetPlacement(previous).center.y, placement.center.y);
      x_differ |= placement.center.x != layout.GetPlacement(layout.HandleAt(0)).center.x;
    }
    double expected = -500 + 1000 * (below + layout.GetWeight(handle) / 2) / total;
    distance = std::max(distance, std::abs(placement.center.y - expected));
    below += layout.GetWeight(handle);
  }
  EXPECT_LT(distance, 1e-3);
  EXPECT_TRUE(x_differ);
}

TEST(LPLayout, StepWithoutTimePlacesPendingItems) {
  Scene scene = MakeBirthScene(5, 3);
  animation::Progress first = scene.layout.Step(0);
  EXPECT_TRUE(first.value_changed);
  EXPECT_FALSE(first.settled);
  animation::Progress second = scene.layout.Step(0);
  EXPECT_FALSE(second.value_changed);
  EXPECT_TRUE(second.settled);
  for (const Item& item : scene.items) EXPECT_EQ(scene.layout.GetPlacement(item.handle).scale, 0);
}

TEST(LPLayout, OverlappingPairsOfEveryShapeSeparate) {
  for (Kind first : {Kind::Circle, Kind::Rect, Kind::Polygon}) {
    for (Kind second : {Kind::Circle, Kind::Rect, Kind::Polygon}) {
      Scene scene = MakeScene(1000);
      SetSquareBoundary(scene);
      XorShift32 random{.state = 5};
      Item a = MakeItem(random, first, scene.length), b = MakeItem(random, second, scene.length);
      a.y_order = 16;
      b.y_order = 32;
      AddItem(scene, std::move(a));
      AddItem(scene, std::move(b));
      scene.layout.SetPlacement(scene.items[0].handle, Vec2(-20, 0),
                                100 / std::sqrt(InputArea(scene.items[0])));
      scene.layout.SetPlacement(scene.items[1].handle, Vec2(20, 10),
                                100 / std::sqrt(InputArea(scene.items[1])));
      float before = Gap(scene, scene.items[0], scene.items[1]);
      ASSERT_LT(before, -40);
      for (int step = 0; step < 600; ++step) scene.layout.Step(kFrame);
      EXPECT_GE(Gap(scene, scene.items[0], scene.items[1]), -1e-5f * scene.length)
          << int(first) << " and " << int(second);
    }
  }
}

TEST(LPLayout, OverlappingMixedItemsSeparate) {
  Scene scene = MakeScene(1000);
  SetSquareBoundary(scene);
  AddRandomItems(scene, 30, 77);
  XorShift32 random{.state = 78};
  for (Item& item : scene.items) {
    scene.layout.SetPlacement(item.handle,
                              Vec2(random.RollFloat(-200, 200), random.RollFloat(-200, 200)),
                              90 / std::sqrt(InputArea(item)));
  }
  ASSERT_GT(WorstOverlap(scene), 40);
  EXPECT_GE(StepsToSettle(scene, kFrame), 0);
  EXPECT_LE(WorstOverlap(scene), 1e-5f * scene.length);
  EXPECT_LE(WorstOutside(scene), 1e-5f * scene.length);
}

TEST(LPLayout, ShapeChangesKeepTheArea) {
  Scene scene = MakeBirthScene(12, 5);
  ASSERT_GE(StepsToSettle(scene, kFrame), 0);
  Item& item = scene.items[3];
  double area = Area(scene, item);
  ASSERT_GT(area, 0);

  scene.layout.SetCircle(item.handle, 7);
  item.kind = Kind::Circle;
  item.radius = 7;
  EXPECT_NEAR(Area(scene, item), area, 1e-5 * area);

  scene.layout.SetRect(item.handle, Vec2(30, 10));
  item.kind = Kind::Rect;
  item.size = Vec2(30, 10);
  EXPECT_NEAR(Area(scene, item), area, 1e-5 * area);

  Vec2 triangle[] = {Vec2(100, 100), Vec2(140, 100), Vec2(110, 150)};
  scene.layout.SetPolygon(item.handle, triangle);
  item.kind = Kind::Polygon;
  item.vertices = Vec<Vec2>(std::begin(triangle), std::end(triangle));
  EXPECT_NEAR(Area(scene, item), area, 1e-5 * area);

  EXPECT_GE(StepsToSettle(scene, kFrame), 0);
  EXPECT_LE(WorstOverlap(scene), 1e-5f * scene.length);
  EXPECT_LE(WorstOutside(scene), 1e-5f * scene.length);
}

TEST(LPLayout, PolygonChangesKeepTheOtherPolygons) {
  Scene scene = MakeScene(1000);
  SetSquareBoundary(scene);
  XorShift32 random{.state = 31};
  for (int i = 0; i < 12; ++i) {
    Item item = MakeItem(random, Kind::Polygon, scene.length);
    item.y_order = i;
    AddItem(scene, std::move(item));
  }
  ASSERT_GE(StepsToSettle(scene, kFrame), 0);
  for (int round = 0; round < 500; ++round) {
    Item& changed = scene.items[round % 2 ? 4 : 9];
    changed.vertices = MakeRandomConvexPolygon(random, scene.length / 20);
    scene.layout.SetPolygon(changed.handle, changed.vertices);
    if (round % 50 == 0) {
      scene.layout.Remove(scene.items.front().handle);
      scene.items.erase(scene.items.begin());
      Item added = MakeItem(random, Kind::Polygon, scene.length);
      added.y_order = 100 + round;
      AddItem(scene, std::move(added));
    }
  }
  EXPECT_GE(StepsToSettle(scene, kFrame), 0);
  EXPECT_LE(WorstOverlap(scene), 1e-5f * scene.length);
  EXPECT_LE(WorstOutside(scene), 1e-5f * scene.length);
}

TEST(LPLayout, StepsStayWithinTheSpeedLimits) {
  Scene scene = MakeBirthScene(60, 7);
  scene.layout.PlacePending();
  float delta_times[] = {1 / 60.f, 1 / 30.f, 1 / 144.f, 1 / 60.f, 0.1f};
  float excess = -INFINITY;
  for (int step = 0; step < 1500; ++step) {
    excess = std::max(excess, StepSpeedExcess(scene, delta_times[step % 5]));
  }
  EXPECT_LE(excess, 1e-6f * scene.length);
}

TEST(LPLayout, BornItemsSettleAndFillTheSquareAtEveryFrameRate) {
  for (float rate : {30.f, 60.f, 144.f}) {
    float delta_time = 1 / rate;
    Scene scene = MakeBirthScene(60, 11);
    int settled_after = StepsToSettle(scene, delta_time);
    ASSERT_GE(settled_after, 0) << rate << " Hz";
    float drift = Drift(scene, delta_time, 10);
    EXPECT_LT(drift, 1e-4f * scene.length) << rate << " Hz";
    EXPECT_GE(CoveredShare(scene), 0.6f) << rate << " Hz";
    EXPECT_LE(WorstOverlap(scene), 1e-5f * scene.length) << rate << " Hz";
    EXPECT_LE(WorstOutside(scene), 1e-5f * scene.length) << rate << " Hz";
    EXPECT_LE(WorstOrder(scene), 1e-5f * scene.length) << rate << " Hz";
    printf(
        "square at %.0f Hz: settled after %.2f s, covered %.3f, drift %.2g of the side in 10 s\n",
        rate, settled_after * delta_time, CoveredShare(scene), drift / scene.length);
  }
}

TEST(LPLayout, HeavierItemsAreLarger) {
  double sum = 0, least = INFINITY;
  for (U32 seed = 20; seed <= 31; ++seed) {
    Scene scene = MakeScene(1000);
    SetSquareBoundary(scene);
    XorShift32 random{.state = seed};
    for (int i = 0; i < 40; ++i) {
      Item item = MakeRandomItem(random, scene.length, Mix::Mixed);
      item.y_order = (uint64_t)random.Roll() << 4;
      item.weight = i % 2 ? 4 : 1;
      AddItem(scene, std::move(item));
    }
    EXPECT_GE(StepsToSettle(scene, kFrame), 0);
    double heavy = 0, light = 0;
    for (const Item& item : scene.items) (item.weight == 4 ? heavy : light) += Area(scene, item);
    sum += heavy / light;
    least = std::min(least, heavy / light);
  }
  double mean = sum / 12;
  printf("heavier items: mean ratio of the areas %.3f, least %.3f\n", mean, least);
  EXPECT_GE(mean, 2);
  EXPECT_LE(mean, 4);
  EXPECT_GT(least, 1);
}

TEST(LPLayout, ZeroWeightShrinksTheItemUntilItIsRemoved) {
  Scene scene = MakeBirthScene(12, 5);
  ASSERT_GE(StepsToSettle(scene, kFrame), 0);
  Item& item = scene.items[6];
  double area = Area(scene, item);
  double others_before = 0;
  for (const Item& other : scene.items) others_before += &other == &item ? 0 : Area(scene, other);

  scene.layout.SetWeight(item.handle, 0);
  double resize = scene.layout.max_resize_speed * kFrame;
  for (;;) {
    double size = std::sqrt(Area(scene, item));
    animation::Progress progress = scene.layout.Step(kFrame);
    EXPECT_FALSE(progress.settled);
    EXPECT_NEAR(std::sqrt(Area(scene, item)), std::max(0.0, size - resize), 1e-5 * scene.length);
    if (size <= resize) break;
  }
  EXPECT_EQ(scene.layout.GetPlacement(item.handle).scale, 0);
  ASSERT_GE(StepsToSettle(scene, kFrame), 0);
  EXPECT_TRUE(scene.layout.Contains(item.handle));
  EXPECT_EQ(scene.layout.GetPlacement(item.handle).scale, 0);
  double others_after = 0;
  for (const Item& other : scene.items) others_after += &other == &item ? 0 : Area(scene, other);
  printf("zero weight: area of the other items before %.0f, after %.0f\n", others_before,
         others_after);
  EXPECT_GT(others_after, others_before);

  scene.layout.SetWeight(item.handle, item.weight);
  ASSERT_GE(StepsToSettle(scene, kFrame), 0);
  printf("weight restored: area %.0f, before the shrink %.0f\n", Area(scene, item), area);
  EXPECT_GT(Area(scene, item), area / 4);
  EXPECT_LE(WorstOverlap(scene), 1e-5f * scene.length);

  LPLayout::Handle removed = item.handle;
  scene.layout.Remove(removed);
  EXPECT_FALSE(scene.layout.Contains(removed));
  EXPECT_EQ(scene.layout.Count(), 11u);
  LPLayout::Handle added = scene.layout.AddCircle(10, 0);
  EXPECT_EQ(added.slot, removed.slot);
  EXPECT_NE(added.generation, removed.generation);
  EXPECT_TRUE(scene.layout.Contains(added));
  EXPECT_FALSE(scene.layout.Contains(removed));
  EXPECT_FALSE(scene.layout.Contains(LPLayout::Handle()));
}

TEST(LPLayout, SameInputGivesTheSameLayout) {
  Scene first = MakeBirthScene(60, 3);
  Scene second = MakeBirthScene(60, 3);
  for (int step = 0; step < 400; ++step) {
    first.layout.Step(kFrame);
    second.layout.Step(kFrame);
  }
  Vec<LPLayout::Placement> a = Placements(first), b = Placements(second);
  ASSERT_EQ(a.size(), b.size());
  EXPECT_EQ(std::memcmp(a.data(), b.data(), a.size() * sizeof(LPLayout::Placement)), 0);
}

TEST(LPLayout, ScrolledLayoutSettlesWithinTheSpeedLimits) {
  Scene scene = MakeBirthScene(60, 11);
  ASSERT_GE(StepsToSettle(scene, kFrame), 0);
  float shift = 0.2f * scene.length;
  uint64_t y_order_most = 0;
  Vec<float> weights;
  for (Item& item : scene.items) {
    LPLayout::Placement placement = scene.layout.GetPlacement(item.handle);
    scene.layout.SetPlacement(item.handle, placement.center - Vec2(0, shift), placement.scale);
    y_order_most = std::max(y_order_most, item.y_order);
    if (Bottom(scene, item) < -scene.length / 2) {
      weights.push_back(item.weight);
      item.weight = 0;
      scene.layout.SetWeight(item.handle, 0);
    }
  }
  ASSERT_GT(weights.size(), 0u);
  XorShift32 random{.state = 99};
  for (Size k = 0; k < weights.size(); ++k) {
    Item item = MakeRandomItem(random, scene.length, Mix::Mixed);
    item.y_order = y_order_most + 16 * (k + 1);
    item.weight = weights[k];
    AddItem(scene, std::move(item));
  }
  scene.layout.PlacePending();
  float excess = -INFINITY;
  for (int step = 0; step < 600; ++step) excess = std::max(excess, StepSpeedExcess(scene, kFrame));
  EXPECT_LE(excess, 1e-6f * scene.length);
  int settled_after = StepsToSettle(scene, kFrame);
  EXPECT_GE(settled_after, 0);
  EXPECT_LE(WorstOverlap(scene), 1e-5f * scene.length);
  EXPECT_LE(WorstOutside(scene), 1e-5f * scene.length);
  printf("scroll: %zu items replaced, settled %.2f s after the scroll, covered %.3f\n",
         weights.size(), 10 + settled_after * kFrame, CoveredShare(scene));
}

TEST(LPLayout, ItemsStayInsideTheDisc) {
  for (float cut : {1.f, 0.86f}) {
    for (Mix mix : {Mix::Mixed, Mix::Rects}) {
      for (int count : {1, 8, 40, 96}) {
        Scene scene = MakeDiscScene(count, 41 + count, cut, mix);
        float outside_most = 0;
        int settled_after = -1;
        for (int step = 1; step <= 60 / kFrame && settled_after < 0; ++step) {
          if (scene.layout.Step(kFrame).settled) settled_after = step;
          outside_most = std::max(outside_most, WorstOutside(scene));
        }
        const char* mix_name = mix == Mix::Mixed ? "mixed" : "rectangles";
        EXPECT_GE(settled_after, 0) << count << " " << mix_name << ", cut " << cut;
        EXPECT_LE(outside_most, 1e-4f * kDiscRadius) << count << " " << mix_name << ", cut " << cut;
        EXPECT_LE(WorstOutside(scene), 5e-6f * kDiscRadius) << count << " " << mix_name;
        EXPECT_LE(WorstOverlap(scene), 1e-5f * kDiscRadius) << count << " " << mix_name;
        EXPECT_LE(WorstOrder(scene), 1e-5f * kDiscRadius) << count << " " << mix_name;
        float drift = Drift(scene, kFrame, 10);
        EXPECT_LT(drift, 1e-4f * kDiscRadius) << count << " " << mix_name << ", cut " << cut;
        printf(
            "disc cut at %.2f, %d %s: settled after %.2f s, covered %.3f, outside at most %.2g "
            "of the radius, drift %.2g\n",
            cut, count, mix_name, settled_after * kFrame, CoveredShare(scene),
            outside_most / kDiscRadius, drift / kDiscRadius);
      }
    }
  }
}

TEST(LPLayout, OneCircleFillsTheDisc) {
  Scene scene = MakeScene(2 * kDiscRadius);
  SetDiscBoundary(scene, kDiscRadius, 1);
  AddItem(scene, {.kind = Kind::Circle, .radius = 1_cm});
  ASSERT_GE(StepsToSettle(scene, kFrame), 0);
  EXPECT_NEAR(CoveredShare(scene), 1, 1e-4f);
  EXPECT_LE(WorstOutside(scene), 5e-6f * kDiscRadius);
}

TEST(LPLayout, DiscAndPolygonOfManyEdgesGiveTheSameCover) {
  float covered[2];
  for (int native = 0; native < 2; ++native) {
    Scene scene = MakeScene(2 * kDiscRadius);
    if (native) {
      SetDiscBoundary(scene, kDiscRadius, 0.86f);
    } else {
      SetPolygonBoundary(scene, MakeCutDisc(kDiscRadius, 64, 0.86f));
    }
    AddRandomItems(scene, 96, 137, Mix::Rects);
    auto start = std::chrono::steady_clock::now();
    int settled_after = StepsToSettle(scene, kFrame);
    auto duration = std::chrono::steady_clock::now() - start;
    EXPECT_GE(settled_after, 0);
    EXPECT_LE(WorstOutside(scene), 1e-6f * kDiscRadius);
    covered[native] = CoveredShare(scene);
    printf("%s: settled after %.2f s, covered %.3f, %.3f ms per step\n",
           native ? "disc cut at 0.86" : "polygon of 64 edges", settled_after * kFrame,
           covered[native],
           std::chrono::duration<double, std::milli>(duration).count() / settled_after);
  }
  EXPECT_NEAR(covered[1], covered[0], 0.03);
}

TEST(LPLayout, DiscRadiusChangeMovesAtSpeedLimits) {
  Scene scene = MakeDiscScene(40, 23, 0.86f);
  ASSERT_GE(StepsToSettle(scene, kFrame), 0);
  SetDiscBoundary(scene, 0.6f * kDiscRadius, 0.86f);
  float excess = -INFINITY;
  for (int step = 0; step < 600; ++step) excess = std::max(excess, StepSpeedExcess(scene, kFrame));
  EXPECT_LE(excess, 1e-6f * scene.length);
  int settled_after = StepsToSettle(scene, kFrame);
  EXPECT_GE(settled_after, 0);
  EXPECT_LE(WorstOutside(scene), 1e-6f * kDiscRadius);
  EXPECT_LE(WorstOverlap(scene), 1e-5f * kDiscRadius);
  printf("radius change: settled %.2f s after the change, covered %.3f\n",
         10 + settled_after * kFrame, CoveredShare(scene));
}

TEST(LPLayout, ItemsStayInsideAPolygonAndARectangle) {
  Vec2 pentagon[] = {Vec2(-400, -300), Vec2(350, -450), Vec2(500, 100), Vec2(0, 480),
                     Vec2(-450, 200)};
  for (int polygon = 0; polygon < 2; ++polygon) {
    Scene scene = MakeScene(1000);
    if (polygon) {
      SetPolygonBoundary(scene, pentagon);
    } else {
      SetRectBoundary(scene, Rect(-500, -200, 500, 300));
    }
    AddRandomItems(scene, 40, 19);
    EXPECT_GE(StepsToSettle(scene, kFrame), 0);
    EXPECT_GE(CoveredShare(scene), 0.55f);
    EXPECT_LE(WorstOutside(scene), 1e-5f * scene.length);
    EXPECT_LE(WorstOverlap(scene), 1e-5f * scene.length);
    EXPECT_LE(WorstOrder(scene), 1e-5f * scene.length);
    printf("%s: covered %.3f\n", polygon ? "pentagon" : "rectangle", CoveredShare(scene));
  }
}

TEST(LPLayout, ScaleAllScalesEveryPlacement) {
  Scene scene = MakeBirthScene(20, 3);
  ASSERT_GE(StepsToSettle(scene, kFrame), 0);
  Vec<LPLayout::Placement> before = Placements(scene);
  scene.layout.ScaleAll(2);
  Vec<LPLayout::Placement> doubled = Placements(scene);
  scene.layout.ScaleAll(0.75f);
  Vec<LPLayout::Placement> scaled = Placements(scene);
  for (Size k = 0; k < before.size(); ++k) {
    EXPECT_EQ(doubled[k].center, before[k].center * 2);
    EXPECT_EQ(doubled[k].scale, before[k].scale * 2);
    EXPECT_NEAR(scaled[k].center.x, before[k].center.x * 1.5f, 1e-4f);
    EXPECT_NEAR(scaled[k].center.y, before[k].center.y * 1.5f, 1e-4f);
    EXPECT_NEAR(scaled[k].scale, before[k].scale * 1.5f, 1e-6f * before[k].scale);
  }
}
