# How a document is decoded into a zone

`msgpack_class.h` (`MsgPack::Body`), `msgpack_ctor.h`, `msgpack_serialize.h` (`unserialize`), `xchange/rapidjson.hpp`
(`msgpack_wrapper::zone_handler`, `msgpack_wrapper::json_unpacker`, the DOM adaptor).

## The model

A `MsgPack` is a tree of `msgpack::object`s in a `msgpack::zone` it holds through a `std::shared_ptr`, and is one
of two kinds:

- owned: the zone is the value's alone (`unserialize(bytes)`, `MsgPack(v)`, any copy). Writes edit the tree in
  place, as a `MsgPack` always did.
- view: the zone is the caller's and may hold other documents and other views (`MsgPack(zone, root)`,
  `unserialize(bytes, zone)`). The tree is read-only: the first write through any node copies the whole tree
  into a zone of the value's own, and the value is owned from then on (copy on write, O6).

Either way the root's 24-byte header is a member of the value's body, never in the zone, so making a value writes
nothing shared (O2). Children are bodies over objects in the tree, made lazily and kept in their parent's index.

```text
MsgPack(std::shared_ptr<msgpack::zone> zone, const msgpack::object& root)    a view; no copy, no zone write
MsgPack::unserialize(bytes)                     owned: a zone of its own, decoded into
MsgPack::unserialize(bytes, zone)               = MsgPack(zone, msgpack::unpack(*zone, bytes)), a view
json_unpacker::unpack(zone, text, root)         JSON text into the zone, no DOM
MsgPack(rapidjson::Document)                    owned: the DOM's Accept() into the same handler
```

A batch passes one zone to every document, keeps the roots (`msgpack::object` by value, 24 bytes each), makes
a view over a root where it needs one, and frees the zone with its last value. Kept roots and every view read the
documents as decoded for the zone's whole life; an edit lives in the editing value's own zone.

## JSON without a DOM

`zone_handler` takes the handler calls of a RapidJSON `Reader` (text) or of `GenericValue::Accept` (a DOM). A
scalar is pushed on a stack of `msgpack::object`s; a string is copied into the zone; at the end of an array or
map the zone gets its items as one block and the stack keeps the container in their place. Only the zone and the
stack are written. `json_unpacker` owns a `Reader` and that stack and is reused, so a warm one allocates nothing
per document: the zone's chunks are the only allocations.

Numbers are typed as the DOM conversion typed them, which the handler applies by value so that text and DOM
agree: an integer that fits an `int32` is `NEGATIVE_INTEGER` (a `5` included), one that fits a `uint32` only is
`POSITIVE_INTEGER`, one that fits an `int64` is `NEGATIVE_INTEGER`, the rest `POSITIVE_INTEGER`; a number with a
fraction or exponent, or past 64 bits, is `FLOAT`. MessagePack bytes are canonical either way (a non-negative
`NEGATIVE_INTEGER` packs as a positive integer); only `get_type()` sees the difference, as before.

`json_unpacker(max_depth)` refuses a container past `max_depth` levels from `StartObject`/`StartArray`, so the
reader's recursion stops there (`kParseErrorTermination` at the offset after the bracket). The parse flags are
`kParseDefaultFlags`, the ones `Document::Parse` uses (`RAPIDJSON_PARSE_DEFAULT_FLAGS`), and a refusal has the
code and offset `Document::Parse` gives.

## Ownership rules

