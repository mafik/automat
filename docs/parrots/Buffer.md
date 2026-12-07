# Buffer

## Problem

Many objects hold bytes that other objects want to see: a Register holds the value of a machine
register, an Instruction holds its immediate operand, a File holds the contents of a file, and a
MemMeld holds a local view of the memory of another process. The observers (the Primitive Adapter,
the adapters of `docs/parrots/Buffer Adapters.md`) must read these bytes, sometimes write them, and
learn when they change, without knowing which object provides them. The providers differ in what
must happen around an access: the register lives in a machine code controller whose thread may be
executing, the immediate lives inside an LLVM instruction that must be encoded again after a change,
and a change of the contents of a File must reach the user's disk file and the picture of the File.

## Solution

`Buffer` (src/buffer.hpp) is an interface (`Interface::kBuffer`) through which an object exposes one
contiguous run of bytes. The bytes are the provider's own storage, not a copy. An observer reads
and writes through a `BufferGuard`. Change notification has
three forms, and the provider chooses the one that fits it; an observer that polls needs one call,
`Buffer::PollChanged`, for all of them. When the bytes lie in the memory of another process, the
object also provides `AddressSpace`, which tells where each part of the bytes lies in that memory.

## The table

`Buffer::Def` fills each entry of `Buffer::Table` from the implementer member of the same name
(`OnLock`, `OnUnlock`, `kWritable`, `OnMonitor`, `ChangedIdx`, `AddressSpaceIdx`) when the
implementer has one.

- `lock(bytes)` stops every writer of the bytes other than the caller, stores the bytes in `bytes`
  and returns the buffer that holds the lock as a `Locked<Buffer>`, which keeps its object alive.
  That is the provider's own buffer, or the buffer of another object to which the provider passed
  its lock on; in the second case the provider may narrow `bytes` to its part of the other
  buffer's bytes. An empty binding means that nothing was locked. A provider that has no bytes at
  the moment stores an empty span. The default locks nothing.
- `unlock(written)` is called on the buffer that `lock` returned, never on a provider that passed
  its lock on. `written` tells the buffer whether the caller may have changed the bytes, so that it
  does the work that follows a change (waking toys, encoding machine code) only after a write. The
  entry is null for a provider without such work, and the guard then calls nothing. Because
  `unlock` only reports a possible change, the toys of the adapters, which change nothing, end
  their guard right after they have taken the bytes and read the bytes afterwards, while writers
  may change them, with a reference to the object of the buffer
  (`docs/parrots/Buffer Adapters.md`).
- `writable` is false for a provider whose bytes must not be written. The default is true. Code
  that writes tests it on the buffer that holds the lock (`guard.buffer`).
- `monitor` returns an atomic counter that the provider increments after every change of its
  bytes. The entry is null when the bytes change without notice.
- `changed_idx` is the slot in the provider's table of contents of a Command that the provider
  runs after a change, so that an observer can sync to it (`docs/parrots/Hooks.md`). Slots are
  numbered from 1, and 0 means that the provider has no such Command.
- `address_space_idx` is the slot of the `AddressSpace` of the same object, and 0 when the object
  has none. Slot indices are the way in which a table names another interface of its object (as
  `Command::next_idx` and `OnOff::turn_on_idx` do), so the Buffer and the `AddressSpace` stay two
  tables of two kinds.

## The guard

`BufferGuard` holds `bytes` and `buffer`, the `Locked<Buffer>` that `lock` returned, and `written`,
which the code that writes sets. It calls `lock` when it is made and, when `buffer` is not empty and
its table has an `unlock` entry, `unlock(written)` when it is destroyed, so an early return cannot
leave a buffer locked. One guard type serves readers and writers: a writer tests
`guard.buffer.table->writable`, writes into `bytes` and sets `written`. `bytes` is declared before
`buffer`, because `lock` stores into it while `buffer` is initialized.

A guard is held for one short access on one thread: a provider may stop other threads while it is
locked (the Assembler pauses the machine code). Code that needs several registers at once locks the
buffer of the Assembler once.

## Change notification

The three forms correspond to three kinds of providers:

