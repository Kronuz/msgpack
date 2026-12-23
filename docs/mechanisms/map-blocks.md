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

Only a chain's first block is ever held from outside: every handle and parent link that owns or locks a block
holds the first one, which owns the rest through `next`.

| Link | Kind | Why |
|---|---|---|
| map body to its first block, a block to the next | owning `shared_ptr` | the map owns its index |
| a handle in its own place: the entry's key and value handles, a value body's `_key` | an alias with no owner (`use_count() == 0`) | a link inside the block owning the block is a cycle |
| a handle out of its own place (`Away`, its own control block) | outside the chain's tree: holds the chain (`hold`); inside it: a `weak_ptr` to the chain (`link`) | each counts its slot's `away` once; inside the tree it owns nothing it lives in (F1, D2) |
| a child's `_parent`, for a map in a block | an alias of the chain the map lives in | it locks while the map is indexed; a dropped index cuts it (D1) |
| an element's `_parent`, for an array in a block | the array's anchor (`Body::_anchor`, a control block of its own) | an element leaves without a trace (a vector moves elements), so its link expires with the array |
| a child's `_parent`, for a parent of its own (a root, an element) | a `weak_ptr` from the parent's own control block | as on main |
| a copy (`MsgPack(const MsgPack&)`) | a new body over a deep copy | a copy shares nothing |

Where a handle goes decides its kind (`_leave`, `_store`):

- `MsgPack(MsgPack&&)` from a block body: an alias gets a holding `Away` (one allocation, `away` + 1); an `Away`
  that only links holds again. A vector's growth moves its elements this way.
- A move into an empty place (`operator=(MsgPack&&)`): its own place takes the alias back (the `Away` goes,
  `away` - 1). Otherwise `_place_in` walks what the source's chain owns: a place in one of those blocks gets a
  linking `Away`; a place among an array's elements gets a copy, since a vector would move a link out; a place
  outside gets a holding one.

## Lifecycle of a slot

`away` (atomic) counts the slot's `Away` handles, with `KEPT_BIT` set once the entry is erased. A dropped index
marks its chain `orphaned`: nothing in it is reclaimed again.

| State \ event | emplace | an `Away` made | an `Away` released | erase | index dropped | block destroyed |
|---|---|---|---|---|---|---|
| FREE | LIVE, `away` 0 | - | - | - | - | - |
| LIVE | - | LIVE | LIVE | its places' stored handles released, then FREE if `away` is 0, else KEPT | FREE if `away` is 0, else parent links cut | bodies destroyed |
| KEPT | - | KEPT | at 0 on a live chain: onto the chain's `reclaim` list | - | parent links cut | bodies destroyed |

- Erase releases every handle in the slot's three places that is not its own body's alias (D3): a body of the
  slot stored in its own other place counts like any other.
- The release that takes a KEPT slot to 0 runs on any thread: it only pushes the slot onto the chain's atomic
  `reclaim` list (D4). The owner drains the list in `reserve`, before it counts room, and frees those slots.
- When a held chain loses its index (the map destroyed, `clear`, `_deinitialize`), LIVE slots with `away` 0 go
  at once; the slots that stay lose their parent links (D1), so a held part keeps only itself, as on main. A
  chain nothing holds is destroyed whole.
- `find` and iteration see LIVE slots only. `_erase` and `_update_map` read an entry's bodies in its slot, so a
  moved-out entry can be erased and the entries after it move.
- If the control block of a move out cannot be allocated (a `noexcept` move), the handle holds the chain as an
  alias and the slot keeps a count nothing gives back: it stays until its block goes.

## Proof

`test/alloc_test.cc` (`msgpack_alloc`) counts allocations and frees: a decoded map of 1, 8, 9 or 1,000 keys
allocates once on its first search; k puts into a new map allocate the chain's blocks; a nested map and a view's
nested map changed after a search; a nested key renamed; erase and put again reuse the slot; handles moved out;
and every scenario frees what it allocated. `test/lifetime_test.cc` (`msgpack_lifetime`, under AddressSanitizer in
CI) reads a key and a child moved out after their map is gone, a reference held across 1,000 puts, and children
held while their parent entry is erased and its key put again.
`test/bakeoff/run.sh probes` runs the reviews' paths: moves back and swaps, both churn loops and a key stored in
its own value place (live bytes flat), an index dropped while a block is held (D1, ASan), stores into a sibling's
subtree and into an array place (D2), and parts released on another thread, erased first or not (D4, TSan).

## Limits

- A handle moved out of a map leaves its place in the index empty: reading that entry through the map is not
  supported (most operations dereference it). Moving the handle back into that place restores the entry.
- A body stored inside its own subtree counts its own slot, so the slot stays until its block goes (R7). When the
  store's handle is the chain's last owner it keeps holding it: a cycle, as main's.
- A LIVE slot whose moved-out handle is gone keeps its bodies until the entry is erased (N3).
