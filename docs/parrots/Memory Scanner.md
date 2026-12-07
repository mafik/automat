# Memory Scanner

## Problem

A Buffer can hold megabytes of memory of several kinds: pictures, tables of records, series of
samples, text, machine code, compressed data, tables of pointers and empty memory. A user who looks
at such memory wants the parts that hold something, each part shown by the adapter that fits its
kind (`docs/parrots/Buffer Adapters.md`), in the order of their addresses. The memory changes while
it is shown, so the analysis runs again and again and must take a bounded time. The objects that the
analysis produces must stay the same objects while the memory that they show keeps its kind, because
their toys and their connections belong to these objects.

## Solution

`library::MemoryScanner` (src/library_memory_scanner.hpp, src/library_memory_scanner.cpp) is an
Object with three interfaces:

- `memory`, an `InterfaceArgument<Buffer>` that is connected to the scanned Buffer.
- `scan`, a Command whose `OnRun` runs one pass every time it is called. A caller that wants a
  pass on a worker thread schedules this Command, and `PollResults` schedules it when the results
  are older than its caller accepts.
- `results`, a `Container` with its own `OnEach` and `OnExtract` and without `OnInsert`. It yields
  the adapter objects of the last pass in the order of their addresses.

A result is one of these objects:

- A `library::BufferSlice` of the scanned Buffer with a `BufferHint::Kind` for bytes (`Data`,
  `Code`, `Compressed` or `Pointers`) and a `period` of 0.
- A `library::BufferSlice` of a table of records with the hint kind `Data` and the size of one
  record as its `period`.
- A `library::TextAdapter` with a `TextFormat::Encoding`, a `library::PictureAdapter` with a
  `PictureFormat` or a `library::SamplesAdapter` with a `SamplesFormat`. Its `contents` hold the
  Buffer Slice of its bytes, and its `buffer` argument is connected to that slice.

The scanner owns each result through an `Owned<Object>` link (`docs/parrots/Object Ownership.md`),
so a result lists the scanner among its owners.

The header exports only the object, its constants (`kProbeBudget`, `kMaxResults` and
`kCacheTTL`), the `Results` type and `PollResults`. The probes, the classes, the groups, the
pieces and the cache of adapters are private to the .cpp file: their types lie in an anonymous
namespace. No code outside the file depends on the analysis, so the analysis can change without
changes elsewhere. The constants are not parameters of an object, so a pass reads no setting that
another thread could change during it.

`MemoryScanner::State` holds only the data that outlives a pass: the cache of probe classes, the
cache of empty groups, `scan_scheduled`, the cache of adapters, the published `Results` and the
record of the last pass (`last_target`, `last_monitor`, the extraction generations and
`last_scan_at`). The arrays of a pass (the regions, the probes, the groups, the finds, the pieces,
the arrays of the joins and the scratch arrays of the analyses) are local variables of
`scan_Impl::OnRun`, so no memory is held for them between passes. The first pass allocates the
caches of probe classes and empty groups, so a scanner that never runs a pass, such as a prototype,
allocates no cache. A pass allocates the scratch array of 512 KiB (`scratch`) when an analysis of
pictures, tables, sample runs or text edges first reads memory, and the two arrays of the picture
analysis (`scan` for the block differences at every candidate row stride and `columns` for the sums
and flags of byte columns) when the first anchor of a picture is analysed. The analysis of a number
series reads its one probe into an array on the stack, and so does the record size of a table for a
probe without `best_lag`. A pass whose analyses all reuse cached adapters or hit cached empty groups
allocates none of these arrays.

## Published results

`MemoryScanner::Results` is a reference-counted list of the adapters of the active cache entries,
in address order. `MemoryScanner::State::latest_results` holds the current list under
`results_mutex` and is never null. A published `Results` is never changed: a pass and `OnExtract`
build a new one and replace `latest_results`, so every holder of an older one keeps a complete and
consistent list. A pass builds a new `Results` only when the set of active adapters changed. A
pass that finds the same adapters keeps the current `Results`, so a caller tells whether the
results changed by comparing the addresses of two `Results`. The pass and `OnExtract` release the
replaced `Results` after they release `results_mutex`, because it can hold the last references to
adapters.

