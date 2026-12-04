# Buffer Adapters

This document describes the Picture Adapter, the toys that show the bytes of a Buffer as pictures
(the toy of the Picture Adapter and the toy of the Buffer Slice), and the texture upload that both
toys use: `UploadTextures` in src/textures.hpp and src/textures.cpp, and `vk::UploadTexturesDirect`
in src/vk.hpp and src/vk.cpp. The objects and their toys are in src/library_buffer_adapters.hpp and
src/library_buffer_adapters.cpp. The header exports only `library::BufferSlice` and
`library::PictureAdapter`; the toys, the constants, the colours and the helper functions are private
to the .cpp file. The Buffer Slice object and the Primitive Adapter
(src/library_primitive_adapter.hpp) are described in `docs/parrots/Buffer.md`.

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

`PictureAdapter` uses `PictureFormat` (src/memory_formats.hpp), which holds the pixel layout
(`Gray8`, `Gray16`, `RGB24`, `BGR24`, `RGBX32`, `BGRX32`, `YUV420`), `row_stride`, `width` and
`height`, and for planar 4:2:0 frames `chroma_row_stride` and the offsets of the two chroma planes
from the first byte.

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

src/library_buffer_adapters_test.cpp tests an adapter that reads through a Buffer Slice inside its
`contents` before and after a copy, and the saved format.

## Upload in Tick, colours on the GPU in Draw

Both toys read the bytes in `Tick` and upload them unchanged as textures; `Draw` reads no memory of
the provider. A texture holds bytes, not colours: a texel of a Buffer Slice is one byte value, and
the texels of a picture hold the channels of its pixel format. `Draw` binds the textures to a
runtime shader (assets/buffer_slice.sksl, assets/picture_adapter.sksl) that maps every screen pixel
to the texels under it and computes its colour. Because the shader works per screen pixel, the
picture is exact at every zoom without a new upload. A zoom, a move or a change of the holder only
draws the toy again, so `Tick` does not depend on the size of the toy on the screen and the toys do
not override `TransformUpdated`.

A provider such as the Assembler is locked for one tick at most: the checksum and the upload run
inside one `BufferGuard` (`docs/parrots/Buffer.md`), and the drawing never waits for the provider.

### The base toy

`BufferAdapterToy` is the `ObjectToy` that both toys derive from. It implements `OnPoll`, `Tick`,
`CoarseBounds`, `Shape` and `Draw` once, so the cadence of the uploads, the checksum, the call of
the upload, the shape and the borders are the same for every adapter. It holds the checksum of the
last complete upload, the poll interval, the monitor values and the state of the borders. Each toy
holds its own textures (the toy of a Buffer Slice one `texture`, the toy of a Picture Adapter three
`planes`) and its own layout, and implements six virtual functions:

- `SourceLink` returns the link to the Buffer whose monitor tells when the shown bytes change: the
  `buffer` of a Picture Adapter or the `source` of a Buffer Slice.
- `ShownBuffer` returns the Buffer whose bytes the toy reads: the target of `buffer` for a Picture
  Adapter, and the Buffer of the slice itself for a Buffer Slice.
- `PlanTextures` reads the parameters of the object and plans the textures for the number of bytes
  and `vk::graphite_context->maxTextureSize()`. It writes the uploads and their regions into the
  `TexturePlan` of the tick, which lies on the stack of `Tick` and holds fixed arrays for three
  uploads and six regions with their counts, and it stores in the toy as `planned` the layout that
  `Draw` will use. The regions of each upload are a span of the regions of the plan, which is safe
  because the plan is passed by reference and never copied. A layout holds only the values that
  `Draw` reads, so the uploads and the regions are not kept in the toy.
- `ShowPlannedTextures` receives the uploaded textures and makes `planned` the layout that `Draw`
  uses.
- `ContentRect` returns the rectangle of the toy. `CoarseBounds` and `Shape` are this rectangle, and
  a `Tick` whose upload changes it returns `Tock::Shape`.
