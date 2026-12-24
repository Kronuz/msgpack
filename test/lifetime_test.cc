// Lifetime tests for MsgPack::unserialize, which keeps the unpacker's zone as the value's own.
//
// The value must stay valid after the input buffer is gone, after the other values that were
// made from it are gone, and when it is copied, moved, mutated and read from other threads.
// Run under AddressSanitizer to see a premature release of the zone.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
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


static MsgPack record(int i) {
	return MsgPack({
		{ "id", i },
		{ "name", "record number " + std::to_string(i) },
		{ "tags", { "alpha", "beta", "a tag that is longer than the small string buffer holds" } },
		{ "nested", { { "ratio", 0.25 * i }, { "ok", true }, { "none", nullptr }, { "deep", { { "list", { 1, 2, 3 } } } } } },
	});
}


// A value read from a buffer that is overwritten and released straight after the read.
static void test_value_does_not_point_into_the_input() {
	MsgPack source = record(7);
	const std::string wire = source.serialize();

	std::size_t off = 0;
	char* buffer = static_cast<char*>(std::malloc(wire.size()));
	std::memcpy(buffer, wire.data(), wire.size());
	MsgPack value = MsgPack::unserialize(buffer, wire.size(), off);
	CHECK(off == wire.size());
	std::memset(buffer, 0xa5, wire.size());
	std::free(buffer);

	CHECK(value.serialize() == wire);
	CHECK(value["name"].str() == "record number 7");
	CHECK(value["tags"].at(2).str() == "a tag that is longer than the small string buffer holds");
	CHECK(value["nested"]["deep"]["list"].at(2).as_u64() == 3);
	CHECK(value.to_string() == source.to_string());
	CHECK(value.hash() == source.hash());
}


// The value is returned out of the frame that made it and out of the function that holds the bytes.
static MsgPack read_from_a_local(int i) {
	std::string wire = record(i).serialize();
	MsgPack value = MsgPack::unserialize(wire);
	for (char& c : wire) {
		c = 'x';
	}
	return value;
}

static void test_value_outlives_its_unpacker() {
	std::vector<MsgPack> values;
	for (int i = 0; i < 50; ++i) {
		values.push_back(read_from_a_local(i));
	}
	for (int i = 0; i < 50; ++i) {
		CHECK(values[i].serialize() == record(i).serialize());
		CHECK(values[i]["id"].as_i64() == i);
		CHECK(values[i]["name"].str() == "record number " + std::to_string(i));
	}
}


static void test_copies_are_independent() {
	std::string wire = record(3).serialize();
	std::unique_ptr<MsgPack> original(new MsgPack(MsgPack::unserialize(wire)));
	MsgPack copy(*original);
	MsgPack assigned;
	assigned = *original;

	// the copy and the assignment do not depend on the original
	original.reset();
	CHECK(copy.serialize() == wire);
	CHECK(assigned.serialize() == wire);
	CHECK(copy["nested"]["deep"]["list"].at(0).as_u64() == 1);

	// nor the other way around
	copy["name"] = "changed";
	copy["nested"]["deep"]["list"].push_back(4);
	CHECK(assigned["name"].str() == "record number 3");
	CHECK(assigned["nested"]["deep"]["list"].size() == 3);
	CHECK(copy["name"].str() == "changed");
	CHECK(copy["nested"]["deep"]["list"].size() == 4);

	// a copy of a part of the value
	std::unique_ptr<MsgPack> value(new MsgPack(MsgPack::unserialize(wire)));
	MsgPack part((*value)["nested"]);
	value.reset();
	CHECK(part["deep"]["list"].at(1).as_u64() == 2);
	CHECK(part["ok"].as_boolean());
}


