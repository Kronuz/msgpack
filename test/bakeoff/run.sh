#!/bin/sh
# Builds and runs the map-ownership bake-off at this checkout (docs/design/map-ownership.md).
#   run.sh probes   the reviewers' probes (lifetime under ASan+UBSan, counts, churn), the D1-D4 probe (counting,
#                   ASan, TSan) and the 40-seed trace, diffed against main's (msgpack:38e58a0)
#   run.sh count    the indexing walk's allocations and held bytes per document
#   run.sh time     the indexing walk's ns per document (run it under quiet strict)
# count and time take an optional source tree to build against instead of this checkout; BAKEOFF_CXXFLAGS adds
# compiler flags (a variant's macros).
# probe_count.cc, probe_diff.cc and probe_lifetime.cc are the correctness review's probes, unchanged.
set -u
S=$(cd "$(dirname "$0")/../.." && pwd)
T=$S/test/bakeoff
OUT=$S/build/bakeoff
MAIN_COMMIT=38e58a0
mode=${1:-probes}
if [ ! -f "$S/build/build.ninja" ]; then
	cmake -B "$S/build" -S "$S" -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null || exit 1
fi
cmake --build "$S/build" --target located_exception repr >/dev/null || exit 1
D=$S/build/_deps
INC="-I$D/atomic_shared_ptr-src -I$D/enum_reflection-src -I$D/constexpr_phf-src -I$D/hashes-src -I$D/static_string-src -I$D/char_classify-src -I$D/strict_stox-src -I$D/located_exception-src -I$D/repr-src -I$D/rapidjson-src/include"
DEF='-DRAPIDJSON_PARSE_DEFAULT_FLAGS=(kParseCommentsFlag|kParseTrailingCommasFlag|kParseNanAndInfFlag)'
LIBS="$D/located_exception-build/liblocated_exception.a $D/repr-build/librepr.a"
ASAN="-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
mkdir -p "$OUT"
# build NAME SRC_TREE SOURCE FLAGS...
build() {
	name=$1 src=$2 file=$3
	shift 3
	c++ -std=gnu++20 "$DEF" -I"$src" $INC "$@" ${BAKEOFF_CXXFLAGS:-} "$file" "$src/msgpack_patcher.cc" $LIBS -lpthread -o "$OUT/$name" || { echo "BUILD FAILED $name"; exit 1; }
}
fail=0
case $mode in
probes)
	MAIN=$OUT/main-src
	if [ ! -d "$MAIN" ]; then
		mkdir -p "$MAIN" && git -C "$S" archive $MAIN_COMMIT | tar -x -C "$MAIN" || exit 1
	fi
	build probe_lifetime "$S" "$T/probe_lifetime.cc" -O1 -g $ASAN &
	build probe_lifetime_main "$MAIN" "$T/probe_lifetime.cc" -O1 -g $ASAN &
	build probe_count "$S" "$T/probe_count.cc" -O2 -g &
	build probe_diff "$S" "$T/probe_diff.cc" -O2 -DNDEBUG &
	build probe_diff_main "$MAIN" "$T/probe_diff.cc" -O2 -DNDEBUG &
	wait
	build probe_bakeoff_count "$S" "$T/probe_bakeoff.cc" -O2 -g -DCOUNTING &
	build probe_bakeoff_asan "$S" "$T/probe_bakeoff.cc" -O1 -g $ASAN &
	build probe_bakeoff_tsan "$S" "$T/probe_bakeoff.cc" -O1 -g -fsanitize=thread &
	build probe_bakeoff_main "$MAIN" "$T/probe_bakeoff.cc" -O2 -g -DCOUNTING &
	wait
	echo "== lifetime (ASan+UBSan): each case's exit must equal main's"
	for c in copy move_out nested_erase_held growth clear_assign self_assign rename modify view swap_round_trip repeated; do
		ASAN_OPTIONS=detect_leaks=0 "$OUT/probe_lifetime_main" $c > "$OUT/lifetime_main_$c.log" 2>&1
		mrc=$?
		ASAN_OPTIONS=detect_leaks=0 "$OUT/probe_lifetime" $c > "$OUT/lifetime_$c.log" 2>&1
		rc=$?
		echo "$c exit=$rc main=$mrc $(grep -E '^(PASS|FAIL)|ERROR: AddressSanitizer|runtime error|Assertion' "$OUT/lifetime_$c.log" | head -3 | tr '\n' ' ')"
		[ $rc = $mrc ] || fail=1
	done
	echo "== count"
	"$OUT/probe_count" || fail=1
	echo "== D1-D4 (counting; main's for reference)"
	"$OUT/probe_bakeoff_main" | sed 's/^/main: /'
	"$OUT/probe_bakeoff_count" || fail=1
	echo "== D1-D3 (ASan+UBSan)"
	for c in d1 d2 d3; do
		ASAN_OPTIONS=detect_leaks=0 "$OUT/probe_bakeoff_asan" $c > "$OUT/bakeoff_asan_$c.log" 2>&1
		rc=$?
		echo "$c exit=$rc $(grep -E '^(PASS|FAIL|RAN)|ERROR: AddressSanitizer|runtime error' "$OUT/bakeoff_asan_$c.log" | head -3 | tr '\n' ' ')"
		[ $rc = 0 ] || fail=1
	done
	echo "== D4 (TSan; d4k informational: main cannot erase a moved-out entry)"
	for c in d4 d4k; do
		TSAN_OPTIONS=halt_on_error=1 "$OUT/probe_bakeoff_tsan" $c > "$OUT/bakeoff_tsan_$c.log" 2>&1
		rc=$?
		echo "$c exit=$rc $(grep -E '^(RAN|FAIL)|WARNING: ThreadSanitizer|ERROR: ThreadSanitizer' "$OUT/bakeoff_tsan_$c.log" | head -3 | tr '\n' ' ')"
		[ $c = d4k ] || [ $rc = 0 ] || fail=1
	done
	echo "== trace against main"
	"$OUT/probe_diff" > "$OUT/diff.trace" || fail=1
	"$OUT/probe_diff_main" > "$OUT/diff_main.trace" || fail=1
	if cmp -s "$OUT/diff.trace" "$OUT/diff_main.trace"; then
		echo "TRACE IDENTICAL ($(wc -l < "$OUT/diff_main.trace") lines)"
	else
		echo "TRACE DIFFERS"; diff "$OUT/diff_main.trace" "$OUT/diff.trace" | head -5; fail=1
	fi
	;;
count)
	build bench_count "${2:-$S}" "$T/bench_docs.cc" -O2 -DNDEBUG -DCOUNTING
	"$OUT/bench_count" 20000 || fail=1
	;;
time)
	build bench_time "${2:-$S}" "$T/bench_docs.cc" -O2 -DNDEBUG
	"$OUT/bench_time" 20000 9 || fail=1
	;;
*)
	echo "usage: run.sh probes|count|time"; exit 2
	;;
esac
[ $fail = 0 ] && echo "BAKEOFF $mode OK" || echo "BAKEOFF $mode FAILED"
exit $fail
