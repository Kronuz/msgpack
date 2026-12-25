// The lifetimes of a map's pool and of a value born a scalar (docs/mechanisms/map-pool.md), checked by value.
//
// Parts moved out of a map are read and changed after the map is gone; parts of one map are released on
// other threads than the map's, at once; a nested map is changed after its first search; and a value born a
// scalar is given a string, a map and an array. Run under AddressSanitizer for a pool freed while a part
// holds it, and under ThreadSanitizer for releases that race on a pool.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "msgpack.h"

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
			std::exit(1); \
		} \
	} while (0)


static const std::string long_text = "a string longer than any small string buffer holds";


// A map of n keys "k0".."k<n-1>": value i at "k<i>" for even i, {"i": i, "s": "<long_text><i>"} for odd i.
// Packed with msgpack-c alone, so the expected bytes do not come from the code under test.
static std::string doc_wire(std::size_t n) {
	msgpack::sbuffer buffer;
	msgpack::packer<msgpack::sbuffer> packer(&buffer);
	packer.pack_map(static_cast<uint32_t>(n));
	for (std::size_t i = 0; i < n; ++i) {
		packer.pack(std::string("k") + std::to_string(i));
		if (i % 2 == 0) {
			packer.pack(i);
		} else {
			packer.pack_map(2);
			packer.pack(std::string("i"));
			packer.pack(i);
			packer.pack(std::string("s"));
			packer.pack(long_text + std::to_string(i));
		}
	}
	return std::string(buffer.data(), buffer.size());
}


static std::string key(std::size_t i) {
	return std::string("k") + std::to_string(i);
}


static void check_value(const MsgPack& v, std::size_t i) {
	if (i % 2 == 0) {
		CHECK(v.u64() == i);
	} else {
		CHECK(v.size() == 2);
		CHECK(v.at("i").u64() == i);
		CHECK(v.at("s").str() == long_text + std::to_string(i));
	}
}


// The same document, from the wire and from puts into a new map.
static MsgPack decoded(std::size_t n) {
	return MsgPack::unserialize(doc_wire(n));
}

static MsgPack put_one_by_one(std::size_t n) {
	MsgPack m = MsgPack::MAP();
	for (std::size_t i = 0; i < n; ++i) {
		if (i % 2 == 0) {
			m.put(key(i), i);
		} else {
			MsgPack inner = MsgPack::MAP();
			inner.put("i", i);
			inner.put("s", long_text + std::to_string(i));
			m.put(key(i), inner);
		}
	}
	CHECK(m.serialize() == doc_wire(n));
	return m;
}


// Every value and one key moved out of a searched map, the map dropped, then each part read and changed.
static void test_parts_kept_past_their_map() {
	for (std::size_t n : {std::size_t(1), std::size_t(8), std::size_t(9), std::size_t(100)}) {
		for (auto make : {decoded, put_one_by_one}) {
			std::vector<MsgPack> values;
			std::optional<MsgPack> first_key;
			{
				MsgPack m = make(n);
				for (std::size_t i = 0; i < n; ++i) {
					check_value(m.at(key(i)), i);   // every nested map searched, so it has a pool of its own
				}
				first_key.emplace(std::move(*m.begin()));
				values.reserve(n);
				for (std::size_t i = 0; i < n; ++i) {
					values.emplace_back(std::move(m.at(key(i))));
				}
			}
			CHECK(first_key->str() == "k0");
			*first_key = "renamed";
			CHECK(first_key->str() == "renamed");
			for (std::size_t i = 0; i < n; ++i) {
				check_value(values[i], i);
			}
			// Changed after the map is gone: a new key into a kept map, a kept number given a map.
			for (std::size_t i = 0; i < n; ++i) {
				if (i % 2 == 1) {
					values[i].put("new", long_text);
					for (std::size_t j = 0; j < 20; ++j) {
						values[i].put(key(j), j);   // past the map's first chunk
					}
					CHECK(values[i].size() == 23);
					CHECK(values[i].at("new").str() == long_text);
					CHECK(values[i].at("k19").u64() == 19);
					CHECK(values[i].at("s").str() == long_text + std::to_string(i));
				} else {
					values[i] = MsgPack({ { "was", i }, { "s", long_text } });
					CHECK(values[i].at("was").u64() == i);
					CHECK(values[i].at("s").str() == long_text);
				}
			}
			// Released in an order unlike the map's.
			while (!values.empty()) {
				values.pop_back();
				if (!values.empty()) {
					CHECK(values.front().at("was").u64() == 0);
				}
			}
			CHECK(first_key->str() == "renamed");
		}
	}

	// A part of a nested map kept past the root, its map and its grandparent's pool both pinned.
	std::optional<MsgPack> deep;
	{
		MsgPack root = MsgPack::MAP();
		root.put("outer", MsgPack::unserialize(doc_wire(4)));
		CHECK(root.at("outer").at("k1").at("i").u64() == 1);
		deep.emplace(std::move(root.at("outer").at("k1")));
	}
	check_value(*deep, 1);
	deep->put("i", long_text);
	CHECK(deep->at("i").str() == long_text);

	std::printf("parts kept past their map OK\n");
}


