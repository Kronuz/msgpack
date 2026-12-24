# Map ownership: the block model or main's ownership over a pool

Status: bake-off for the lead's decision; the CPU row waits on its strict jobs (quest msgpack-map-blocks, Decisions 2026-12-23). Both candidates meet
Xapiand's design D2 goal (indexing-allocations.md: a map's index about 4 / 3 allocations per C-logs / C-wiki
document instead of 40.0 / 30.1) and pass every probe. **Recommendation: (b).** It gets the same allocation
count with 1 new ownership rule instead of 11, keeps main's thread contract with no new hazard, and changes about 500
fewer header lines. (a) holds about 20% less memory per held document (two control blocks per key in
(b)); (b)'s exact first chunk (below) holds less than (a) for one more allocation on C-wiki.

## Candidates

- **(a) The block model** (msgpack:232bbbb, branch quest/xapiand/msgpack-map-blocks-a). A map's first search
  makes one block of max(8, k) slots (two bodies, the entry, a hash) and a `uint32_t` table; growth chains blocks
  twice the size. Links inside a block own nothing; the round-1 lifecycle table (docs/mechanisms/map-blocks.md)
  with the design review's D1-D4 fixed: an atomic `away` count per slot through an `Away` control block per
  moved-out handle, stores classified by where the place is, an array anchor, parent links cut when an index
  drops while a block is held, and KEPT slots reclaimed through an atomic list the owner drains.
- **(b) Main's ownership over a pool** (msgpack:5d349e5, branch quest/xapiand/msgpack-map-blocks-b). Ownership is
  main's: every body its own `shared_ptr` control block, `_parent` a `weak_ptr`, no aliases. The memory changes:
  a map's key and value bodies (`allocate_shared`), hash nodes and bucket arrays come from a msgpack-private pool
  (`msgpack_detail::Pool`, msgpack_class.h). The map's first key makes one chunk for max(8, capacity) keys that
  also holds the pool's header; a map past its chunk chains one twice the size. Freed control blocks and nodes go
  on per-size free lists that later puts pop. The pool lives while its map holds it (`PoolHold`, declared before
  the map) or any allocation from it is live: no cycle, since the pool holds no body.
  - Scope: per map. A held part keeps only its own map's chunks, and the first chunk's size is known at the first
    search. A per-document pool would cut a C-logs document from 3 chunks to 1 or 2 but keep the whole document's
    index alive for one held part, and its size is not known when the first map is searched.
  - Thread rule: main's, unchanged (ARCHITECTURE.md: a part taken out is a value of its own, released on any
    thread). The pool's allocate and free take a spin lock (`std::atomic_flag`), uncontended on the tree's thread;
    the live count is under that lock, so allocator copies are plain pointers.

The harness is the same file set at all three commits (test/bakeoff/, base = main + harness at msgpack:e0a5603):
the correctness review's probes unchanged, a probe of the design review's paths D1-D4, the 40-seed trace diffed
against main's, and an indexing walk (`bench_docs.cc`): C-logs-like documents (13 keys in 3 maps, an array of 2)
and C-wiki-like ones (9 keys in 3 maps, a body of a few KB), each decoded, every map and array iterated and every
value read, 5 or 2 puts into the decoded map (D2's puts landing on indexed maps), then dropped.

## Results

Counts are deterministic: the walk's rows are local runs at the heads below and the jobs named in the last row
repeat them. The probe and churn rows are local runs of `run.sh probes` ((b)'s churn bytes before its last commit
added 8 bytes to `Body`); their jobs are named too.

| | main (base) | (a) block model | (b) pool |
|---|---|---|---|
| Walk allocations per document, C-logs / C-wiki (index part) | 65 (62) / 41 (38) | 11 (8) / 6 (3) | 10 (7) / 6 (3) |
| Bytes held per document, batch of 1,000 held, C-logs / C-wiki | 11,424 / 6,792 | 23,280 / 13,792 | 28,800 / 17,248 |
| ns per document, `quiet strict`, min of 9 rounds of 20,000, C-logs / C-wiki | pending 261223-175136-a35bcd | pending 261223-175130-35d323 | pending 261223-175133-db9078 |
| Churn loops' live bytes (lent, held-at-erase; 1k = 30k iterations) | 1,264 flat | 5,144 flat | 5,952 flat |
| D3 key-into-value churn, live bytes 1k = 4k | 1,920 flat | 5,800 flat | 6,640 flat |
| A1 counting test (1, 8, 9, 1,000 keys; puts chain 1, 1, 2, 7) | fails (3k + 1) | passes | passes |
| Reviewers' probes, D1-D3 ASan, 40-seed trace identical | (reference) | pass | pass |
| D4: parts released on another thread (TSan); d4k: erased first | d4 pass; d4k segfaults (main) | pass; pass | pass; segfaults as main |
| Full suite | | 17 of 17 locally; job 261223-175102-89110e | job 261223-175106-15f184 |
| New ownership rules | 0 | 11 | 1 |
| Header lines changed against main | 0 | +743 / -67 | +241 / -5 |
| Jobs | counts 261223-175115-31bc73 | probes 261223-175100-5b2034, counts 261223-175108-f7957b | probes 261223-175104-08d65e, counts 261223-175111-c83200 |

The (b) variant with an exact first chunk (`MSGPACK_POOL_MIN_KEYS=1`, job 261223-175121-a57e5d): 10 (7) / 7 (4) allocations, 20,000 / 12,576 bytes held per document.

### Ownership rules

(a), as its code keeps them (msgpack:6994945, docs/mechanisms/map-blocks.md):

1. Handles in their own place are aliases that own nothing.
2. Only a chain's first block is held from outside.
3. Each `Away` control block counts its slot's atomic `away` once; a move out makes one that holds the chain.
4. A store into an empty place follows where the place is: its own place takes back the alias, a place in a
   block the chain owns gets an `Away` that only links (weak), an array place gets a copy, anything else a
   holding `Away`.
5. A store whose `Away` is the chain's last owner keeps holding it (R7's cycle, as on main).
6. A map child's parent link is an alias of the chain's first block; an index dropped while held frees the slots
   with `away` 0 and cuts the parent links of the slots it keeps.
