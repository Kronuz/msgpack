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

Fix round 1 (findings F1, F2) changes the rows marked *new*; the code at msgpack:8028b62 still has the round-0
rows (a parent link that can lock to a destroyed body is what made round 0 keep slots, `Body::_lent`).

| Link | Kind | Why |
|---|---|---|
| map body to its first block, a block to the next | owning `shared_ptr` | the map owns its index |
| a handle in its own place: the entry's key and value handles, a value body's `_key` | an alias with no owner (`use_count() == 0`) | a link inside the block owning the block is a cycle |
| *new*: a handle moved out of a block (`MsgPack(MsgPack&&)`, or a move into an empty `MsgPack` outside the source's tree) | a control block of its own whose deleter holds the block and counts the slot's `away` down | the slot learns when the last outside handle goes (F2); one allocation per move out |
| *new*: a handle moved into an empty place inside the source's own tree (its own place, another entry of its map, a deeper map or array) | an alias with no owner (F1); its own place restores the slot, another place of the same chain counts `away`, a deeper place pins the slot | an owning handle there is a cycle that never frees the block |
| *new*: a child's `_parent`, for a parent in a block | a `weak_ptr`: for a map's children, an alias of the block the parent lives in; the parent's anchor (`Body::_anchor`, its own control block, made on first need, released with the parent) for an array's elements and for a child moved out of the map | the anchor expires when the parent is destroyed, as a parent's own control block does on main, so no slot is kept for a child |
| a child's `_parent`, for a parent of its own (a root, an element) | a `weak_ptr` from the parent's own control block | unchanged |
| a copy (`MsgPack(const MsgPack&)`) | a new body over a deep copy | unchanged: a copy shares nothing |

A child that stays inside the parent's block is reached only through the parent's index or through a moved-out
handle, so a parent link that locks to its block is safe while the parent's index holds the child. Moving a child
out converts its slot's two links (key and value) to the parent's anchor first. An array's element moves out
without a trace (a vector's growth moves elements too), so elements link to the anchor from the start.

## Lifecycle of a slot

Each slot has an `away` count: the handles to its key or value body that are not in their own place (moved out,
or stored in another entry of the same chain), and a `pinned` bit for a body stored deeper in its own tree. A
chain is *live* while its first block is: the first block's destructor marks every block of its chain orphaned
before it destroys anything, and an orphaned block never reclaims and never counts another block's slot.

| State \ event | emplace | a handle leaves its place (`away` + 1) | the last outside handle goes (`away` - 1 to 0) | erase | block destroyed |
|---|---|---|---|---|---|
| FREE (never used, or on the free list) | LIVE: bodies built, `away` 0, number in the table | - | - | - | nothing to destroy |
| LIVE | - | LIVE | LIVE | out of the table, its handles that point into other slots released; FREE (bodies destroyed, on the free list) if `away` is 0 and not pinned, else KEPT | bodies destroyed |
| KEPT | - | KEPT | FREE at once (bodies destroyed, on the free list) if the chain is live and not pinned | - | bodies destroyed |

What each event changes and who watches it:

| Event | Bumps | Watched by |
|---|---|---|
| move out (`MsgPack(MsgPack&&)` from a handle in its place) | the slot's `away` + 1; the slot's key and value links to the parent's anchor | the new control block's deleter |
| move out of a handle in another place | nothing: its count moves to the new control block | the deleter |
| the moved-out handle's last copy goes (deleter) | `away` - 1, then reclaim if KEPT and 0; then the block reference drops | - |
| move into its own place | the control block goes: `away` - 1 | - |
| move into another place of the chain | the source slot's `away` + 1 (its old handle, if any, is released as above) | the target slot's erase and destructor |
| move into a deeper place of its own tree | the source slot pinned | the block's destructor |
| move into a place outside its tree | as a move out | the deleter |
| a slot holding a handle into another slot is erased or destroyed | that slot's `away` - 1 (skipped when orphaned) | - |
| the parent body is destroyed | its anchor goes: links to it expire, `lock()` gives null as on main | `_assignment`'s rename, `_own_entries`, `_writable` |

What a lookup answers: `find` and iteration see LIVE slots only; a KEPT or pinned slot is reachable only through
the handles that keep it. If the allocation of a move out fails (it runs in a `noexcept` move), the handle becomes
an owning alias of the block as in round 0, and both the slot and its parent's slot are pinned. Handles of one tree
are used from one thread at a time: `away` is a plain count, as the rest of the index.

What the round removes: `Body::_lent`, `drop_children`'s and `drop_elements`' held checks, `Index::held()` and
`Slot::held()`: no slot is kept for a child, and `away` is the only reason a slot is kept.

## Proof

`test/alloc_test.cc` (`msgpack_alloc`) counts allocations and frees: a decoded map of 1, 8, 9 or 1,000 keys
allocates once on its first search; k puts into a new map allocate the chain's blocks; a nested map and a view's
nested map changed after a search; a nested key renamed; erase and put again reuse the slot; handles moved out;
and every scenario frees what it allocated. `test/lifetime_test.cc` (`msgpack_lifetime`, under AddressSanitizer in
CI) reads a key and a child moved out after their map is gone, a reference held across 1,000 puts, and children
held while their parent entry is erased and its key put again.

## Limits

- A handle moved out of a map leaves its place in the index empty, as before: reading that entry again through the
  map is not supported (most operations dereference it). Moving a handle back into that place restores the entry.
- A body stored deeper in its own tree (a value moved into an empty place of its own child map) pins its slot until
  the block goes; on main such a move leaves the tree inconsistent too.
