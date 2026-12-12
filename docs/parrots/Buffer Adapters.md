# Buffer Adapters

This document describes the Picture Adapter, the Samples Adapter and the Text Adapter, the toys that
show the bytes of a Buffer as pictures, plots and text (the toys of the three adapters and the toy
of the Buffer Slice), and the texture upload that the toys use: `UploadTextures` in src/textures.hpp
and src/textures.cpp, and `vk::UploadTexturesDirect` in src/vk.hpp and src/vk.cpp. The objects and
their toys are in src/library_buffer_adapters.hpp and src/library_buffer_adapters.cpp. The header
exports only `library::BufferSlice`, `library::PictureAdapter`, `library::SamplesAdapter` and
`library::TextAdapter`; the toys, the constants, the colours and the helper functions are private to
the .cpp file. The Buffer Slice object and the Primitive Adapter (src/library_primitive_adapter.hpp)
are described in `docs/parrots/Buffer.md`.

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
File, or addresses of another process in a Buffer with an `AddressSpace`, such as a MemMeld, and a
Cropped MemMeld (`library::MemMeld::Cropped`) selects addresses of another process. An adapter
therefore has no range of its own, and the bytes of every adapter are selected in the same two
ways. The Memory Scanner (`docs/parrots/Memory Scanner.md`) makes Picture Adapters, Samples
Adapters and Text Adapters with a Buffer Slice in their `contents` for the pictures, the series of
samples and the text that it finds, and Buffer Slices alone for the other parts: bytes with a
`BufferHint::Kind`, and tables of records with the size of one record as `BufferHint::period`. An
adapter reads the bytes that `lock` returns as they are, without an `AddressSpace` and without a
test of residency: a provider whose memory can be absent narrows its bytes itself
(`docs/parrots/Buffer.md`).

`PictureAdapter` uses `PictureFormat` (src/memory_formats.hpp), which holds the pixel layout
(`Gray8`, `Gray16`, `RGB24`, `BGR24`, `RGBX32`, `BGRX32`, `YUV420`), `row_stride`, `width` and
`height`, and for planar 4:2:0 frames `chroma_row_stride` and the offsets of the two chroma planes
from the first byte.

`SamplesAdapter` uses `SamplesFormat` (src/memory_formats.hpp), which holds the `kind` of a
sample (`Int16`, `Int32`, `Int64`, `Float32`, `Float64`, all little-endian) and the number of
interleaved `channels`, from 0 to 255. A frame is one sample of every channel, and
`SampleSize(kind) * channels` bytes long. The format is saved as `"kind"` with one of the
names `"int16"`, `"int32"`, `"int64"`, `"float32"` and `"float64"`, and as `"channels"`. An unknown
name, or a number of channels above 255, is reported on the adapter with `ReportError` and leaves
the format unchanged.

`TextAdapter` uses `TextFormat` (src/memory_formats.hpp), which holds the `encoding` of the text:
`UTF8`, `Latin1`, `UTF16LE` or `UTF16BE`. The format is saved as `"encoding"` with one of the names
`"utf8"`, `"latin1"`, `"utf16le"` and `"utf16be"`. An unknown name is reported on the adapter with
`ReportError` and leaves the format unchanged.

The adapters are registered with `HideInToolbar` (src/prototypes.cpp). They save their format under
named keys; the buffer is saved as a link. Their argument uses the `Cable` style and stays visible
while it is disconnected, so an adapter whose buffer was deleted keeps a connector that can be
dragged onto another buffer.

## The contents

`contents` holds the object that selects the bytes of an adapter when that object belongs to the
adapter alone, such as a Buffer Slice of a File or a Cropped MemMeld that no board shows. Because
the container has the default state, the object inside it is copied, saved and loaded together with
the adapter (`docs/parrots/Object Ownership.md`):

- `OnClone` of an adapter connects the copy to the buffer of the original. When that buffer lies
  inside `contents`, `Object::Clone` connects the copy again to the copy of the buffer, and the copy
  of a Buffer Slice inside `contents` is connected to the same source as the original slice. When
  the buffer lies outside the adapter, such as a File on a board, the copy stays connected to it.
- The objects inside `contents` are saved under the `"containers"` member of the adapter and
  inserted into `contents` again when the adapter is loaded.

## Upload in Tick, colours on the GPU in Draw

The toys of the Buffer Slice, the Picture Adapter and the Samples Adapter read the bytes in `Tick`
and upload them unchanged as textures; `Draw` reads no memory of the provider. The toy of a Text
Adapter decodes the bytes into lines of text in `Tick` instead and draws the lines in `Draw` (see
the section on the toy of a Text Adapter), so its `Draw` reads no memory of the provider either. A
texture holds bytes, not colours: a texel of a Buffer Slice is one byte value, the texels of a
picture hold the channels of its pixel format, and a texel of a plot holds two or four bytes of a
sample. `Draw` binds the textures to a runtime shader (assets/buffer_slice.sksl,
assets/picture_adapter.sksl, assets/samples_adapter.sksl) that maps every screen pixel to the texels
under it and computes its colour. Because the shader works per screen pixel, the picture is exact at
every zoom without a new upload. A zoom, a move or a change of the holder only draws the toy again,
so `Tick` does not depend on the size of the toy on the screen and the toys do not override
`TransformUpdated`.