## The results container

- `OnEach` takes the current `Results` from `PollResults()` and calls the callback for each of its
  adapters. It copies no adapter and schedules no pass. The `Results` stays alive while the
  callbacks run, so a callback can call `Extract` or `Each` of the same scanner without a deadlock
  and without a change of the list that `OnEach` walks.
- `OnExtract` removes the entry of an active result from the cache, releases its `Owned<Object>`
  link, increments `extract_generation`, publishes a `Results` without the object, wakes the toys
  of the scanner and returns the object. The extracted object keeps its Buffer Slice and its link
  to the scanned Buffer. The next pass makes a new adapter for the same memory, because the cache
  no longer holds the extracted one.
- Without `OnInsert` the table of `results` has no default state (`has_default_state` is false).
  `Object::Clone` copies no results, and the serializer writes no `"containers"` member for them,
  so the results are transient. `OnClone` makes a scanner that is connected to the same Buffer and
  has an empty state.

## When a pass runs

`scan_Impl::OnRun` runs a whole pass every time it is called. It holds `scan_mutex` for the whole
pass, so passes do not overlap. It reads the time `started_at` right after it takes `scan_mutex`
and before it reads any memory, so every byte of the pass is read at `started_at` or later. The
commit stores `started_at` in `last_scan_at`, so the published results show the memory as it was at
`last_scan_at` or later.

- When `memory` is not connected, every cached adapter becomes inactive and leaves the results, and
  inactive entries older than `kCacheTTL` are removed. `last_target`, a `Linked<Buffer>` that
  holds no reference, still identifies the last Buffer, so a Buffer that is connected again within
  `kCacheTTL` gets its cached adapters back.
- When the connected Buffer is another object or another interface than in the last pass, the pass
  matches no cached entry and replaces the whole cache atomically at the commit, so `adapter_cache`
  and `latest_results` stay consistent while the new Buffer is scanned.
- The pass reads the monitor of the Buffer and `extract_generation` before it reads memory and
  records both at the commit, so a write or an extraction during a pass leads to another pass.

`PollResults(min_freshness)` returns the current `Results` and schedules the `scan` Command when a
pass is needed:

- With `min_freshness` at `time::kZeroSteady`, the default, it only reads `latest_results`. It
  neither looks at `memory` nor schedules a pass, so `OnEach` does not start passes.
- Otherwise a pass is needed when `memory` is not connected and the results are not empty, when
  the Buffer or its interface differs from the last pass, when no pass with the Buffer has
  committed, and when an extraction happened after the start of the last pass. For a Buffer with a
  monitor a pass is needed when the monitor differs from its value at the last pass, at any
  `min_freshness`, because the monitor reports every change. For a Buffer without a monitor a pass
  is needed when the last pass started before `min_freshness`.

`PollResults` schedules a needed pass only when its exchange of `scan_scheduled` from false to true
succeeds. The pass clears `scan_scheduled` after its commit and before it wakes the toys, on every
way out of `OnRun`, so the poll of a woken toy can schedule the next pass. At most one scheduled
pass therefore waits or runs at a time. A poll that needs a pass while another pass is scheduled
schedules nothing, and a later poll schedules again when that pass did not give the results that
it needs.
`PollResults` reads the connected Buffer and its monitor before it takes `results_mutex`.

## The flow of a pass

### Regions

The pass takes a `BufferGuard` of the connected Buffer only to collect the memory, and ends it
before it reads any byte, as the toys of the adapters do. It keeps a `Ptr<Object>` of the object
of `guard.buffer`, which owns the bytes also when the lock was passed on (a Cropped MemMeld passes
it on to its MemMeld), so the memory stays allocated until the pass ends. The scanner writes
nothing, so it needs no lock while it reads.