- `MakeShader` returns the runtime shader that colours the textures for the current size of a screen
  pixel, or null to draw paper.

`Tick` takes one guard, plans, computes the checksum and uploads. The plan becomes the layout only
after an upload that made every texture that has regions, so a tick that faults, finds no change
or makes an incomplete upload keeps the previous textures together with their layout. An upload is
incomplete, for example, when the staging copy faults or when the renderer has no upload recorder.
`Draw` draws paper until the first complete upload and the shader of the toy afterwards, and then
the borders.

When the shown buffer is missing (a Picture Adapter whose buffer was deleted), `Tick` reads nothing,
keeps the last textures and draws the gray border.

### Adding an adapter

src/library_buffer_adapters.cpp starts with the parts that every adapter shares: the saved names,
the limits of an upload, the checksum and `BufferAdapterToy`. A section per adapter follows, with
its saved names, its object, its planner and its toy, in that order. Every constant stands next to
the code that uses it. A new adapter adds such a section: an object with an
`InterfaceArgument<Buffer>`, a format and `contents`, a planner that fills the uploads and their
regions, a toy that implements the six functions, and a runtime shader in assets/.

### When to upload

The rule depends on whether the observed buffer has a monitor:

- A buffer with a monitor (a File): `OnPoll` calls `Buffer::PollChanged` and wakes the toy only when
  the monitor changed. `Tick` reads the bytes only after such a change, after a change of the
  parameters or before the first upload, and returns at once in the ticks of the fading red border.
  After an upload the toy is idle until the monitor changes again. Whether the buffer has a monitor
  is tested again in every tick, because the link can change.
- A buffer without a monitor (a MemMeld, a Cropped MemMeld, a Buffer Slice): `Tick` computes the
  checksum at every tick. When the checksum changed, the toy uploads and ticks again in the next
  frame. When it did not change, or when the upload was incomplete, the wait before the next tick
  doubles, from 20 ms up to 1 s. `OnPoll` wakes the toy only when no tick is scheduled, so it never
  shortens that wait.
- The parameters changed when the monitor of the object of the toy (`Toy::observed_monitor`) changed
  since the last upload: `Argument::Connect`, `SetRange`, `SetHint` and every writer of the format
  bump it. A change of the parameters always uploads. The constructor of the toy starts with the
  current value of that monitor, because a new toy is ticked before it is polled for the first time
  and would otherwise upload twice.
- There is no test of visibility: a toy is ticked whenever the renderer ticks it.

An idle toy, one that nothing woke and whose border has faded, makes no `Tick` and no `Draw`.

### The checksum

`Checksum` hashes exactly the rows that the plan of the tick uploads, together with the number of
bytes, the uploads and their regions. It mixes 8-byte words into four independent 64-bit
lanes (an exclusive or, a multiplication by 0x9e3779b97f4a7c15 and a rotation by 29 bits), so the
lanes do not wait for each other. It runs inside `ERROR_RECOVERY_TRY`
(`docs/parrots/Error Recovery.md`), because the memory of another process can be unmapped or
truncated during a read; a fault ends the tick, and the toy keeps its last textures. The checksum
reads every page that the upload reads after it, so a page that faults is found before the GPU reads
it.

An upload after a change of the checksum without a change of the parameters sets the red border.

### The limits of one texture

A texture holds at most 8 MiB (`kMaxUploadBytes`) and at most
`vk::graphite_context->maxTextureSize()` texels on a side, which is `maxImageDimension2D` of the
device. The plans keep both limits, so a tick reads at most 8 MiB per texture also from a buffer of
gigabytes.

## Texture upload

The upload has two layers. `UploadTextures` (src/textures.hpp) is the function that the toys call;
it chooses the path, holds the lock of the image provider and recovers from faults.
`vk::UploadTexturesDirect` (src/vk.hpp) is the GPU layer: it knows no Object, no image provider and
no fault recovery, and it receives the recorder that wraps its images as a parameter.

### The request