- No notification (`monitor` is null): the bytes change at any time. Observers poll continuously
  at a rate that they choose.
- A monitor: the provider increments a counter after it wrote, so an observer reads the bytes only
  after a change and reads nothing while nothing changes.
- A notification Command (`changed_idx`): a provider that learns of changes from an event runs the
  Command, and an observer can be synced to it.

`Buffer::PollChanged(seen)` is the one call that an observer that polls needs. With a monitor it
returns true once per change of the counter and stores the new value in `seen`. Without a monitor
it always returns true, also when the provider has a notification Command, because an observer that
polls has no other way to see a change. The toys call it from `OnPoll` and wake themselves when it
returns true. No object implements a notification Command, and nothing syncs to `changed_idx`
automatically.

## Address space

The bytes of a MemMeld are one contiguous local view, but the memory that they show is scattered
over the address space of the target process, and its parts lie in the view in the order in which
they were allocated, not in the order of their addresses. `AddressSpace` (src/address_space.hpp,
`Interface::kAddressSpace`) describes this placement. It is a separate interface and not a part of
`Buffer`, so that a provider whose bytes are not memory of another process (a Register, an
Instruction, a File) carries nothing of it, and an observer reads every Buffer the same way.

`AddressSpace::Region` is one mapped part: `remote_address` in the target, `data`, a pointer into
the bytes that `lock` of the Buffer of the same object returns, which is used while a guard of that
Buffer exists, `size`, and the flags `writable` and `executable`.

`find_lower_bound(address)` returns the region that contains the address, cut to start at the
address, or the next region above it, or an empty region (`size` 0) when no region lies at or above
the address. A walk over all regions starts at 0 and asks again at the end of each answered region.
A provider whose memory can be absent answers only with memory that is present, so a reader reads
every byte of every region without a test of its own: the address space of a MemMeld answers runs of
resident pages (see below).

`AddressSpaceOf(buffer)` returns the address space that `address_space_idx` of a Buffer names, or
an empty binding when the index is 0. A reader asks it of the Buffer that it is connected to and
not of `guard.buffer`, because a provider that passes its lock on may have an address space of its
own. With an address space, an address of the target is the byte at
`region.data + (address - region.remote_address)`; without one, the addresses of an observer are
offsets into the bytes. The data of a region can lie outside `guard.bytes`: a region that the
target maps after `lock` can lie past the end of the bytes that `lock` returned, and a provider
that narrows its bytes (the Cropped MemMeld) returns only a part of the local view while its address
space answers every resident run of its selection. Both lie in the local view of the MemMeld, which
the object of the `Locked<Buffer>` that `lock` returned keeps allocated. The two readers of regions,
the Buffer Slice and the Memory Scanner (`docs/parrots/Memory Scanner.md`), therefore use a region
without a comparison with `guard.bytes`, and the code that reads the bytes catches faults (see
"Memory of another process").

`writable` of a region states whether the target can write that memory, and `writable` of the
Buffer states whether its bytes may be written at all. A writer that has an address space tests
both.

## The providers

### Assembler and Register

`library::Assembler` (src/library_assembler.hpp) exposes all registers of its machine code
controller as one buffer, the 16 registers of `mc::Regs` with 8 bytes each. The bytes are
`Assembler::state.regs`, the Assembler's own copy of the state of the controller.

`mc::SignalController` (src/machine_code.cpp) keeps the registers in `regs`, the save area of the
glue code at the end of the code buffer, while no machine code runs: the prologue loads every
register from `regs`, and the epilogue stores every register into it. While machine code runs, the
registers are in the CPU of the executing thread, and while that thread is stopped, in its context.

`mc::Controller::State` (src/machine_code.hpp) holds the instruction that is about to be executed,
the registers and `paused`. `GetState` reads the state, and `ChangeState` calls a visitor on it and
applies the result. Each of them holds the mutex of the controller for its whole body and releases
it before it returns. `Pause` and `Resume` are `ChangeState` calls whose visitors set `paused` to
true and to false.

