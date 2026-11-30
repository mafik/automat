# LP Layout

## Problem

A set of items of given shapes and weights must be placed inside a boundary: without overlaps,
inside the boundary, with a higher `y_order` higher up, each as large as its weight allows, and with
the boundary filled. Items appear, disappear and change their shapes and weights while the layout
is shown, and the boundary can change. A layout that is solved again from scratch for every change
makes items jump, so the layout must move continuously at bounded speeds, change only what a change
of the input requires, and come to a standstill when the input stops changing. The same input must
give the same layout on every system and in every unit of length.

## Solution

`LPLayout` (`src/lp_layout.hpp`, `src/lp_layout.cpp`) advances the layout by one bounded step per
call of `Step(delta_time)`. Each step is the solution of a linear program over the changes of the
centers and the sizes of the items, with bounds that limit the speed of every item. The program
prices every change, so an item moves only when the move improves the layout by more than its
price. The program is solved approximately by a primal-dual hybrid gradient iteration that starts
from the multipliers of the previous step.

## Interface

### Handles

`AddCircle`, `AddRect` and `AddPolygon` return a `Handle`: the index of a slot and the generation
of that slot. The slot stores the index of the item in the dense arrays of the layout, so every
access through a handle takes constant time. `Remove` moves the last item of the dense arrays into
the freed place, increments the generation of the slot and puts the slot on a free list, so the
handle of a removed item fails `Contains` even after its slot is reused. A default `Handle` is
invalid.

### Placements

`GetPlacement` returns a `Placement`: the `center` in the coordinates of the boundary and the
dimensionless `scale`. The item is shown as its input shape multiplied by `scale` around its center.
The center of a circle or a rectangle is its geometric center, and the center of a polygon is its
centroid. `SetPlacement` sets both values directly, for example when the caller shifts every item
at once.

### Shapes

The layout stores every shape at unit area and keeps the size of each item, the square root of its
area, separately. The `scale` of a placement is the size divided by the square root of the area of
the input shape, so a change of the shape through `SetCircle`, `SetRect` or `SetPolygon` keeps the
area of the item.

- A circle is described by the fixed-size `Shape` record of the item alone.
- A rectangle is described by the `Shape` record and its half extents at unit area.
- A polygon is convex and given counter-clockwise. Its vertices, moved so that the centroid is at
  the origin and scaled to unit area, and the outward normals of its edges are stored in two flat
  arrays shared by all polygons. A new shape with the same number of vertices is written in place.
  The freed vertices are counted, and the arrays are compacted once more than 64 vertices and more
  than half of the arrays are free.

The data of the items are parallel arrays that grow with the number of items, so circles and
rectangles need no allocation of their own.

### Boundaries

- `SetCircleBoundary(center, radius, min_y, max_y)` sets a disc, optionally cut by horizontal lines
  at `min_y` and `max_y`.
- `SetRectBoundary(bounds)` sets a rectangle.
- `SetPolygonBoundary(ccw_vertices)` sets a convex polygon given counter-clockwise.

Each call computes once what the steps need: the half-planes of the straight edges (the edges of
the polygon, the sides of the rectangle and the cuts of the disc), the bounding rectangle and the
area. The area of a disc and of a cut disc is computed analytically, and the area of a polygon by
the shoelace formula. A disc is not approximated by a polygon. In the test
`DiscAndPolygonOfManyEdgesGiveTheSameCover`, 96 rectangles cover 0.784 of a disc cut at 0.86 of its
radius and 0.788 of a polygon of 64 edges inscribed in it.

### Order and weights

After `PlacePending` and `Step`, the dense arrays are sorted by `y_order`, and items of equal
`y_order` keep the order of their addition. `HandleAt(sorted_index)` returns the handle at a
position of that order, and `Count` returns the number of items.

The weight of an item is zero or more. The target size of an item with a positive weight is the
side of a square whose area is the share of the area of the boundary that its weight claims. An
item of weight 0 shrinks at the full resize speed until its scale is 0, and its neighbors grow into
its room. After that it is dormant: it has no rows, does not move and does not count in the targets
of the other items. It stays in the layout until the caller removes it or gives it a positive
weight, after which it grows from its place.

### Births

`PlacePending` places all items added since its previous call in one batch, and `Step` calls it
first. A new item starts with scale 0. Its y is the middle of its share of the total weight in
`y_order` (the weight of the items below it plus half its own, as a fraction of the height of the
boundary), clamped between the centers of its placed neighbors. Its x is the best of 64 random
candidates on the chord of the boundary at that y: the candidate farthest from the boundary and
from the other placed items. The placement of an item accounts for the items placed before it in
the same batch. The random numbers are seeded from the number of the addition of the item by one SplitMix64 step, so the same
sequence of calls gives the same layout on every system.

### Steps