`Tick` holds the lock of a provider only while it takes the bytes: inside one `BufferGuard`
(`docs/parrots/Buffer.md`) it takes the span of the bytes and a reference to the object of the
buffer that holds the lock, and it ends the guard at once. `unlock` only notifies the provider of a
modification, and an upload modifies nothing, so the plan, the checksum, `ScanChannelScales`, the
upload and `DecodeText` read the bytes after the guard has ended. A provider such as the Assembler
is therefore paused only while the bytes are taken, and the drawing never waits for the provider.

### The upload state of a toy

Every toy of this file derives directly from `ObjectToy` and holds a `BufferUpload` as its member
`upload`. `BufferUpload` is a struct without virtual functions and without a base class. It holds
the checksum of the last complete upload, the poll interval, the monitor values and the state of the
borders, and its functions implement the cadence of the uploads, the checksum, the call of the
upload and the borders once, so they are the same for every adapter. Each toy implements `OnPoll`,
`Tick`, `CoarseBounds`, `Shape` and `Draw` itself. It locks its object with the type of the object
(`LockOwner<BufferSlice>`, `LockOwner<PictureAdapter>`, `LockOwner<SamplesAdapter>` or
`LockOwner<TextAdapter>`), so it needs no cast, and it passes the parts that differ between the
adapters to the functions of `upload` as arguments:

- `Poll` receives the toy and the link to the Buffer whose monitor tells when the shown bytes
  change: the `buffer` of an adapter or the `source` of a Buffer Slice. `OnPoll` calls it.
- `TickFade` fades the red border. `Tick` calls it first, also when the object of the toy is gone.
- `Acquire` receives the same link, the Buffer whose bytes the toy reads and
  `Toy::observed_monitor`. The Buffer is the target of `buffer` for an adapter, and the Buffer of
  the slice itself for a Buffer Slice. `Acquire` decides whether the tick reads the bytes, takes the
  bytes inside a guard that it ends at once, and returns a `Snapshot` with the span of the bytes, a
  reference to the object of the buffer that holds the lock, and the values that the upload needs.
  The snapshot is not ready when the buffer has a monitor and nothing changed, or when the shown
  buffer is missing, and a tick with such a snapshot ends at once. A snapshot of a buffer without
  bytes is ready, so the textures of a buffer that became empty are replaced.
- The planner of the toy (`PlanSlice`, `PlanPicture` or `PlanSamples`) receives the parameters of
  the object, the span of the bytes and `MaxTextureSize()`, which is
  `vk::graphite_context->maxTextureSize()`. It uses only the address and the size of the span and
  does not read the bytes, because it runs outside fault recovery. It writes the uploads and their
  regions into the `TexturePlan` of the tick, which lies on the stack of `Tick` and holds
  `upload_bytes` and fixed arrays for three uploads and six regions with their counts, and it
  returns the layout that `Draw` will use. The offsets of the regions count from the start of
  `upload_bytes`, which `Tick` sets to the bytes of the buffer and which the planner of a Samples
  Adapter widens to texel boundaries. The regions of each upload are a span of the regions of the
  plan, which is safe because the plan is passed by reference and never copied. A layout holds only
  the values that `ScanChannelScales` and `Draw` read, so the uploads and the regions are not kept
  in the toy.
- `Upload` receives the snapshot, the plan, a span of the new textures and optionally a function
  that adds to the new layout the values that need the bytes themselves. Only the toy of a Samples
  Adapter passes such a function, which calls `ScanChannelScales` to compute the scale of each
  channel (see the section on the scale of a channel). `Upload` computes the checksum, calls the
  function, uploads, and returns true only after a complete upload.
- `BackOff` and `Commit` end a tick that read the bytes. `BackOff` ends a tick that faulted, found
  no change or made an incomplete upload: it lengthens the wait before the next tick of a buffer
  without a monitor. `Commit` ends a tick that changed what the toy shows: it sets the red border
  when the parameters did not change, records the monitor of the object and schedules the next tick
  of a buffer without a monitor for the next frame. `Upload` calls them, and the toy of a Text
  Adapter, which uploads no texture, calls them itself after `DecodeText`, so its cadence and its
  borders are those of the other toys.
- `DrawBorder` draws the borders. The `Draw` of every toy calls it at the end.

The new layout and the new textures lie on the stack of `Tick`: one texture for the toys of a
Buffer Slice and of a Samples Adapter, and three planes for the toy of a Picture Adapter. `Tick`
moves them into the members `layout` and `texture` or `planes` only when `Upload` returns true, so
a tick that faults, finds no change or makes an incomplete upload keeps the previous textures
together with their layout. An upload is complete when it made every texture that has regions. It
is incomplete, for example, when the staging copy faults or when the renderer has no upload
recorder. Until the first complete upload, `Draw` draws only paper and the borders.