The thread that executes the machine code is held from a call that ends with `paused` true until a
call that ends with `paused` false. On Linux it waits in the handler of `SIGUSR1`, and the member
`context` holds the address of its `ucontext_t`. On Windows it is suspended, and the member
`context`, an `Optional<CONTEXT>`, holds its context. On both platforms `context` is present only
while the thread is held, so a call tells a held thread by `context` alone.

`ChangeState` goes through these steps:

1. While no code runs (`executing_thread_tid` is 0), the state is `regs` without an instruction,
   the visitor runs on it, and the registers are written back into `regs`. `paused` has no effect
   there and is reported false. An instruction set by the visitor appends an error, because setting
   an instruction does not start an execution.
2. While code runs, the thread is stopped once, unless it is held already: on Linux by `SIGUSR1`,
   whose handler stores the address of its context in `context` and waits until the caller sets it
   back to null; on Windows by `SuspendThread`, followed by `GetThreadContext` into `context`.
   `paused` is true when the thread was held before the call. The instruction pointer in the context
   tells where the thread is:
   - In an instruction of the program (its body, or the jump or the exit call that follows it), the
     state comes from the context (`StateFromNative`).
   - In the epilogue (from `epilogue_address` to `prologue_fn`), the registers are split between the
     CPU and `regs`, and a write could be lost. The thread is released, and the call waits on the
     condition variable `execution_ended` until `executing_thread_tid` is 0. The wait releases the
     mutex, so the thread can leave the epilogue and take the mutex in `Execute`, which sets
     `executing_thread_tid` to 0 and notifies `execution_ended`. The call then continues with
     step 1.
   - Elsewhere (in the prologue, or in the C++ code of `Execute` before or after it), the state is
     `regs` without an instruction.
3. The visitor runs on the state.
4. In an instruction, the registers are written into the context (`StateToNative`). While
   `current_instruction` is the instruction of the stop, the instruction pointer stays where the
   thread was stopped, because a stop often lands on the jump or the exit call that follows an
   instruction, and a restart of that instruction would execute it twice. When the visitor set
   another instruction, the thread moves to its start. When the visitor reset the instruction, the
   thread leaves through the epilogue, as if the code at the stop had called the epilogue.
   Elsewhere, the registers are written into `regs`, and the instruction pointer does not change.
5. With `paused` true the thread stays held; on Windows `SetThreadContext` writes the context into
   the thread at once. With `paused` false the thread is released: on Linux `context` is set to
   null, and the handler returns into the context; on Windows `SetThreadContext` and
   `ResumeThread` follow, and `context` is emptied.

`GetState` is a `ChangeState` whose visitor copies the state, so it changes nothing: a held thread
stays held, and a thread that the call stopped is released. `Cancel` is a `ChangeState` that resets
the instruction. Failures of `SuspendThread` and `GetThreadContext` are appended to `status`.

`Assembler::buffer_Impl::OnLock` calls `Pause` and then `GetState` into `Assembler::state`, and
returns the bytes of `Assembler::state.regs`. `OnUnlock` calls `ChangeState` with a visitor that
copies `Assembler::state.regs` into the state after a write and sets `paused` to false. Both report
a failure as an Error of the Assembler. After a write, `OnUnlock` calls `WakeToys` of each Register
in `Assembler::regs`, so the toys that observe the monitors of the registers (`RegisterWidget` and
the toys of their Primitive Adapters) wake. The Assembler's buffer has no monitor, because its bytes
change whenever machine code runs.

`library::Register` passes its lock on: `Register::buffer_Impl::OnLock` locks the buffer of the
Assembler that its argument points to, narrows `bytes` to the 8 bytes of its register and returns
the Assembler's `Locked<Buffer>`. The Register keeps no state and has no `unlock`, so the `unlock`
always reaches the Assembler that was locked, also when the Register is connected to another
Assembler or the Assembler is removed while the guard exists. A Register without an Assembler, or
whose Assembler has no controller, reports an Error and returns an empty binding and empty bytes.

The mutex of the controller is held only during a call of `GetState` or `ChangeState`, so the
thread that holds a guard of an Assembler, and every other thread, may call the controller while
the guard exists. A call during the guard keeps a held thread held, unless its visitor sets `paused`
to false.