// Parts of one map released at once on threads other than the one that drops the map.
static void test_parts_released_on_other_threads() {
	constexpr std::size_t threads = 4;
	for (std::size_t round = 0; round < 50; ++round) {
		const std::size_t n = 8 + 13 * round % 120;
		std::vector<std::vector<MsgPack>> parts(threads);
		std::optional<MsgPack> map;
		map.emplace(round % 2 ? decoded(n) : put_one_by_one(n));
		for (std::size_t i = 0; i < n; ++i) {
			check_value(map->at(key(i)), i);
		}
		for (std::size_t i = 0; i < n; i += 2) {   // every other value leaves; the rest go with the map
			parts[i % threads].emplace_back(std::move(map->at(key(i))));
		}
		std::atomic<bool> go{false};
		std::vector<std::thread> workers;
		for (std::size_t t = 0; t < threads; ++t) {
			workers.emplace_back([&, t] {
				while (!go.load(std::memory_order_relaxed)) { }   // relaxed: no order between the releases
				for (const auto& part : parts[t]) {
					CHECK(!part.is_undefined());
				}
				parts[t].clear();
			});
		}
		std::thread dropper([&] {
			while (!go.load(std::memory_order_relaxed)) { }
			map.reset();
		});
		go.store(true, std::memory_order_relaxed);
		for (auto& w : workers) {
			w.join();
		}
		dropper.join();
	}
	std::printf("parts released on other threads OK\n");
}


// {"a": {"b": 1, "c": {"d": "<long_text>"}}, "e": [1, {"f": 2}]}, and the same after the changes below,
// packed with msgpack-c alone.
static std::string nested_wire(bool changed) {
	msgpack::sbuffer buffer;
	msgpack::packer<msgpack::sbuffer> packer(&buffer);
	packer.pack_map(2);
	packer.pack(std::string("a"));
	packer.pack_map(changed ? 12 : 2);
	packer.pack(std::string(changed ? "renamed" : "b"));
	packer.pack(changed ? 5 : 1);
	packer.pack(std::string("c"));
	packer.pack_map(1);
	packer.pack(std::string("d"));
	packer.pack(changed ? std::string("short") : long_text);
	if (changed) {
		for (int j = 0; j < 10; ++j) {
			packer.pack(key(j));
			packer.pack(long_text + std::to_string(j));
		}
	}
	packer.pack(std::string("e"));
	packer.pack_array(2);
	packer.pack(1);
	packer.pack_map(1);
	packer.pack(std::string("f"));
	packer.pack(changed ? 7 : 2);
	return std::string(buffer.data(), buffer.size());
}


