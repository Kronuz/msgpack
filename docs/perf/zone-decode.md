# Zone decode: allocations and time per document

What a RESTORE batch costs to decode, before and after the zone decode (`docs/mechanisms/zone-decode.md`), on
speed-floor's corpora.

## Method

- Program: `test/zone_decode_corpus.cc`, driven by `test/zone_decode_ab.sh`. The before binary is the same source
  built against the library at msgpack:b7fc78c (`-DMSGPACK_BEFORE_DIR`, the before path only); the after binary is
  this checkout. Both are Release, Apple clang, on the same host, in one `strict` job per corpus; the binaries
  alternate, 5 runs each, and the time is the median of the runs.
- Paths, batches of 1,000 lines as Xapiand's RESTORE sends them:
  - before: a `rapidjson::Document` per line and a `MsgPack` per document (`Request::append` today);
  - after: one `json_unpacker`, one zone per batch (default 8 KB chunks), the roots kept by value;
  - after+view: after, and a `MsgPack` over each root.
- Allocations: every `operator new`, `malloc` and `realloc` call of the library, its zone and RapidJSON, divided
  by the documents. A counter increment per call is in both binaries' times.
- Identity: a type-exact digest of every decoded document (types, values, key order) must be one value across
  both binaries and the three paths, and every document must equal the frozen DOM conversion
  (`test/frozen_dom.h`); the script fails otherwise.
- Corpora: `logs.ndjson` (C-logs, 200,000 lines, 27 MB) and `wiki.ndjson` (C-wiki, 50,000 articles, 55 MB).

## Results

Jobs 261209-071708-661ffb (C-logs) and 261209-071709-e5b1b7 (C-wiki), `strict`, head msgpack:32385e1 against
base msgpack:b7fc78c, x86_64 macOS host. One digest per corpus across both binaries and the three paths; 0 of
250,000 documents differ from the frozen DOM conversion.

| Corpus | Path | Allocations per document | Fewer | ns per document, median (5 runs) | Faster |
| --- | --- | ---: | ---: | ---: | ---: |
| C-logs | before, base binary | 12.011 | | 2,359.9 (2,129-2,419) | |
| C-logs | before, head binary (`MsgPack(Document)`) | 12.011 | 1.0x | 2,386.8 (2,283-2,685) | 0.99x |
| C-logs | after | 0.042 | 286x | 369.7 (365-454) | 6.38x |
| C-logs | after+view | 1.045 | 11.5x | 501.4 (469-549) | 4.71x |
| C-wiki | before, base binary | 14.321 | | 5,126.2 (4,573-5,647) | |
| C-wiki | before, head binary (`MsgPack(Document)`) | 14.321 | 1.0x | 5,320.3 (5,197-5,763) | 0.96x |
| C-wiki | after | 0.153 | 93.6x | 2,511.0 (2,185-2,713) | 2.04x |
| C-wiki | after+view | 1.156 | 12.4x | 2,344.9 (2,302-2,511) | 2.19x |

The same A/B at msgpack:499b960 (jobs 261209-053713-146c3f and 261209-053714-fc5c81) gave the same allocation
counts and 5.72x (C-logs) and 2.18x (C-wiki) for the decode: the time ratios move by about 10% between runs.

- The decode (after) is 286x and 94x fewer allocations per document: what is left is the zone's 8 KB chunks
  (one per ~24 C-logs documents, per ~6.5 C-wiki articles) and the batch's own vectors. A value per document
  adds its body, one allocation, and keeps 11.5x and 12.4x.
- Time falls 5.7-6.4x on C-logs and 2.0-2.2x on C-wiki, freeing included (the batch's values go at its end).
  C-wiki's articles are mostly one long string, whose copy into the zone is the same work either way; there,
  after and after+view overlap in their runs' spread.
- The head binary's before path (`MsgPack(rapidjson::Document)`, now through `Accept()` and the handler) is within
  its runs' spread of the base binary on both corpora.
- In CPU: at speed-floor's loads (22.4k C-logs and 9.2k C-wiki documents per second), the decode saves 1.99 and
  2.62 us per document: 0.045 and 0.024 of a core, before Xapiand's side (indexing-restructure phase 4) reads the
  roots instead of building a `MsgPack` per document.