### Instruction

`library::Instruction` (src/library_instruction.hpp) exposes its immediate operand inside its
`llvm::MCInst`. `mc::ImmediateBytes` (src/machine_code.hpp) returns all 8 bytes of the `int64_t`
inside the `llvm::MCOperand` of the first immediate operand. LLVM keeps that value private and has
no accessor that returns a reference, so the pointer comes from the layout of the class: the kind of
the operand is one byte at offset 0, and the 8-aligned union of values follows at offset 8, which a
`static_assert` on the size of the class (16 bytes) guards. x86-64 is little-endian, so the low N
bytes of the value, where N is `mc::ImmediateSize`, are the bytes that the encoder writes into the
machine code. An instruction without an immediate operand has an empty span. A condition code is an
immediate operand too, but its opcode has `ImmediateSize` 0, so the Instruction has no Buffer for
it.

The buffer is the whole `int64_t`, because the printer and the saved state read all of it, and a
write of only the low N bytes would leave the high bytes of an earlier value. Whether the value
extends into the high bytes with its sign or with zeros is known only to the Primitive Adapter that
edits it, which holds the display type and the size of the value, so the Primitive Adapter clamps
and extends the value, and the Instruction does not change the bytes. The generated data of
src/llvm_asm.py states the size of an immediate and not whether the CPU extends it with its sign,
and LLVM's own assembler stores either form (`$-1` and `$0xff` of an 8-bit immediate encode the same
byte).

`OnLock` takes no lock and returns the Instruction's own buffer. After a write, `OnUnlock` wakes the
toys and calls `UpdateMachineCode` of the Assembler.

### File

`library::File` (src/library_file.hpp) exposes `contents`. `OnLock` returns the File's own buffer
without a lock. After a write, `OnUnlock` increments `contents_monitor`, writes the contents to the
user's disk file (`FlushToFilesystem`) and decodes them again (`Analyze`), so that the file on disk
and the picture of the File follow the write. The monitor of the buffer is `contents_monitor`,
which changes only when the bytes change, so observers of the bytes are not woken by other changes
of the File.

### MemMeld

`library::MemMeld` (src/library_mem_meld.hpp) exposes `automat::MemMeld::Local()`, the whole local
view of the target: the regions in the order of their allocation and the places of freed regions,
which read as zeros (`docs/parrots/Mem Meld.md`). It takes no lock, because no lock in Automat can
stop the target from writing, and returns its own buffer. It has no monitor, because the target
writes at any time; its observers poll.

Its `AddressSpace` answers runs of resident pages (`FindResidentLowerBound`,
src/library_mem_meld.cpp). It walks the regions of the target in the region table of
`automat::MemMeld` from the region that contains the address, and asks `mincore` about the pages of
their local mirror in chunks of 1024 pages, whose results it keeps in an array on the stack. It
returns the first run of resident pages at or above the address: `remote_address` and `data` are
the start of the run, `size` is its length, and `writable` and `executable` are the `PROT_WRITE`
and `PROT_EXEC` bits of the protection of the mapping in the target. A run ends at the first page
that is not resident and at the end of its mapping, so two adjacent mappings give two runs. When
`mincore` fails, a run that was found ends before the failed chunk, and without a run the rest of
the mapping is skipped.

### Cropped MemMeld

`library::MemMeld::Cropped` (src/library_mem_meld.hpp) exposes a `Buffer` and an `AddressSpace` for
the address range selected by its `scissors` chain (`MemMeldAtChainEnd`,
src/library_mem_meld.cpp). Its `lock` returns the `Buffer` of the `MemMeld` at the end of the chain
as the buffer that holds the lock, and chooses `bytes` by the resident runs of the composed
selection:

- When the first resident run starts at the start of the selection and no other resident run lies in
  the selection, `bytes` are that run, so an observer that does not use `AddressSpace`, such as the
  Primitive Adapter or a Picture Adapter (`docs/parrots/Buffer Adapters.md`), sees the selected
  bytes from offset 0 up to the first page that is not resident.
