# Buffer Adapters

This document describes the adapters in src/library_adapter.hpp. The Primitive Adapter
(src/library_primitive_adapter.hpp) is described in `docs/parrots/Buffer.md`.

## What an adapter is

An adapter shows the bytes of another object as one kind of data. It is an Object with three parts:
an `InterfaceArgument<Buffer>` `buffer`, a link to a Buffer (`docs/parrots/Buffer.md`) that holds no
reference and is locked for every access; a `format` that states how to read the bytes; and
`contents`, a `Container` with the default state. The format is guarded by the mutex of the adapter.
An adapter owns no bytes, so it can show memory of any provider: a File, a Buffer Slice, a MemMeld
or a Cropped MemMeld.

An adapter reads the bytes of its buffer from offset 0 and selects no part of them. Selecting a part
of the bytes is the task of the object that the adapter is connected to: a Buffer Slice
(`library::BufferSlice`) selects offsets in the bytes of a flat buffer, such as the Buffer of a
File, and a Cropped MemMeld (`library::MemMeld::Cropped`) selects addresses of another process. An
adapter therefore has no range of its own, and the bytes of every adapter are selected in the same
two ways. An adapter reads the bytes that `lock` returns as they are, without an `AddressSpace` and
without a test of residency: a provider whose memory can be absent narrows its bytes itself
(`docs/parrots/Buffer.md`).

The adapter objects are in src/library_adapter.hpp, with their formats in src/memory_formats.hpp:

- `PictureAdapter` uses `PictureFormat`, which holds the pixel layout (`Gray8`, `Gray16`, `RGB24`,
  `BGR24`, `RGBX32`, `BGRX32`, `YUV420`), `row_stride`, `width` and `height`, for planar 4:2:0
  frames `chroma_row_stride` and the offsets of the two chroma planes from the first byte.

The adapters are registered with `HideInToolbar` (src/prototypes.cpp). They save their format under
named keys; the buffer is saved as a link. Their argument uses the `Cable` style and stays visible
while it is disconnected, so an adapter whose buffer was deleted keeps a connector that can be
dragged onto another buffer.

## The contents

`contents` holds the object that selects the bytes of an adapter when that object belongs to the
adapter alone, such as a Buffer Slice of a File or a Cropped MemMeld that no board shows. Because
the container has the default state, the object inside it is copied, saved and loaded together with
the adapter (`docs/parrots/Object Ownership.md`):

- `PictureAdapter::OnClone` connects the copy to the buffer of the original. When that buffer lies
  inside `contents`, `Object::Clone` connects the copy again to the copy of the buffer, and the copy
  of a Buffer Slice inside `contents` is connected to the same source as the original slice. When
  the buffer lies outside the adapter, such as a File on a board, the copy stays connected to it.
- The objects inside `contents` are saved under the `"containers"` member of the adapter and
  inserted into `contents` again when the adapter is loaded.

## Fetching in Tick and drawing in Draw

The toy of an adapter copies the bytes that it shows in `Tick` and draws the copy in `Draw`. Bytes
are read in one place with a lock on the buffer and fault recovery around the reads, and `Draw`
touches no memory of the provider. A provider such as the Assembler is locked only for the duration
of a fetch, and the drawing never waits for it.

## The render functions

### What each function shows

- `RenderPicture` averages the source pixels under each output pixel. Above two source pixels per
  output pixel on an axis it takes two evenly spaced taps on that axis; below, it weights every
  covered source pixel by its exact coverage. A planar frame takes one chroma sample per plane per
  output pixel and is converted with integer arithmetic. A chroma plane with a negative offset lies
  before the first byte and is absent, and a pixel without both chroma samples is absent. `Gray16`
  shows the high byte. Columns that lie beyond a row stride smaller than the row are paper.

### Palette and absent memory

The colours come from one palette of light paper tones (`kPaperColor` and the other constants at the
top of src/library_adapter.cpp). Each visual channel has one meaning: the paper means that a pixel
shows no memory (gaps, the space beside content). A pixel that shows memory shows only that memory:
there are no labels and no lines over data.

Bytes past the end of the span are drawn as absent: gray with a dot of paper at every fourth pixel
in both directions (`AbsentPixel`), so absent memory is distinguished from zero bytes and from
paper.

### Bounds on the reads

A function takes the bytes as one `Span<const char>` and reads them in place. The bytes that it
reads are bounded by its output, not by the number of bytes of the buffer, because a fetch runs on
the render thread and a buffer can hold gigabytes. A function reads a whole row at once when the row
lies inside the span, and otherwise tests each pixel against the end of the span.

## The toys

Each adapter has a toy class in src/library_adapter.cpp. The parts that they share are file-level
functions and the plain structs `AdapterFetch` (the state of fetching) and `AdapterPixels` (the
pixel storage). The toys with pixels fetch through one function, `RenderPixels`, which they call
with the buffer, the size of the preview and the one `Render...` call that differs, so each `Tick`
reads: copy the parameters of the adapter, choose the size, fetch.

### The size of the preview

`ScreenPreviewSize` takes the size of the rectangle in window pixels from `local_to_window` and
notes the time at which that size, in whole pixels, last changed. `PreviewSize` turns it into the
size of the preview, the picture that a fetch renders, with the longer side between 16 and 512 and
the shorter side derived from the aspect:

- While the size changes, the longer side is rounded up to a power of two. An adapter that grows or
  is zoomed therefore fetches again only when its size passes a power of two, and the pixel storage
  of the previous size can be reused.
