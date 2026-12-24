// The paths of a map block's ownership rules (docs/mechanisms/map-blocks.md, "Ownership rules"), each checked
// for values. The including test defines CHECK, balanced(what, f), live_count() and `counted`:
// msgpack_alloc counts allocations and frees; msgpack_lifetime runs the same paths under the sanitizers.
#pragma once

#include <algorithm>
#include <cstdio>
#include <exception>
#include <string>
#include <utility>
#include <vector>

#include "msgpack.h"


// {"a": {"b": 1, "c": 2}, "d": [1, {"e": 3}], "t": 1}
static std::string ownership_wire(int b = 1) {
	return MsgPack({ { "a", { { "b", b }, { "c", 2 } } }, { "d", { 1, { { "e", 3 } } } }, { "t", 1 } }).serialize();
}


// Rule 1: a handle back in its own place, or swapped into a sibling's, owns nothing of its block (F1).
static void ownership_own_place() {
	balanced("a value moved out and back into its place", [&] {
		MsgPack m = MsgPack::unserialize(ownership_wire());
		MsgPack h = std::move(m.at("a"));
		CHECK(h.at("b").u64() == 1);
		m.at("a") = std::move(h);
		m.at("a").put("b", 5);
		CHECK(m.at("a").at("b").u64() == 5);
		CHECK(m.at("a").at("c").u64() == 2);
		CHECK(m.serialize() == ownership_wire(5));
	});

	balanced("std::swap of two entries, and back", [&] {
		MsgPack m = MsgPack::unserialize(ownership_wire());
		std::swap(m.at("a"), m.at("d"));
		CHECK(m.at("a").size() == 2);
		CHECK(m.at("a").at(1).at("e").u64() == 3);
		CHECK(m.at("d").at("c").u64() == 2);
		std::swap(m.at("a"), m.at("d"));
		CHECK(m.at("a").at("b").u64() == 1);
		CHECK(m.at("d").at(0).u64() == 1);
		CHECK(m.serialize() == ownership_wire());
	});
}


// Rule 2: a handle out of a later block of the chain holds the chain's first block, which owns the rest.
static void ownership_first_block() {
	balanced("a value of a later block moved out, erased, and its map dropped", [&] {
		std::vector<MsgPack> held;   // a move constructs: an assignment into a value copies
		{
			MsgPack m = MsgPack::MAP();
			for (int i = 0; i < 1000; ++i) {
				m.put("k" + std::to_string(i), MsgPack({ { "v", i } }));
			}
			held.emplace_back(std::move(m.at("k999")));
			CHECK(m.erase("k999") == 1);
		}
		MsgPack& h = held[0];
		CHECK(h.at("v").u64() == 999);
		for (auto it = h.begin(); it != h.end(); ++it) {
			*it = "w";   // the rename reaches h's index through the key's parent link, which holds the chain
		}
		CHECK(h.find("v") == h.end());
		CHECK(h.at("w").u64() == 999);
		h.put("x", 1);
		CHECK(h.size() == 2);
	});
}


