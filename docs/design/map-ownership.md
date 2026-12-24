# Map ownership: the block model or main's ownership over a pool

Status: ruled (a), the block model (lead, quest msgpack-map-blocks, Decisions 2026-12-23): (b)'s cost step left it
31% / 26% slower than (a). (a) is the implementation; its rules, each with its test and mutant, are in
docs/mechanisms/map-blocks.md. What follows is the bake-off as it ran. Both candidates meet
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

The harness was the same file set at all three commits (test/bakeoff/, base = main + harness at msgpack:e0a5603;
the walk and the comparisons with main are test/map_blocks/ now, the D1-D4 and churn probes test/map_ownership.h):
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
| ns per document, `quiet strict`, median of 9 rounds of 20,000, C-logs / C-wiki | 10,124 / 4,645 (261223-175136-a35bcd) | 4,823 / 3,175 (261223-175130-35d323) | 7,018 / 4,951 (261223-175133-db9078); 6,441 / 4,000 after the cost step (below) |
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

### (b)'s cost step

The lead's CPU read (quest Decisions, 2026-12-23): (b) at 5d349e5 walked a document 46% / 56% slower than (a)
on C-logs / C-wiki. One cost step for (b), main's ownership kept: bar (b) within 10% of (a) on both corpora,
five experiments, stop at the third loser in a row. Machine: i9-9980HK (x86_64, Coffee Lake), macOS libc++.

Profile at 5d349e5 (`sample` of the walk, self samples, share of the walk): the index's `find` 11.9% / 9.3%,
its insert, node free and rehash 11.5% / 11.7% (libc++ divides each hash by a prime bucket count, a 64-bit
`div`; the walk looks a key up about four times), `Pool::allocate` and `deallocate` 10.3% / 11.1% (a locked
`xchg` each), malloc 16.6% / 15.9% (decode zones, the ~5 KB chunks, and make_shared bodies past the nano
size), `~Body` 3.9%, `allocate_shared` 3.7% (C-logs). (a) on C-logs: its `Slot` constructor 9.4%, its own
power-of-two index 5.5%, `release_weak` 4.6%, malloc 21.3%.

Each change on quest/xapiand/msgpack-map-blocks-b, timed by one strict job that builds the change, its
predecessor, (a) at 232bbbb and main at e0a5603 from the same harness and runs them interleaved, 3 passes of
9 rounds of 20,000 documents. ns per document, median of the passes' medians, C-logs / C-wiki:

| Change | Commit | Job | (b) | its predecessor | (a) | main | Verdict |
|---|---|---|---|---|---|---|---|
| 1. A power-of-two bucket count (at least 4) at the first fill: libc++ masks instead of dividing | 5218115 | 261223-194200-821956 | 6,842 / 4,612 | 8,227 / 5,102 | 4,912 / 3,262 | 9,185 / 5,410 | -17% / -10% |
| 2. One lookup per new key (`try_emplace`, bodies made only for a new key) | 5bfc8cb | 261223-194513-741d4e | 5,667 / 3,785 | 5,834 / 3,884 | 4,331 / 2,681 | 8,682 / 5,123 | -2.9% / -2.5% |
| 3. Nodes and buckets without the lock (control blocks keep it) | 377a164 | 261223-195431-9eed73 | 6,358 / 4,247 | 6,305 / 4,372 | 4,168 / 3,139 | 8,927 / 5,376 | +0.8% / -2.9%, in the spread: loser, reverted at d742bf3 |
| 4. Body's five flags together: 248 to 232 bytes, make_shared bodies back in nano's 256 | 2933252 | 261223-200225-f0e3fb | 6,133 / 4,051 | 6,469 / 4,259 | 4,273 / 3,248 | 7,890 / 5,725 | -5.2% / -4.9% |
| 5. The index holds its pool (`PoolIndex`), `PoolHold` goes: Body 224, main's size | 79c5340 | 261223-203907-c4c225 | 6,035 / 4,117 | 6,163 / 4,079 | 4,017 / 2,826 | 7,979 / 5,494 | -2.1% / +0.9%: loser on CPU, kept for 4.7% less held |

Final head d742bf3 (1, 2, 4, 5), job 261223-204447-b16ed0, 5 passes: (b) 6,441 / 4,000, (b) at 5d349e5
8,097 / 4,528, (a) 4,929 / 3,178, main 9,290 / 5,012. (b) is 20% / 12% faster than at 5d349e5 and 1.44x /
1.25x faster than main, and still 31% / 26% slower than (a): **the bar (within 10% of (a)) is not met**; the
step stopped at its budget of five experiments (losers: 3 and 5, not in a row). Held per document 26,168 / 15,688
bytes (from 28,800 / 17,248); allocations 10 / 6 unchanged; probes 261223-204448-d0a257, full suite
261223-204449-1674b3.

Where the rest goes. Per new key, main's ownership costs (b) about 18 atomic read-modify-writes: building the
two bodies takes the zone twice, the parent's weak count twice and the key once, with a pool lock for each body
and for the node; dropping them gives each back, plus the two shared counts. (a) takes the zone and the parent
link (its block's control block) for each body, about 8. At 18-20 cycles a locked instruction on this core, the
10 extra over C-logs' 18 keys are about 1 us of its gap; libc++'s node-based table against (a)'s flat index is
most of the rest (lookups, inserts and frees 1.7 us against 0.6 us per C-logs document in a light-hold profile of
change 4, which runs about twice the strict times). Neither goes without changing main's ownership (a body's own
control block, a weak parent, a value owning its key) or replacing `std::unordered_map`; this step does neither.

Notes: change 1 helps libc++ only (libstdc++ always takes a prime count, so Linux keeps the division); change 4's
packing would also take main's and (a)'s Body from 224 to 208 bytes, where no size class changes.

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