A call uploads several textures from one span of bytes, one `vk::TextureUpload` per texture, so one
call carries every texture of a picture, such as the three planes of a `YUV420` frame. An upload
holds the colour type and the size of its texture, whether the texture has mipmaps, and a span of
its regions. A `vk::TextureUpload::Region` describes one copy: `extent_w` by `extent_h` texels that
start at `byte_offset` and whose rows lie `row_length` texels apart in the bytes, copied to
(`dst_x`, `dst_y`) in the texture. An upload without regions makes no texture. Regions let one call
upload a strided window of a picture or several bands of a Buffer Slice without a copy on the CPU.
The colour types are `kR8_unorm` (`VK_FORMAT_R8_UNORM`), `kR16_unorm` (`VK_FORMAT_R16_UNORM`),
`kRGB_888x` and `kRGBA_8888` (`VK_FORMAT_R8G8B8A8_UNORM`) and `kBGRA_8888`
(`VK_FORMAT_B8G8R8A8_UNORM`). A region must lie inside the bytes and inside its texture, and a
texture side must not exceed `vk::graphite_context->maxTextureSize()`; `vk::UploadTexturesDirect`
asserts this, because the planners guarantee it.

Texels that no region covers are not initialized on either path. The planners leave such texels
only after the last complete pixel of a partial last row, where the shaders draw paper or absent
pixels.

### UploadTextures

`UploadTextures` locks `image_provider->mutex` only for the call of `vk::UploadTexturesDirect` on
`image_provider->upload_recorder`. Skia records the generation of mipmaps on that recorder, so when
an image made by the call has mipmaps, `UploadTextures` sets `has_uploads`, and the renderer
inserts the recording of the upload recorder after the copy. The mutex also serializes
`AutomatImageProvider::findOrCreate` of the recorder threads, so it is not held while the CPU waits
for the GPU. Without an image provider or without its upload
recorder, before the renderer is initialized or after it has shut down, `UploadTextures` makes no
texture, calls `on_copy_done` and returns false.

The caller passes `on_copy_done` when the bytes stay readable after its guard ends: the toys pass a
function that holds a reference to the object of the buffer that holds the lock when the table of
that buffer has no `unlock` (`docs/parrots/Buffer.md`), which is a MemMeld, also behind a Buffer
Slice or a Cropped MemMeld. Without `on_copy_done`, `UploadTextures` calls
`vk::WaitForTextureUploads` after it has released the mutex when `vk::UploadTexturesDirect`
submitted a copy, so the GPU reads the bytes while the caller still holds its guard. A File, the
Assembler and an Instruction have work in `unlock`, and their uploads wait. An upload that only the
staging copy makes reads the bytes on the CPU before `UploadTextures` returns, so it does not wait
for the pending uploads of other toys.

Every texture with regions that the GPU path did not make is copied by the staging copy.
`UploadTextures` returns whether every texture with regions was made.

### The copy on the GPU from imported memory

`vk::UploadTexturesDirect` copies the bytes with the GPU when the device has
`VK_EXT_external_memory_host` and its `minImportedHostPointerAlignment` is at most 4096 bytes. It
returns whether it submitted a command buffer. Before Vulkan is initialized, without a recorder or
without regions, it submits nothing.

- The byte range of each region is widened to that alignment, which keeps it inside the pages that
  hold the bytes. Page ranges that overlap or touch are merged, also across textures, and every
  disjoint page range is imported as a `VkBuffer` of its own (`ImportMemoryRange`). The three planes
  of a contiguous `YUV420` frame therefore import as one buffer, and the unread gaps between the
  three bands of a large Buffer Slice are not imported, so a driver that pins imported pages pins
  only the bands.
  When the offset of a region in its range is not a multiple of the texel size, the function makes
  no texture.
- `CreateAndWrapImage` allocates each device-local image through the memory allocator of Skia
  (`vk::memory_allocator`, VMA), so the images are sub-allocated from the blocks that Skia uses, and
  wraps it into an `SkImage` on the given recorder right away. The release procedure of an image
  destroys the image and frees its allocation; its context holds a reference to the allocator,
  because `vk::Destroy` drops the global reference before the Graphite contexts are destroyed. A
  failed wrap calls the release procedure, so the command buffer copies only into the images that
  were wrapped, and a texture whose image could not be made or wrapped is left to the staging copy.
