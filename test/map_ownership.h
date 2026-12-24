// The paths of a map block's ownership rules (docs/mechanisms/map-blocks.md, "Ownership rules"), each checked
// for values. The including test defines CHECK, balanced(what, f), live_count() and `counted`:
// msgpack_alloc counts allocations and frees; msgpack_lifetime runs the same paths under the sanitizers.
#pragma once

#include <cstdio>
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


// Rule 4: a store into an empty place inside the source's tree owns nothing it lives in, in a sibling's subtree
// as anywhere in the chain; a store into an array place is a copy, so the vector's growth moves no link (D2).
static void ownership_stores() {
	// A value moved into the place its sibling left, the sibling held past the map: the stored handle only links
	// the chain it lives in, so the chain goes with the last outside handle.
	balanced("a value moved into a sibling's emptied place", [&] {
		std::vector<MsgPack> held;
		{
			MsgPack m = MsgPack::unserialize(ownership_wire());
			held.emplace_back(std::move(m.at("a")));
			m.at("a") = std::move(m.at("d"));   // into the emptied handle: a store, not a copy
			CHECK(m.at("a").at(1).at("e").u64() == 3);
		}
		CHECK(held[0].at("b").u64() == 1);
	});

	balanced("a store into a sibling's subtree", [&] {
		MsgPack m = MsgPack::unserialize(MsgPack({ { "a", { { "x", { { "q", 1 } } }, { "y", { { "z", 1 } } } } } }).serialize());
		MsgPack hz = std::move(m.at("a").at("y").at("z"));
		m.at("a").at("y").at("z") = std::move(m.at("a").at("x"));
		CHECK(hz.u64() == 1);
		CHECK(m.at("a").at("y").at("z").at("q").u64() == 1);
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
	ownership_index_drop();
	ownership_anchor();
	ownership_erase_releases();
	std::printf("map ownership OK\n");
}