// Rules 3 and 9: a slot erased while a handle reaches it stays (KEPT), its bodies read through the handle, and
// the release that ends its count gives the slot back to the map.
static void ownership_kept() {
	balanced("a value held at its erase, its key put again", [&] {
		MsgPack m = MsgPack::unserialize(ownership_wire());
		MsgPack h = std::move(m.at("a"));
		CHECK(m.erase("a") == 1);
		m.put("a", 9);
		for (int i = 0; i < 20; ++i) {
			m.put("k" + std::to_string(i), i);
		}
		for (int i = 0; i < 10; ++i) {
			CHECK(m.erase("k" + std::to_string(i)) == 1);
		}
		CHECK(h.at("b").u64() == 1);
		CHECK(h.at("c").u64() == 2);
		h.put("b", 7);
		CHECK(h.at("b").u64() == 7);
		CHECK(m.at("a").u64() == 9);
		CHECK(m.at("k15").u64() == 15);
		CHECK(m.size() == 13);
	});

	// Erasing an entry before a moved-out one moves the moved-out entry's object, which its slot's body follows.
	balanced("an entry erased before a moved-out one", [&] {
		MsgPack m = MsgPack::unserialize(ownership_wire());
		MsgPack h = std::move(m.at("d"));
		CHECK(m.erase("a") == 1);
		CHECK(h.at(1).at("e").u64() == 3);
		CHECK(m.at("t").u64() == 1);
		CHECK(m.erase("d") == 1);
		CHECK(h.at(0).u64() == 1);
		CHECK(m.serialize() == MsgPack({ { "t", 1 } }).serialize());
	});

	// A long-lived map under churn keeps the same allocations: a child held while its entry is erased (held at
	// erase), a child held while its parent's index drops (lent), and neither (plain).
	for (int kind = 0; kind < 3; ++kind) {
		static const char* const names[] = { "churn, a child held at its entry's erase", "churn, a child held as its parent's index drops", "churn, nothing held" };
		balanced(names[kind], [&] {
			MsgPack m = MsgPack::MAP();
			m["base"] = 0;
			long at1k = 0, at4k = 0;
			for (int i = 0; i < 4000; ++i) {
				m["v"] = { { "x", { { "y", i } } } };
				if (kind == 0) {
					MsgPack h = std::move(m["v"]["x"]);
					CHECK(h.at("y").u64() == unsigned(i));
					m.erase("v");
				} else if (kind == 1) {
					MsgPack h = std::move(m["v"]["x"]);
					m["v"] = 5;   // drops v's index while x is held
					CHECK(h.at("y").u64() == unsigned(i));
					m.erase("v");
				} else {
					CHECK(m["v"]["x"]["y"].u64() == unsigned(i));
					m.erase("v");
				}
				if (i == 999) {
					at1k = live_count();
				}
				if (i == 3999) {
					at4k = live_count();
				}
			}
			std::printf("%s: %ld allocations live after 1k iterations, %ld after 4k\n", names[kind], at1k, at4k);
			CHECK(at1k == at4k);
			CHECK(m.serialize() == MsgPack({ { "base", 0 } }).serialize());
		});
	}
}


