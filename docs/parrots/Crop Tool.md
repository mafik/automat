# Crop Tool

The Crop Tool shows a part of another object's toy. A cropped object (`library::File::Cropped`,
`library::MemMeld::Cropped`) is an object of its own on the board; its argument `scissors` (the Crop
Scissors, an argument of the kind `Scissors`) connects it to the object that it crops through the
interface `Croppable`, and the gizmos `CropBox` and `CropHandle` select the part (src/crop_tool.hpp,
src/crop_tool.cpp, src/library_file.cpp, src/library_mem_meld.cpp). A cropped object is Croppable
too, so cropped objects can form a chain.

## The tool for the user

The menus of a File and of a MemMeld, and the menu of a cropped object, offer `Crop` on the west,
shown as closed scissors in a random hue. Choosing it drags out a new cropped object of that hue
whose scissors are already connected to the object of the menu, with the whole toy selected. The
cropped toy starts at the icon and follows the pointer, and the scissors fly from the icon onto the
object of the menu, where they turn, open and split while the Crop Box unfolds. The hue of the
cropped object colors its scissors, its fabric and its gizmos as one tool. Grabbed scissors leave
their home on the cropped toy,
connect over a Croppable toy (on a spear: over its shaft), open and split, and a Crop Box with
handles unfolds around the touch point. Scissors dragged off the toy return home while the box
folds where it was. A drag of the scissors on one board moves the box of the same cropped object on
another board.

## VM world and UI world

The crop is divided into a VM world, which works on objects without widgets, and a UI world, which
needs toys. The VM world is the interface `Croppable` and the argument kind `Scissors`. The UI
world is the toy of the scissors argument, a subclass of `CropScissors` for each kind of cropped
object. The crop parameters (`File::Cropped::rect`, `MemMeld::Cropped::range`) are the only state
of a crop. A window sees a gesture made in another window only as a change of that state, so the
toys derive what they show from the parameters and their own widgets. The parameters are written by
pointer actions and by `DeserializeKey` under the mutex of the cropped object, followed by
`WakeToys()`, and never by a `Tick`, because a `Tick` that bumps the monitor wakes itself again and
the tool would never become idle.

## Croppable and Scissors

`Croppable::Table` has one entry of its own, `make_cropped`, filled from `MakeCropped` of the
implementer. It returns a new cropped object whose scissors are connected to this Croppable. An
implementer with `MakeCropped` also gets a `make_icon` and an `activate`. `make_icon` returns a
`ScissorsIcon`, a toy of the Croppable that draws closed scissors in a random hue at their home pose
with the drawing of the scissors toy (`DrawScissors`). The bubble menu passes an icon that is a toy
to `activate` (`MenuWidget::Activate`, src/menu.cpp), so `activate` receives the icon. It makes a
cropped object and writes the hue of the icon into the state of its scissors, then makes the cropped
toy and the scissors toy under the icon, so both start at the pose and in the hue of the icon.
`DragNew` (src/object_source.hpp) gives the cropped object to the board under the pointer. When that
board also owns the Croppable, which is the condition under which `BoardWidget::Tick` shows the
connection, `activate` moves the scissors toy into the scope of that board (`ToyScope::Insert`),
where `BoardWidget::Tick` finds it as the toy of the connection. Otherwise the scissors toy is
destroyed, and a board that shows the connection later makes a new one. An `activate` that receives
another toy makes the cropped object with a random hue and its toy under that toy, and leaves the
scissors toy to the board.

`Scissors` is a sub-kind of `InterfaceArgument<Croppable>` (`Interface::kScissors`). Its table sets
the entries that every scissors argument shares: the cursor `Grab` and an `activate` that starts
`DragScissorsAction` on the scissors toy (`Scissors::Table::DefaultActivate`). Its state
(`Scissors::State`) holds the target and the hue of the tool, so `CropScissors` and `CroppedToy`
read the hue of every kind of cropped object through the argument. A cropped object declares its
`scissors` with `OnCanConnect` and `OnMakeToy` only.

## The methods of CropScissors