static void test_moves() {
	std::string wire = record(4).serialize();
	MsgPack a = MsgPack::unserialize(wire);
	MsgPack b(std::move(a));
	CHECK(b.serialize() == wire);
	MsgPack c;
	{
		MsgPack d = MsgPack::unserialize(wire);
		c = std::move(d);
	}
	CHECK(c.serialize() == wire);
	std::vector<MsgPack> v;
	for (int i = 0; i < 100; ++i) {
		v.push_back(MsgPack::unserialize(wire));   // reallocations move the values
	}
	for (auto& m : v) {
		CHECK(m.serialize() == wire);
	}
}


// A part taken out of the value keeps the whole tree alive.
static void test_a_part_outlives_the_value() {
	std::string wire = record(5).serialize();
	std::unique_ptr<MsgPack> value(new MsgPack(MsgPack::unserialize(wire)));
	MsgPack nested = std::move((*value)["nested"]);
	value.reset();
	CHECK(nested["deep"]["list"].at(2).as_u64() == 3);
	CHECK(nested["ratio"].as_f64() == 1.25);
	nested["extra"] = "added after the value is gone";
	CHECK(nested["extra"].str() == "added after the value is gone");
	CHECK(nested.to_string().find("added after") != std::string::npos);
	CHECK(nested.hash() == nested.hash());
}


// A map's bodies live in one block (docs/mechanisms/map-blocks.md): a key moved out of an iteration keeps the
// block, and the map's later blocks keep its earlier bodies where they were.
static void test_a_key_outlives_its_map() {
	std::string wire = record(6).serialize();
	std::vector<MsgPack> keys;
	{
		MsgPack value = MsgPack::unserialize(wire);
		for (auto it = value["nested"].begin(); it != value["nested"].end(); ++it) {
			keys.emplace_back(MsgPack(*it));            // a copy
		}
		auto it = value["nested"].begin();
		keys.emplace_back(std::move(*it));              // the key's handle itself
	}
	CHECK(keys.size() == 5);
	CHECK(keys[4].str() == keys[0].str());
	for (const auto& key : keys) {
		CHECK(!key.str().empty());
	}

	MsgPack grown = MsgPack::MAP();
	grown.put("k0", 0);
	MsgPack& first = grown["k0"];
	for (int i = 1; i < 1000; ++i) {
		grown.put("k" + std::to_string(i), i);           // chains blocks; the first body stays
	}
	CHECK(first.as_i64() == 0);
	first = 7;
	CHECK(grown["k0"].as_i64() == 7);
	CHECK(grown["k999"].as_i64() == 999);
}


// An erased entry whose value has a child held outside the map stays in its block until the block goes, so
// the child's parent link stays valid; an entry nothing holds gives its place to the next key.
static void test_an_erased_entry_with_a_held_child() {
	std::string wire = record(8).serialize();
	MsgPack deep;
	MsgPack tag;
	{
		MsgPack value = MsgPack::unserialize(wire);
		MsgPack moved_deep(std::move(value["nested"]["deep"]));
		deep = moved_deep;   // a copy, to read after the original goes
		MsgPack moved_tag(std::move(value["tags"].at(2)));
		CHECK(value.erase("nested") == 1);
		CHECK(value.erase("tags") == 1);
		value.put("nested", 1);
		value.put("tags", "none");
		CHECK(value["nested"].as_i64() == 1);
		CHECK(value["tags"].str() == "none");
		CHECK(value.find("id") != value.end());
		CHECK(moved_deep["list"].at(2).as_u64() == 3);
		moved_deep["list"].push_back(4);
		CHECK(moved_deep["list"].size() == 4);
		CHECK(moved_tag.str() == "a tag that is longer than the small string buffer holds");
		tag = std::move(moved_tag);
	}
	CHECK(deep["list"].at(0).as_u64() == 1);
	CHECK(tag.str() == "a tag that is longer than the small string buffer holds");
}