- With mipmaps, the wrap records the generation of the levels on the recorder. The images are
  therefore made after the command buffer and the fence, so after the first wrap only a failed
  submission abandons the copy. A mipmapped texture is made only when its format supports
  `COLOR_ATTACHMENT` and linear filtering, because Skia generates the levels by drawing.
- One command buffer from `upload_command_pool` holds the work of the whole call: the barrier that
  moves every image to `TRANSFER_DST_OPTIMAL` for the copy stage, one `vkCmdCopyBufferToImage` per
  region, and the barrier that moves every image to `SHADER_READ_ONLY_OPTIMAL`, with the copy stage
  as the source and every graphics stage as the destination. It is submitted on the graphics queue
  with one fence, before the frame that draws the images. A `YUV420` frame is one submission and
  one fence.
- The upload is kept in `pending_uploads` with its buffers, its imported memory, its command
  buffer, its fence, `on_copy_done` and a reference to each of its images. The reference keeps a
  texture that its caller drops before the copy has finished, such as the texture of a toy that is
  destroyed in the same frame, from being destroyed while the copy writes it.

`on_copy_done` is called exactly once, on the render thread: after the fence of the upload has
signalled, or before the function returns when it submitted nothing.

### The release of finished uploads

`vk::ReleaseFinishedTextureUploads` releases the uploads whose fence has signalled and calls their
`on_copy_done`. It runs at the start of `vk::UploadTexturesDirect` and in `RenderFrame` right after
the wait for `render_fence`. `vk::Fence::Wait` only waits for its fence.
`vk::WaitForTextureUploads` waits for every pending upload and releases it.

`RenderFrame` waits for `render_fence` and calls `vk::ReleaseFinishedTextureUploads` before it packs
the frame, and `Fence::Submit` signals that fence with an empty submission that follows every upload
of the frame on the same queue. Fences signal in the order of the submissions, so every upload of
frame N has finished and is released, together with the reference that its `on_copy_done` holds,
before the `Tick` calls of frame N+1. An object whose last reference such a function holds, such as
a deleted MemMeld, is therefore destroyed at the start of the next frame. `vk::Destroy` waits for
the pending uploads and releases them before the allocator and the device.

`vk::WaitForTextureUploads` also waits for the pending uploads of other toys, which were submitted
earlier on the same queue and finish before the upload that the caller waits for.

`UploadTextures`, `vk::UploadTexturesDirect`, `vk::ReleaseFinishedTextureUploads` and
`vk::WaitForTextureUploads` run on the render thread, which also submits the frames, so the graphics
queue, the command pool of the uploads and `pending_uploads` need no lock.

### Staging copy

When the extension is missing, the alignment is larger than 4096 bytes, an offset of a region in
its imported range is not a multiple of the texel size, or the driver refuses a step of the GPU
path, `UploadTextures` copies the regions of every texture with regions that the GPU path did not
make into one tightly packed `SkData` per texture inside `ERROR_RECOVERY_TRY` and uploads it with
`SkImages::TextureFromImage` on the upload recorder. Skia makes a three-byte texture for
`kRGB_888x` and cannot generate its mipmaps on every device, so the staging copy uploads
`kRGB_888x` as `kRGBA_8888` and stores 0xff in the fourth byte, which gives the same texels as the
imported texture.

## The toy of a Buffer Slice

The toy shows the selected bytes in a square with sides of 4 cm without text, and the cable of
`source` starts at its left side. It locks the Buffer of the slice itself, so it shows the bytes
that `lock` returns to every other reader, and it observes the Buffer of the source.

The texture is one `R8_UNORM` texture whose rows are rows of bytes:

- A byte map (`period` 0) has rows whose length is the largest power of two that is not above the
  square root of twice the number of bytes shown, at most the largest texture side. The last row may
  be partial.