`CoarseBounds` and `Shape` are the rectangle of the toy: a constant for the toys of a Buffer Slice
and of a Samples Adapter, and `PictureRect` of the format in the layout for the toy of a Picture
Adapter, whose `Tick` returns `Tock::Shape` when an upload changes that rectangle. `Draw` draws the
textures into that rectangle for the current size of a screen pixel. The toys of a Buffer Slice and
of a Picture Adapter fill the whole rectangle with their runtime shader, or with paper when there
is nothing to show. The toy of a Samples Adapter fills the rectangle with paper and draws one
rectangle per channel and range over it.

When the shown buffer is missing (a Picture Adapter whose buffer was deleted), `Tick` reads nothing,
keeps the last textures or lines and draws the gray border.

### Adding an adapter

src/library_buffer_adapters.cpp starts with the parts that every adapter shares: the saved names,
the limits of an upload, the checksum and `BufferUpload`. A section per adapter follows, with its
saved names, its object, its planner and its toy, in that order. Every constant stands next to the
code that uses it. A new adapter adds such a section: an object with an `InterfaceArgument<Buffer>`,
a format and `contents`, a planner that fills the uploads and their regions, a toy that derives from
`ObjectToy`, holds a `BufferUpload` and implements `OnPoll`, `Tick`, `CoarseBounds`, `Shape` and
`Draw` with it, a function that adds to the layout the values computed from the bytes when the
layout needs them, and a runtime shader in assets/. An adapter that shows no texture, such as the
Text Adapter, has no planner and no shader: its `Tick` computes its layout from the bytes inside
`ERROR_RECOVERY_TRY` and ends with `BufferUpload::BackOff` or `BufferUpload::Commit`.

### When to upload

The rule depends on whether the observed buffer has a monitor:

- A buffer with a monitor (a File): `BufferUpload::Poll` calls `Buffer::PollChanged` and wakes the
  toy only when the monitor changed. `Tick` reads the bytes only after such a change, after a change
  of the parameters or before the first upload, and returns at once in the ticks of the fading red
  border. After an upload the toy is idle until the monitor changes again. Whether the buffer has a
  monitor is tested again in every tick, because the link can change.
- A buffer without a monitor (a MemMeld, a Cropped MemMeld, a Buffer Slice): `Tick` computes the
  checksum at every tick. When the checksum changed, the toy uploads and ticks again in the next
  frame. When it did not change, or when the upload was incomplete, the wait before the next tick
  doubles, from 20 ms up to 1 s. `BufferUpload::Poll` wakes the toy only when no tick is scheduled,
  so it never shortens that wait.
- The parameters changed when the monitor of the object of the toy (`Toy::observed_monitor`) changed
  since the last upload: `Argument::Connect`, `SetRange`, `SetHint` and every writer of the format
  bump it. A change of the parameters always uploads. The constructor of the toy starts with the
  current value of that monitor, because a new toy is ticked before it is polled for the first time
  and would otherwise upload twice.
- There is no test of visibility: a toy is ticked whenever the renderer ticks it.
- The toy of a Text Adapter decodes the bytes at the same moments as the other toys compute the
  checksum, and compares the new layout with the current one instead of a checksum.

An idle toy, one that nothing woke and whose border has faded, makes no `Tick` and no `Draw`.

### The checksum

`Checksum` hashes exactly the rows that the plan of the tick uploads, together with the size of
`upload_bytes`, the uploads and their regions. It mixes 8-byte words into four independent 64-bit
lanes (an exclusive or, a multiplication by 0x9e3779b97f4a7c15 and a rotation by 29 bits), so the
lanes do not wait for each other. It runs inside `ERROR_RECOVERY_TRY`
(`docs/parrots/Error Recovery.md`), because the memory of another process can be unmapped or
truncated during a read; a fault ends the tick, and the toy keeps its last textures. The checksum
reads every page that the upload reads after it, so a page that faults is found before the GPU reads
it.

