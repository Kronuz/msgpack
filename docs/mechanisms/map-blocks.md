# A map's index lives in blocks

A map is indexed on its first search (`_init_map`): every key gets a key body and a value body, and a table finds
the value by the key's bytes. The bodies of one map live in one block, so indexing a map of k keys is one
allocation, not two `make_shared<Body>` and a hash node per key plus a bucket array (3k + 1). Xapiand's design
docs/design/indexing-allocations.md (D2, S1) states why: an indexed C-logs document made 40 such allocations.

## Layout

```text
Body (the map) --map._first--> Block 0 --next--> Block 1 --next--> ...
                                 | slots 0..cap0-1   | slots cap0..cap0+cap1-1
                                 | chain state       | table (the chain's while newest)
```

- `MsgPack::Index` (`Body::map`) holds one `shared_ptr<Block>`: the first block.
- A block is one `allocate_shared` allocation: the control block, then `cap` slots (a key body, a value body, the
  entry `{key bytes, {key handle, value handle}}` and the key's hash), a state byte per slot, and a table of
  `uint32_t` slot numbers (open addressing, linear probing, at most half full, backward-shift deletion).
- The first block holds max(8, keys, the map's reserved capacity) keys. A map that outgrows its blocks chains a
  block twice the size of the last, with a table for the whole chain; bodies never move, so a `MsgPack&` into a
  map survives its growth. k puts into a new map make ceil(log2(k / 8 + 1)) blocks: 1 up to 8, 2 up to 24, 7
  for 1,000.
- The chain's state (live count, the block new slots come from, the free list, the current table) is in the
  first block.

## Ownership

| Link | Kind | Why |
|---|---|---|
| map body to its first block, a block to the next | owning `shared_ptr` | the map owns its index |
| the entry's key and value handles, a value body's `_key` | an alias with no owner (`use_count() == 0`) | a link inside the block owning the block is a cycle: the block would never be freed |
| a child's `_parent` | a `weak_ptr` from the parent's owning handle (`_owning`): the parent's own, or an alias of the block it lives in | an alias with no owner gives an expired `weak_ptr`, and path updates (`_own_entries`) and the root lookup (`_writable`) lock it |
| a handle moved out of a block (`MsgPack(MsgPack&&)`, move into an empty `MsgPack`) | an owning alias of the block (`_owning`) | it keeps the block alive after the map goes |
| a copy (`MsgPack(const MsgPack&)`) | a new body over a deep copy | unchanged: a copy shares nothing |

## Lifecycle of a slot

| State \ event | emplace (`_init_map`) | erase | block destroyed |
|---|---|---|---|
| FREE (never used, or on the free list) | LIVE: bodies built, number in the table | - | nothing to destroy |
| LIVE | - | out of the table; FREE (bodies destroyed, on the free list) unless held, then KEPT | bodies destroyed |
| KEPT | - | - | bodies destroyed |

A slot is held when one of its handles moved out of the block, or its value has a child held outside: a body in
the value's own blocks with an outside handle (the value's index `held()`), an array element moved out or shared,
or such a child the value dropped earlier (`Body::_lent`, set by `drop_children` and `drop_elements`, the one place
a body lets go of its index or elements). Such a child's `_parent` is an alias of this block, which outlives the
slot, so destroying the value would leave the child a parent link that locks to a destroyed body; KEPT bodies are
destroyed with the block. A free slot's storage holds the next free slot's number.

What each operation sees:

- `find` probes the newest table; `emplace` takes the free list first, then the next unused slot.
- `rekey` (a key renamed through its key body) moves the slot to the new key's place in the table; the handles stay.
- `clear` (`_deinitialize`, `_clear`, a repeated key's fold, `_update_array`) drops the first block: the chain goes,
  except blocks an outside handle holds, which go with that handle.
- `_commit_copy` (a view's first write) re-points each entry's key bytes at the copy; the hash is the same.

## Proof

`test/alloc_test.cc` (`msgpack_alloc`) counts allocations and frees: a decoded map of 1, 8, 9 or 1,000 keys
allocates once on its first search; k puts into a new map allocate the chain's blocks; a nested map and a view's
nested map changed after a search; a nested key renamed; erase and put again reuse the slot; handles moved out;
and every scenario frees what it allocated. `test/lifetime_test.cc` (`msgpack_lifetime`, under AddressSanitizer in
CI) reads a key and a child moved out after their map is gone, a reference held across 1,000 puts, and children
held while their parent entry is erased and its key put again.

## Limits

- A handle moved out of a map leaves its place in the index empty, as before: reading that entry again through the
  map is not supported (most operations dereference it). Moving a handle into that empty place (through the
  reference `m.at(0)` returns) stores an owning alias inside the block: a cycle that keeps the block.
- A slot is reused only when nothing outside holds it; KEPT slots cost their bodies until the block goes, one per
  erased entry that was held.
