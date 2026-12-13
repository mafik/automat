# Beta Flask

The toolbar object `BetaShelf` (src/library_beta_shelf.cpp, `BetaShelfToy`) is drawn as the
Erlenmeyer flask of the Krita master `art/masters/Flask.kra`, about a third full of a green
opalescent liquid. The liquid is a particle simulation, drawn by the shader
`assets/flask_liquid.sksl`.

## Requirements

The liquid reacts to every movement of the flask on the screen: a drag on a board, the pull of a
new flask out of the toolbar, the shift and growth of the toolbar icons, the drop animation and a
camera pan. A flask whose liquid is settled is idle: it neither ticks nor draws. The settled
liquid is exact at every zoom: a level surface with a small meniscus and an edge of one pixel.
The look is modest in detail, because the flask stands next to the hand-crafted toys of the
toolbar and is not drawn in the beta style (see `docs/parrots/Beta Brand.md`).

## The flask picture

`src/krita.py` exports two layers of `Flask.kra` into `build/generated/krita_flask.hpp`: the paint
layer `bg`, a photograph of the empty glass with its open lip, its walls, its reflections and a
faint haze inside, as `krita::flask::bg`; and the shape layer `inside`, the cavity of the glass as
a closed path of cubic curves, as `krita::flask::Inside()`. Both are in the metric coordinates of
the Krita canvas, which follow the resolution stored in the file. `KritaToLocal` scales them so
that the picture is `kFlaskHeight` tall, so the size of the toy on the board does not depend on
the resolution of the artwork.

`Shape` is the silhouette of the glass. `Silhouette` reads the alpha of `bg` once per process,
takes the first and the last pixel of every row whose alpha reaches `kSilhouetteAlpha`,
simplifies the outline to `kSilhouetteTolerance` and rounds its corners with
`kSilhouetteRoundingPasses` passes of corner cutting. The threshold contour of the soft edges of
the photograph has small dents; the simplification and the rounding remove them, so the edge of
the liquid that follows the silhouette (see below) has no corners. Pointer presses on the
transparent corners of the picture miss the flask, and the highlight of the pointer follows the
glass. `CoarseBounds` and `DrawBounds` are the rectangle of the picture, so the lip is never
clipped.

## The walls

The liquid lives inside the `inside` path, limited to the silhouette inset by `kMinGlassWall`.
The limit keeps a visible wall of glass outside the liquid wherever the path of the artwork
reaches the outer edge of the glass, which it does on the left of the belly.

`WallSdf` bakes the signed distance to this region once per process into a grid of
`kWallSdfTexel` that covers the picture: the `inside` path is sampled with `SkPathMeasure`
and simplified to `kInsideTolerance`, and every texel takes the smaller of the distance to that
polygon and the distance to the silhouette minus `kMinGlassWall`. The grid stores millimetres
as 16-bit floats, which keep a resolution of a fraction of a micrometre near the wall, where
the precision matters. The same grid serves the simulation and the shader, so the particles and
the drawn edge of the liquid agree. `DistanceToWall` interpolates the grid bilinearly and takes
the inward direction from the gradient of the interpolation, so the cost of a wall test does not
grow with the number of points of the paths. Outside the grid the interpolation of the border
cells continues linearly.

The shader samples the grid as the image `iWallSdf` through a raw image shader whose local
matrix maps texels to the coordinates of the toy. It reads the distance to the wall for the
shading near the glass and for the edge of the liquid, and it reads the horizontal distance
from the wall at the height of the level for the meniscus: the distance at that point divided
by the absolute horizontal slope of the field, which equals the cosine of the angle between the
wall and the vertical.

## Two pictures of the liquid

The liquid has two pictures. The level picture is computed from a formula: the height `level`
plus the meniscus near the wall. It needs no particles, it is exact at every zoom, and it is the
picture that stays on the screen while the toy is idle. The particle picture shows the liquid
while it moves. The particles alone cannot be exact or idle, because the surface of a particle
liquid is never exactly level and never exactly still.

`level_weight` mixes the two pictures: at 1 only the level picture is drawn, at 0 only the
particle picture. It also scales the strength of the streaks, so the streaks fade together with
the particle picture. `BetaShelfToy::Tick` lowers `level_weight` towards 0 while the particles
are not settled, and raises it towards 1 while they are settled and the flask moves at the
velocity that the liquid already follows. Before it rises, `level` is set from `Liquid::Level`,
so the level picture takes over at the height of the particles. The fall is fast, so that a
disturbance shows at once, and the rise is slow, so that the change of picture is not seen.
While `level_weight` is below 1 the particle picture is on the screen, and the toy ticks and
draws in every frame. When it reaches 1, every `sheen` is set to zero, so that old streaks do
not return with the next movement, and the toy becomes idle unless the flask moves.

## How movement reaches the liquid

The renderer writes `local_to_window` before `Tick` and calls `TransformUpdated` when it
changed. `TransformUpdated` only wakes the toy at `timer.last`, so that the woken `Tick` sees the
time of one frame. `Tick` maps the change of the window position of the liquid back into local
units with the inverse of `local_to_window` and divides it by the frame time. The result is the
velocity of the flask in local units, so a flask behaves the same at every zoom relative to its
own size. Window coordinates are used instead of the position on the board because the toolbar
icon never changes its position on a board, and a camera pan moves no location.