// Rule 4: a store into an empty place that the stored body owns, through its tree and the chains the handles in
// it hold, is a deep copy, so no store makes an ownership cycle; any other store holds the body (D2, R1).
static void ownership_stores() {
	// A value moved into the place its sibling left, the sibling held past the map: the place is in the chain the
	// value's handle would hold, so it takes a copy, and the chain goes with the last outside handle.
	balanced("a value moved into a sibling's emptied place", [&] {
		std::vector<MsgPack> held;
		{
			MsgPack m = MsgPack::unserialize(ownership_wire());
			held.emplace_back(std::move(m.at("a")));
			m.at("a") = std::move(m.at("d"));   // into the emptied handle: a store, not an assignment
			CHECK(m.at("a").at(1).at("e").u64() == 3);
		}
		CHECK(held[0].at("b").u64() == 1);
	});

	balanced("a store into a sibling's subtree, its parts held past the map", [&] {
		std::vector<MsgPack> held;
		held.reserve(2);
		{
			MsgPack m = MsgPack::unserialize(MsgPack({ { "a", { { "x", { { "q", 1 } } }, { "y", { { "z", 1 } } } } } }).serialize());
			held.emplace_back(std::move(m.at("a").at("y").at("z")));
			m.at("a").at("y").at("z") = std::move(m.at("a").at("x"));
			CHECK(m.at("a").at("y").at("z").at("q").u64() == 1);
			held.emplace_back(std::move(m.at("a").at("y")));
		}
		CHECK(held[0].u64() == 1);
		CHECK(held[1].at("z").at("q").u64() == 1);
	});

	// A body stored into a place of its own subtree owns that place: a copy, where main's handle makes a cycle.
	balanced("a body stored into its own subtree", [&] {
		MsgPack m = MsgPack::unserialize(MsgPack({ { "a", { { "x", { { "q", 1 } } }, { "y", 2 } } }, { "t", 1 } }).serialize());
		MsgPack& a = m.at("a");
		MsgPack& x = a.at("x");
		MsgPack hx = std::move(x);
		x = std::move(a);   // a's own body into x's emptied place
		CHECK(x.at("y").u64() == 2);
		CHECK(x.at("x").at("q").u64() == 1);
		a = std::move(x);   // the copy back into a's place: a body of its own, owning nothing of the map
		CHECK(a.at("y").u64() == 2);
		CHECK(a.at("x").at("q").u64() == 1);
		CHECK(hx.at("q").u64() == 1);
		CHECK(m.at("t").u64() == 1);
	});

	balanced("a root stored into its own subtree", [&] {
		MsgPack r = MsgPack::unserialize(MsgPack({ { "x", { { "q", 1 } } }, { "y", 2 } }).serialize());
		MsgPack& x = r.at("x");
		MsgPack hx = std::move(x);
		x = std::move(r);   // r's body into x's emptied place: a copy, or r's body would own itself
		CHECK(x.at("y").u64() == 2);
		CHECK(hx.at("q").u64() == 1);
	});

	// A root whose place k holds the map's chain owns every place of the map: its store there copies its bytes,
	// as `MsgPack(const MsgPack&)` does, which a store into an emptied place does not change (as on main).
	balanced("a root holding the map's chain, stored into the map", [&] {
		MsgPack m = MsgPack::unserialize(MsgPack({ { "a", { { "x", 1 } } }, { "c", 0 } }).serialize());
		MsgPack r = MsgPack::unserialize(MsgPack({ { "k", 0 } }).serialize());
		MsgPack hk = std::move(r.at("k"));
		r.at("k") = std::move(m.at("a"));   // r holds m's chain
		CHECK(r.at("k").at("x").u64() == 1);
		MsgPack hc = std::move(m.at("c"));
		m.at("c") = std::move(r);
		CHECK(m.at("c").serialize() == MsgPack({ { "k", 0 } }).serialize());
		CHECK(m.at("c").at("k").u64() == 0);
		CHECK(hk.u64() == 0);
		CHECK(hc.u64() == 0);
	});

	// b's place y holds c's chain after the first store; the second would make c's place d hold b's chain, so
	// it copies, and the parts read their swapped values after the map goes.
	balanced("a swap whose second store would close a cycle of two chains", [&] {
		std::vector<MsgPack> held;
		held.reserve(2);
		{
			MsgPack m = MsgPack::unserialize(MsgPack({ { "b", { { "y", { { "v", 1 } } } } }, { "c", { { "d", { { "v", 2 } } } } } }).serialize());
			std::swap(m.at("b").at("y"), m.at("c").at("d"));
			CHECK(m.at("b").at("y").at("v").u64() == 2);
			CHECK(m.at("c").at("d").at("v").u64() == 1);
			held.emplace_back(std::move(m.at("b")));
			held.emplace_back(std::move(m.at("c")));
		}
		CHECK(held[0].at("y").at("v").u64() == 2);
		CHECK(held[1].at("d").at("v").u64() == 1);
	});

	// The array is held past its map, so nothing inside it may hold the map's chain.
	balanced("a store into an array place, then 100 push_backs", [&] {
		std::vector<MsgPack> held;
		held.reserve(2);
		{
			MsgPack m = MsgPack::unserialize(MsgPack({ { "arr", { 1, 2, 3 } }, { "v", { { "q", 1 } } } }).serialize());
			held.emplace_back(std::move(m.at("arr").at(0)));
			m.at("arr").at(0) = std::move(m.at("v"));
			CHECK(m.at("arr").at(0).at("q").u64() == 1);
			for (int i = 0; i < 100; ++i) {
				m.at("arr").push_back(i);
			}
			held.emplace_back(std::move(m.at("arr")));
		}
		const MsgPack& he = held[0];
		MsgPack& arr = held[1];
		CHECK(he.u64() == 1);
		CHECK(arr.size() == 103);
		CHECK(arr.at(1).u64() == 2);
		CHECK(arr.at(102).u64() == 99);
	});

	// A store into a place the stored body owns allocates its copy (its body and its zone),
	// where a handle that owned nothing would allocate none.
	balanced("the cost of a store inside its tree", [&] {
		MsgPack m = MsgPack::unserialize(MsgPack({ { "a", { { "x", 1 } } }, { "b", { { "k", 0 } } } }).serialize());
		MsgPack hk = std::move(m.at("b").at("k"));
		const long before = live_count();
		m.at("b").at("k") = std::move(m.at("a"));
		const long copy = live_count() - before;
		std::printf("  a store inside its tree: %ld allocations\n", copy);
		CHECK(!counted || copy == 2);
		CHECK(m.at("b").at("k").at("x").u64() == 1);
	});
}


