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
  - after+view: after, and a `MsgPack` over each root;
  - before+write and after+write: before and after+view, and one write per document (`doc["_write"] = 1`) on
    the owned value and through the view, whose first write copies its tree (O6).
- Allocations: every `operator new`, `malloc` and `realloc` call of the library, its zone and RapidJSON, divided
  by the documents. A counter increment per call is in both binaries' times.
- Identity: a type-exact digest of every decoded document (types, values, key order) must be one value across
  both binaries and the three read paths, the written documents' digest one value across both binaries' write
  paths, and every document must equal the frozen DOM conversion (`test/frozen_dom.h`); the script fails
  otherwise.
- Corpora: `logs.ndjson` (C-logs, 200,000 lines, 27 MB) and `wiki.ndjson` (C-wiki, 50,000 articles, 55 MB).

## Results

Jobs 261214-072659-15b654 (C-logs) and 261214-072704-ed2de5 (C-wiki), `strict`, head msgpack:0b22e88 (round 3:
views read-only, first write copies) against base msgpack:b7fc78c, x86_64 macOS host. One digest per corpus
across both binaries and the three read paths, one across the write paths; 0 of 250,000 documents differ from
the frozen DOM conversion. Ranges are the five runs' extremes.

| Corpus | Path | Allocations per document | Fewer | ns per document, median (5 runs) | Faster |
| --- | --- | ---: | ---: | ---: | ---: |
| C-logs | before, base binary | 12.011 | | 2,721.9 (2,284-2,758) | |
| C-logs | before, head binary (`MsgPack(Document)`) | 12.011 | 1.0x | 2,656.0 (2,246-2,882) | 1.02x |
| C-logs | after | 0.042 | 286x | 375.2 (363-446) | 7.25x |
| C-logs | after+view | 1.042 | 11.5x | 473.7 (472-582) | 5.75x |
| C-logs | before+write, base binary | 32.011 | | 6,142.6 (5,312-6,583) | |
| C-logs | before+write, head binary | 32.011 | 1.0x | 6,299.9 (5,263-6,586) | 0.98x |
| C-logs | after+write | 25.042 | 1.3x | 5,961.1 (5,371-7,267) | 1.03x |
| C-wiki | before, base binary | 14.321 | | 4,824.8 (4,603-6,023) | |
| C-wiki | before, head binary (`MsgPack(Document)`) | 14.321 | 1.0x | 5,323.4 (4,610-5,941) | 0.91x |
| C-wiki | after | 0.153 | 93.6x | 2,510.0 (2,169-2,700) | 1.92x |
| C-wiki | after+view | 1.153 | 12.4x | 2,392.4 (2,239-2,804) | 2.02x |
| C-wiki | before+write, base binary | 28.322 | | 6,886.5 (6,363-8,245) | |
| C-wiki | before+write, head binary | 28.322 | 1.0x | 7,256.3 (7,062-8,588) | 0.95x |
| C-wiki | after+write | 19.168 | 1.5x | 6,658.2 (5,800-7,882) | 1.03x |

Round 2's A/B at msgpack:32385e1 (jobs 261209-071708-661ffb and 261209-071709-e5b1b7) gave the same read-path
allocation counts (12.011 -> 0.042 and 14.321 -> 0.153) and 6.38x and 2.04x for the decode; round 1's at
msgpack:499b960, 5.72x and 2.18x: the time ratios move by about 10-15% between runs. Round 3's code differs from
0b22e88's head msgpack:932fcd0 only in tests; the same A/B reruns there.

- The decode (after) is 286x and 94x fewer allocations per document: what is left is the zone's 8 KB chunks
  (one per ~24 C-logs documents, per ~6.5 C-wiki articles) and the batch's own vectors. A value per document
  adds its body, one allocation, and keeps 11.5x and 12.4x.
- Time falls 5.7-7.3x on C-logs and 1.9-2.2x on C-wiki across rounds, freeing included (the batch's values go at its end).
  C-wiki's articles are mostly one long string, whose copy into the zone is the same work either way; there,
  after and after+view overlap in their runs' spread.
- A view's first write costs 24 allocations and 5.5 us per C-logs document over after+view (18 and 4.3 us per
  C-wiki article): it copies the view's whole tree into a zone of its own (O6 in docs/mechanisms/zone-decode.md), then indexes
  and writes as an owned value does. The owned value's own write costs 20 (C-logs) and 14 (C-wiki) allocations
  over before, so after+write still ends 1.3x and 1.5x fewer allocations and 1.03x faster than before+write,
  inside both paths' spread. Making a view stays one allocation, its body (O2).
- The head binary's before path (`MsgPack(rapidjson::Document)`, now through `Accept()` and the handler) is within
  its runs' spread of the base binary on both corpora.
- In CPU: at speed-floor's loads (22.4k C-logs and 9.2k C-wiki documents per second), the decode saves 2.35 and
  2.31 us per document (this round's medians): 0.053 and 0.021 of a core, before Xapiand's side (indexing-restructure phase 4) reads the
  roots instead of building a `MsgPack` per document.