- When the Buffer has an `AddressSpace` (`AddressSpaceOf`), the pass walks `find_lower_bound`
  from address 0 and stores every answered `AddressSpace::Region`, cut to start at the queried
  address. A MemMeld and a Cropped MemMeld answer runs of resident pages, so the pass reads no page
  that is not resident (`docs/parrots/Buffer.md`).
- Otherwise the bytes of the guard form one region at address 0, so the addresses of the pass are
  offsets into the bytes.

Every read goes through one function, `ReadFromRegion`, which receives the region of the read.
Every probe, group and find stores the index of its region, so a read needs no search. The function
copies bytes of that region only, with one `memcpy` inside `ERROR_RECOVERY_TRY`
(`docs/parrots/Error Recovery.md`). A region without data, an address outside the region and a read
that faults give no bytes.

### Probes

A probe is a read of 512 bytes. When the regions hold at most `kProbeBudget * 512` bytes (4096
probes), probes lie side by side and every byte is read. Otherwise the probes lie at the addresses
of `SelectMemoryLandmarks` (src/memory_landmarks.hpp), which mostly survive maps and unmaps, so the
same memory is probed at the same addresses in the next pass. A refinement then places up to
`kProbeBudget` further probes between neighbouring probes of different classes in one region, by
bisection, at the address with the most trailing zero bits in the middle half of the gap, until the
gap is smaller than 4 KiB or 12 steps were taken.

The class of a probe is cached under its address, the hash of its bytes and the flag `executable`
of its region, in eight-way sets of `bit_ceil(kProbeBudget) * 4` entries. A probe whose bytes did
not change is not classified again, which saves most of the time of a pass. The class is a function
of the bytes and of `executable` alone, so the cache stays valid when the connected Buffer changes.

### Classification

A probe that returns no bytes is absent, and a probe that returns fewer than 64 bytes is other
data. Every other probe is classified by `Classify`, whose ordered rules decide on the first rule
that matches. `Classify` computes each statistic right before the first rule that reads it and
returns as soon as a rule of text, pointers or code matches, so a probe pays only for the statistics
of the rules up to its class. The first two rules return before any statistic is computed, because
they need only the flag `executable`, the share of zero bytes and the test for constant bytes. The
histogram of the bytes, the smoothness at strides of 1, 2, 3, 4 and 8 bytes and the byte columns at
strides of 2, 3, 4 and 8 bytes are computed next, because the rules of text, of float series, of
pictures and of integer series read them.

1. A probe of an executable region is code.
2. Constant bytes or at least 97% zero bytes are empty memory.
3. The rules for UTF-8 text, Latin-1 text and runs of words of text follow, in this order.
4. A probe is pointers when at least about a fifth of its 8-byte words lie in `[2^40, 2^47)` and
   are 8-byte aligned.
5. The rules for series of float64, of float32 and of monotone values follow.
6. The rules for UTF-16 text in either byte order follow.
7. A probe is a picture when neighbouring bytes at a pixel lag differ little.
8. A probe is an integer series by the statistics of its byte columns at a stride of 2, 4 or 8
   bytes, which also give its `SamplesFormat::Kind`.
9. A remaining probe is code by the share of common opcode bytes, by the rhythm of its byte columns
   or by signature instructions of other architectures; then a textured picture; then compressed
   data by its entropy; then a table by repeated bytes at a lag; otherwise it is other data.

The rates of equal bytes at lags of up to 256 bytes (`RepeatLags`) are the most expensive statistic.
Only the rules of step 9 after the share of opcode bytes read them, so text, pointers, series and
the pictures of step 7 never compute them. `RepeatLags` counts the equal bytes of one lag in a
vector of 16 one-byte counters and adds the counters once per lag. A lag compares at most 256 bytes,
16 bytes per step, so no counter exceeds 16. The record size of a table counts equal bytes in the
same way; it compares at most 512 bytes per window, so no counter exceeds 32.

The pointer test uses a fixed address window and no table of mappings, because a class that depends
on the scanned regions would make the cached class of a probe depend on the selection.