// R1's escapes: a store inside the tree whose place then leaves it by a move that holds only a nested chain, a
// root of its own or an array element; the map goes, and the part still reads the stored value.
static const char* const ownership_text = "a string longer than any small string's buffer";

static void ownership_escape_nested() {
	balanced("a store inside the tree, its nested chain moved out", [&] {
		std::vector<MsgPack> keep;
		keep.reserve(2);
		{
			MsgPack m = MsgPack::unserialize(MsgPack({ { "a", { { "x", 41 }, { "s", ownership_text } } }, { "b", { { "c", { { "k", 0 } } } } } }).serialize());
			keep.emplace_back(std::move(m.at("b").at("c").at("k")));
			m.at("b").at("c").at("k") = std::move(m.at("a"));
			CHECK(m.at("b").at("c").at("k").at("x").u64() == 41);
			keep.emplace_back(std::move(m.at("b").at("c")));   // holds b's chain only
		}
		CHECK(keep[0].u64() == 0);
		CHECK(keep[1].at("k").at("x").u64() == 41);
		CHECK(keep[1].at("k").at("s").str_view() == ownership_text);
	});
}

static void ownership_escape_root() {
	balanced("a store inside the tree, through a root of its own moved out", [&] {
		std::vector<MsgPack> keep;
		keep.reserve(2);
		{
			MsgPack m = MsgPack::unserialize(MsgPack({ { "a", { { "x", 41 }, { "s", ownership_text } } }, { "c", 0 } }).serialize());
			MsgPack r = MsgPack::unserialize(MsgPack({ { "k", 1 } }).serialize());
			{
				MsgPack old = std::move(m.at("c"));
			}
			m.at("c") = std::move(r);   // a root of its own in m's place
			keep.emplace_back(std::move(m.at("c").at("k")));
			m.at("c").at("k") = std::move(m.at("a"));
			CHECK(m.at("c").at("k").at("x").u64() == 41);
			keep.emplace_back(std::move(m.at("c")));   // a body of its own: holds nothing of m
		}
		CHECK(keep[0].u64() == 1);
		CHECK(keep[1].at("k").at("x").u64() == 41);
		CHECK(keep[1].at("k").at("s").str_view() == ownership_text);
	});
}

static void ownership_escape_array() {
	balanced("a store inside the tree, through an array element moved out", [&] {
		std::vector<MsgPack> keep;
		keep.reserve(2);
		{
			MsgPack m = MsgPack::unserialize(MsgPack({ { "a", { { "x", 41 }, { "s", ownership_text } } }, { "arr", { { { "k", 1 } }, 2 } } }).serialize());
			keep.emplace_back(std::move(m.at("arr").at(0).at("k")));
			m.at("arr").at(0).at("k") = std::move(m.at("a"));
			CHECK(m.at("arr").at(0).at("k").at("x").u64() == 41);
			keep.emplace_back(std::move(m.at("arr").at(0)));   // an element: holds nothing of m
		}
		CHECK(keep[0].u64() == 1);
		CHECK(keep[1].at("k").at("x").u64() == 41);
		CHECK(keep[1].at("k").at("s").str_view() == ownership_text);
	});
}


// {"x": n, "y": {"x": n + 1, ...}}, `depth` maps deep.
static MsgPack ownership_small(int n, int depth) {
	if (depth == 0) {
		return MsgPack(n);
	}
	return MsgPack({ { "x", n }, { "y", ownership_small(n + 1, depth - 1) } });
}