When the checksum changed, the parameters changed or nothing was uploaded yet, the function that
`Upload` received runs inside the same `ERROR_RECOVERY_TRY`, right after the checksum, so a fault in
either ends the tick without an upload. An upload after a change of the checksum without a change
of the parameters sets the red border.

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
holds the colour type, the alpha type and the size of its texture, whether the texture has mipmaps,
and a span of its regions. A `vk::TextureUpload::Region` describes one copy: `extent_w` by
`extent_h` texels that start at `byte_offset` and whose rows lie `row_length` texels apart in the
bytes, copied to (`dst_x`, `dst_y`) in the texture. An upload without regions makes no texture.
Regions let one call upload a strided window of a picture or several ranges of a Buffer Slice
without a copy on the CPU. The colour types are `kR8_unorm` (`VK_FORMAT_R8_UNORM`), `kR8G8_unorm`
(`VK_FORMAT_R8G8_UNORM`), `kR16_unorm` (`VK_FORMAT_R16_UNORM`), `kRGB_888x` and `kRGBA_8888`
(`VK_FORMAT_R8G8B8A8_UNORM`), `kBGRA_8888` (`VK_FORMAT_B8G8R8A8_UNORM`) and `kRGBA_F16`
(`VK_FORMAT_R16G16B16A16_SFLOAT`), which the slope image of the water of the Memory Scanner uses
(`docs/parrots/Memory Scanner.md`). Both paths make the image with the alpha type of the upload.
The alpha type is `kOpaque_SkAlphaType` by default, and the Samples Adapter sets
`kUnpremul_SkAlphaType` for its `kRGBA_8888` texture, because the fourth byte of its texels holds
data: an opaque alpha type allows Skia to assume that the fourth channel is 1, and a raw shader
does not premultiply an unpremultiplied image. The slope image of the water sets
`kUnpremul_SkAlphaType` for the same reason. A region must lie inside the bytes
and inside its texture, and a texture side must not exceed `vk::graphite_context->maxTextureSize()`;
`vk::UploadTexturesDirect` asserts this, because the planners guarantee it.

Texels that no region covers are not initialized on either path. The planners leave such texels
only at the end of a partial row, after its last complete pixel or frame or after the added texel of
a plot, where the shaders draw paper or absent pixels, or which the shader of a plot never reads.

### UploadTextures

`UploadTextures` locks `image_provider->mutex` only for the call of `vk::UploadTexturesDirect` on
`image_provider->upload_recorder`. Skia records the generation of mipmaps on that recorder, so when
an image made by the call has mipmaps, `UploadTextures` sets `has_uploads`, and the renderer
inserts the recording of the upload recorder after the copy. The mutex also serializes
`AutomatImageProvider::findOrCreate` of the recorder threads, so it is not held while the CPU waits
for the GPU. Without an image provider or without its upload
recorder, before the renderer is initialized or after it has shut down, `UploadTextures` makes no
texture, calls `on_copy_done` and returns false.

The caller passes `on_copy_done` when the bytes stay readable after `UploadTextures` returns. The
toys pass a function that holds a reference to the object of the buffer that held the lock, for
every provider, so the GPU reads the bytes after the guard has ended and the render thread does
not wait for the copy. The toys pass no function only when `lock` returned no buffer. Without
`on_copy_done`, `UploadTextures` calls `vk::WaitForTextureUploads` after it has released the mutex
when `vk::UploadTexturesDirect` submitted a copy, so the GPU has read the bytes when
`UploadTextures` returns. An upload that only the staging copy makes reads the bytes on the CPU
before `UploadTextures` returns, so it does not wait for the pending uploads of other toys.

Every texture with regions that the GPU path did not make is copied by the staging copy.
`UploadTextures` returns whether every texture with regions was made.

### The copy on the GPU from imported memory

`vk::UploadTexturesDirect` copies the bytes with the GPU when the device has
`VK_EXT_external_memory_host` and its `minImportedHostPointerAlignment` is at most 4096 bytes. It
returns whether it submitted a command buffer. Before Vulkan is initialized, without a recorder or
without regions, it submits nothing.

- The byte range of each region is widened to that alignment, which keeps it inside the pages that
  hold the bytes. Page ranges that overlap or touch are merged, also across textures, and every
  disjoint page range is imported as a `VkBuffer` of its own (`ImportMemoryRange`). On Linux,
  `ImportMemoryRange` checks with `PROCMAP_QUERY` on `/proc/self/maps` that every VMA covering the
  range is writable before calling `vkAllocateMemory`, because NVIDIA's Linux driver rejects
  read-only mappings with `VK_ERROR_OUT_OF_DEVICE_MEMORY` and breaks subsequent host-pointer
  imports on that `VkDevice`; read-only ranges (such as read-only file mappings in `MemMeld`) fall
  back to Skia's staging copy without touching `VK_EXT_external_memory_host`. The three planes
  of a contiguous `YUV420` frame therefore import as one buffer, and the unread gaps between the
  three ranges of a large Buffer Slice are not imported, so a driver that pins imported pages pins
  only the ranges.
  When the offset of a region in its imported range is not a multiple of the texel size, the
  function makes no texture. The planners of the toys start every region at an address that is a
  multiple of its texel size, so every upload of a toy can take this path.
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
- When the rows fit into one texture, one range holds all of them. Otherwise the texture holds three
  ranges of whole rows: the start, the middle and the end of the slice, so the last byte stays
  visible. Each range is one region of the upload, and the partial last row is a region of its own.

`Draw` passes the layout to assets/buffer_slice.sksl. The shader draws paper after the last byte of
the partial last row and a separator line of one screen pixel at the borders between ranges. In a
table, `Draw` chooses the number of groups of rows that are shown side by side from the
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
same rule with `chroma_row_stride`.