- When the resident pages of the selection lie in another arrangement, `bytes` are the whole local
  view of the `MemMeld`, so that the `data` pointer of every run lies inside `bytes`.
- When no page of the selection is resident, `bytes` are empty.

Its `AddressSpace` answers the resident runs of that `MemMeld` from the larger of the address and
the start of the selection up to the end of the selection, so a run that overlaps the selection is
cut to the overlap, and an address at or above the end of the selection produces an empty region. A
reader therefore queries `AddressSpaceOf` on the `Buffer` to which it is connected and not on
`guard.buffer`, whose `AddressSpace` belongs to the uncropped `MemMeld`. The buffer has no monitor,
so observers poll continuously and observe changes to both the target memory and the cropped range.
When the `scissors` chain does not reach a live `MemMeld`, `lock` returns an empty binding and
`find_lower_bound` returns an empty region. `library::File::Cropped` does not expose a `Buffer`.

### Buffer Slice

`library::BufferSlice` (src/library_buffer_adapters.hpp, src/library_buffer_adapters.cpp) exposes
a part of the bytes of another Buffer: the Buffer that its argument `source` points to, cut to the
range `[begin, end)` of its `range`. When the source has no `AddressSpace`, the range holds offsets
into the bytes of the source, so the slice cuts flat buffers such as the Buffer of a File, of an
Assembler, of a Register or of another Buffer Slice. When the source has an `AddressSpace` (a
MemMeld or a Cropped MemMeld), the range holds addresses of the target, as the selection of a
Cropped MemMeld does. The Memory Scanner (`docs/parrots/Memory Scanner.md`) makes its results from
Buffer Slices of both kinds without code for either provider.

- `lock` locks the source. Without an `AddressSpace` it narrows `bytes` to the part of the returned
  bytes that `range` selects. A `range` that does not fit is clamped to the returned bytes: a
  `begin` at or past their end gives no bytes, an `end` past their end is moved to their end, and
  an `end` below `begin` gives no bytes. With an `AddressSpace` it asks `find_lower_bound` for the
  start of the range and sets `bytes` to the part of the answered run that lies inside the range;
  a run that is empty, has no data or starts at or after the end of the range gives no bytes. In
  both cases `lock` returns the `Locked<Buffer>` that the source returned, so the Buffer Slice
  passes its lock on: `unlock` and `writable` are those of the buffer that holds the lock, and a
  write through a slice reaches that buffer together with the work that it does after a write. A
  slice of a slice adds the offsets of both. A slice without a source, or whose source locks
  nothing, returns an empty binding.
- `BufferSlice::mutex` guards `range` and `hint`. `SetRange` and `SetHint` change them and wake the
  toys, and the next `lock` uses the new range. The default range `{0, UINT64_MAX}` selects all
  bytes of the source.
- `hint` is a `BufferHint` (src/memory_formats.hpp) that states how the toy shows the selected
  bytes: `kind` (`Data`, `Code`, `Compressed` or `Pointers`) selects the colour map of the bytes,
  and a `period` above 0 is the size of one record in bytes and selects the table of records. `lock`
  does not read the hint, so the hint changes no byte that a reader of the Buffer receives.
- The Buffer has no monitor, because the bytes change when the source changes or when the range
  changes; its observers poll. It has no `AddressSpace`.
- `source` refuses an end that is not a Buffer, and a Buffer Slice whose chain of sources leads
  back to the slice itself.
- The argument is named "Source" and the Buffer "Buffer", because links are saved and loaded by
  the names of the interfaces of an object, and with two interfaces named "Buffer" a link to the
  Buffer would load as a link to the argument.
- `contents` is a `Container` with the default state, as in the adapters
  (`docs/parrots/Buffer Adapters.md`). It holds the source of the slice when that source belongs to
  the slice alone, such as another Buffer Slice, and the objects inside it are copied, saved and
  loaded together with the slice (`docs/parrots/Object Ownership.md`).