static MsgPack ownership_model_root() {
	return MsgPack::unserialize(MsgPack({ { "a", ownership_small(1, 2) }, { "b", ownership_small(10, 3) }, { "c", { { "d", ownership_small(20, 1) }, { "e", 5 } } } }).serialize());
}

// The re-review's model seed 16, reduced to the steps that matter: /c/d takes b's slot a's body by a swap, b's
// chain goes with its index, and a store into /c/d reads what the swap left there.
static void ownership_seed16() {
	balanced("the model's seed 16", [&] {
		std::vector<MsgPack> pool;
		{
			MsgPack root = ownership_model_root();
			std::swap(root.at("c").at("e"), root.at("c").at("d").at("x"));
			root.at("a") = 3;
			std::swap(root.at("b").at("y").at("y"), root.at("c").at("e"));
			CHECK(root.at("c").at("d").erase("x") == 1);
			root.at("b").put("a", ownership_small(10, 1));
			std::swap(root.at("b").at("a"), root.at("c").at("d"));
			CHECK(root.at("c").at("d").at("y").u64() == 11);
			root.at("b") = 17;   // b's index drops
			*root.find("b") = "d";
			pool.emplace_back(std::move(root.at("d")));
			root.at("d") = ownership_small(121, 0);
			MsgPack old = std::move(root.at("c").at("d"));
			root.at("c").at("d") = std::move(pool[0]);
			pool[0] = std::move(old);
			CHECK(root.at("c").at("d").u64() == 17);
			CHECK(pool[0].at("x").u64() == 10);
			CHECK(pool[0].at("y").u64() == 11);
		}
		CHECK(pool[0].at("x").u64() == 10);
		CHECK(pool[0].at("y").u64() == 11);
	});
}


// The re-review's random model: swaps, moves out and in, scalar assignments, erases, puts, renames and deep copies
// over a nested map and a pool of parts. Each part reads the same after the root goes; the sanitizers and the
// count (`balanced`) check the rest. Renames and puts take a fresh key: an existing one reaches main's N2 and
// N6.
static unsigned ownership_rng(unsigned& state, unsigned n) {
	state = state * 1103515245u + 12345u;
	return (state >> 16) % n;
}

static void ownership_places(MsgPack& v, std::vector<std::string>& path, std::vector<std::vector<std::string>>& out) {
	if (!v.is_map()) {
		return;
	}
	std::vector<std::string> keys;   // from a decoded copy: a stored body's own `_key` may be another map's
	MsgPack copy = MsgPack::unserialize(v.serialize());
	for (auto it = copy.begin(); it != copy.end(); ++it) {
		keys.emplace_back(MsgPack(*it).str_view());
	}
	for (const auto& k : keys) {
		path.push_back(k);
		out.push_back(path);
		ownership_places(v.at(k), path, out);
		path.pop_back();
	}
}

static MsgPack& ownership_at(MsgPack& root, const std::vector<std::string>& p) {
	MsgPack* v = &root;
	for (const auto& k : p) {
		v = &v->at(k);
	}
	return *v;
}