While a pointer drags the flask, its board position moves in steps of whole millimetres and the
toy follows it with an easing, but the picture on the screen follows the pointer through the
texture anchor that `LocationWidget::AnchorToPointer` puts on the toy. `Tick` therefore adds the
displacement of every pointer anchor in `texture_anchors` to the window position, and ticks in
every frame while such an anchor exists, because the pointer can move without a change of
`local_to_window`. The anchors are only read.

A change of position faster than `kJumpSpeed` is a jump of the picture (the first placement of
the toolbar icons, a camera jump, a widget that returns to the screen) and is not passed to the
liquid. While the flask moved in a frame, `Tick` requests the next frame, so the `Tick` in which
the flask stops is seen and the stop reaches the liquid. A flask that moves at a constant velocity
ticks in every frame but does not simulate or draw.

The liquid is simulated in the frame of the flask, so the walls do not move, and the acceleration
of the flask acts on every particle with the opposite sign. `Liquid::Simulate` lets
`Liquid::flask_velocity` approach the measured velocity in every fixed step and takes the change
per step as the acceleration, so a change of velocity within one frame does not become an
acceleration that depends on the frame time. The response saturates: a small acceleration is
passed at a fixed fraction and a large one approaches a maximum. A linear response cannot serve
both ends, because movements on the screen range from the shift of a toolbar icon to a shake
that is two orders of magnitude stronger; a gentle movement must show and a shake must keep the
liquid inside the flask. Gravity is scaled down so that the small flask sloshes like a large
vessel.

## Simulation

`Liquid::Simulate` implements double density relaxation in its symmetric form (Clavet, Beaudoin
and Poulin, "Particle-based viscoelastic fluid simulation", 2005), with pairs found in a grid of
cells, the signed distance of `DistanceToWall` and a viscosity impulse for approaching pairs.
The same step also updates `sheen`, the shear of every particle, which the shader draws as
streaks. It runs whole steps of `kStepTime` and keeps the remainder in `unsimulated_time`, so the
result does not depend on the frame rate; one `Tick` simulates at most `kMaxTickTime`. `settled`
in the returned `animation::Progress` means that every particle is slower than `kSettledSpeed`.
The cells of the pair grid cover a square of `kFlaskHeight` from the lower left corner of the
`inside` path; a particle outside that square falls into the nearest border cell, which keeps the
pair search complete for any artwork.

`SettledLiquid` fills the inside with a lattice of `kParticles` particles and simulates it for
`kSettleTime`, once per process. Every new toy copies that liquid, so a new flask starts settled.
The particle count sets the level: 384 particles fill the cavity of `Flask.kra` to about 37 % of
the height of the flask, which shows the whole round belly. The top edge of the `inside` path
closes the neck for the simulation, so splashes stay inside without a stopper.

## Drawing

The liquid is drawn into a layer in device space whose paint is `SkImageFilters::RuntimeShader`
with the shader of the liquid. While `level_weight` is below 1 every particle is drawn into the
layer as a soft round sprite, in one `drawAtlas` call, and the red channel of the sprite carries
its `sheen`. The alpha of the layer is then a density field. The shader computes the signed
distance to the surface from the field and its gradient, measured in pixels, so the edge of the
moving liquid is one pixel wide at every zoom instead of a blur that scales with the sprites. The
edge of the liquid at the glass comes from the distance of `iWallSdf` in the same way, so the
layer needs no clip path. The layer has 16-bit float channels because the shader takes
differences of the field between neighbouring pixels and divides the red channel by the alpha,
and 8-bit channels would quantize both into visible steps. The colors depend only on the position
in the flask and on the layer; the shader has no time uniform, so the picture is still when the
particles are.

`bg` is drawn over the liquid, so the reflections and the edges of the glass lie in front of it.
The haze inside `bg` lifts the dark tones of the liquid and lowers its saturation, so the colors
of the shader are deeper and more saturated than the liquid that is seen: a pale side towards the
light at the upper left, a bright core below the surface, a deep side at the lower right, a
darkening towards the bottom and along the glass, and warm light along the right wall.

The grid, the silhouette, the sprite image, the compiled shader and the scaled paths are built
once. Every draw composites with source-over, because cached images drawn with other blend modes
rendered wrong at small sizes on a Windows GPU (the same rule as the Process globe in
src/library_process.cpp).

## Decisions

The flask is open, as in the artwork; the top edge of the `inside` path takes the place of a
stopper in the simulation. The flask carries no lettering, because the requirement of modest
detail excludes labels and marks.

## Cost

Measured in a standalone program built with the compiler flags of the fast variant on an AMD
Ryzen 9 9900X: tracing the silhouette (including the decoding of `bg`) takes 10 ms and baking the
grid of 122 by 180 texels 10 ms, once per process.
`SettledLiquid` takes 100 ms once per process. While the liquid moves, `Liquid::Simulate` takes
0.5 to 0.6 ms per frame at 60 frames per second; a test of `DistanceToWall` takes 0.06 µs. An
idle flask costs nothing. A toy holds 7.7 kB of particles; the grid holds 44 kB of pixels.

## Known limits

Gravity points down in local coordinates, so a rotated toy would show a level that is not
horizontal on the screen. The grid rounds sharp corners of the walls by about half a texel.
The silhouette follows the pixel rows of `bg` and is accurate to the simplification tolerance;
the rounding also rounds the corners of the lip by a fraction of a millimetre.
Pairs beyond `kMaxPairs` are ignored. Below `1 / kMaxTickTime` frames per second the liquid moves
slower than real time. A movement faster than `kJumpSpeed` is not passed to the liquid.
