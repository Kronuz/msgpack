#!/bin/sh
# Map blocks against main (docs/mechanisms/map-blocks.md, "Proof"), built at this checkout:
#   run.sh main    the correctness review's lifetime probe under ASan+UBSan, each case's exit equal to main's, and
#                  the 40-seed trace of map operations, identical to main's (msgpack:38e58a0)
#   run.sh count   the indexing walk's allocations and held bytes per document
#   run.sh time    the indexing walk's ns per document (run it under quiet strict)
# count and time take an optional source tree to build against instead of this checkout (main's, for the
# before); MAP_BLOCKS_CXXFLAGS adds compiler flags.
set -u
S=$(cd "$(dirname "$0")/../.." && pwd)
T=$S/test/map_blocks
OUT=$S/build/map_blocks
MAIN_COMMIT=38e58a0
mode=${1:-main}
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
	c++ -std=gnu++20 "$DEF" -I"$src" $INC "$@" ${MAP_BLOCKS_CXXFLAGS:-} "$file" "$src/msgpack_patcher.cc" $LIBS -lpthread -o "$OUT/$name" || { echo "BUILD FAILED $name"; exit 1; }
}
fail=0
case $mode in
main)
	MAIN=$OUT/main-src
	if [ ! -d "$MAIN" ]; then
		mkdir -p "$MAIN" && git -C "$S" archive $MAIN_COMMIT | tar -x -C "$MAIN" || exit 1
	fi
	build probe_lifetime "$S" "$T/probe_lifetime.cc" -O1 -g $ASAN &
	build probe_lifetime_main "$MAIN" "$T/probe_lifetime.cc" -O1 -g $ASAN &
	build probe_diff "$S" "$T/probe_diff.cc" -O2 -DNDEBUG &
	build probe_diff_main "$MAIN" "$T/probe_diff.cc" -O2 -DNDEBUG &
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
	echo "usage: run.sh main|count|time"; exit 2
	;;
esac
[ $fail = 0 ] && echo "MAP BLOCKS $mode OK" || echo "MAP BLOCKS $mode FAILED"
exit $fail
