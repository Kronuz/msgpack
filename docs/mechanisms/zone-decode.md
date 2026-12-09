# How a document is decoded into a zone

`msgpack_class.h` (`MsgPack::Body`), `msgpack_ctor.h`, `msgpack_serialize.h` (`unserialize`), `xchange/rapidjson.hpp`
(`msgpack_wrapper::zone_handler`, `msgpack_wrapper::json_unpacker`, the DOM adaptor).

## The model

Every `MsgPack` is a node of a tree of `msgpack::object`s in a `msgpack::zone` it shares through a
`std::shared_ptr`. A root keeps its own object (the 24-byte header) in that zone too, so the zone alone keeps
the tree alive; children share their root's zone. There is one way to make a value from decoded objects:

```text
MsgPack(std::shared_ptr<msgpack::zone> zone, const msgpack::object& root)
    the root's header is copied into the zone; the tree under it is shared, not copied
MsgPack::unserialize(bytes, zone = std::make_shared<msgpack::zone>())
    = MsgPack(zone, msgpack::unpack(*zone, bytes))
json_unpacker::unpack(zone, text, root)        JSON text into the zone, no DOM
MsgPack(rapidjson::Document)                    the DOM's Accept() into the same handler, in the value's own zone
```

Today's owned value is the default: `unserialize` without a zone makes a zone of the value's own, as before.
A batch passes one zone to every document, keeps the roots (`msgpack::object` by value, 24 bytes each), makes
a `MsgPack` over a root only where it needs one, and frees the zone with its last value.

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
| O2 | The root's header is the zone's: the caller's object can go at once, and making a value allocates its body only | `zone_decode_test` (the caller's header overwritten), `zone_alloc_test` (a value over a root: 1 allocation) | the body points at the caller's object |
| O3 | A copy, constructed or assigned, owns a zone of its own: writing to it leaves the source as it was | `zone_decode_test` | the copy's object is the source's header, not a deep copy |
| O4 | The default zone is the value's own: two values share nothing, and a value frees what it allocated | `zone_alloc_test` (live blocks back to where they were) | the default is one zone for every value |
| O5 | Decoding writes the zone and the unpacker's own stacks only: nothing per node, nothing per document when warm | `zone_alloc_test` (0 allocations at 10 and 10,000 nodes) | a stack of its own per document |

A zone has one writer at a time, as a single `MsgPack` tree always had: a write through any value over the zone
allocates in it, and a decode into it allocates in it. A batch that hands documents to several threads either
only reads them there or copies (O3) what a thread edits.

## Lifecycle of a batch's zone

| State \ event | decode a document | make a value over a root | write through a value | copy a value | drop a value | drop the batch's handle |
| --- | --- | --- | --- | --- | --- | --- |
| held by the batch only | zone grows, root returned | value shares the zone (+1 reference) | - | - | - | zone freed |
| held by the batch and values | zone grows | +1 reference | allocates in the zone; that value's tree changes | new zone, the copy's own | -1 reference | values keep the zone |
| held by values only | (no handle to decode with) | from another value's object only | as above | as above | -1; the last frees the zone | - |

## Allocations

| Path | Allocations |
| --- | --- |
| `unserialize` with the default zone (0.5 KB record) | 4 (body, zone, first chunk, unpack's stack), was 5 (the root's header had an allocation of its own); 7 in the frozen implementation |
| `MsgPack(zone, root)` over a decoded root | 1 (the body) |
| `unserialize` into a caller's zone with room, any size | 2 (the body, and the `std::vector` msgpack-c's `unpack` keeps its open containers on) |
| `json_unpacker::unpack`, warm, zone with room, any size | 0 |
| `MsgPack(rapidjson::Document)` | the body, the zone and its chunks, and the handler's stack (32 values reserved, then doubling) |

The measured counts per document on speed-floor's corpora, and the decode time, are in `docs/perf/zone-decode.md`.