`CropScissors` has four virtual methods that work on the toy under the scissors and on the cropped
object of the scissors. `FileCropScissors` (src/library_file.cpp) works with a `FileToy`, and
`MemMeldCropScissors` (src/library_mem_meld.cpp) with a `MemMeldToy`; the `OnMakeToy` of the
`scissors` of each cropped object returns the subclass of its kind.

- `OpenCrop` (from `DragScissorsAction`, right after `Connect`) gets the cropped object, the toy of
  the target under the scissors (`croppable_toy`) and the pointer in its coordinates, and writes
  the first target value.
- `MoveCrop` (from `DragScissorsAction`, while connected) gets the changed touch point, the center
  of the box, in the coordinates of `croppable_toy`. It writes the target value and assigns the
  seen target of the group of the target.
- `UnfoldGroup` (from `CropScissors::Tick`, while the target has a toy under the scissors) reads
  the target value, finds or makes the group of the target and its gizmos, animates the apparent
  value, assigns `CropScissors::box` and writes the fields of the gizmos (`CropBox::size`,
  `CropHandle::origin`, `scale`, `option`). Without a box the group folds.
- `FoldGroup` (from `CropScissors::Tick`, for every other group) gets the group and no Croppable
  and no toy, because the scissors may lie on no toy of that object and the object may be deleted.
  It folds the group, places its gizmos from `Group::extent` and clears the `option` of the
  handles, so the group of a deleted Croppable folds like any other.

## The cropped objects

A cropped object holds its parameters and a `mutex` that guards them. Its `scissors` is a
`Scissors` argument whose `OnCanConnect` accepts only the Croppable of its own kind (a File or a
cropped File; a MemMeld or a cropped MemMeld) and refuses a chain that leads back to the object
itself. The methods of each `CropScissors` subclass read the cropped object's parameters with a
`static_cast` to its own kind, which `OnMakeToy` guarantees, and cast `croppable_toy` to the target
toy kind, which `OnCanConnect` guarantees. The parameters of each cropped object
are relative to what the toy of its target shows, which for a target that is a cropped object is
that object's crop. `FileAtChainEnd` and `MemMeldAtChainEnd` walk from a cropped object along
`scissors` to the File or MemMeld at the end and compose the parameters on the way. A cropped
object in the middle of a chain forwards nothing; disconnected scissors keep the parameters.

`CropScissors::OnPoll` and `CroppedToy::OnPoll` sum the monitors and addresses of the objects
along the chain (`SumOfTargetMonitors`) and wake their toy when the sum changes, because a crop
depends on every object up to the end. The walk follows the first `Scissors` argument of each
object and stops at the first target that has none.

## Target value and apparent value

The target value is the parameters of the cropped object. The apparent value is what the gizmos of
one scissors toy show, kept in a `CropScissors::Group`. `Group::center` and `Group::size` are the
seen target, the target value as the group last saw it, in units that a change of the toy does not
change: fractions of the body of a File toy, or of the visible shaft of a spear. `Group::extent`,
the size of that whole in box coordinates, is written by `UnfoldGroup` for `FoldGroup`, which has no
toy to measure. The drawn value is the seen target plus the remainders `center_deflection` and
`size_deflection`, the height multiplied by `unfolding` (`DrawnSize`). `Group::Unfold` lets the
remainders take up a change of the seen target (`SmoothTargetUpdate`), so a dragged toy, a dragged
globe or a changed outer crop moves the box without delay, and only a change of the parameters is
animated. `MoveCrop` and the handle drags assign the seen target of their own group right after they
write the target value, so the dragged scissors follow the pointer, while every other scissors toy
of the cropped object is woken by the monitor and animates.

## Groups of gizmos

`CropScissors::groups` holds one group per Croppable (`Group::croppable`). Only `UnfoldGroup` makes
a group (`FindOrMakeGroup`), because the apparent value starts with the gizmos; `MoveCrop` and the
handle drags use `FindGroup`. A new group starts folded, except in the first `Tick` of a scissors
toy that has no base yet (`StartsSettled`), so a loaded connection shows no unfolding, while the box
of scissors made by the Crop option unfolds. The group of the target is the current one
when its `UnfoldGroup` assigned a box. Every other group gets `FoldGroup`, also when its Croppable
is deleted, and groups without gizmos are erased. Scissors swung across several toys fold several
boxes while the new one unfolds, and scissors that return to a box that is still folding unfold it
from where it is drawn.