// A key moved out of a nested map is renamed after its map's entry was erased and the key put again: the rename
// goes to the erased map (kept while the key holds its block), never to the new value in the erased one's place.
// The second case drops the nested map's index (a replace) before the erase.
static void test_a_held_key_renamed_after_its_map_is_erased() {
	for (bool replace_first : {false, true}) {
		MsgPack value = MsgPack::unserialize(MsgPack({ { "id", 1 }, { "nested", { { "ratio", 1 }, { "ok", true } } } }).serialize());
		auto it = value["nested"].begin();
		MsgPack key(std::move(*it));
		CHECK(key.str() == "ratio");
		if (replace_first) {
			value["nested"] = 7;
			CHECK(value["nested"].as_i64() == 7);
		}
		CHECK(value.erase("nested") == 1);
		value.put("nested", MsgPack({ { "ratio", 5 }, { "ok", false } }));
		CHECK(value["nested"]["ratio"].as_i64() == 5);
		key = "renamed";
		CHECK(key.str() == "renamed");
		CHECK(value["nested"].size() == 2);
		CHECK(value["nested"]["ratio"].as_i64() == 5);
		CHECK(value["nested"].find("renamed") == value["nested"].end());
		CHECK(value["nested"]["ok"].as_boolean() == false);
		CHECK(value.serialize() == MsgPack({ { "id", 1 }, { "nested", { { "ratio", 5 }, { "ok", false } } } }).serialize());
	}
}


// Mutation allocates in the zone the unpacker filled: grow it well past one chunk.
// (Pushing records onto an array of maps after touching some of them is not exercised: that
// sequence reads freed memory in the frozen implementation too, see CHANGELOG.md.)
static void test_growth_after_unserialize() {
	MsgPack numbers = MsgPack::ARRAY();
	for (int i = 0; i < 400; ++i) {
		numbers.push_back(i * 1000003LL);
	}
	std::string wire = numbers.serialize();
	MsgPack value = MsgPack::unserialize(wire);
	CHECK(value.size() == 400);
	for (int i = 400; i < 4000; ++i) {
		value.push_back(i * 1000003LL);
	}
	CHECK(value.size() == 4000);
	for (int i = 0; i < 4000; i += 37) {
		CHECK(value.at(static_cast<std::size_t>(i)).as_i64() == i * 1000003LL);
	}
	MsgPack again = MsgPack::unserialize(value.serialize());
	CHECK(again == value);

	MsgPack map = MsgPack::unserialize(record(1).serialize());
	for (int i = 0; i < 2000; ++i) {
		map["key" + std::to_string(i)] = std::string(static_cast<std::size_t>(i % 200), 'v');
	}
	for (int i = 0; i < 500; ++i) {
		map["tags"].push_back("tag " + std::to_string(i));
	}
	CHECK(map.size() == 2004);
	CHECK(map["key1999"].str().size() == 199);
	CHECK(map["tags"].size() == 503);
	CHECK(map["tags"].at(502).str() == "tag 499");
	CHECK(map["id"].as_u64() == 1);
	CHECK(MsgPack::unserialize(map.serialize()) == map);
}


// A read that fails frees what it allocated, and leaves the offset alone.
static void test_failed_reads() {
	const std::string first = record(1).serialize();
	const std::string two = first + record(2).serialize();
	for (std::size_t len = first.size(); len < two.size(); ++len) {
		std::size_t off = first.size();
		bool threw = false;
		try {
			MsgPack::unserialize(two.data(), len, off);
		} catch (const std::exception&) {
			threw = true;
		}
		CHECK(threw);
		CHECK(off == first.size());
	}
	std::string bad = "\xc1";
	bool threw = false;
	try {
		MsgPack::unserialize(bad);
	} catch (const std::exception&) {
		threw = true;
	}
	CHECK(threw);

	// the offset advances past one value, and the next reads the next
	std::size_t off = 0;
	MsgPack one = MsgPack::unserialize(two.data(), two.size(), off);
	MsgPack second = MsgPack::unserialize(two.data(), two.size(), off);
	CHECK(off == two.size());
	CHECK(one["id"].as_u64() == 1 && second["id"].as_u64() == 2);
}