A texel of two or four bytes is used only when both the row stride and the address of the first
byte are multiples of the pixel size, because the GPU path copies a region only when its start is
a multiple of the texel size. A picture whose bytes start at another address, such as the picture
of a Buffer Slice whose range starts at an odd offset, is uploaded as `R8_UNORM` texels, so every
picture takes the GPU path. The texture per format:

| format | texture | texels per pixel | row length | mipmaps |
|---|---|---|---|---|
| `Gray8` | `R8_UNORM` | 1 | `row_stride` | yes |
| `Gray16`, even stride and even address | `R16_UNORM` | 1 | `row_stride / 2` | no |
| `Gray16`, odd stride or odd address | `R8_UNORM` | 2, the high byte is shown | `row_stride` | no |
| `RGB24`, `BGR24` | `R8_UNORM` | 3 | `row_stride` | no |
| `RGBX32`, `BGRX32`, stride and address multiples of 4 | `R8G8B8A8_UNORM`, `B8G8R8A8_UNORM` | 1 | `row_stride / 4` | yes |
| `RGBX32`, `BGRX32`, other stride or address | `R8_UNORM` | 4 | `row_stride` | no |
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

## The toy of a Samples Adapter

The toy shows the frames as plots in a rectangle of 4 cm by 1 cm, one plot per visible channel and
range. The toy uploads the bytes unchanged and leaves the decoding of the samples to
assets/samples_adapter.sksl, so every plot is exact at every zoom, from many frames per screen
pixel to many screen pixels per frame, without a new upload.

### The texture

`PlanSamples` plans one texture whose rows hold whole frames. An `Int16` sample is one
`R8G8_UNORM` texel, an `Int32` or `Float32` sample is one `R8G8B8A8_UNORM` texel, and an `Int64` or
`Float64` sample is two `R8G8B8A8_UNORM` texels, the low four bytes first. The shader therefore
reads one texel for most samples and two for an `Int64` and for some `Float64` values (see the
section on the scale of a channel). The regions give their widths and row lengths in texels and
their offsets in bytes.

The GPU path copies a region only when its start is a multiple of the texel size. When the bytes
start at an address that is not such a multiple, such as the samples of a Buffer Slice whose range
starts at an odd offset, `PlanSamples` widens `upload_bytes` to texel boundaries: it starts at the
multiple of the texel size below the first byte, `byte_shift` bytes earlier, and every run of frames
in the texture is followed by one added texel, which holds the last bytes of its last frame. The
texel size of 2 or 4 bytes divides 4096, so the widened span stays inside the pages that hold the
frames, and the GPU path imports no other page. The shader takes the bytes of a sample from its
texel and the next one, shifted by `byte_shift`, so it reads twice as many texels as for aligned
bytes. The texel after the last texel of a row is the first texel of the next row, which after the
last row of a range is the added texel. The bytes before the first frame and after the last frame
are uploaded but not shown.

A frame is at most 510 texels long (255 channels of two texels), and every Vulkan device has a
largest texture side of at least 4096 texels, so a frame never spans two rows. A row holds the
largest power of two of frames that fits into the largest texture side, or all frames when they fit
into one row. The power of two keeps the division of a frame index by the number of frames per row
exact in the 32-bit floating point arithmetic of the shader. Trailing bytes that do not form a whole
frame are not shown.

- When the rows fit into 8 MiB and into the largest texture side, one range holds all frames: one
  region of full rows, and a second region for the partial last row, which ends with the added
  texel of unaligned bytes.
- Otherwise the texture holds three ranges of the same number of whole rows: frames from the start,
  the middle and the end of the buffer. Each range is one contiguous run of frames and one region of
  the upload, and the last range ends with the last frame, so no range has a partial row. For
  unaligned bytes, each range has one row fewer and is followed by a row whose first texel is the
  added texel of the range, a region of its own, so the texture keeps its height and has six
  regions. The layout keeps the row stride of the ranges, from which `Draw` passes the first row of
  each range to the shader, and the offsets of the ranges in the bytes, from which
  `ScanChannelScales` reads the frames.

### The scale of a channel

The plots of a channel show the values from -2^e to 2^e, where e is the smallest integer for which
the largest finite absolute value of the channel is at most 2^e, and 0 when that value is 0.
`ScanChannelScales` computes e for the first eight channels in `double`, from at most 8192 frames
evenly spaced over the frames of the ranges, and only after a change of the checksum, so a buffer
that does not change costs no scan. Every plot receives the exponent of its channel as the uniform
`limit_exp`. The shader subtracts e from the exponent of each sample before it calls `exp2`, so a
sample of every kind is normalized into [-1, 1] with 32-bit floating point arithmetic, without an
overflow or an underflow, also for values such as 1e200 in `Float64` or `INT64_MIN` in `Int64`:

- An integer is read as 16-bit words: one from the texel of an `Int16`, two from the texel of an
  `Int32` and four from the two texels of an `Int64`. An `Int16` is exact in 32-bit floating point
  arithmetic and is read with its sign. The words of a wider integer are summed from the least
  significant word up, in Horner's scheme, and the magnitude of a negative one is formed from the
  complemented words plus one, because the sum of a negative high word and positive low words loses
  the low words of small negative values to rounding.
