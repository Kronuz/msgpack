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
| a handle out of its own place (`Away`, its own control block) | holds the chain's first block (`hold`) | it counts its slot's `away` once; a store where it would own the place it lives in copies instead (rule 4) |
| a child's `_parent`, for a map in a block | an alias of the chain the map lives in | it locks while the map is indexed; a dropped index cuts it |
| an element's `_parent`, for an array in a block | the array's anchor (`Body::_anchor`, a control block of its own) | an element leaves without a trace (a vector moves elements), so its link expires with the array |
| a child's `_parent`, for a parent of its own (a root, an element) | a `weak_ptr` from the parent's own control block | as for any body |
| a copy (`MsgPack(const MsgPack&)`) | a new body over a deep copy | a copy shares nothing |

## Ownership rules

Each rule, the event that applies it, and the test that fails if it is wrong. The tests' paths are in
`test/map_ownership.h`, run counted by `msgpack_alloc` (allocations equal frees, live counts flat under churn)
and under the sanitizers by `msgpack_lifetime`; each mutant in `test/map_blocks/mutants.py` breaks its rule and
fails the named test.

| # | Rule | Event (code) | Test | Mutant |
|---|---|---|---|---|
| 1 | A handle in its own place is an alias that owns nothing. | decode and `_init_map` make the slot's handles; a move back into the handle's own place takes the alias back and frees its `Away` (`_store`) | "a value moved out and back into its place", "std::swap of two entries, and back" (balanced); "the cost of a move out and back" | `own-place-owns` |
| 2 | Only a chain's first block is held from outside. | a move out holds `home->head` (`_leave`); a child's parent link is an alias of the head (`_link`) | "a value of a later block moved out, erased, and its map dropped" (its key renamed after the map goes reaches its index) | `holds-own-block` |
| 3 | Each `Away` counts its slot's atomic `away` once; a move out makes one that holds the chain, one allocation. | `MsgPack(MsgPack&&)` from a block body (`_leave`); the `Away` deleter counts down (`Block::release`) | "a value held at its erase, its key put again" (values); "the cost of a move out and back" (one allocation) | `erase-ignores-away` |
| 4 | A store into an empty place never makes an ownership cycle: its own place takes back the alias; a place the stored body owns, through its tree and the chains its handles hold, gets a deep copy that keeps the body's position; anywhere else the place holds the body (a block body by `_leave`'s `Away`). | `operator=(MsgPack&&)` into an empty handle (`_store`, `_owned_by`) | "a value moved into a sibling's emptied place", "a store into a sibling's subtree, its parts held past the map", "a body stored into its own subtree", "a root stored into its own subtree", "a swap whose second store would close a cycle of two chains", "a root holding the map's chain, stored into the map", "a store into an array place, then 100 push_backs" (values; balanced) | `inside-holds`, `walk-skips-holds`, `root-skips-walk` |
| 5 | Every handle out of its own place owns what it reaches: no alias that owns nothing survives a store. | `_leave`, `_store`'s copy | R1's escapes ("a store inside the tree, its nested chain moved out", "... through a root of its own moved out", "... through an array element moved out"), "the model's seed 16" (each part read after its map goes); "the cost of a store inside its tree" (a copy: 2 allocations); the random model's 200 seeds | `inside-links` |
| 6 | An index dropped while a block of it is held destroys the LIVE slots with `away` 0 and cuts the parent links of the slots it keeps. | the map body destroyed, `clear`, `_deinitialize`, `drop_children` (`Index::clear`) | "an index dropped while a block is held", "a view's index dropped while a block is held" (frees at the erase; the view's write stops at its own subtree, copying nothing) | `drop-keeps-live`, `drop-keeps-parents` |
| 7 | An array in a block links its elements to an anchor that expires with the array. | `_init_array` of an array whose body is in a block | "a view's element written through its array's anchor", "a view's element held after its array is erased" (its write copies nothing); "the cost of an array in a block" (one anchor) | `no-anchor` |
| 8 | Erase releases what the slot's three places hold besides their own bodies' aliases, before testing `away`. | `Index::erase` (`Slot::release_stored`) | "churn of a key stored in its own value's place" (live count flat) | `erase-keeps-stored` |
| 9 | Erase frees a slot with `away` 0, else marks it KEPT; the release that takes a KEPT slot to 0 pushes it onto the chain's atomic `reclaim` list, which the owner drains in `reserve`. | `Index::erase`, `Block::release`, `Index::_reclaim` | "churn of a long-lived map" (held at erase, lent, plain: live count flat); `test_parts_released_on_another_thread` (TSan) | `no-reclaim` |
| 10 | A slot made KEPT gives its bodies headers of their own and cuts their parent links, before the map's entries move over it. | `Index::erase` (`Slot::detach`), which `_erase` calls before its `memmove` | "a value held at its erase, its key put again", "an entry erased before a moved-out one" (the part reads and writes its own value; the map is unchanged) | `kept-shares-objects` |
| 11 | A move out that cannot allocate its `Away` becomes an alias holding the chain, and its slot keeps a count nothing gives back. | `_leave`'s `catch` (the move is `noexcept`) | "a move out whose control block cannot be allocated" (the erased slot is never reused while the handle reads it) | `oom-gives-count-back` |

A dropped index destroys every LIVE slot nothing outside reaches (rule 6), so a handle that wrongly holds its own
chain leaks only when the slot it lives in outlives the index: the tests of rules 1 and 4 hold that slot past the
map.

## Lifecycle of a slot

`away` (atomic) counts the slot's `Away` handles, with `KEPT_BIT` set once the entry is erased.

| State \ event | emplace | an `Away` made | an `Away` released | erase | index dropped | block destroyed |
|---|---|---|---|---|---|---|
| FREE | LIVE, `away` 0 | - | - | - | - | - |
| LIVE | - | LIVE | LIVE | its places' stored handles released (rule 8), then FREE if `away` is 0, else KEPT and detached (rules 9, 10) | FREE if `away` is 0, else parent links cut (rule 6) | bodies destroyed |
| KEPT | - | KEPT | at 0: onto the chain's `reclaim` list (rule 9), drained by the next `reserve` | - | parent links cut (rule 6) | bodies destroyed |

- `find` and iteration see LIVE slots only. `_erase` and `_update_map` read an entry's bodies in its slot, so a
  moved-out entry can be erased and the entries after it move.

## Threads

A part moved out of a map is a value of its own: it is read and released on any thread while the map's thread
changes the map. Its release touches only `away` (atomic) and, for a KEPT slot, the chain's `reclaim` list (a
lock-free push); the map's thread drains the list. `test_parts_released_on_another_thread` runs that under
ThreadSanitizer in CI, with the parts erased first and not. Writes through a part walk its parent links (a view's
first write, a key's rename), as for any value: they are not concurrent with the tree they came from.

## Proof

`test/alloc_test.cc` (`msgpack_alloc`) counts allocations and frees: a decoded map of 1, 8, 9 or 1,000 keys
allocates once on its first search; k puts into a new map allocate the chain's blocks; a nested map and a view's
nested map changed after a search; a nested key renamed; erase and put again reuse the slot; handles moved out;
the costs of the rules (one `Away` per move out, one anchor per array in a block); and every scenario frees what
it allocated. The ownership rules' paths (above) run there counted and in `test/lifetime_test.cc`
(`msgpack_lifetime`, under AddressSanitizer and ThreadSanitizer in CI). Both run the correctness re-review's
random model for 200 seeds (moves, swaps, stores, erases, puts, renames, copies, scalar assignments and drops over a
nested map and a pool of parts): each part reads the same after the root goes, and each seed frees what it
allocated (counted in `msgpack_alloc`, LeakSanitizer in CI's Linux ASan job).

`test/map_blocks/run.sh` compares a checkout with main (msgpack:38e58a0): `main` runs the correctness review's
lifetime probe under ASan+UBSan (each case's exit equal to main's) and a 40-seed trace of random map operations
(identical to main's); `count` and `time` run the indexing walk over C-logs-like and C-wiki-like documents
(allocations, held bytes and ns per document; docs/design/map-ownership.md has the numbers).

## Limits

- A handle moved out of a map leaves its place in the index empty: reading that entry through the map is not
  supported (most operations dereference it). Moving the handle back into that place restores the entry.
- A store into a place the stored body owns is a deep copy (rule 4): from then on the place's value and the source
  are separate. It copies the body's bytes, as `MsgPack(const MsgPack&)` does, so what was stored into the
  source's emptied places (which serialize does not see, as on main) is not in it. Main stores the body itself,
  and makes a cycle when the place is in the body's own subtree.
- A map's growth (`_update_map`) repoints its slots' own bodies wherever their handles are; a body stored into one
  of its places keeps its own object. After a swap across two maps the swapped-in handle reads its own body, where
  main repoints the handle in the place and leaves that body on the old entries (N5).
- A stored body keeps its own position and key (main's N6): at its place, `find`'s iterator, a rename through it
  and a put over the key use them. A copy keeps the source's position.
- A LIVE slot whose moved-out handle is gone keeps its bodies until the entry is erased.
- Erasing a moved-out entry, or an entry before one, writes that part's object pointer (rule 10, or the entry
  that moved): the part must not be in use on another thread while its map erases there. Main cannot erase there
  at all (its erase dereferences the moved-out handle).
- Each store into an empty place outside its own place walks what the stored body owns (`_owned_by`), with two
  temporary vectors: the source's chain for a block body, else its own tree.