| Rule | What holds | Test | Mutant |
| --- | --- | --- | --- |
| O1 | A value keeps its zone alive; the last value over a zone releases it | `zone_decode_test`: a `weak_ptr` to the zone outlives the caller's handle while a value lives, and expires with the last one | the zone constructor keeps a non-owning handle |
| O2 | Making a value writes nothing into the zone: the root's header is the value's (a member of its body), so the caller's object can go at once and threads that each view their own root share no memory but the tree they read | `zone_alloc_test` (a view: 1 allocation, and the zone hands out the next byte it would have), `zone_threads_test` under TSan (N threads, each a view over its own root of one zone, read every node) | the header is allocated in the zone |
| O3 | A copy, constructed or assigned, owns a zone of its own: writing to it leaves the source as it was | `zone_decode_test` | the copy's object is the source's header, not a deep copy |
| O4 | The default zone is the value's own: two values share nothing, and a value frees what it allocated | `zone_alloc_test` (live blocks back to where they were) | the default is one zone for every value |
| O5 | Decoding writes the zone and the unpacker's own stacks only: nothing per node, nothing per document when warm | `zone_alloc_test` (0 allocations at 10 and 10,000 nodes) | a stack of its own per document |
| O6 | A view's first write, through any of its nodes, copies its tree into a zone of its own first; the write lands there. No other view and no kept root sees it | `zone_decode_test`: two views over one root, each grows and shrinks a nested node (the review's sequence), the other and the root read as decoded; erase and set through a view while the root is kept; a node held across the copy writes the copy | the write edits the shared tree |
| O7 | Reading a view writes nothing shared: building a map's index over a repeated key, which rewrites the map (the last value wins), is a write and copies first (O6) | `zone_decode_test`: a view over `{"a":1,"a":2}` reads `a` as 2, the kept root still has both entries | the repeated key is folded in the shared tree |

A view is read-only and copies on its first write, so a batch can hand its documents to any number of threads
that each read their own views. One value is still one writer at a time, as a single `MsgPack` tree always was;
decoding into a zone is a write of the zone and has one writer at a time.

What the first write costs: one zone (one allocation, with its first 8 KB chunk), more chunks only for a tree
past that, one deep copy of the tree (`msgpack::object(root, zone)`, as O3's copy), and a walk of the bodies
already made to point them at the copy. A value written many times pays it once. A caller that decodes to edit
decodes owned (`unserialize(bytes)`) and pays nothing extra.

## Lifecycle of a value

| Kind \ event | make | read a node (index built lazily) | index meets a repeated key | write through any node | copy | move | drop |
| --- | --- | --- | --- | --- | --- | --- | --- |
| view (caller's zone) | `MsgPack(zone, root)`: body with the header, +1 zone reference; nothing in the zone | builds bodies in the value only; tree, zone and roots untouched | as a write | copy the tree into a new own zone, repoint every body made, -1 shared zone reference; then the write, as owned | a new owned value | the body moves, still a view | -1 zone reference; the last frees the zone |
| owned (own zone) | `unserialize(bytes)`, `MsgPack(v)`, a copy, or a view after its first write | as for a view | folds the key in its own tree | edits its own tree in place, allocates in its own zone | a new owned value | the body moves | frees its zone |

Every body made over the tree carries its kind. The copy repoints the bodies reachable from the root through
the indexes (keys and values). A body held outside them (a child moved out of its parent's index) is not
repointed, still a view after the copy, and its write is refused (`msgpack::const_error`) rather than landing in
the shared tree.

| Batch zone \ event | decode a document | make a view | a view's first write | drop the batch's handle |
| --- | --- | --- | --- | --- |
| held by the batch only | zone grows, root returned | +1 reference, zone unchanged | - | zone freed |
| held by the batch and views | zone grows (one writer) | +1 reference | that view leaves: -1 reference, zone unchanged | views keep it |
| held by views only | (no handle to decode with) | from a kept root, while a view keeps the zone | as above | - |

## Allocations

| Path | Allocations |
| --- | --- |
| `unserialize` with the default zone (0.5 KB record) | 4 (body, zone, first chunk, unpack's stack), was 5 before this quest; 7 in the frozen implementation |
| `MsgPack(zone, root)` over a decoded root | 1 (the body); nothing in the zone |
| A view's first write (0.5 KB record) | the zone and its first chunk, then the write's own; measured in `zone_alloc_test` |
| `unserialize` into a caller's zone with room, any size | 2 (the body, and the `std::vector` msgpack-c's `unpack` keeps its open containers on) |
| `json_unpacker::unpack`, warm, zone with room, any size | 0 |
| `MsgPack(rapidjson::Document)` | the body, the zone and its chunks, and the handler's stack (32 values reserved, then doubling) |

The measured counts per document on speed-floor's corpora, and the decode time, are in `docs/perf/zone-decode.md`.