The scissors write `box->ToScissors()` (the box without the remainders of the pose of the
scissors) into the `local_to_parent` of the gizmos of the current group and leave the other gizmos
where they are, so a box unfolds at its place on the toy while the scissors travel to it and folds
where it was while they travel away. `OnReparent` fixes every gizmo, and `CropScissors::DrawBounds`
include every gizmo, because the renderer does not visit the children of a widget whose bounds lie
outside the window. `CropHandle::outline` is made once, relative to `origin`, and scaled by the
unfolding factor; `CropHandle::FindOption` returns its option, bound to the cropped object, only
while it is set, so a folding handle cannot be pressed. `CropBox` has an empty shape. The gizmos of
the current group have no texture anchors, so a texture that is not fresh takes the anchors of the
scissors and follows the pointer. The gizmos of other groups have one plain anchor at their origin,
because the renderer gives a detached child without anchors those of its parent (`PackFrame`,
src/renderer.cpp), and a folding box must stay where it is while the held scissors move on.

## The drag

The toy of the target under the scissors (`TargetToy`) is the toy of the target in the `ToyScope`
of the scissors, or, for a cropped target, the inner toy of its `CroppedToy`; its owner must be the
target. A point lies on the Croppable when the stored `shape` of the widget that this toy returns
from `FindWidget` with the table of the Croppable contains it. The default `FindWidget` returns the
toy itself; `MemMeldToy` returns its shaft, on which the crop is selected. A Croppable thus offers
its area through the shape of one widget.

`DragScissorsAction` keeps an offset from the pointer to the center of the box, taken at a press on
scissors with a box, so the box does not jump; the touch point is the pointer plus the offset. It
does not read `Pointer::hover`, which includes the scissors and their gizmos. Connected scissors
stay connected while the pointer or the touch point lies on the Croppable, because a press on a
half of the scissors can lie outside the shape (always on the narrow band of a spear). Otherwise
they disconnect, the offset becomes zero, `base_source` is cleared so that the next `Tick` takes a
new box as a new source, and the search runs in the same call: the locations of the board of the
scissors, top first, under `engine.mutex`, as in `BoardWidget::ConnectAtPoint`; the first object
that `CanConnect` accepts and on which the pointer lies is connected, and `OpenCrop` writes its
first crop. Scissors that no board holds find no target. A release keeps the connection.

## The cropped toy

`CroppedToy` is the toy of every cropped object. It holds the inner toy, a `FileToy` or a
`MemMeldToy` owned by the cropped object, and draws the fabric and its stitches around the shape of
the inner toy, in the hue of the scissors of the object. `CroppedFileToy` and `CroppedMemMeldToy`
(in the library files) make the inner toy and override `UpdateInner`, which composes the crop of the
chain into the inner toy (`FileToy::Pull`, `MemMeldToy::UpdateCrop`); `CroppedToy::Tick` calls it
before it measures the inner toy, so the fabric follows a changed crop in the same frame. A
`MemMeldToy` of a cropped object makes its own shaft for the MemMeld at the end of the chain and
makes it again when that MemMeld changes; no board holds that shaft. The inner toy lies 0.3 mm above
the fabric, its pointer events go to the `CroppedToy`, and the menu of the `CroppedToy` offers
`Crop` for a chain.

## The scissors toy