`Step(delta_time, stats)` places the pending items, solves the linear program of one step and
applies its changes. It returns an `animation::Progress`. `value_changed` is set when an item was
placed or changed. `settled` is set when no item shrinks and no center or size changed by more than
2e-4 of the canvas scale per second (`kRelSettledVelocity`), where the canvas scale is the square
root of the area of the boundary. `Step(0)` only places the pending items.

The caller sets `max_move_speed` and `max_resize_speed` (the largest change of the square root of
the area per second) before the first step. Because the bounds are speeds, the layout moves at the
same rate at every frame rate: in the test `BornItemsSettleAndFillTheSquareAtEveryFrameRate`, 60
items born together on a square settle after 7.77 s, 7.75 s and 7.63 s at 30, 60 and 144 steps per
second and cover 0.835, 0.835 and 0.836 of the square.

`StepStats` reports the largest speed along x and along y, the largest resize speed, the largest
violation of a row of the program after the step, and the number of iterations of the solver.

`ScaleAll(factor)` multiplies all centers and sizes by the factor, for a change of the boundary
that the items follow at once instead of at their bounded speeds. The caller sets the scaled
boundary as well.

## Units

The layout works in meters, but it has no constant of length: every threshold is relative to the
canvas scale, to the bounds of a step or to the radius of the disc. A layout computed in meters is
therefore the same as one computed in millimeters. The test `LayoutIsTheSameInEveryUnitOfLength`
finds no difference between lengths of 1/16, 1 and 1024 units, at which the mantissas of all
floating-point values are the same, and a largest difference of 0.0039 of the length, or of the
scale, between lengths of 0.1, 1 and 1000 units, at which the rounding differs.

The settled threshold is 0.03 mm/s on a disc of radius 8.5 cm. At 144 steps per second, the
threshold of one step is about 12 times the rounding unit of a `float` of the size of the canvas
scale, so the settled test does not depend on the rounding of the centers, which are stored as
`float`.

## The linear program of one step

### Variables and bounds

Each item has three variables: the change of the x and of the y of its center and the change of its
size. The changes of the center are bounded by `max_move_speed * delta_time`, the change of the
size by `max_resize_speed * delta_time`, and a shrink by the current size, so a size never becomes
negative. An item of weight 0 has its change of size fixed at the largest shrink, and a dormant
item has all three changes fixed at 0.

### Rows

Every row has the form `sum of coefficient * variable <= limit`, with the three variables of at
most two items. A row is added only when one step could reach its limit, so the number of rows
grows with the number of neighbors and not with the square of the number of items.

- Pair rows keep two items apart along a separating direction. The candidate pairs are those whose
  bounding circles, grown by one step, intersect. For two items that are circles or rectangles, the
  direction is the axis with the larger gap between their boxes, or the direction between their
  nearest corners when the boxes are apart along both axes; a circle counts as the box of its
  center. For a pair with a polygon, the direction is the one with the largest gap among the edge
  normals of both shapes and the direction between their nearest vertices, which is the separating
  axis test. The row states that after the step the support of the first item along that direction
  does not pass the support of the second.
- Boundary rows keep an item inside the boundary. A straight edge gives one row with the support of
  the shape along the normal of the edge, which is exact. A disc gives rows that are linearized at
  the current placement: one row per vertex of a rectangle or a polygon, along the direction from
  the center of the disc to the vertex, and up to four rows for a circle, along the direction from
  the center of the disc to the center of the circle, its opposite and the two perpendicular
  directions. The rows of the opposite and perpendicular directions are needed for a circle that
  nearly fills the disc: with the first row alone, such a circle could move past the center of the
  disc and grow beyond the disc on the other side in the same step.
- Order rows keep the y of each item at or below the y of the next item in `y_order`. Only the
  centers are ordered.

### Objective

The objective is minimized. It is the price of change (`kPriceOfChange`, 0.02) times the absolute
change of each variable, minus a gain of size for every item with a positive weight. The price
makes an item move only for a gain larger than the price, so small gains cause no motion and the
layout comes to a standstill.

The gain of size is concave and logarithmic: its slope at size `s` is `w * g / s`, where `g` is the
target size and `w` is `g` divided by the mean target size. It is approximated by linear pieces
between break points at ratios of 1.05 of the target size, with the exact mean slope on each piece
and the slope without `w` capped at 30, so the size term of each item is a convex piecewise linear
function. At the optimum the areas follow the targets, because the gain of growing falls as the
size grows while the room that growing takes rises with the area. The cap keeps the slopes finite
near size 0, so a new item has the largest slope and grows at the full resize speed while it has
room.

## The solver

The program is solved by the primal-dual hybrid gradient iteration of Chambolle and Pock, with
extrapolation of the primal step and diagonal step sizes scaled by the step bounds of the
variables. The proximal step of a change of the center is a soft threshold by the price followed by
a clamp to its bounds, and the proximal step of a change of size is a scan of its linear pieces.