- A table (`period` above 0) has rows of as many whole records as make at least 32 bytes, at most as
  many as fit in the largest texture side and in the bytes. A record longer than the largest texture
  side has a row of its own, and the texture shows its first bytes.
- When the rows fit into one texture, one band holds all of them. Otherwise the texture holds three
  bands of whole rows: the start, the middle and the end of the slice, so the last byte stays
  visible. Each band is one region of the upload, and the partial last row is a region of its own.

`MakeShader` passes the layout to assets/buffer_slice.sksl. The shader draws paper after the last
byte of the partial last row and a separator line of one screen pixel at the borders between bands.
In a table, `MakeShader` chooses the number of groups of rows that are shown side by side from the
size of the toy on the screen: the number, up to 64, that makes the smaller side of a byte cell
largest while every byte keeps at least one screen pixel of width. Groups are 3 screen pixels apart
and the records of a row 1 pixel apart, both drawn as paper. When no number of groups gives a byte
one pixel, one group without gaps is drawn. The texture is sampled with nearest filtering, because a
mix of the colours of two bytes would show the colour of a third byte value.

The colour of a byte comes from a palette of 256 colours per kind, a raster image of 256 by 5 pixels
that is made once and uploaded once by the image provider. Each visual channel has one meaning:
paper means that a pixel shows no bytes, the ground of a palette means a zero byte, the hue of the
ink names the kind, and the density of the ink is the value of the byte. `MakeDistinctColors`
changes a colour that an earlier byte value of the palette already has by the smallest step of one
channel, so that every byte value of a palette has its own colour.

- `Data` mixes a brown-gray ink into a light gray ground, with a blue-gray ink for printable ASCII.
- `Code` mixes a gray-blue ink into a light blue-gray ground, and a stronger blue into a light blue
  ground for the bytes of the most common x86-64 opcodes and prefixes (`kCommonOpcodes`).
- `Compressed` is a ramp from a light sand ground to a brown ink.
- `Pointers` is a ramp from the ground of `Data` to a teal ink.
- A table of `Data` uses a ramp from a light green ground to a dark gray ink, so a table is
  distinguished from a byte map; a table of another kind uses the palette of that kind.

## The toy of a Picture Adapter

The toy keeps the aspect of the picture, clamped to 8:1, with the longer side 4 cm. It uploads a
window of the picture from its top left corner: the columns that lie inside the row stride and
inside the largest texture side, and the rows that lie inside the bytes, inside the largest texture
side and inside 8 MiB. The rows of the bytes are uploaded with their stride as the row length of the
region, so a picture needs no copy on the CPU.

The last row of a plane may be partial: when the bytes end inside a row, the complete pixels of that
row are uploaded as a second region of the plane, as the partial last row of a Buffer Slice is.
This also holds for the first row, when the bytes are fewer than one row. `AddPlane` plans the
rows and the regions of one plane, and every plane has a window of three numbers for the shader:
its columns, its rows and the columns of its last row. The chroma planes of a `YUV420` frame use the
same rule with `chroma_row_stride`. The texture per format:

| format | texture | texels per pixel | row length | mipmaps |
|---|---|---|---|---|
| `Gray8` | `R8_UNORM` | 1 | `row_stride` | yes |
| `Gray16`, even stride | `R16_UNORM` | 1 | `row_stride / 2` | no |
| `Gray16`, odd stride | `R8_UNORM` | 2, the high byte is shown | `row_stride` | no |
| `RGB24`, `BGR24` | `R8_UNORM` | 3 | `row_stride` | no |
| `RGBX32`, `BGRX32`, stride a multiple of 4 | `R8G8B8A8_UNORM`, `B8G8R8A8_UNORM` | 1 | `row_stride / 4` | yes |
| `RGBX32`, `BGRX32`, other stride | `R8_UNORM` | 4 | `row_stride` | no |
| `YUV420` | three `R8_UNORM` planes | 1 | `row_stride`, `chroma_row_stride` | no |