// The map ownership rules' paths (test/map_ownership.h), here for the sanitizers: nothing is counted.
static constexpr bool counted = false;
template <typename F>
static void balanced(const char* what, F&& f) {
	try {
		f();
	} catch (const std::exception& exc) {
		std::fprintf(stderr, "%s: CHECK failed: threw %s\n", what, exc.what());
		std::exit(1);
	}
}
static long live_count() { return 0; }
#include "map_ownership.h"


// Parts moved out of a map are read and released on another thread while the map's thread changes the map's
// other entries, and drops its index: a release only counts its slot down, and a KEPT slot's last release
// pushes it onto the map's reclaim list, which the map's thread drains (docs/mechanisms/map-blocks.md, rule 9).
static void test_parts_released_on_another_thread() {
	for (bool erase_parts : { false, true }) {
		MsgPack m = MsgPack::unserialize(MsgPack({ { "base", 0 } }).serialize());
		for (int round = 0; round < 50; ++round) {
			for (int i = 0; i < 8; ++i) {
				m["p" + std::to_string(i)] = MsgPack({ { "x", i } });
			}
			for (int i = 0; i < 8; ++i) {
				m["c" + std::to_string(i)] = i;   // after the parts: their erases move no part's entry
			}
			std::vector<MsgPack> parts;
			for (int i = 0; i < 8; ++i) {
				parts.push_back(std::move(m["p" + std::to_string(i)]));
			}
			if (erase_parts) {
				for (int i = 0; i < 8; ++i) {
					CHECK(m.erase("p" + std::to_string(i)) == 1);
				}
			}
			std::thread t([parts = std::move(parts)]() mutable {
				for (std::size_t i = 0; i < parts.size(); ++i) {
					CHECK(parts[i].at("x").u64() == i);
				}
				parts.clear();
			});
			for (int i = 0; i < 200; ++i) {
				const auto key = "c" + std::to_string((i + 4) % 8);
				CHECK(m.erase(key) == 1);
				m[key] = i;
			}
			t.join();
			m = MsgPack::unserialize(MsgPack({ { "base", 0 } }).serialize());   // drops the index
		}
		CHECK(m.at("base").u64() == 0);
	}
}


// Values made on one thread are read and released on others.
static void test_threads() {
	std::vector<std::string> wires;
	for (int i = 0; i < 8; ++i) {
		wires.push_back(record(i).serialize());
	}
	std::vector<std::unique_ptr<MsgPack>> made(8);
	{
		std::vector<std::thread> makers;
		for (int i = 0; i < 8; ++i) {
			makers.emplace_back([&, i] {
				MsgPack m;
				for (int k = 0; k < 200; ++k) {
					m = MsgPack();
					MsgPack v = MsgPack::unserialize(wires[i]);
					CHECK(v.hash() == record(i).hash());
					m = MsgPack::unserialize(wires[i]);
				}
				made[i].reset(new MsgPack(MsgPack::unserialize(wires[i])));
			});
		}
		for (auto& t : makers) {
			t.join();
		}
	}
	std::vector<std::thread> readers;
	for (int i = 0; i < 8; ++i) {
		readers.emplace_back([&, i] {
			MsgPack mine(std::move(*made[i]));
			CHECK(mine.serialize() == wires[i]);
			CHECK(mine["id"].as_i64() == i);
		});
	}
	for (auto& t : readers) {
		t.join();
	}
}


int main() {
	test_value_does_not_point_into_the_input();
	test_value_outlives_its_unpacker();
	test_copies_are_independent();
	test_moves();
	test_a_part_outlives_the_value();
	test_a_key_outlives_its_map();
	test_an_erased_entry_with_a_held_child();
	test_a_held_key_renamed_after_its_map_is_erased();
	test_growth_after_unserialize();
	test_failed_reads();
	test_threads();
	map_ownership();
	test_parts_released_on_another_thread();
	std::printf("msgpack lifetime OK\n");
	return 0;
}