7. An array in a block links its elements to an anchor that expires with the array.
8. Erase releases the stored handles in the slot's three places before testing `away`.
9. A KEPT slot at 0 goes onto an atomic reclaim list, drained by the owner in `reserve`.
10. An orphaned chain never reclaims.
11. A move out that cannot allocate becomes an alias holding the chain, its count never given back.

(b): main's two (a body is its own control block; `_parent` is weak), unchanged, and one new one: **a pool lives
while its map holds it or an allocation from it is live.** Free lists and chunk chaining are allocation policy,
not ownership.

### Known limits

- (a): R7's self-subtree store keeps its slot until the block goes; a LIVE slot keeps its bodies after its
  moved-out handle goes (N3); each store into an empty place walks the source chain's subtree; cutting parent
  links on an index drop writes into a moved-out part from the owner's thread, which races if that part is in use
  on another thread at the time (d4/d4k only release parts); the out-of-memory alias can form a cycle if later
  stored inside its own tree.
- (b): a held part keeps its map's whole chunk (as (a) keeps its block); free-list memory returns only when the
  pool goes, so a map's index memory stays at its peak while it lives; a bucket array outgrown by a rehash stays
  in its chunk (bounded: rehashes double); arrays still make a body per element, as on main and in (a). Main's
  own limits stay: erasing or growing a map with a moved-out entry reads its missing body (d4k, and the
  `_update_map` crash after a move out); (a) fixes those because its slots keep the bodies.

## Memory

Both hold more per indexed document than main, for the same reason: a first chunk or block of at least 8 keys
(D2's rule, so a map's puts stay in one allocation) and growth by doubling. Per key, (b) spends two control
blocks of 272 bytes (a 240-byte `Body`) and an 80-byte node; (a) spends a slot of two bodies, an entry and a
hash. The exact first chunk trades C-wiki's one put chain for less held memory ((b) at 20,000 / 12,576 bytes, under (a) at its 8-slot minimum, for one more allocation per C-wiki document). Shrinking `Body`
(its `map` and `array` members are paid by every scalar) helps both equally and is a separate step.

## Recommendation

(b). The criteria the lead set:

1. Allocations per document: equal within one: (a) 8 / 3 index allocations per document, (b) 7 / 3 (a's extra one is the array anchor, review N1), main 62 / 38; both meet D2's 4 / 3 for maps.
2. CPU per document: pending the strict jobs above (local light-hold runs were too noisy to quote); (b) adds a spin lock per allocation and free, (a) an atomic per move out and the store classification.
3. Peak under churn: both flat; (a) 5,144 bytes, (b) 5,952 (main 1,264): a first chunk or block per map.
4. Ownership rules: 1 against 11. Each review round of (a) found a new hole in a rule of F1's or F2's class
   (D1-D3); (b)'s probes pass on main's ownership because it is main's ownership.

(a)'s one structural advantage, erasing a moved-out entry, fixes a main bug that no Xapiand call site reaches
(design review grep); it can be fixed on main's ownership separately (`_erase` and `_update_map` reading the
entry's key instead of its body). If the lead takes (b), the quest's outcome text (in-block non-owning links,
`_parent` from the block's alias) changes to the pool, and docs/mechanisms/map-blocks.md becomes a pool note.