The scissors are the toy of the `scissors` argument of a cropped object, a `FileCropScissors` or a
`MemMeldCropScissors` made by `OnMakeToy`, and held by the scope of the board like a cable
(`docs/parrots/Boards.md`). Their home lies on the cropped toy, and they read their hue from the
state of their argument, as the `CroppedToy` does. The pose (pivot, turn, scale), the distance
between the halves and the elevation are each a base plus a remainder, as in `SyncBelt`
(src/sync.cpp). The base of the pose is the box, else the pointer with a horizontal turn, else the
home; when the widget that gives it (`base_source`) changes, the remainders take up the difference.
A scissors toy that a board makes has no `base_source` before its first `Tick`, which places it at
its base with the blades open over a box and closed elsewhere. A scissors toy made by the Crop
option starts at the home pose on the new cropped toy, which is the pose of the icon, and its
`base_source` is the cropped toy, so its first `Tick` lets the remainders take up the difference to
the box. The base of the distance between the halves is the drawn height of the box; each half is
clipped to its half of the picture, so a box of any height shows each half outside it. The base of
the elevation lies 1 mm above the toy under the scissors, or 5 mm while a pointer holds them,
because the renderer measures a shadow from the elevations of the widgets in one texture
(`RenderHeightMap` in src/renderer.cpp). The scissors and the gizmos have `local_to_parent_weight`
0, and the scissors have a texture anchor at the drawn pivot only while a pointer holds them or
drags the toy that gives their base, computed as `EndpointAnchor` (src/ui_connection_widget.cpp)
computes the end of a connection. A press on the scissors moves the location of the cropped object
to the top of its board (`Board::MoveToTop`). The board orders a connection toy above the higher of
the locations at its ends and above the widget that `FindWidget` returns at its end when that widget
is a child of the board, so the scissors lie above every object and above the shaft that they crop.

## Persistence

A cropped object is saved as an object of its own (the prototypes `Cropped File` and `Cropped
MemMeld`, hidden in the toolbar, src/prototypes.cpp). It writes `"hue"` and its parameters
(`"rect"`, `"range"`), and its scissors are saved as any link (`"Scissors": "File.Crop"`), which the
second pass of a load connects to the Croppable of the target.

## The two Croppables

`library::File::Cropped` stores a rectangle in fractions of what the toy of its target shows, which
is also the seen target; `FileToy::crop` is the composed rectangle. A cropped toy has the aspect
ratio of the crop and no label. Four corner handles (`kDragCropHandle`) keep the opposite corner and
`kMinCropSize`. The `croppable` slot of the `HeapToC` of a File is always present, so a link to it
survives a load. `library::MemMeld::Cropped` stores an address range as offsets from the begin of
the range that its target shows (`CropInside` keeps it inside and never empty);
`MemMeldToy::crop` is the absolute range. The box lies on the shaft between the positions of the
ends of the range (`SpearShaft::sections`), and two `MemMeldToy::CropEndHandle`s keep
`kMinCropLength` (`docs/parrots/Mem Meld.md`). `library::MemMeld::Cropped` also exposes `Buffer`
and `AddressSpace` clipped to the composed range of the chain (`docs/parrots/Buffer.md`);
`library::File::Cropped` does not expose a `Buffer`.

## Look

The colors share one HSV hue (`CropColor`): the hue in the state of the scissors of the cropped
object, saved with the object. The hue is chosen at random (`RandomCropHue`) when the scissors icon
of a menu is made, and `activate` gives it to the scissors of the cropped object that the icon
makes, so the scissors keep their color when they leave the menu. A cropped object made in another
way (a copy, a prototype, an activation without the icon) gets a random hue of its own. The outline
of the Crop Box is a white hairline with dashes of the tool's color, so it is seen on light and dark
content. The light comes from the upper left at every pose: shading that does not depend on it is
cached (`RasterPatch`), and the gradients that depend on it turn with each part; a handle uses the
turn of its own `local_to_parent`. The stitches follow an outline built from the inner toy, not from
`shape`.

## Known limits

- Held scissors are drawn under the toolbar. A copy of a cropped object gets a new hue and no
  connection. A File without an image is cropped by its icon.
- Scissors dragged off their Croppable keep the parameters, but the cropped object shows nothing
  until they connect again, and connecting writes a new crop at the touch point.
- A press between the two halves of connected scissors reaches the toy under them, because the
  shape of the scissors is two outlines around the pivot that move apart with the halves.
- A shaft without visible length folds the box. A loaded MemMeld is not attached until it is
  started, so its crop is a short box at the bottom of its shaft. A new memory layout can make a
  cropped range shorter than `kMinCropLength`.
- A toy dragged fast over a board is bent by the weight of its location, so a part of it far from
  the grabbed point is drawn behind the scissors. Crop modes and an animation of the shape of the
  cropped toy are not implemented.