An iteration costs one pass over the variables and one pass over the rows. The forces of the
multipliers on the variables (the product of the transposed matrix of the rows with the
multipliers) are updated incrementally: when the multiplier of a row changes, the change is added
to the forces of the at most six variables of the row. A row is stored as a 64-byte `Constraint`
(the limit, the indices of two items and six coefficients), which is one cache line. The keys of
the rows (`ConstraintKey`), which only the warm start reads, are stored in a separate array.

At most `kMaxIterations` (300) iterations run. Every 16 iterations, the iteration stops when no
variable changed by more than 5e-7 of the larger step bound and no row is exceeded by more than
1e-7 of the canvas scale.

Every row is elastic: the multipliers are clamped to at most 1e6, which is the dual form of
replacing the row by a penalty proportional to its violation. A step that starts with overlapping
items, an item outside the boundary or two centers out of order is therefore a feasible program
whose solution reduces the violation as far as the step bounds allow. No special case exists for
such a start, which a smaller boundary, a call of `SetPlacement` or a birth in too little room can
create.

### Warm start

The positive multipliers at the end of a step are kept, sorted by the keys of their rows: the kind
of the row, the numbers of the addition of its items, and the index of the edge, the direction or
the vertex of a boundary row. A row of the next step with the same key starts from the kept value,
which is found by binary search, even when the direction of the row changed. The changes of the
variables start from zero in every step, so an item that no row pushes keeps its place exactly. A
layout that changes little therefore needs few iterations.

## Cost

The times below were measured once in the fast variant (optimization level 1 with assertions) on
an idle virtual machine, with steps of 1/60 s, on the scene of the test
`BornItemsSettleAndFillTheSquareAtEveryFrameRate` (circles, rectangles and convex polygons with the
weights 1, 1/2, 1/3 and so on, born together on a square) with the given number of items:

- births: the time of `PlacePending` for all items;
- until settled: the mean time of a step from the births to the first settled step, with the births
  included in the first step;
- worst: the slowest of the 400 steps after the first step;
- after settling: the mean time of the 300 steps after the first settled step.

| items | births | steps until settled | until settled | worst | after settling |
|---|---|---|---|---|---|
| 50 | 0.45 ms | 346 | 0.22 ms | 0.35 ms | 0.06 ms |
| 100 | 0.96 ms | 345 | 0.50 ms | 0.84 ms | 0.32 ms |
| 200 | 3.7 ms | 330 | 1.17 ms | 1.82 ms | 0.74 ms |
| 400 | 14.7 ms | 327 | 2.60 ms | 3.54 ms | 2.08 ms |

For 96 rectangles born together in a disc cut at 0.86 of its radius, the mean step until settled
took 0.45 ms over 187 steps and the mean step after settling 0.21 ms. In the polygon of 64 edges
inscribed in that cut disc, the same numbers were 0.46 ms over 177 steps and 0.16 ms.

A step after settling still runs between 53 and 233 iterations on average in these scenes, because
the stop test of the iteration is stricter than the settled test of the step. The caller does not
call `Step` after it returned `settled` until the input changes.

## What the caller does

- It sets the boundary, `max_move_speed` and `max_resize_speed` before the first step, and calls
  `Step` with the time since the previous call while the layout is not settled.
- It adds and removes items through handles, and it sets the weight of an item to 0 to let the item
  shrink before it removes the item.
- It shifts the centers of all items together through `SetPlacement` when the boundary shows
  another part of the ordered items, so that the items that stay keep their places relative to each
  other. The layout alone would follow such a shift only at its bounded speed.
- It calls `ScaleAll` and sets a scaled boundary when the items follow a change of the size of the
  boundary at once.

## Known limits

- The areas follow the weights only roughly: with weights 4 and 1, the settled ratio of the areas of
  the two groups was 2.52 on average and at least 1.88 over 12 scenes (test
  `HeavierItemsAreLarger`).
- The order rows order centers, not shapes, so a tall item can reach below an item of a lower
  `y_order`.
- The search for pairs tests every pair of bounding circles, and the placement of a birth tests 64
  candidates against every placed item, so their costs grow with the square of the number of items:
  400 births in one batch take 14.7 ms.
- The rows of a disc are linearized at the current placement, so an item can leave the disc by a
  small amount while it moves: by at most 4.2e-5 of the radius in the test `ItemsStayInsideTheDisc`,
  which allows 5e-6 of the radius after settling.
- The iteration stops before it converges exactly, so a step after settling can still move an item
  by a small amount. Over 10 s of steps after settling, the largest change was 1e-5 of the side on
  the square of the test `BornItemsSettleAndFillTheSquareAtEveryFrameRate` and 5.7e-5 of the radius
  in the test `ItemsStayInsideTheDisc`.