static void ownership_model(unsigned seed, int steps = 120) {
	static const char* const keys[] = { "a", "b", "c", "d", "e" };
	unsigned rng = seed;
	std::vector<MsgPack> pool;
	std::vector<std::string> before;
	{
		MsgPack root = ownership_model_root();
		for (int step = 0; step < steps; ++step) {
			std::vector<std::vector<std::string>> ps;
			std::vector<std::string> path;
			ownership_places(root, path, ps);
			const unsigned op = ownership_rng(rng, 9);
			if (ps.empty()) {
				root.put(keys[ownership_rng(rng, 5)], ownership_small(step, 2));
				continue;
			}
			const auto& p = ps[ownership_rng(rng, unsigned(ps.size()))];
			auto prefix = [](const std::vector<std::string>& a, const std::vector<std::string>& b) {
				return a.size() <= b.size() && std::equal(a.begin(), a.end(), b.begin());
			};
			switch (op) {
				case 0: {   // swap two places, neither inside the other
					const auto& q = ps[ownership_rng(rng, unsigned(ps.size()))];
					if (!prefix(p, q) && !prefix(q, p)) {
						std::swap(ownership_at(root, p), ownership_at(root, q));
					}
					break;
				}
				case 1:   // a pool part into a place, the place's value into the pool
					if (!pool.empty()) {
						const unsigned j = ownership_rng(rng, unsigned(pool.size()));
						MsgPack old = std::move(ownership_at(root, p));
						ownership_at(root, p) = std::move(pool[j]);
						pool[j] = std::move(old);
					}
					break;
				case 2:   // a scalar over the place: its index drops
					ownership_at(root, p) = step;
					break;
				case 3: {
					std::vector<std::string> parent(p.begin(), p.end() - 1);
					ownership_at(root, parent).erase(p.back());
					break;
				}
				case 4: {   // a fresh key: an existing one whose place holds a stored body is N6
					auto& v = ownership_at(root, p);
					if (v.is_map()) {
						v.put("p" + std::to_string(step), ownership_small(step, int(ownership_rng(rng, 3))));
					}
					break;
				}
				case 5:
					if (!pool.empty()) {
						pool.erase(pool.begin() + long(ownership_rng(rng, unsigned(pool.size()))));
					}
					break;
				case 6:   // a place moved out into the pool, a fresh value in its place
					pool.emplace_back(std::move(ownership_at(root, p)));
					ownership_at(root, p) = ownership_small(100 + step, int(ownership_rng(rng, 3)));
					break;
				case 7: {   // a rename through an iterator, to a fresh key
					std::vector<std::string> parent(p.begin(), p.end() - 1);
					try {
						*ownership_at(root, parent).find(p.back()) = "r" + std::to_string(step);
					} catch (const std::exception&) {
						// at a place holding a stored body, the iterator is that body's own position (N6, main's)
					}
					break;
				}
				case 8:
					pool.emplace_back(MsgPack(ownership_at(root, p)));
					break;
			}
			(void)root.serialize();
			for (const auto& v : pool) {
				(void)v.serialize();
			}
		}
		for (const auto& v : pool) {
			before.push_back(v.serialize());
		}
	}
	for (std::size_t i = 0; i < pool.size(); ++i) {
		CHECK(pool[i].serialize() == before[i]);
		std::vector<std::vector<std::string>> ps;
		std::vector<std::string> path;
		ownership_places(pool[i], path, ps);
		for (const auto& q : ps) {
			(void)ownership_at(pool[i], q).serialize();
		}
	}
}

static void ownership_models(unsigned seeds) {
	for (unsigned seed = 1; seed <= seeds; ++seed) {
		const std::string what = "the random model, seed " + std::to_string(seed);
		balanced(what.c_str(), [&] { ownership_model(seed); });
	}
}


// Rule 6: a map's index dropped while a block of it is held destroys the slots nothing reaches and cuts the
// parent links of the slots it keeps, so a held grandchild's walk stops at its own subtree (D1).
static void ownership_index_drop() {
	const std::string text = "a string longer than a small string's buffer";
	const auto wire = MsgPack({ { "m", { { "s", 1 }, { "c", { { "g", { { "k", 1 } } } } }, { "b", { { "x", { { "y", 1 } } } } } } }, { "t", 2 }, { "u", text } }).serialize();
	for (bool view : { true, false }) {
		balanced(view ? "a view's index dropped while a block is held" : "an index dropped while a block is held", [&] {
			auto zone = std::make_shared<msgpack::zone>();
			MsgPack R = view ? MsgPack::unserialize(wire, zone) : MsgPack::unserialize(wire);
			CHECK(R.at("m").at("b").at("x").at("y").u64() == 1);
			MsgPack hs = std::move(R.at("m").at("s"));
			MsgPack hg = std::move(R.at("m").at("c").at("g"));
			CHECK(hg.at("k").u64() == 1);
			R["t"] = 2;   // a view's first write copies its tree, the moved-out parts left out, before the count
			const long before = live_count();
			CHECK(R.erase("m") == 1);
			const long after = live_count();
			std::printf("  the erase freed %ld allocations\n", before - after);
			CHECK(!counted || before - after == 2);   // b's and x's blocks, beside the held s
			const char* u = R.at("u").str_view().data();
			for (int round = 0; round < 2; ++round) {
				bool threw = false;
				try {
					hg["k"] = 2 + round;
				} catch (const msgpack::const_error&) {
					threw = true;
				}
				CHECK(threw == view);   // a view's part outside its tree cannot copy itself
				CHECK(R.at("u").str_view().data() == u);   // nor the tree it left
				CHECK(hg.at("k").u64() == (view ? 1u : unsigned(2 + round)));
				CHECK(R.find("m") == R.end());
				CHECK(R.at("t").u64() == 2);
				R["n"] = round;   // reuses the erased entry's place
			}
			CHECK(hs.u64() == 1);
			CHECK(R.size() == 3);
			CHECK(R.serialize() == MsgPack({ { "t", 2 }, { "u", text }, { "n", 1 } }).serialize());
		});
	}
}