A `YUV420` frame uploads its Y, U and V planes as three textures in one call, and the shader
converts them to RGB with the BT.601 limited-range coefficients. A chroma plane whose offset is
negative or lies past the bytes is not uploaded. A plane without a texture, such as the U and V
planes of a picture of another format, is bound to `SkShaders::Color(SK_ColorBLACK)`.

A format whose width or height is 0 is drawn as paper without the shader.
assets/picture_adapter.sksl draws paper for the columns past the window: the columns beyond the row
stride show no memory, and the columns beyond the largest texture side are not uploaded. It draws
the rows past the window, the pixels of a partial last row past its last complete pixel and the
pixels without both chroma samples as absent: gray with a dot of paper at every fourth screen pixel
in both directions, so absent memory is distinguished from zero bytes and from paper. A texture with
one texel per pixel is sampled with nearest filtering when one picture pixel covers at least one
screen pixel, and with linear filtering, with mipmaps when the texture has them, when the picture is
zoomed out. A texture with several texels per pixel is always read with nearest filtering, because
the shader reads the channels of a pixel from separate texels.

## Borders

The border is one screen pixel wide inside the rectangle, drawn over the content. It is gray while
the buffer that holds the lock is not `writable` or nothing was locked. It is red after an upload
that followed a change of the checksum without a change of the parameters, fading to transparent
within 200 ms (`kWriteFadeSpeed`, through `animation::LinearApproach`). The red border thus marks a
change of the uploaded bytes.

## A toy without its object and a toy with another holder

A toy does not depend on a Location or a board, so another toy can hold it as a child, scale it and
forward `Poll` to it. A toy whose object is gone does not mark itself dead: `LockOwner` returns
null, the toy reads nothing and keeps its last textures, so a holder can let it shrink away. A toy
that changes its holder keeps its textures and its layout, and its next `Draw` adapts the drawing to
the new size on the screen.

## Cost

Measured in the fast variant on the development virtual machine, with llvmpipe as the Vulkan driver,
for the three bands of a Buffer Slice of a File of 64 MiB (one texture of 8 MiB with a partial last
row), as the 10th to the 90th percentile of more than 3000 uploads by a test build that uploads in
every frame: the checksum takes 0.35 to 0.40 ms; `UploadTextures` takes 1.3 to 1.8 ms when it waits
for the fence, as it does for a File, and 0.07 to 0.33 ms when the upload stays pending, as it does
for a buffer without `unlock` (measured with the same File on that path). A toy over a buffer
without a monitor that does not change computes one checksum per second after the wait has grown.

## Known limits

- The GPU reads imported memory without fault recovery. When the target of a MemMeld unmaps memory
  between the checksum and the copy, a software driver such as llvmpipe faults in its own thread.
- Rows that 8 MiB or the largest texture side leave out of a picture are drawn as absent, like rows
  past the end of the bytes, and columns that the largest texture side leaves out are drawn as
  paper, like columns beyond the row stride.
- The red border appears only when the uploaded bytes change, so a write to bytes outside the bands
  of a Buffer Slice or outside the window of a picture draws no red border.
- The texels after the last complete pixel of a partial last row are not initialized. The Buffer
  Slice samples its texture with nearest filtering and never shows them, but the linear filtering
  and the mipmaps of a zoomed-out picture can mix their values into the neighbouring pixels.
- The gray border does not show memory that a target process cannot write, because an adapter does
  not use the `AddressSpace`.
- The bytes of a MemMeld, and of a Cropped MemMeld whose selection is not one resident run from its
  start, are the whole local view of the MemMeld. An adapter over such a buffer shows the start of
  the local view instead of the selection, and it reads pages that are not resident
  (`docs/parrots/Buffer.md`).
- A toy whose object is gone is woken at every poll, because `Toy::Poll` wakes a toy whose owner
  expired, so a polled toy without its object is ticked in every frame although it reads nothing.
- A toy over a buffer with a monitor does not repeat an incomplete upload before the monitor of the
  buffer or the parameters change, so it keeps its previous textures until then.