A probe that is not text, code, pointers or empty memory records the parameters that the analyses of
its group start from: the pixel size (the stride of 1 to 4 bytes at which neighbouring bytes differ
least) and the spread of its byte values (the mean absolute difference of two of its bytes). A
picture also records the byte column of a 4-byte stride that holds one value in the whole probe
(`constant_column`), which the per-column histograms of the probe give without another pass over its
bytes. A probe whose rules computed the rates of equal bytes records the shortest lag whose rate is
at least 90% of the best rate (`best_lag`). The other probes record 0, and the table analysis
computes the lag of such a probe from its bytes when it needs it.

A probe that is not text, code, pointers or empty memory is then tested for sound samples (block
`Sample test`). The test first looks for a stretch of 64 plausible float32 values with 32 non-zero
values, and only a probe with such a stretch runs the float32 test, because the float32 test cannot
succeed without one. A probe without a float32 run continues with int16 values. The count of
non-zero int16 values, the sum of the values and the sum of their absolute values are computed once,
and a probe with fewer than 32 non-zero values ends there. Then the test computes whether the probe
looks like text (the share of printable bytes from the histogram of the probe, and the count of
UTF-8 pairs only when that share does not decide) and whether one channel is zero in the whole
probe. These serve both the cheap rejection, which runs only for a probe without a float32 stretch,
and the int16 test. The test records the `SamplesFormat` of the run with its number of channels, the
part of the probe that holds the run, and four times the largest step between neighbouring frames
(`sample_step_limit`).

### Groups

Neighbouring probes of one region whose classes have the same key (the kind, the text encoding and
a known sample kind) form a group. A run of one probe between two groups of the same key in one
region is joined with them, except when that group is empty memory. A boundary between two groups
lies at the address with the most trailing zero bits between their probes. A boundary between empty
memory and other memory is refined to 8 bytes by the run of the pattern word of the empty probe.
This search reads chunks of 4 KiB into an array on the stack and stops at the first word that
differs from the pattern, because it runs in every pass.

### Analyses of groups

The groups of pictures, tables, series and text, together with groups of other or compressed data
that have at least one probe with a sample format, are analysed, largest first, and every analysis
that finds something adds a find (an `AdapterKey` and the region of its group) to the finds of the
pass. Code, pointers, empty memory and absent memory are not analysed. A group that lies entirely
inside a find analysed before it is skipped when that find outranks or matches the analysis: a
picture skips the whole group, any find other than text skips the table analysis, and any find skips
the text analysis.

A group whose analyses read memory and found nothing, while no find overlapped its analysed range,
is recorded by a 64-bit hash of its range, its region range, its kind, its probe count and the
addresses, sizes and hashes of its probes and its neighbouring probes in the same region, in
four-way sets of 2048 entries (`empty_groups`). In a later pass over the same Buffer, a group whose
key matches `empty_groups` is skipped without reading memory, so groups whose analyses fail do not
re-run on every pass while their probes and neighbours stay unchanged. Changing the connected Buffer
clears `empty_groups`.

The analysed groups and the number of bytes that each may read are chosen before any analysis
reads. Groups are taken largest first while the sum of their allowances stays within
`max(kProbeBudget * 24 KiB, 96 MiB)`; the other groups become bytes pieces. The allowance of a group
is the sum of these parts (`AnalysisAllowance`):

- The edges of a picture, a table or text count the span to each neighbouring probe of the region
  plus 1 KiB, when that span is at most 64 KiB.
- A picture counts twice its analysed extent (from the probe before it to the end of the probe after
  it) plus 64 KiB, at most 1 MiB, and in addition 16 KiB for a record size and its edges.
- A table counts 16 KiB for its record size and its edges, text counts its edges, and a series
  counts one probe.
- Every group except text counts 160 KiB for each probe with a sample format, for at most 8 such
  probes.

A read beyond the allowance fails, and the analysis gives up that step. The allowances are fixed
before the analyses read, so the reads of one large analysis do not decide whether a small group is
analysed.