// Rule 7: an array in a block links its elements to an anchor that lives as long as the array: a view's element
// writes through it, and an element of an erased array is outside any tree.
static void ownership_anchor() {
	const std::string text = "a string longer than a small string's buffer";
	const auto wire = MsgPack({ { "arr", { { { "e", 1 } }, 2 } }, { "t", 1 }, { "u", text } }).serialize();
	balanced("a view's element written through its array's anchor", [&] {
		auto zone = std::make_shared<msgpack::zone>();
		MsgPack R = MsgPack::unserialize(wire, zone);
		R.at("arr").at(0).put("e", 5);
		CHECK(R.at("arr").at(0).at("e").u64() == 5);
		CHECK(R.serialize() == MsgPack({ { "arr", { { { "e", 5 } }, 2 } }, { "t", 1 }, { "u", text } }).serialize());
	});

	balanced("a view's element held after its array is erased", [&] {
		auto zone = std::make_shared<msgpack::zone>();
		MsgPack R = MsgPack::unserialize(wire, zone);
		MsgPack e = std::move(R.at("arr").at(0));
		CHECK(e.at("e").u64() == 1);
		CHECK(R.erase("arr") == 1);
		R["n"] = 0;   // reuses the array's place
		const char* u = R.at("u").str_view().data();
		bool threw = false;
		try {
			e["e"] = 5;
		} catch (const msgpack::const_error&) {
			threw = true;
		}
		CHECK(threw);
		CHECK(R.at("u").str_view().data() == u);   // its walk ends at itself: no copy of the tree it left
		CHECK(e.at("e").u64() == 1);
		CHECK(R.serialize() == MsgPack({ { "t", 1 }, { "u", text }, { "n", 0 } }).serialize());
	});
}


// Rule 8: an erase releases what the slot's places hold besides its own bodies, its own other body included, so
// a key moved out and back into its value's place does not keep the slot (D3).
static void ownership_erase_releases() {
	balanced("churn of a key stored in its own value's place", [&] {
		MsgPack m = MsgPack::MAP();
		m["base"] = 0;
		long at1k = 0, at4k = 0;
		for (int i = 0; i < 4000; ++i) {
			m["a"] = MsgPack({ { "x", i } });
			MsgPack k = std::move(*m.find("a"));
			MsgPack v = std::move(m.at("a"));
			CHECK(k.str() == "a");
			CHECK(v.at("x").u64() == unsigned(i));
			m.at("a") = std::move(k);
			v = MsgPack();
			CHECK(m.erase("a") == 1);
			if (i == 999) {
				at1k = live_count();
			}
			if (i == 3999) {
				at4k = live_count();
			}
		}
		std::printf("churn of a key stored in its own value's place: %ld allocations live after 1k, %ld after 4k\n", at1k, at4k);
		CHECK(at1k == at4k);
		CHECK(m.serialize() == MsgPack({ { "base", 0 } }).serialize());
	});
}


static void map_ownership() {
	ownership_own_place();
	ownership_first_block();
	ownership_kept();
	ownership_stores();
	ownership_escape_nested();
	ownership_escape_root();
	ownership_escape_array();
	ownership_seed16();
	ownership_models(200);
	ownership_index_drop();
	ownership_anchor();
	ownership_erase_releases();
	std::printf("map ownership OK\n");
}