- When the size has not changed for 200 ms (`kSizeSettledAfter`), both sides are rounded down to
  whole pixels, and the image is drawn pixel for pixel. A fetch larger than the adapter on the
  screen would be drawn smaller, and nearest sampling would then drop rows and columns of the image
  (half of them for an adapter of 129 pixels fetched at 256); an image that is not larger than the
  adapter loses none.

The toy knows that its size changed because `TransformUpdated` wakes it at every change of its
transform. While the size is not settled, `Tick` asks for one more tick at the time when it will be,
so no polling is added. A change of the size costs one fetch at the power of two and one exact
fetch 200 ms after the last change, which allocates the pixel storage of the new size.

### When to fetch

One rule serves every form of notification:

- `OnPoll` reads the target of the argument without a lock and calls `Buffer::PollChanged`; when it
  returns true, the toy notes the change and, while it lies in the window, wakes itself at the later
  of now and its next allowed fetch. A toy outside the window only notes the change, so an adapter
  over a buffer without a monitor is not ticked while it is off the screen. `Tick` loads no monitor
  of the buffer.
- The parameters of an adapter changed when the monitor of the adapter object changed since the last
  fetch (`Toy::observed_monitor`): `Argument::Connect` and every writer of the format bump it. An
  adapter whose link moves to another buffer therefore fetches again even when the monitor of the
  new buffer has the value that the toy saw before, and the toys keep no copies of the parameters
  for comparison.
- `Tick` fetches when the rectangle intersects the window and either the parameters or the fetch
  size changed, the toy came back into the window, or a change was noted and the allowed time has
  come. A toy tests the window itself (`CoverBoundsInWindowPx`), because the renderer ticks a woken
  widget before it tests its visibility. `TransformUpdated` wakes the toy, so a moved, zoomed or
  reparented toy tests its size and the window again.
- After a fetch that changed the picture, the wait is one frame; after a fetch without a change it
  doubles, up to 1 s. So an adapter over a File fetches once per change of the File, and an adapter
  over a buffer without a monitor (a MemMeld, a Cropped MemMeld or a Buffer Slice) follows changes
  in the next frame and falls back to one fetch per second while nothing changes.
- The next fetch is never sooner than four times the duration of the fetch before it after that
  fetch ended (`kFetchDurationsPerWait`), so one adapter spends at most a fifth of the time of the
  render thread on fetching. Each adapter bounds its own share; there is no budget shared by all
  adapters.

An idle adapter, one that nothing woke and whose border has faded, makes no `Tick` and no `Draw`.

### Reading the buffer

`RenderPixels` takes one `BufferGuard` for the fetch (`docs/parrots/Buffer.md`) and passes
`guard.bytes` to the render function, so an offset of a format is a position in those bytes. The
call runs inside `ERROR_RECOVERY_TRY` (`docs/parrots/Error Recovery.md`), because the memory of
another process can be unmapped or truncated during a read; a fault ends the fetch, and the toy
keeps its last picture. src/library_adapter_test.cpp tests an adapter that reads through a Buffer
Slice inside its `contents` before and after a copy, and the saved format.

### Pixel storage

`AdapterPixels` keeps four `SkData` buffers and the shown `SkImage`. A fetch writes into a buffer
that no image holds, and `RenderPixels` makes a new image only when the pixels differ from the shown
ones, so a fetch that finds equal pixels causes no draw and no upload. After the first fetches no
fetch allocates pixel memory.

### Borders

The border is one screen pixel wide inside the rectangle, drawn over the content. It is gray while
the buffer that holds the lock is not `writable` or nothing was locked. It is red for a fetch that
found changed pixels without a change of the parameters, fading to transparent within 200 ms
(`kWriteFadeSpeed`, through `animation::LinearApproach`). The red border thus marks a change of the
shown bytes as the adapter sees it.

### A toy without its object and a toy with another holder

An adapter toy does not depend on a Location or a board, so another toy can hold it as a child,
scale it and forward `Poll` to it. A toy whose object is gone does not mark itself dead: `LockOwner`
returns null, the toy fetches nothing and keeps its last picture, so a holder can let it shrink
away. A toy that changes its holder keeps its `AdapterFetch` and its image; `TransformUpdated` wakes
it in its new place.

## Cost

The table gives the time of one call of `RenderPicture` over a span of 256 MiB, measured in the fast
variant on the development virtual machine as the best of seven runs:

| picture | 128 x 128 | 512 x 512 | 1024 x 1024 |
|---|---|---|---|
| YUV 4:2:0 1920 x 1080 | 0.09 ms | 1.35 ms | 5.9 ms |
| Gray8 4096 x 2304 | 0.06 ms | 0.81 ms | 3.2 ms |
| BGRX 4096 x 2304 | 0.09 ms | 1.33 ms | 5.5 ms |

The toys fetch at most 512 pixels on a side.

## Known limits

- Every changed picture is a new `SkImage` with a new `uniqueID`, which the image provider of the
  renderer uploads and keeps; its cache evicts only above 1 GiB (`AutomatImageProvider::TickCache`
  in src/textures.cpp). Adapters that change in every frame therefore raise the memory of the
  process by hundreds of megabytes until that limit, as the surfaces of Wayland clients do.
- The gray border does not show memory that a target process cannot write, because an adapter does
  not use the `AddressSpace`. The red border also appears when pages become resident or absent,
  because it compares pixels.
- The bytes of a MemMeld, and of a Cropped MemMeld whose selection is not one resident run from its
  start, are the whole local view of the MemMeld. An adapter over such a buffer shows the start of
  the local view instead of the selection, and it reads pages that are not resident
  (`docs/parrots/Buffer.md`).
- A toy whose object is gone is woken at every poll, because `Toy::Poll` wakes a toy whose owner
  expired, so a polled toy without its object is ticked in every frame although it fetches nothing.