Every analysis first looks in the copy of the cache (see below) for an adapter that it would
reproduce, and it runs only when it finds none. A found entry is claimed: its key, with the range
and the format of the cached adapter, becomes the find together with the index of the entry, and
the analysis reads no bytes for it. The analyses of one group run in the order of the ranks by which
overlaps of finds are resolved (see below), highest rank first:

1. Pictures, for a picture group. Every unclaimed and unexpired cached picture that overlaps the
   group and overlaps a picture probe of the group with the pixel size of its format (1 for `Gray8`
   and `YUV420`, 2 for `Gray16`, 3 for `RGB24` and `BGR24`, 4 for `RGBX32` and `BGRX32`) is
   claimed. Then up to four anchor probes, chosen by the spread of their bytes (the 75th, 50th, 90th
   and 25th percentile among the picture probes of the group), start the detector, except an anchor
   that overlaps a find. The row stride is the lag of the best block match, checked against its
   divisors and multiples and corrected by a vote of blocks. The picture extends as long as its rows
   continue, found by doubling and bisection over rows, and its start and end are found where the
   difference between neighbouring rows changes. The first row is snapped to an aligned address,
   constant bytes at the ends of the rows reduce the width, and a gray picture followed by two
   chroma planes becomes a planar 4:2:0 frame. A pixel of 3 bytes is reported as `RGB24` and a
   pixel of 4 bytes as `BGRX32`.
2. Sample runs, for every group except text. Up to 8 probes with a sample format that do not overlap
   a find are tried. An unclaimed and unexpired cached samples adapter of the same
   `SamplesFormat::Kind` that overlaps the probe and lies inside its region is claimed. Otherwise
   frames are taken forward and backward from the probe, at most 64 KiB away, as long as each step
   stays within the step limit of the probe.
3. Number series, for a series group with a known sample kind that no find overlaps. An unclaimed
   and unexpired cached samples adapter of that kind that overlaps the group by at least half of the
   larger range, or that contains its only probe, is claimed. Otherwise the group becomes samples of
   that kind, with two channels when neighbouring values of its middle probe differ more than twice
   as much as values two apart.
4. Tables, for a table group, or a picture group without a picture, of at least 8 KiB that no find
   covers. The sample run that step 2 finds for a table group can cover the group, and a sample run
   outranks a table, so such a group is not analysed for a table. An unclaimed and unexpired cached
   table that overlaps the group by at least half of the larger range, or that contains the only
   probe of the group, is claimed. Otherwise the record size named by most probes (their `best_lag`)
   is checked by the rate of equal bytes at that lag, compared 16 bytes at a time, against the lags
   around it, against its divisors and against its multiples, in up to eight windows. A picture
   probe without `best_lag` names the lag that `RepeatLags` gives for its bytes, read within the
   allowance of the group. The ends of the table lie where that rate changes, searched up to the
   neighbouring probes. A table has at least 16 records.
5. Text, for a text group. An unclaimed and unexpired cached text adapter of the same encoding that
   overlaps the group by at least half of the larger range, or that contains its only probe, is
   claimed. Otherwise the edges of the text are searched: from the first and the last probe of the
   group, units of the encoding are tested up to the neighbouring probe, at most 64 KiB, and the
   text extends while the units are text. The search does not enter empty memory, another region, or
   a neighbouring text group of another encoding.

A probe overlaps a find when any of its 512 bytes lies in the find. The cached pictures, the anchors
of pictures and the sample runs test the whole probe and not its address, because the first probe of
a picture or of a run usually starts before it. A test of the address alone would start a new walk
of 64 KiB from the first probe of every cached sample run in every pass.

Memory whose contents change in every pass but keep their kind, such as the frames of a video, a
buffer of sound or a table of records, therefore costs only the classification of its changed
probes, because the analyses of its cached finds do not run.

### Overlaps of finds

Finds of different analyses can overlap, and a claimed find has the range of its cached adapter.
The pass resolves the overlaps before it makes pieces:

1. Sample runs of one format that touch or overlap are joined.
2. The finds are ordered by rank (pictures, then samples, then tables, then text) and, among equal
   ranks, larger first. A find that overlaps an accepted find is dropped, except text, which is
   trimmed to the longer side of the overlap and dropped when fewer than 64 bytes remain.

A claimed find that is dropped or joined releases its cache entry, so another piece of the pass can
match the entry. A claimed text find that keeps less than half of the range of its cached adapter
after trimming releases its entry too and is matched again like a new find.

### Pieces

The finds and the parts of the groups that no find covers become pieces in address order. The part
of a group that no find covers becomes a bytes piece with the hint kind of the group: `Code`,
`Compressed` and `Pointers` for these kinds, and `Data` for pictures, tables, series, text and other
data without a find. A bytes piece of fewer than 64 bytes next to a find is dropped. Neighbouring
bytes pieces of the same hint kind in one region form one piece. A piece does not span two regions,
because a Buffer Slice over an `AddressSpace` shows one region only (see below). Empty and absent
groups become nothing.

When there are more than `kMaxResults` (96) pieces, neighbouring pieces are joined into one bytes
piece, the cheapest join first: the join whose higher rank is lowest (bytes 0, text 1, tables and
samples 2, pictures 3), and then the smaller joined size. Pictures are therefore joined last. A
joined piece takes the hint kind of its larger part when that part is a bytes piece, and `Data`
otherwise, and it releases the cache entries of its parts.

### Adapters and their cache

`MemoryScanner::State::adapter_cache` holds one `CachedAdapter` per adapter: its `AdapterKey`, the
`Owned<Object>` link, the time when a pass last matched it (`last_seen`) and whether it is in the
results (`active`). An `AdapterKey` holds the kind of the find (`Bytes`, `Text`, `Table`,
`Picture` or `Samples`), the address range of the adapter and, in a union, the format of that kind:
the hint kind of bytes, the encoding of text, the record size of a table, the `PictureFormat` of a
picture or the `SamplesFormat` of samples. A find, a piece and the copy of an entry hold the same
`AdapterKey`, so a new entry takes the key of its piece unchanged.

After the joins, every piece without a claimed entry is matched against the entries that are still
unclaimed. An entry matches a piece when it is active or inactive for at most `kCacheTTL`, when it
has the kind and the subtype of the piece (the hint kind of bytes, the encoding of text, the pixel
layout of a picture or the sample kind of samples; a table has no subtype), and when the two ranges
overlap by at least half of the larger range. A piece that contains exactly one probe also matches
an entry whose range contains that probe. Among several matches the largest overlap wins, and then
the smallest symmetric difference of the ranges. The analyses use the same test for their cached
tables, number series and text, with the range of the group in place of the range of a piece.

- A matched or claimed entry keeps its object, its range and its format. Its `last_seen` is updated
  and it becomes active. Memory that changes into other memory of the same kind therefore keeps its
  adapter, which shows the new bytes because it reads the memory itself.
- A piece without a match gets a new adapter. A bytes piece gets a Buffer Slice with its range and
  `BufferHint{.kind = hint_kind, .period = 0}`, and a table gets a Buffer Slice with
  `BufferHint{.kind = Data, .period = record size}`. Text, a picture and samples get a Text
  Adapter, a Picture Adapter or a Samples Adapter with the format of the piece, and a Buffer Slice
  of the connected Buffer with the range of the piece in its `contents`.
- After all pieces, every entry that no piece matched becomes inactive and leaves the results.
  Inactive entries older than `kCacheTTL` (20 s) are removed, and their adapters are destroyed
  after `results_mutex` is released. The cache is sorted by the start of the range, so `Each`
  yields the results in address order.
- When the set of active adapters changed, the pass publishes a new `Results` and wakes the toys
  of the scanner.

