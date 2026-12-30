# Architecture

`msgpack` has four layers. The extraction keeps them together because the boundaries are real but the use is one family.

```text
msgpack-c v1.3.0 headers
        |
        v
MsgPack value type
        |
        +--> xchange adaptors (RapidJSON, string_view)
        |
        v
RFC 6902 patcher over MsgPack
```

## Layer 1: msgpack-c core

`msgpack/` and `msgpack.hpp` are the vendored upstream `msgpack-c` v1.3.0 header set. Xapiand forked `msgpack/exception.hpp`, and this library preserves that fork: `msgpack::type_error`, `unpack_error`, `parse_error`, and the size-overflow errors all inherit `BaseException` from `exception.h`.

That choice is deliberate. Xapiand catches these exceptions through its own hierarchy, so swapping to stock `std::exception` types would change behavior.

## Layer 2: `MsgPack`

`msgpack.h` wraps `msgpack::object` with a JSON-like value API. Maps and arrays are lazily materialized into C++ containers when accessed, then written back into the underlying msgpack object storage. The original growth factors, reserve paths, undefined extension type, selector syntax, conversions, and serialize/unserialize format are preserved.

A value owns a `Body`: a `msgpack::zone` (the arena that holds the tree), the root `msgpack::object`, and the lazily built index of its maps and arrays. Every child of a map or array shares its parent's zone and root through `shared_ptr`, so a part taken out of a value keeps the whole tree alive. A root born a scalar (nil, a boolean, a number, undefined, so also an empty `MAP()` or `ARRAY()`) has no zone: its object is inline in the body, and `Body::zone()` makes the zone at the first write that needs storage.

**A map's index comes from one pool per map** (docs/mechanisms/map-pool.md). The key and value bodies' control blocks, the hash nodes and the bucket arrays of a map's index are allocated from a `msgpack_detail::Pool` the index holds: its first search makes one allocation, a chunk for the map's capacity (k keys for a decoded map), and each growth of the capacity chains one chunk for the keys it adds. Ownership is unchanged, and every link owns or is weak:

| Link | What it owns |
|---|---|
| A table entry's key and value | the body (its own control block, in the pool) |
| A value's `_key` | its key's body |
| `_parent` | nothing: a `weak_ptr` |
| `_zone` | the tree's zone (none for a root born a scalar) |
| The table's allocator (`PoolIndex`) | one count of its pool, given back when the table goes |
| Each pooled allocation | one count of its pool, given back when it is freed |

The pool owns only its chunks, so it closes no cycle, and it goes with its last count, on whichever thread gives that back: a part moved out of a map keeps the map's chunks alive until it goes. **The buckets only grow**: a fill rehashes only to a larger power of two, so a map refilled smaller keeps its peak array, an outgrown array stays in its chunk, and a pool's memory is bounded by its map's peak (`msgpack_alloc`, "a value refilled with maps of alternating sizes").

**A map holds each key once.** A document may repeat a key (the wire format allows it). When a map is first filled, the last value of a repeated key wins and takes the position of the key's first occurrence: `{"a":1,"a":2,"b":3,"c":4}` becomes `{"a":2,"b":3,"c":4}`. The merge edits the tree, so `serialize()`, copies and `hash()` after it see the merged map, and a map that nothing has filled still serializes as it came (and `size()` of it counts the entries as they came). `test/merge_test.cc` holds this against a reference built on `std::map` (`test/model.h`). `hash()` of a map reached through maps has the same value as the merged map; a map inside an array is hashed as its packed bytes, merged or not.

**Growing an array moves its elements.** The element bodies of an array live in a `std::vector<MsgPack>`, and `MsgPack(MsgPack&&)` is `noexcept` so that the vector moves them when it reallocates. A copy would give each element a zone of its own, which the element's children then write strings into and which the vector frees with the old elements (`test/growth_test.cc`, under AddressSanitizer).

**A fill that throws changes nothing.** A map with a key that is not a string cannot be indexed. `_init_map` checks the type of every key it is about to index before it changes the tree or the index, so the exception (`MAP keys must be of type STR`) leaves the map as it came: repeated keys before the bad key are not merged, `size()` still counts the entries as they came, `serialize()` and copies work, and every later operation that fills the map throws the same way (`test/failed_fill_test.cc`).