- `OnClone` copies `range` and `hint` and connects the copy to the source of the original, as
  `PictureAdapter::OnClone` and `PrimitiveAdapter::OnClone` do. When the source lies inside
  `contents`, `Object::Clone` connects the copy again to the copy of the source. When the source
  lies outside the slice, such as a File on a board, the copy stays connected to it.
- `range` is saved as `"range": [begin, end]`, `kind` as `"kind"` with one of the names `"data"`,
  `"code"`, `"compressed"` and `"pointers"`, and `period` as `"period"`. An unknown name, or a
  period that does not fit in 32 bits, is reported on the slice with `ReportError` and leaves the
  field unchanged.

#### The toy of a Buffer Slice

The toy shows the selected bytes without text in a square with sides of 4 cm, and the cable of
`source` starts at its left side. It holds a `BufferUpload`, as the toys of the adapters do, so its
polling, its upload, its cadence and its borders are those of the toy of the Picture Adapter
(`docs/parrots/Buffer Adapters.md`):

- It locks the Buffer of the slice itself, so it shows the bytes that `lock` returns to every other
  reader.
- `OnPoll` polls the Buffer of the source. A slice over a File is therefore idle until the File
  changes or the monitor of the slice changes, which `SetRange`, `SetHint` and a new link of
  `source` bump. A slice over a source without a monitor computes a checksum of the shown bytes at
  every tick, with a wait that grows from 20 ms to 1 s while nothing changes.
- The bytes are uploaded unchanged as one `R8_UNORM` texture of rows of bytes, as a byte map when
  `period` is 0 and as a table of records when `period` is above 0. A slice with more rows than one
  texture of 8 MiB holds is shown as three ranges of rows: its start, its middle and its end. The
  shader in assets/buffer_slice.sksl gives every byte value the colour of the palette of its kind.

## Memory of another process

The bytes of a MemMeld are the local mirror. Every reader of them must handle three facts:

- A read of a mirror page that the target never wrote allocates that page in the memfd of the
  target, and a read of a page of a file mapping beyond the end of the file raises `SIGBUS`. The
  `AddressSpace` of a MemMeld and of a Cropped MemMeld therefore answers only runs of resident
  pages, so a reader of its regions reads no page that is absent.
- `mincore` reports whether a page lies in memory, not whether it lies within its file. For a file
  that the calling user neither owns nor may write, `mincore` reports every mapped page as
  resident, so a page beyond the end of such a file is not detected.
- The target can unmap or truncate memory between a test of residency and the read, so a read can
  still fault. A reader must catch the fault with `ERROR_RECOVERY_TRY`
  (`docs/parrots/Error Recovery.md`) and treat the bytes as absent. The toys of the adapters and
  of a Buffer Slice compute the checksum of their bytes inside `ERROR_RECOVERY_TRY` and keep
  their last textures after a fault; the copy of the GPU that follows reads the same pages without
  that protection (`docs/parrots/Buffer Adapters.md`).

## The Primitive Adapter

The display type of a value (`Text`, `Unsigned`, `Signed`, `Hexadecimal`) lives in an observer
object, `library::PrimitiveAdapter` (src/library_primitive_adapter.hpp), and not in the interface. A
Buffer gives bytes only; how they are shown is a property of the observer, so two observers of the
same bytes can show them differently, and the interface carries no state of any observer.

- The Primitive Adapter has an `InterfaceArgument<Buffer>` `buffer`, the `type`, the `size`, a
  `Text` interface `text` and the Command `cycle_type`. It shows at most `kMaxBytes` (8) bytes of
  the guard, and the low `size` of them, or all of them when they are fewer, form the value,
  one little-endian integer. `text_Impl::OnGet` formats the value by the type: `Signed` extended
  with its sign, `Unsigned` and `Hexadecimal` extended with zeros, `Text` as its bytes without the
  trailing zero bytes. The bytes above the value do not change what it shows.
  `text_Impl::OnSet` parses the text and clamps the number to the range of the value for the type
  (an 8-bit `Signed` value to -128 to 127, an 8-bit `Unsigned` or `Hexadecimal` value to 0 to
  255); of a `Text` it takes at most `size` bytes. It writes the result into all bytes that
  it shows through a `BufferGuard`, extended with the sign for `Signed` and with zeros otherwise,
  when the locked buffer is `writable` and has bytes. `cycle_type` changes only the type and keeps
  the bytes, so the same bits are then shown in the next type.