- `Float32` and `Float64` are decoded from their sign, exponent and fraction bits. The power of two
  is clamped so that a value far beyond the scale stays finite. A `Float32` keeps its whole
  fraction, also when it is subnormal, so bytes of small integers read as floating point values
  still show their shape.
- A `Float64` is read from the texel of its high four bytes, which hold the sign, the exponent and
  the high 20 bits of the fraction. The low 32 bits of the fraction of a normal value are dropped,
  which leaves 21 significant bits. The texel of the low four bytes is read in two cases only: for
  an exponent of all ones with zero high fraction bits, where the low bits tell an infinity from a
  NaN, and for a subnormal value, whose fraction is summed from its high 20 bits and its low 32 bits,
  so a value such as 1.5 × 2^-1042 is drawn with its whole fraction. The second case reads the texel
  only when the scale of the channel is below 2^-992, because under a larger scale a subnormal value
  is below 2^-30 of the scale and is drawn on the row of zero.

### The plots

`Draw` chooses the number of visible channels from the size of the toy on the screen: the
number of channels, at most half the height in screen pixels and at most 8
(`kMaxVisibleChannels`). It fills the rectangle of the toy with paper and divides it into one
rectangle per visible channel and range. The edges of these rectangles lie a whole number of screen
pixels away from the top left corner of the toy. The rectangles of two channels are one screen
pixel of paper apart, and between two ranges `Draw` draws a vertical separator line of one
screen pixel in the colour of the separators of the Buffer Slice. The last channel ends at the
bottom of the toy and the last range at its right side.

Each rectangle is drawn with assets/samples_adapter.sksl, which plots one channel over the frames of
one range. The uniforms that differ between the rectangles are the rectangle itself, `channel_texel`
(the first texel of the channel inside a frame), `first_row` (the first row of the range in the
texture) and `limit_exp`; the other uniforms and the shader of the texture are set once per call of
`Draw` on one `SkRuntimeEffectBuilder`. The shader therefore does not divide the toy into channels
and ranges, and the gaps and the separators are plain rectangles. The shader rounds the height of
its rectangle to a whole number of rows and clamps the row of every screen pixel into these rows, so
the top row and the bottom row of a plot, which mark values beyond the scale, are the first and the
last row of screen pixels of its rectangle.

In each plot, a column of one screen pixel covers an equal share of the frames of the range; when a
frame covers several columns, a column shows the frame under its center. The column takes the
minimum and the maximum of at most 16 evenly spaced frames of its share, the first and the last
frame included, and adds the last frame of the previous column. The trace is therefore continuous
inside a range and never joins two ranges.

- The ink covers the rows between the maximum and the minimum. Its colour is a vertical gradient
  whose hue shows the sign: blue above zero and purple below zero, both darker towards the top and
  the bottom of the plot. The row of zero is drawn as a line on the light ground of the plot.
- A column with a sample above 2^e marks the top row of its plot in brown, and a column with a
  sample below -2^e marks the bottom row. An infinity counts as a value beyond the scale.
- NaN samples are skipped. A column whose samples are all NaN is drawn as absent, like the pixels of
  a picture without memory.
- The texture is sampled with nearest filtering, because a texel holds two or four bytes of a
  sample.

## The toy of a Text Adapter

The toy shows at most nine lines of text in a rectangle of 4 cm by 2.25 cm. It uploads no texture:
`Tick` decodes the bytes into lines with `DecodeText`, and `Draw` draws the lines with a font. The
size of the text is the smallest that is readable at zoom 1, so the toy holds few lines; a part of
the bytes that the toy does not show is selected with a Buffer Slice, as for the other adapters.

### Decoding

`DecodeText` runs in `Tick` inside `ERROR_RECOVERY_TRY`, because it reads the memory of the
provider. It returns a `TextLayout`: the number of ranges (0 for a buffer without bytes, otherwise 1
or 3), the number of lines of each range and up to nine lines as UTF-8 strings. `NextCodePoint`
reads one code point through `SkUTF::NextUTF8` or `SkUTF::NextUTF16` (with `std::byteswap` for
`UTF16BE`, and a plain byte read for `Latin1`); a byte sequence that is not valid in the encoding,
such as a UTF-8 continuation byte without its lead byte or an unpaired UTF-16 surrogate, advances
by one code unit and yields one invalid code point. The lines are built from the code points:

- A line ends at a line feed and at a zero. A carriage return is skipped. Empty lines are not kept,
  so a run of zeros ends one line, and the null-terminated strings of a table in memory are shown
  one per line.
- A tab is two spaces. A control character and an invalid code point are a middle dot (U+00B7).
- A line is wrapped when it reaches 36 columns (`kTextWrapColumns`). A tab takes two columns, and
  every other code point one.
- A line that holds only spaces, tabs, control characters and invalid code points is not kept, so
  binary data without text gives no lines.