A pass with a connected Buffer takes `results_mutex` twice. The first time, before it reads any
memory, it reads `extract_generation`, compares the Buffer with `last_target` and copies the cache.
The second time it commits the result. The copy (`CachedAdapterSnapshot`) holds, for every entry,
the address of the adapter object (`id`), its `AdapterKey` and whether the entry expired. The
analyses, the match and the creation of new adapters run on the copy without the mutex, so `Each`
and `Extract` do not wait for them. The commit finds the entry of every matched copy by its `id`,
updates it, makes the unmatched entries inactive and then adds the new adapters. An entry that
`Extract` removed after the copy is not found and is skipped, so its piece has no adapter until the
next pass makes a new one. That pass follows, because the extraction leaves `extract_generation`
ahead of the generation that the pass read together with the copy. The new adapters are added after
the search, so a new adapter that was allocated at the address of an extracted one is not taken for
it.

The kind decides the adapter, and the toy and the connections of a find belong to its adapter
object, so an adapter lives as long as the memory under it keeps its kind. A cached range is
not recomputed, because a range that follows the bytes in every pass would move the toy with every
change of the boundary, and because the analyses of other kinds read much more than one probe. The
time to live of inactive entries lets a find that disappears for a short time (a window that moves
away and back, a pass that classifies the memory differently, pages that are briefly not resident)
return as the same object.

## Buffer Slice over an address space

The scanner makes every adapter from a Buffer Slice of the connected Buffer with the addresses of
the piece. `BufferSlice::buffer_Impl::OnLock` (src/library_buffer_adapters.cpp) therefore reads its
`range` as addresses of the target when its source has an `AddressSpace`: it locks the source, asks
`find_lower_bound(range.begin)` and gives the part of that run that lies inside the range, or no
bytes when the run is empty, has no data or starts at or after the end of the range. Without an
`AddressSpace` the range selects offsets into the bytes of the source (`docs/parrots/Buffer.md`).
The scanner thus treats a File, an Assembler, a Buffer Slice, a MemMeld and a Cropped MemMeld in
one way and contains no code for any of them.

## Cost

The test memory of `MakeEveryKindMemory` (src/library_memory_scanner_test.cpp) is a flat buffer of
2 MiB with four pictures, a table, text in three encodings, two sample runs, a number series,
machine code and noise. In the fast variant on the development machine, the first pass took about
26 ms, a pass over unchanged memory about 0.6 ms, and a pass after a new picture, new sound and new
records about 6.9 ms, with every adapter reused and without allocating the scratch array on the
unchanged pass. In a dump of 517 MiB of the memory of a video player, the first pass took about
50 ms and passes over unchanged memory took about 11 to 13 ms, keeping the same 96 adapters across
passes.

## Known limits

- The scanner has no toy of its own; it is drawn by the default `ObjectToy`, and its results are
  seen only by code that walks `results` or calls `PollResults`.
- A cached adapter keeps its format. A picture whose stride or size changes while its probes keep
  their pixel size keeps the old `PictureFormat`, and a table keeps its record size.
- A group whose find becomes part of a joined bytes piece when the pass has more than `kMaxResults`
  pieces is not in `adapter_cache` and not in `empty_groups`, so it is analysed again in every pass
  and allocates the scratch array.
- The order of colour channels is not detected: a pixel of 3 bytes is always `RGB24` and a pixel of
  4 bytes is always `BGRX32`. The start of a `Gray16` picture can be found some bytes early; on the
  test memory it was found 32 bytes before the first row.
- A Buffer Slice over an `AddressSpace` shows the first run at or above the start of its range, so
  a piece made by a join that spans several regions shows its first region only.
- A cached adapter keeps its range. Memory of the same kind that grows or shrinks by less than half
  of the range keeps the old range, so a reused adapter and a new neighbouring adapter can overlap
  or leave a gap.
- The pass reads the regions after its guard has ended. A provider that moves its bytes in the
  meantime, such as a File whose `Append` reallocates its contents, leaves the pass with stale
  pointers; a fault is caught, and other reads see freed memory.
- Inactive entries expire only during a pass. While no poll needs a pass, for example while the
  monitor of the Buffer does not change, inactive entries and their adapters stay in the cache.