**Replacing and locking.** `replace` and `put` over a value that is a map or array which was already read build the new object first, drop the old value's index (`_deinitialize()`), assign, and set the capacity to the new size; a locked value throws `const_error`. `lock()` fills the whole document before it locks any part of it, so a fill that throws leaves nothing locked. `test/replace_lock_test.cc` holds both against the model.

**Growing an array keeps the index of the elements.** `_reserve_array` moves the element bodies and re-points the tree at them; only `erase` resets the index of the elements after it. A reference to `a.at(0)["k"]` taken before a push stays valid after it (`test/growth_test.cc`).

**An allocation that fails leaves the tree and the index agreeing.** Registering the keys of a map or the elements of an array (`_init_map`, `_init_array`, `_put`, `_insert`) undoes what it registered when `std::bad_alloc` is thrown, and the reserve functions re-point the tree before they build the index. `test/hunt_test.cc` runs random sequences of every mutating operation against the model, with fills that throw and, in `msgpack_hunt_alloc`, allocations that fail. `erase` returns the number erased, 1, for the last element as for any other.

**Writing a map key that is not a string as JSON.** A key that is not a `str` or `bin` is written as its compact JSON text (`msgpack_wrapper::json_key`: `5` is `"5"`, `true` is `"true"`, an array or a map is its own text, a float that is not finite is `"NaN"`, `"Infinity"` or `"-Infinity"` (and `null` inside an array or a map used as a key), an ext is `"null"`), because JSON has string keys only and the key's `via.str` is not there to read. `to_string()` (through `accept_key`) and the `as_document()` adaptor share the rule, and `test/json_keys_test.cc` holds it against the JSON writer of `test/model.h`.

**`update()` checks, then applies.** The merge makes its first pass (`_update_check`) with the calls of the second (`_update_apply`) that can throw for a reason other than memory: reading the source and the target by key (a map with a key that is not a string throws), a target that is not a container, and a constant or locked value. Only when that pass finishes does the second change the tree, so an `update()` that throws for those reasons has changed nothing. An allocation that fails in the second pass leaves the entries before it applied. A copy of the value to build the result aside would make that atomic too, at the cost of the whole value on every call and of the references held into it. `test/update_test.cc` holds the outcome and the document after a throw against a model.

**Copies are deep.** `MsgPack(const MsgPack&)` and `operator=(const MsgPack&)` allocate a new zone and copy every node into it (`object_with_zone`); a scalar is copied inline, with no zone. The copy and its source share nothing. A copy costs time and memory in proportion to the size of the value; a move transfers the `shared_ptr<Body>` and costs one pointer swap.

**The tree is the source of truth.** The index of `Body` objects is built on first touch of a map or array and always points into the tree, so an operation that only reads the data can read the tree directly:

- `unserialize` reads into the new body's own zone (`Body(unpack_tag, ...)`). The unpacked tree is the value's tree, with no second copy. Strings and binaries are copied into the zone, so a value never points into the input buffer.
- `hash()` computes the XOR over the entries of a map, `hash(key) ^ hash(value)`, with values that are maps hashed the same way and every other value hashed as its packed bytes (a 256-byte stack buffer, the heap past that). It does this on the tree, with no `Body` per node, when the maps it reaches through maps have only string keys and no repeated key. Otherwise it fills the map first, as it always did: filling throws for a key that is not a string and merges repeated keys in the tree, so the hash, and what `serialize()` and a copy give afterwards, depend on it.
- `to_string()` makes the calls on a RapidJSON `Writer` (or `PrettyWriter`) that `rapidjson::Document::Accept` would make for the document `as_document()` builds, in the same order and stopping at the first `false`, except that a float that is `NaN` or `Inf` is a `Null()` call (JSON has neither, and the Writer would stop the text there), so the text is always JSON. `as_document()` keeps the number.

The public type remains in the global namespace and the header name stays `msgpack.h` so existing consumers only need this repo on the include path.

## Layer 3: xchange adaptors

`xchange/rapidjson.hpp` converts between msgpack objects and RapidJSON values/documents. It keeps the xpol attribution from the original file. `xchange/string_view.hpp` adds zero-copy `std::string_view` conversion and packing. Its one extraction delta is the documented `THROW(msgpack::type_error)` to `throw msgpack::type_error()` change, because the adaptor has no app exception macro of its own.