- `size` is `kMaxBytes` for a free Primitive Adapter and for the Primitive Adapter of a Register, so
  their value is all bytes that they show and no byte outside it is written.
  `Instruction::UpdateToC` sets it to `mc::ImmediateSize` of the opcode, so the 8 bytes of the
  immediate hold a value of the size of the immediate, and `getImm()` equals the value in the type
  in which it was typed. `size` is not saved: an Instruction sets it from its opcode when the opcode
  is loaded. `PrimitiveAdapter::OnClone` and the copy constructor of the Instruction copy it with
  the type.
- `Register` and `Instruction` each own their Primitive Adapter through
  `Owned<PrimitiveAdapter> primitive_adapter` (`docs/parrots/Object Ownership.md`), connected to
  their own buffer. A Register makes it in its constructor. An Instruction has a Primitive Adapter
  and the Buffer entry in its table of contents only when its opcode has an immediate
  (`mc::ImmediateSize` above 0). `Instruction::UpdateToC` makes or drops both whenever the opcode
  changes, so an Instruction without an immediate shows no field for it. The saved `"opcode"`
  precedes `"immediate_mode"` and `"operands"`, so the Primitive Adapter exists before its type is
  read, and the operands are parsed with that type. An Instruction without a Primitive Adapter saves
  and loads its condition codes, which are immediate operands too, as `Unsigned`, and does not lock
  its buffer for saving, because `buffer.Bind()` reads the slot of the Buffer in the table of
  contents. The Primitive Adapter saves its own type under `"value_type"`, because `"type"` is the
  key of the object type.
- `Interface::MakeController` (src/interface.cpp) makes a free Primitive Adapter connected to a
  Buffer, so a Buffer option dragged out of a menu becomes a Primitive Adapter. The four names of
  the types are one array, `PrimitiveAdapter::kTypeNames`, which the Primitive Adapter and the
  Instruction use for saving.
- `library::PrimitiveAdapterToy` (src/library_primitive_adapter.hpp) is the one toy of a Primitive
  Adapter. It is an `ObjectToy`: `PrimitiveAdapter::MakeToy` makes it for a free Primitive Adapter,
  and `RegisterWidget` and `Instruction::Widget` hold one for the Primitive Adapter that their
  object owns and only forward `Poll` to it. `Instruction::Widget` makes its toy in its constructor
  when the Instruction has a Primitive Adapter; no path changes whether the opcode of an Instruction
  with a widget has an immediate. The toy holds the `size` that it observed as its number of bytes,
  the white background, the type button and the start of the cable. Its child
  `PrimitiveAdapterToy::TextField`, a `TextFieldBase`, reads and writes through the Primitive
  Adapter's `text`, draws the text and maps the caret, with the font of the type that its toy shows.
  The type button lies in front of the text field, so that a press on it cycles the type instead of
  placing a caret.
- The fonts and the sizes are parameters of the class `PrimitiveAdapterToy`, the same for every toy.
  `GetFont` gives one font per display type. `VerticalMargin` and `Height` follow from the fonts
  alone. `Width` follows from the fonts and the number of bytes, and gives the width that the
  widest value of every display type needs; the widths for 0 to `kMaxBytes` bytes are computed
  once. `CoarseBounds` computes the bounds of a toy from its number of bytes. `RegisterWidget` and
  `Instruction::Widget` lay out their own parts with `CoarseBounds` of their toy and with
  `VerticalMargin`.
- The toy wakes itself. `Toy::Poll` compares the monitor of the Primitive Adapter, which a change of
  the type and a new target of the argument bump. `OnPoll` compares the monitor of the shown Buffer,
  a pointer that `Tick` takes from the target of the argument whenever that target changes, so that
  polling needs no lock, no pointer traversal and no cast. `Tick` wakes the text field, marks it for
  redrawing when the type changed, and reads `size` again from the Primitive Adapter, which it holds
  already, without a `BufferGuard`; when that number changed, the shape of the toy and of the text
  field is computed again. The constructor reads `size` first. A Buffer without a monitor gives a
  null pointer; while such a Buffer is shown, `Tick` asks for the next frame.