// A nested map changed after its first search: the root serializes the change and reads it back by value.
static void test_nested_map_changed_after_its_search() {
	MsgPack m = MsgPack::unserialize(nested_wire(false));
	CHECK(m.serialize() == nested_wire(false));
	CHECK(m.at("a").at("b").u64() == 1);
	CHECK(m.at("a").at("c").at("d").str() == long_text);
	CHECK(m.at("e").at(1).at("f").u64() == 2);

	m.at("a").put("b", 5);
	m.at("a").at("c").put("d", "short");
	for (std::size_t j = 0; j < 10; ++j) {
		m.at("a").put(key(j), long_text + std::to_string(j));   // grows the map past its first chunk
	}
	m.at("e").at(1).put("f", 7);
	for (auto it = m.at("a").begin(); it != m.at("a").end(); ++it) {
		if (it->str() == "b") {
			*it = "renamed";
		}
	}

	CHECK(m.serialize() == nested_wire(true));
	auto& a = m.at("a");
	CHECK(a.size() == 12);
	CHECK(a.find("b") == a.end());
	CHECK(a.at("renamed").u64() == 5);
	CHECK(a.at("c").at("d").str() == "short");
	for (std::size_t j = 0; j < 10; ++j) {
		CHECK(a.at(key(j)).str() == long_text + std::to_string(j));
	}
	CHECK(m.at("e").at(1).at("f").u64() == 7);

	// A copy reads the same and shares nothing.
	MsgPack copy = m;
	m.at("a").put("renamed", 6);
	CHECK(copy.serialize() == nested_wire(true));
	CHECK(copy.at("a").at("renamed").u64() == 5);
	CHECK(m.at("a").at("renamed").u64() == 6);

	std::printf("nested map changed after its search OK\n");
}


// A value born a scalar (no zone) given a string, a map and an array, then read and changed.
static void test_scalar_born_values() {
	MsgPack v(5);
	MsgPack copy = v;   // a scalar's copy: no zone either
	v = long_text;
	CHECK(v.str() == long_text);
	CHECK(copy.u64() == 5);
	v = MsgPack({ { "a", 1 }, { "b", long_text } });
	CHECK(v.size() == 2);
	CHECK(v.at("a").u64() == 1);
	CHECK(v.at("b").str() == long_text);
	v.put("c", MsgPack({ 1, 2, long_text }));
	CHECK(v.at("c").at(2).str() == long_text);
	v.at("c").push_back(MsgPack({ { "d", long_text } }));
	CHECK(v.at("c").at(3).at("d").str() == long_text);

	msgpack::sbuffer buffer;
	msgpack::packer<msgpack::sbuffer> packer(&buffer);
	packer.pack_map(3);
	packer.pack(std::string("a"));
	packer.pack(1);
	packer.pack(std::string("b"));
	packer.pack(long_text);
	packer.pack(std::string("c"));
	packer.pack_array(4);
	packer.pack(1);
	packer.pack(2);
	packer.pack(long_text);
	packer.pack_map(1);
	packer.pack(std::string("d"));
	packer.pack(long_text);
	CHECK(v.serialize() == std::string(buffer.data(), buffer.size()));

	// Back to a scalar and to a map again; its zone stays.
	v = 7;
	CHECK(v.u64() == 7);
	v = MsgPack({ { "x", long_text } });
	CHECK(v.at("x").str() == long_text);

	// Born undefined: built by operator[] and push_back.
	MsgPack w;
	w["x"]["y"] = long_text;
	w["x"]["z"] = 2;
	CHECK(w.at("x").at("y").str() == long_text);
	CHECK(w.at("x").at("z").u64() == 2);
	MsgPack a = MsgPack::ARRAY();
	a.push_back(long_text);
	a.push_back(3);
	CHECK(a.size() == 2);
	CHECK(a.at(0).str() == long_text);
	CHECK(a.at(1).u64() == 3);

	// A scalar copied into a tree and a tree's scalar copied out.
	MsgPack m = MsgPack::unserialize(doc_wire(4));
	m.put("k0", copy);
	CHECK(m.at("k0").u64() == 5);
	MsgPack out = m.at("k2");
	m.put("k2", 9);
	CHECK(out.u64() == 2);
	out = long_text;
	CHECK(out.str() == long_text);
	CHECK(m.at("k2").u64() == 9);

	// Undefined whose marker is another unit's, freed after the copy: nothing points at it.
	{
		auto marker = std::make_unique<char[]>(2);
		msgpack::object o;
		o.type = msgpack::type::EXT;
		o.via.ext.ptr = marker.get();
		o.via.ext.size = 1;
		MsgPack u(o);
		MsgPack held = MsgPack::MAP();
		held.put("u", o);
		marker.reset();
		CHECK(u.is_undefined());
		CHECK(held.at("u").is_undefined());
		CHECK(u.serialize() == MsgPack().serialize());
	}

	std::printf("scalar-born values OK\n");
}


int main() {
	test_parts_kept_past_their_map();
	test_parts_released_on_other_threads();
	test_nested_map_changed_after_its_search();
	test_scalar_born_values();
	std::printf("msgpack map pool OK\n");
	return 0;
}