## Layer 4: patcher

`msgpack_patcher.{h,cc}` applies JSON-Patch operations over `MsgPack`. It uses RapidJSON's JSON Pointer tokenizer for RFC 6901 path splitting, `strict-stox` for array indices, `perfect-hash`/`hashes` for operation dispatch, and `repr` for error text.

## Exception seam

`msgpack.h` and `msgpack_patcher.*` include exceptions through `MSGPACK_EXCEPTION_HEADER` when it is defined. Standalone builds use `msgpack_exception.h`, which includes `located-exception`'s `exception.h`, adds `ClientError`, and exposes lowercase aliases for the wrapper's historical `THROW(out_of_range, ...)` / `THROW(invalid_argument, ...)` use.

The vendored `msgpack/exception.hpp` still includes `exception.h` directly. In standalone builds that resolves to `located-exception`. In Xapiand, `src/exception.h` stays earlier on the include path, so msgpack exceptions keep Xapiand's real `BaseException` hierarchy.

## Invariants

- **Wire format is byte-identical.** Do not change the `UNDEFINED` extension type, msgpack-c pack/unpack behavior, or the serialized bytes emitted by `MsgPack::serialize()`.
- **Every link owns or is weak; a pool owns only its chunks.** A table entry owns its key and value, a value its key, a body its tree's zone; `_parent` is weak; the pool lives while its index holds it or an allocation from it is live (`msgpack_map_pool` under AddressSanitizer and ThreadSanitizer, `msgpack_alloc`'s allocations equal frees).
- **Copy semantics are preserved.** A copy is deep. Lazy fill, reserve, map key storage, and parent/key update behavior are lifted from Xapiand.
- **`unserialize`, `hash()` and `to_string()` give what the earlier implementation gave**, for every input except the three that implementation got wrong (a repeated key in a map, growing an array of maps, and a fill that throws on a key that is not a string; see the CHANGELOG): the same values, offsets, exceptions, and the same changes to the tree; `erase` of the last element of an array or map returns 1 here and 0 there, so the differential test compares the change in size; and the text of a document with a `NaN` or `Inf` goes on past the number (`null`) where the frozen text stops, so `msgpack_diff` requires the frozen text to be the beginning of the current one. `test/diff_test.cc` checks them against the frozen `test/frozen_msgpack.h`, reading a document that repeats a key as the merged document on the frozen side. `test/merge_test.cc` and `test/growth_test.cc` hold the two fixes to a model.
- **The msgpack-c fork stays forked.** Its exceptions inherit `BaseException` by design.
- **RapidJSON stays lenient.** The parse flags for comments, trailing commas, and NaN/Inf are part of Xapiand behavior.
- **Names and layout stay stable.** Consumers include the same file names they did inside Xapiand.

## What's included

- **`msgpack/` + `msgpack.hpp`**: upstream `msgpack-c` v1.3.0 headers, with Xapiand's forked `msgpack/exception.hpp` preserved. The fork makes msgpack exceptions inherit `BaseException`.
- **`msgpack.h`**: Xapiand's `MsgPack` value type, with JSON-like map/array access, serialize/unserialize helpers, typed accessors, selectors, and deep-copy storage.
- **`xchange/rapidjson.hpp` and `xchange/string_view.hpp`**: msgpack adaptors for RapidJSON and `std::string_view`.
- **`msgpack_patcher.{h,cc}`**: RFC 6902 JSON-Patch operations (`add`, `remove`, `replace`, `move`, `copy`, `test`, plus Xapiand's `incr`/`decr`).

## Dependencies

CMake fetches the Kronuz support libraries at `main`: `atomic-shared-ptr`, `enum-reflection`, `strict-stox`, `located-exception`, `perfect-hash`, `hashes`, and `repr`. RapidJSON is fetched at `v1.1.0` and kept header-only. The library also carries Xapiand's `likely.h` locally.

The build defines RapidJSON's default parse flags as Xapiand did, accepting comments, trailing commas, and `NaN`/`Inf`.

Use local dependency checkouts with the normal FetchContent overrides, for example
`-DFETCHCONTENT_SOURCE_DIR_LOCATED_EXCEPTION=/path/to/located-exception`.