Every string that the decoding writes is constructed before the first byte is read, because a fault
runs the cleanup of the next call site (`docs/parrots/Error Recovery.md`), which can destroy an
object whose construction lies between the fault and that call.

### One range or three ranges

`DecodeText` decodes from the first byte until it has nine lines or has read 4096 bytes
(`kMaxRangeScanBytes`). When that reached the last byte, the layout has one range with these lines.
Otherwise it has three ranges of at most three lines, as the Buffer Slice and the Samples Adapter
show the start, the middle and the end of their bytes:

- The start keeps the first three of the lines already decoded.
- The middle starts at the middle of the bytes, rounded down to a whole code unit. It skips the rest
  of the line there: up to the next line feed or zero within 256 bytes, or otherwise only the UTF-8
  continuation bytes at that position. It decodes up to three lines from the bytes that lie less
  than 4096 bytes after the middle.
- The end starts 4096 bytes before the last byte, or at the first byte of a shorter buffer, skips
  the rest of a line in the same way when it does not start at the first byte, and decodes up to
  the last byte. It keeps the last three lines in a ring of three strings, so the last line of the
  bytes is shown.

A tick therefore reads at most 12 KiB of a buffer of any size.

### Drawing

`Draw` fills the rectangle with paper when the layout has no range, and with a light yellow ground
otherwise. It draws the lines with Noto Sans at a cap height of 1.6 mm (`kTextLetterSize`), 6 to 7
screen pixels at zoom 1 on a monitor of 96 to 110 pixels per inch, with baselines 2.1 mm apart
(`kTextLinePitch`) and a left margin of 0.8 mm. One range is a block of nine line positions in the
middle of the rectangle. Three ranges divide the height into three equal parts with a separator
line of one screen pixel between them, in the colour of the separators of the Buffer Slice, and
each part holds a block of three line positions in its middle. A block is centered by the height
from the top of the capital letters of its first line to the descent of the font below its last
line. The lines are
drawn with `ui::Font::DrawText` and clipped to the rectangle, so a line wider than the toy is cut at
its right side.

The toy is 2.25 cm high (`kLongerSide * 9 / 16`) so that at zoom 1 at least one screen pixel of
ground lies between the separators and the ascenders and descenders of three lines. Three lines
with their ascenders and descenders are 6.44 mm high, so a toy 2 cm high would leave 0.11 mm, less
than half a screen pixel, above and below them in each part.

## Borders

The border is one screen pixel wide inside the rectangle, drawn over the content. It is gray while
the buffer that holds the lock is not `writable` or nothing was locked. It is red after an upload
that followed a change of the checksum, or after a change of the decoded lines of a Text Adapter,
without a change of the parameters, fading to transparent within 200 ms (`kWriteFadeSpeed`, through
`animation::LinearApproach`). The red border thus marks a change of the shown bytes.

## A toy without its object and a toy with another holder

A toy does not depend on a Location or a board, so another toy can hold it as a child, scale it and
forward `Poll` to it. A toy whose object is gone does not mark itself dead: `LockOwner` returns
null, the toy reads nothing and keeps its last textures or lines, so a holder can let it shrink
away. A toy
that changes its holder keeps its textures and its layout, and its next `Draw` adapts the drawing to
the new size on the screen.

## Cost

Measured in the fast variant on the development virtual machine, with llvmpipe as the Vulkan driver,
for the three ranges of a Buffer Slice of a File of 64 MiB (one texture of 8 MiB with a partial last
row), as the 10th to the 90th percentile of more than 3000 uploads by a test build that uploads in
every frame: the checksum takes 0.35 to 0.40 ms; `UploadTextures` takes 1.3 to 1.8 ms when it waits
for the fence, as it does without `on_copy_done`, and 0.07 to 0.33 ms when the upload stays pending,
as it does for every toy. A toy over a buffer
without a monitor that does not change computes one checksum per second after the wait has grown.

The toy of a Samples Adapter was measured with the same driver, with the toy 1136 by 284 screen
pixels large. A test build that draws the toy in every rendered frame measured the median over 1200
rendered frames, with buffers of 48000 frames of samples: drawing one `Float32` channel raised the
render time of a frame (`real_render_millis` in src/renderer.cpp) from 6.4 ms for the same
rectangle drawn as paper to 7.7 ms, and the processor time of all threads of the process by about
30 ms per rendered frame; eight `Float64` channels raised the render time to 8.2 ms and the
processor time by about 34 ms. The frame rate stayed at 60 frames per second. Per upload, measured
as the median of more than 2000 uploads by a test build that uploads in every frame, the checksum
took 0.012 ms for 192 KB and 0.41 ms for the three ranges of a file of 24 MiB, `ScanChannelScales`
took 0.03 ms, and `UploadTextures` took 0.28 ms for 192 KB and 1.66 ms for the 7.9 MiB of the three
ranges when it waited for the fence.

