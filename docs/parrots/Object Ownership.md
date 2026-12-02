# Object Ownership

## Problem

An Object can be held by several owners at once: a Location on every board that shows it, a
Timeline for each of its tracks, a Program Launcher for its launch. Objects need to find their
owners: to reach the boards they are placed on and to wake the connection widgets of the boards
they appear on. Scanning every board for the owner does not scale to the intended size of Automat
(millions of objects, most of them nested inside others), and a scan needs a global lock.

## Owner links

Structural ownership is expressed with `Owned<T>` (src/object.hpp). An `Owned<T>` holds a
`Ptr<T>` and is at the same time a node in an intrusive circular list kept by the owned object
(`Object::owners`). The node records the owning Object, so the owned object enumerates its owners
through `Object::Owners()` in constant time per owner. The link registers itself when it receives
a target, unregisters itself when it loses the target or is destroyed, and re-registers itself in
place when it is moved, so links can live in a `deque` or a `Vec` whose elements shift. Links are
not copyable, because a copy would register the same owner twice. Unlike `Ptr`, a link is not
trivially relocatable.

Owners are listed in the order in which they took the object. All owners are equal peers: no owner
has a role that the other owners lack, and no operation reorders the list. `Object::Locations()`
walks up from the object through `Object::Owners()` and returns every Location that owns the object,
either directly or through containers, such as the Timeline that owns a track. The walk stops at
each Location and visits every object once, so an object that is reached through several paths or
through a cycle of containers yields each Location once. `Object::AnyLocation()` returns one of
these Locations, or null when the object has none. `Board::LocationOrNull` returns the owner
Location that belongs to the given board. These queries need no scan of `engine.boards`.

Because no Location is preferred, each caller chooses the Locations that fit its purpose. A change
that concerns every board, such as a scheduled update of observers or the invalidation of
connection widgets, is applied to every Location from `Object::Locations()`. A new object that
belongs next to an existing object, such as a missing argument target or a window opened by a
launch, is placed next to `Object::AnyLocation()` on its board, or on the default board when the
existing object has no Location. A Gear between two objects is placed on a board that shows both
objects when such a board exists (`MakeGearBetween`, src/sync.cpp). Timers are keyed by the Object
(src/timer_thread.hpp), so an object on several boards has one schedule.

The structural holders are `Location::object`, `Board::locations`, `Board::wallpaper`
(docs/parrots/Boards.md), `Timeline::tracks`, `ProgramLauncher::launch`,
`Register::primitive_adapter` and `Instruction::primitive_adapter`, the Primitive Adapter that a
Register owns and that an Instruction owns when its opcode has an immediate
(docs/parrots/Buffer.md), and `Container::State::items`, the objects of every container with the
default state (see Containers below). Every other reference to an Object stays a `Ptr`: locals, task
targets, the locations dragged by a pointer, prototypes, the results of an owner walk. A `Ptr` keeps
an object alive without becoming its owner, so an object held only by temporaries reports no owners.
A holder becomes an `Owned` link exactly when a query for the object's owners should find it.

## Containers

The `Container` interface (src/container.hpp, src/container.cpp) lets generic code visit, insert
and extract the objects that an Object owns without knowing the type of that Object. Its table
has three entries: `each` visits the owned objects, `insert` adds an object, and `extract` removes
an object and returns it. `PickUp` (src/object.cpp) uses `extract` to take an object out of the
container that holds it and wraps the object in a new Location when it is not a Location already.

### Containers with the default state

An interface definition that provides none of `OnEach`, `OnInsert` and `OnExtract` receives the
default state, `Container::State`: a mutex and a list of `Owned<Object>` links. The three table
entries are then the default implementations, so an Object declares such a container with a
`DEF_INTERFACE` block that has an empty body. `has_default_state` in the table is true for these
containers.

The default `each` copies the list as `Ptr`s under the mutex and calls the callback after it has
released the mutex. The callback may therefore extract objects, walk owners or clone objects
without a deadlock.

The default `insert` refuses a null object, an object that the container already holds, and an
object whose insertion would close a cycle of ownership. A cycle is detected by walking up from the
container through `Object::Owners()`, including Locations and Boards, and looking for the inserted
object. Cycles are refused because the objects of an ownership cycle keep each other alive and are
never destroyed.

### Custom containers

