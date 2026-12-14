#!/bin/sh
# zone_decode_ab.sh BUILD_DIR ROUNDS FILE...
# Runs msgpack_zone_decode_corpus_before (the before path, built against the older checkout MSGPACK_BEFORE_DIR) and
# msgpack_zone_decode_corpus (this checkout) on each NDJSON file, alternating the binaries ROUNDS times, and fails
# unless both decode the same documents (equal digests, and the frozen DOM conversion's objects) and the after
# path (the decode, without a MsgPack per document) takes at least 10 times fewer allocations per document than the
# before binary; after+view is reported, and the write paths (one write per document, a view's first write against
# an owned value's) must decode and write the same documents in both binaries.
set -eu
BUILD=$1 ROUNDS=$2
shift 2
status=0
for f in "$@"; do
	echo "== $f"
	: > "$BUILD/ab.before" ; : > "$BUILD/ab.after"
	r=0
	while [ "$r" -lt "$ROUNDS" ]; do
		if [ $((r % 2)) -eq 0 ]; then
			"$BUILD/msgpack_zone_decode_corpus_before" "$f" >> "$BUILD/ab.before"
			"$BUILD/msgpack_zone_decode_corpus" "$f" >> "$BUILD/ab.after"
		else
			"$BUILD/msgpack_zone_decode_corpus" "$f" >> "$BUILD/ab.after"
			"$BUILD/msgpack_zone_decode_corpus_before" "$f" >> "$BUILD/ab.before"
		fi
		r=$((r + 1))
	done
	cat "$BUILD/ab.before" "$BUILD/ab.after" | grep -v '^corpus'
	python3 - "$BUILD/ab.before" "$BUILD/ab.after" <<'EOF' || status=1
import re, statistics, sys
def rows(path):
    out = {}
    for line in open(path):
        m = re.match(r'path (\S+)\s+docs (\d+) refused (\d+) allocations/doc ([\d.]+) ns/doc median ([\d.]+) \[.*\] digest (\w+)', line)
        if m:
            out.setdefault(m[1], []).append((int(m[2]), float(m[4]), float(m[5]), m[6]))
    return out
b, a = rows(sys.argv[1]), rows(sys.argv[2])
base = b['before']
digests = {r[3] for r in base} | {r[3] for k in ('before', 'after', 'after+view') for r in a[k]}
ok = len(digests) == 1
print(f"digests: {'one' if ok else 'DIFFER: ' + ' '.join(sorted(digests))}")
written = {r[3] for r in b['before+write']} | {r[3] for k in ('before+write', 'after+write') for r in a[k]}
print(f"written digests: {'one' if len(written) == 1 else 'DIFFER: ' + ' '.join(sorted(written))}")
ok = ok and len(written) == 1
ba = base[0][1]
ns_b = statistics.median(r[2] for r in base)
print(f"{'path':<24} {'allocations/doc':>16} {'fewer':>8} {'ns/doc (median of runs)':>24} {'faster':>8}")
print(f"{'before (base binary)':<24} {ba:16.3f} {'':>8} {ns_b:24.1f} {'':>8}")
for k in ('before', 'after', 'after+view'):
    al = a[k][0][1]
    ns = statistics.median(r[2] for r in a[k])
    print(f"{k + ' (this binary)':<24} {al:16.3f} {ba / al if al else float('inf'):7.1f}x {ns:24.1f} {ns_b / ns:7.2f}x")
bwa = b['before+write'][0][1]
ns_bw = statistics.median(r[2] for r in b['before+write'])
print(f"{'before+write (base)':<24} {bwa:16.3f} {'':>8} {ns_bw:24.1f} {'':>8}")
for k in ('before+write', 'after+write'):
    al = a[k][0][1]
    ns = statistics.median(r[2] for r in a[k])
    print(f"{k + ' (this binary)':<24} {al:16.3f} {bwa / al if al else float('inf'):7.1f}x {ns:24.1f} {ns_bw / ns:7.2f}x")
va, vn = a['after+view'][0][1], statistics.median(r[2] for r in a['after+view'])
wa, wn = a['after+write'][0][1], statistics.median(r[2] for r in a['after+write'])
print(f"a view's first write: {wa - va:+.3f} allocations/doc, {wn - vn:+.1f} ns/doc over after+view")
if a['after'][0][1] * 10 > ba:
    print("FAIL: the decode is not 10x fewer allocations per document")
    ok = False
sys.exit(0 if ok else 1)
EOF
done
exit $status