On Windows 11 with an Intel HD Graphics 620 (`harder`, Vulkan 1.3.215, 4096-byte host pointer
alignment), the same 1136 by 284 pixel toy redrawing continuously (redrawn on every second frame
while a cable sits under it) raised `real_render_millis` on drawn frames from 10.30 ms for paper
alone to 15.15 ms for two `Int16` channels (59.7 frames per second), 16.67 ms for one `Float32`
channel (57.6 frames per second), 17.44 ms for eight `Float64` channels (56.6 frames per second)
and 15.40 ms for three ranges of a 24 MiB `Float32` file (59.1 frames per second), compared with
18.00 ms, 19.17 ms, 29.54 ms (42.3 frames per second) and 18.05 ms before the switch from `R8_UNORM`
to `RG8_UNORM` and `RGBA8_UNORM`. On the same host, one asynchronous direct upload per frame took a
median `UploadTextures` time of 0.35 ms for 192 KB, 0.41 ms for 3 MiB and 0.82 ms for the three
ranges of a 24 MiB file or a 64 MiB Buffer Slice (compared with 2.01 to 2.05 ms for the staging
fallback at 8 MiB), and unaligned slices at offset 1 stayed on `UploadTexturesDirect` at 0.30 ms
for 192 KB and 0.92 ms for three ranges.

## Known limits

- The GPU reads imported memory without fault recovery. When the target of a MemMeld unmaps memory
  between the checksum and the copy, a software driver such as llvmpipe faults in its own thread.
- Rows that 8 MiB or the largest texture side leave out of a picture are drawn as absent, like rows
  past the end of the bytes, and columns that the largest texture side leaves out are drawn as
  paper, like columns beyond the row stride.
- The red border appears only when the uploaded bytes or the decoded lines change, so a write to
  bytes outside the three ranges of a Buffer Slice, outside the window of a picture or outside the
  lines of a Text Adapter draws no red border.
- The texels after the last complete pixel of a partial last row are not initialized. The Buffer
  Slice samples its texture with nearest filtering and never shows them, but the linear filtering
  and the mipmaps of a zoomed-out picture can mix their values into the neighbouring pixels.
- The gray border does not show memory that a target process cannot write, because an adapter does
  not use the `AddressSpace`.
- The bytes of a MemMeld, and of a Cropped MemMeld whose selection is not one resident run from its
  start, are the whole local view of the MemMeld. An adapter connected directly to such a buffer
  shows the start of the local view instead of the selection, and it reads pages that are not
  resident (`docs/parrots/Buffer.md`). A Buffer Slice between them gives the adapter one resident
  run.
- A toy whose object is gone is woken at every poll, because `Toy::Poll` wakes a toy whose owner
  expired, so a polled toy without its object is ticked in every frame although it reads nothing.
- A toy over a buffer with a monitor does not repeat an incomplete upload before the monitor of the
  buffer or the parameters change, so it keeps its previous textures until then.
- A plot shows a single outstanding frame, such as an infinity among finite values, only when one of
  the 16 sampled frames of its column falls on it, and its scale includes it only when one of the
  8192 scanned frames does. A value beyond a scale that missed it is marked on the top or the bottom
  row of its plot.
- Every screen pixel of a plot computes the minimum and the maximum of its column again, with up to
  17 samples of one to four texel reads each, so the cost of the shader grows with the area of the
  toy on the screen.
- A plot divides the frames of a range among the width of its rectangle in screen pixels, which is
  not a whole number for the last range. When the right edge of the toy lies between the centers of
  two screen pixels, the partial last column is not drawn, so up to one column of frames at the end
  of the last range, the last frame included, is not shown.
- The bytes are read after the guard has ended, while the toy holds only a reference to the object
  of the buffer. A provider that replaces the storage of its bytes without the lock, such as
  `File::Append` (see the TODO in `File::buffer_Impl::OnLock`), can free memory that the checksum
  or a pending copy still reads.
- The toy of a Samples Adapter shows at most 8 channels (`kMaxVisibleChannels`).
- The rectangle of the last channel ends at the bottom of the toy, which lies between two rows of
  screen pixels when the height of the toy is not a whole number of screen pixels. Depending on the
  position of the toy, that rectangle then covers one row of screen pixels more or one row less than
  its rounded height, so its bottom row is drawn twice or is missing.
- A wrapped line of 36 columns is fixed by code points rather than measured width, so wide
  characters can extend past the right edge of the toy and get clipped by `clipRect`.
- A text of nine lines followed by empty lines is shown as three ranges, because the first decoding
  stops after the ninth line, before it reaches the last byte.
- The middle and the end ranges start at the end of a line only when one lies within 256 bytes.
  Otherwise they start inside a line, and a UTF-16 text can start with the second half of a
  surrogate pair, which is shown as a middle dot.
- `SkUTF::NextUTF8` does not reject overlong UTF-8 sequences or encoded UTF-16 surrogates.
- `ui::Font::DrawText` shapes its text at every call, so the toy of a Text Adapter shapes up to nine
  lines in every frame in which it is drawn, such as every frame of a zoom.