## Known limits

- The Primitive Adapter sets `written` before it parses the text, so a text that changes nothing
  still wakes the toys of the registers, encodes an Instruction again, or writes a File to its disk
  file and decodes it again.
- `Assembler::buffer_Impl::OnUnlock` wakes only the Registers in `Assembler::regs`, as
  `RefreshState` does.
- The printer shows `getImm()`, which keeps the form in which the value was typed: 255 typed as
  `Unsigned` into the 8-bit immediate of `add rax, imm8` shows `255`, while the CPU adds -1.
  `cycle_type` keeps the bits, so -1 typed as `Signed` and cycled to `Unsigned` shows `255` in the
  field and `-1` in the printed text.
- A free Primitive Adapter connected to the Buffer of an Instruction has `size` 8, so it shows and
  writes all 8 bytes of the immediate, and a value larger than the immediate reaches `getImm()`,
  of which the encoder writes only the low N bytes.
- The Primitive Adapter shows only the lowest 8 bytes of a buffer. The type of the Primitive Adapter
  of a Register is not saved.
- No provider uses the notification Command.
- The `lock` of a File stops no writer: `File::Append`, which a Data Offer transfer calls on a worker
  thread (src/library_data_offer.cpp), can move `contents` to new memory during a guard, and the
  guard then reads and writes freed memory. `File::buffer_Impl::OnLock` has a TODO for it: taking
  `File::mutex` there would exclude `Append`, and would also block every other user of the mutex
  while a guard exists.
- The Assembler's buffer has no monitor, so a Primitive Adapter connected to it ticks in every
  frame.
- An observer that reads the bytes of a MemMeld without its `AddressSpace`, such as a Picture
  Adapter or a Primitive Adapter over a MemMeld or over a Cropped MemMeld whose bytes are the whole
  local view, reads pages that are not resident, with the effects described in "Memory of another
  process".
- A Buffer Slice over a source with an `AddressSpace` shows only the first resident run at or above
  the start of its range, also when further runs lie inside the range.
- The toy of a Buffer Slice with more rows than one texture of 8 MiB holds shows three ranges of
  them, and a table with records longer than the largest texture side shows the first bytes of each
  record. A write to a byte that is not uploaded changes no texel and draws no red border.
- `find_lower_bound` of a MemMeld asks `mincore` about every page between the address and the next
  resident page, so a query above a large mapping without resident pages calls `mincore` once per
  1024 pages of that mapping.
- A register write while the thread is in the prologue reaches only the registers that the prologue
  has not loaded yet: the other registers are in the CPU already, and the epilogue writes them over
  `regs`.
- A change of the instruction while the thread is in the prologue or in the C++ code of `Execute`
  does not move the thread, so a `Cancel` there does not end the execution.
- A `Cancel` while the thread is held moves the thread to the epilogue and keeps it held. The
  execution ends at the next call, which finds the thread in the epilogue.
- `Pause` holds nothing while no code runs, and a call that finds the thread in the epilogue waits
  for the end of the execution. An execution that starts after that and before the `unlock` of the
  guard runs during the guard, and the `unlock` after a write replaces all of its registers with the
  copy that `lock` read.
- Two guards of the same Assembler on two threads do not exclude each other: the `unlock` of the
  first releases the thread while the second guard exists, and the `unlock` of the second after a
  write replaces the registers that the machine code produced in between.
- The mutex is free while a call waits for the end of an execution, so another execution can start
  before the call takes the mutex again; the call then also waits until that execution has ended.
- `UpdateCode` stops and releases the thread with its own signal and context and does not test
  whether the thread is held. On Windows the member `context` of a held thread then keeps the
  instruction pointer from before `UpdateCode`, and the next call writes it back into the thread.
- On Windows, a call uses the member `context` without testing whether `GetThreadContext`
  succeeded; a failure is only appended to `status`.