An interface definition that provides any of `OnEach`, `OnInsert` and `OnExtract` is a custom
container. It keeps its objects in typed members of its Object, such as `Owned<T>` links, and the
interface definition derives from `Container::EmptyState` instead of `Container::State`, so the
interface adds no bytes to the Object. A table entry without its handler stays null:
`Container::Each` then visits no objects, `Container::Insert` and `Container::Extract` return false
and null, and `Container::CanInsert` reports whether insertion is possible.

### Saving and loading

Only the containers with the default state are saved, because a custom container stores its
objects in members that its Object saves together with the rest of its state.
`ObjectSerializer::Serialize` (src/object.cpp) writes a `"containers"` member that maps the name of
every non-empty container to the names of its objects. The objects are written as top-level
entries of the file with their own state, links and containers. An object that is owned both by a
Location and by a container is therefore written once. `LoadState` (src/persistence.cpp) creates
every object in its first pass and inserts the named objects into their containers in its second
pass, so such an object is loaded as one object with both owners. The containers keep the loaded
objects alive after the deserializer releases its references.

### Copying

`Object::Clone` (src/container.cpp) copies an object together with the objects inside its
containers with the default state. Each subclass implements the protected `Object::OnClone`, which
copies one object and leaves the containers of the copy empty. `Clone` is not virtual and
`OnClone` is protected in `Object`, so code that refers to an object as an `Object` copies it only
with `Clone`, and every such copy includes the objects inside its containers.

An object whose table of contents has no container with the default state is copied by one call
of `OnClone`. `Clone` allocates no map for it and leaves its links as `OnClone` made them, so the
copy of such an object costs one scan of its table of contents and the call of `OnClone`.

For any other object, `Clone` calls `OnClone` and then copies every object that the containers with
the default state hold, directly or through other such containers, into the matching containers of
the copies. It walks the containers of the copied subgraph breadth first and keeps one local map
from every original object to its copy. An object that several containers of the subgraph hold is
copied once and inserted into each copied container. One map for the whole subgraph is necessary
for links that cross several levels of nesting and for objects that several containers share.

After the objects are copied, the links of every copied object are connected again. A link whose
target was copied is connected to the copy of the target. A link of an inner object whose target
lies outside the subgraph is connected to the same target, unless the `OnClone` implementation of
the inner object has connected it already. The links of the outermost object that leave the
subgraph are left as its `OnClone` implementation made them.

An `OnClone` implementation that copies objects outside of containers, such as `Board::OnClone`,
copies each of them with `Clone`. These calls may run inside another call of `Clone`, for example
for a Board inside a container. Every call keeps its own map, so the containers of those copies are
copied as well.

## Locking

Every object carries a one-byte spinlock (`Object::owners_lock`, `SpinLock` in
src/spin_lock.hpp) that guards only its owner list. The lock lives in the padding after
`Object::suspended`, so it costs no memory. A per-object lock was chosen over `engine.mutex` for
three reasons.

- Every query reads one object's owners. The object's cache line is in use anyway, so the lock
  costs one uncontended atomic exchange, and queries on different objects from the worker
  threads, the timer thread and the UI thread never contend on a shared line.
- A spinlock cannot be taken recursively, so no callback can run under it. `engine.mutex` is
  recursive because board mutations happen inside connection callbacks; the owner list must not
  inherit that.
- Each link belongs to the list of its target, so it is guarded by the target's lock alone. No
  operation takes two owner locks. Walking up a chain of owners is done hand over hand: lock the
  child, copy the owners out, unlock, then lock the parent.

`Object::Owners()` copies the owners out as `Ptr`s under the lock and returns them; callers work
on the copy, never inside the lock. An owner is taken with `IncrementOwningRefsNonZero`, the same
operation `WeakPtr::Lock` uses. An owner whose reference count already reached zero is being
destroyed on another thread: its destructor is blocked in the link's unlink on this very lock, its
memory stays valid until the destructor completes, and the walk skips it.

The critical sections consist of pointer writes only. The lock spins a few dozen times and then
yields.

`engine.mutex` guards `engine.boards` and the order of every board's `locations`. It does not answer
ownership questions.

## Object destruction

An object is destroyed only after its last `Ptr` is released, and every link holds one, so at
destruction the owner list is empty. `Object::~Object` asserts this.
