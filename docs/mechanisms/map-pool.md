# How a map's index takes its memory: one pool per map, and no zone for a scalar

`msgpack_class.h` (`msgpack_detail::Pool`, `PoolAllocator`, `PoolIndex`, `MsgPack::Body`), `msgpack_init.h`
(`_init_map`), `msgpack_modify.h` and `msgpack_ctor.h` (the writes that build objects). Tests:
`test/alloc_test.cc` (counts, allocations equal frees), `test/map_pool_test.cc` (lifetimes by value, for
AddressSanitizer and ThreadSanitizer).

## The model

Ownership is the one `MsgPack` always had; only where the memory comes from changes. A map's index (its
`std::unordered_map` of key and value bodies) takes the bodies' control blocks, its hash nodes and its bucket arrays
from a pool of its own, `msgpack_detail::Pool`:

```text
map body ── map (PoolIndex) ──hold──> Pool ── chunk ── chunk (one per capacity step) ── ...
                │                      ^
                └─ entry: key, value ──┘ each pooled allocation is one count (_live)
```

- **Chunks follow the map's capacity.** `_init_map` makes the pool at the map's first key: one `operator new`
  for the pool's header and a first chunk sized for the map's capacity (two `allocate_shared<Body>` control
  blocks and a hash node per key, and a bucket array of bit_ceil(max(4, capacity)) pointers with half again for
  a library that rounds to a prime, `Pool::estimate`). A decoded map's capacity is its size, so a map of k keys
  indexes in one allocation and holds nothing for keys it does not have. Each time the capacity grows (by
  `MSGPACK_GROWTH_FACTOR`, as the entries' storage does) `Pool::grow` adds the keys it adds and the larger
  bucket array to the next chunk, which is made when the room left runs out: k puts into a new map take at most
  one chunk per capacity step (4, 6, 9, 13, ...), a decoded map given one put one more for its new capacity's keys,
  and an erase and a put that grow the capacity take none while the free lists serve. A request the estimate
  did not foresee gets a chunk of its own size, and the bump keeps the room it had.
- **Free lists for single objects.** A freed control block or node goes on its size's free list
  (`Pool::deallocate`), which the next allocation of that size pops: erase-and-put and refills reuse memory.
- **Buckets only grow.** A fill rehashes only when bit_ceil(max(4, capacity)) is over the bucket count. A map
  refilled smaller (an overwrite through `put`, `_deinitialize`) keeps its peak array; an outgrown array stays in
  its chunk until the pool goes. Growth doubles, so those arrays sum to under the peak one, and a pool's memory is
  bounded by its map's peak. A shrink would strand one array per shrink-and-grow refill and chain chunks without
  bound. A power-of-two count also lets libc++ mask a hash instead of dividing it (libstdc++ keeps its primes).
- **A scalar needs no zone.** A root born a nil, a boolean, a number or undefined (so also `MsgPack()`,
  `MsgPack::MAP()` and `MsgPack::ARRAY()` before their first element) keeps its object inline in `_root` and its
  `_zone` empty. `Body::zone()` makes the zone at the first write that needs storage (a string, a map's or an
  array's entries, a key's bytes); `Body::make_object()` builds every written object, keeping a scalar out of the
  zone, a copy of one too. Undefined is found by its bytes (an ext of type 0 and one zero byte), since each
  translation unit has its own `::undefined` pointer and a linker may merge or not merge their literals, and the
  value is re-pointed at the static marker, so nothing it keeps points into the source. A node's zone is never
  empty: its parent has storage, so it has a zone.

## Ownership

| Link | What it owns | Why it closes no cycle |
|---|---|---|
| A table entry's key and value (`MsgPack`, a `shared_ptr` to the body's own control block) | the body | points down |
| A value's `_key` | its key's body | a key owns no value |
| `_parent` | nothing: a `weak_ptr`, locked for path updates and root lookups | not owning, never dangles |
| `_zone` | the tree's zone, or nothing for a root born a scalar | a zone holds objects and older zones, never a body |
| The table's allocator (`PoolIndex`) | one count of its pool, the hold (`_held`), given back by `Pool::release()` when the table is destroyed | a pool owns only its chunks |
| Each pooled allocation (a control block, a node, a bucket array) | one count of its pool (`_live`), taken in `allocate`, given back in `deallocate` | as above |

The pool is the one new object and it owns nothing but its chunks, so a cycle would have to run through the body
links, which point down or are weak. The pool is destroyed exactly once, under its lock, when it is not held and
nothing allocated from it is live.

A part moved out of a map holds its control block, which holds a count of the map's pool, so the chunks live as long
as the map or any part of it: what a user holds never dangles. A kept part's `_parent` also pins its map's control
block, which lives in the grandparent map's pool, so a held part keeps two pools' chunks: memory only, released with
the part.

## Threads

The thread rule is the one `MsgPack` had: a tree is written by one thread at a time, and a part taken out of it is a
value of its own that any thread may read and release. The pool's count and free lists are under a spin lock
(`std::atomic_flag`), uncontended on the tree's thread, so the last count may go on any thread and the pool goes
with it there (`test/map_pool_test.cc`, `test_parts_released_on_other_threads`, under ThreadSanitizer).

## What it costs

Each pooled allocation takes the lock; per new key that is about 18 atomic read-modify-writes with the bodies'
own counts. A pool holds what main's per-node allocations held for its map's capacity plus one header and the
outgrown bucket arrays: the capacity runs at most `MSGPACK_GROWTH_FACTOR` (1.5) ahead of the keys, and freed nodes
return to the system only when the pool goes.

An 8-key first chunk (the pool's first form) held 5,632 bytes for every map of 8 keys or fewer: at C-wiki's peak
in Xapiand 2,113 such pools, 11.3 MiB, where main held 6.0 MiB for the same maps (Xapiand
`docs/perf/footprint-regression.md`, mechanism 2).

## Tests and mutants

| Rule | Test | Fails at |
|---|---|---|
| One allocation per map's first search; puts chain at most a chunk per capacity step; a scalar has no zone | `msgpack_alloc` (`map_pool`, `scalars`) | main: 3k + 1 per map, a zone per scalar |
| A pool holds at most its capacity's keys at a large map's per-key cost, plus a bucket array and a header, while a part keeps it past its document, and nothing once the part goes | `msgpack_alloc` (`pool_bound_after_document`) | an 8-key first chunk |
| A part keeps its pool | `msgpack_map_pool` (`test_parts_kept_past_their_map`), AddressSanitizer | `Pool::release()` destroying the pool while `_live` is not 0 |
| Allocations equal frees | `msgpack_alloc` (`balanced` around every case) | the table never giving its hold back |
| Buckets only grow | `msgpack_alloc` ("a value refilled with maps of alternating sizes") | a rehash to bit_ceil(capacity) on every fill |
| Undefined from another unit needs no zone | `msgpack_alloc` ("undefined with another unit's marker"), `msgpack_map_pool` (its source freed, AddressSanitizer) | undefined found by the marker's address |
| Releases on any thread | `msgpack_map_pool` (`test_parts_released_on_other_threads`), ThreadSanitizer | `Pool::lock()` taking no lock |
