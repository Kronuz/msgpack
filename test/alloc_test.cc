// Allocation counts of unserialize, hash() and to_string() against the frozen implementation, and of a
// map's index (docs/mechanisms/map-blocks.md).
//
// The counts are deterministic, unlike a timing, and they are where the cost was: an unpacker
// zone copied into a second zone, a Body per node and an 8 KB buffer per leaf for hash(), a
// RapidJSON Document for to_string(), and two bodies and a hash node per key of an indexed map.
// It counts global operator new calls and RapidJSON's allocations, and the malloc calls of
// msgpack::zone (its chunks and its operator new), and what of them is not freed yet.
#ifndef NDEBUG
#define NDEBUG
#endif

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <list>
#include <memory>
#include <new>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

static std::atomic<std::size_t> g_allocations{0};
static std::atomic<std::size_t> g_bytes{0};
static std::atomic<std::size_t> g_news{0};   // operator new calls alone: bodies, hash nodes, blocks
static std::atomic<long> g_live{0};          // allocations not freed yet
static std::atomic<long> g_live_news{0};     // of them, operator new's: a zone's chunks grow with its writes
static std::atomic<long> g_fail_in{-1};      // operator new throws when this many more calls are made

static void* counted_malloc(std::size_t n) {
	++g_allocations;
	g_bytes += n;
	void* p = std::malloc(n);
	if (p) {
		++g_live;
	}
	return p;
}

static void* counted_realloc(void* p, std::size_t n) {
	++g_allocations;
	g_bytes += n;
	void* q = std::realloc(p, n);
	if (!p && q) {
		++g_live;
	}
	return q;
}

// The zone's finalizer array grows with ::realloc: only what it adds to the live allocations is counted.
static void* zone_realloc(void* p, std::size_t n) {
	void* q = std::realloc(p, n);
	if (!p && q) {
		++g_live;
	}
	return q;
}

static void counted_free(void* p) {
	if (p) {
		--g_live;
	}
	std::free(p);
}

void* operator new(std::size_t n) {
	if (g_fail_in.load() >= 0 && g_fail_in.fetch_sub(1) == 0) {
		throw std::bad_alloc();
	}
	++g_allocations;
	++g_news;
	g_bytes += n;
	if (void* p = std::malloc(n ? n : 1)) {
		++g_live;
		++g_live_news;
		return p;
	}
	throw std::bad_alloc();
}

static void counted_delete(void* p) noexcept {
	if (p) {
		--g_live_news;
	}
	counted_free(p);
}

void operator delete(void* p) noexcept { counted_delete(p); }
void operator delete(void* p, std::size_t) noexcept { counted_delete(p); }

// msgpack::zone allocates with ::malloc and frees with ::free: count those calls too.
#define malloc(size) counted_malloc(size)
#define realloc(ptr, size) zone_realloc(ptr, size)
#define free(ptr) counted_free(ptr)
#include "msgpack/zone.hpp"
#undef free
#undef realloc
#undef malloc

#define RAPIDJSON_MALLOC(size) counted_malloc(size)
#define RAPIDJSON_REALLOC(ptr, new_size) counted_realloc(ptr, new_size)
#define RAPIDJSON_FREE(ptr) counted_free(ptr)

#include "msgpack.h"
#include "frozen_msgpack.h"

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
			std::exit(1); \
		} \
	} while (0)


template <typename F>
static std::size_t count(F&& f) {
	std::size_t before = g_allocations;
	f();
	return g_allocations - before;
}

template <typename F>
static std::size_t bytes(F&& f) {
	std::size_t before = g_bytes;
	f();
	return g_bytes - before;
}


template <typename F>
static std::size_t news(F&& f) {
	std::size_t before = g_news;
	f();
	return g_news - before;
}


// Runs f and checks that everything it allocated is freed when it returns.
template <typename F>
static void balanced(const char* what, F&& f) {
	const long before = g_live;
	try {
		f();
	} catch (const std::exception& exc) {
		std::fprintf(stderr, "%s: CHECK failed: threw %s\n", what, exc.what());
		std::exit(1);
	}
	const long after = g_live;
	std::printf("%s: %ld allocations not freed\n", what, after - before);
	CHECK(after == before);
}


// A map of n keys "k0".."k<n-1>", value i at key "k<i>", packed with msgpack-c alone.
static std::string keys_wire(std::size_t n) {
	msgpack::sbuffer buffer;
	msgpack::packer<msgpack::sbuffer> packer(&buffer);
	packer.pack_map(static_cast<uint32_t>(n));
	for (std::size_t i = 0; i < n; ++i) {
		packer.pack(std::string("k") + std::to_string(i));
		packer.pack(i);
	}
	return std::string(buffer.data(), buffer.size());
}


// {"a": {"b": b, "c": 2}, "d": [1, {"e": e}]}, packed with msgpack-c alone.
static std::string nested_wire(int b, int e) {
	msgpack::sbuffer buffer;
	msgpack::packer<msgpack::sbuffer> packer(&buffer);
	packer.pack_map(2);
	packer.pack(std::string("a"));
	packer.pack_map(2);
	packer.pack(std::string("b"));
	packer.pack(b);
	packer.pack(std::string("c"));
	packer.pack(2);
	packer.pack(std::string("d"));
	packer.pack_array(2);
	packer.pack(1);
	packer.pack_map(1);
	packer.pack(std::string("e"));
	packer.pack(e);
	return std::string(buffer.data(), buffer.size());
}


// The blocks of a map grown by k puts: a first block of 8 keys, then each one twice the one before.
static std::size_t chained_blocks(std::size_t k) {
	std::size_t blocks = 0;
	for (std::size_t room = 0, cap = 8; room < k; room += cap, cap *= 2) {
		++blocks;
	}
	return blocks;
}


// A map's index is one block (two bodies a key, and its table), so a search of a decoded map of k keys
// allocates once; puts into a new map fill a first block of 8 keys and then chain blocks twice the size;
// and every block goes when the map goes.
static void map_blocks() {
	for (std::size_t k : {std::size_t(1), std::size_t(8), std::size_t(9), std::size_t(1000)}) {
		const std::string wire = keys_wire(k);
		balanced("a decoded map's search", [&] {
			MsgPack m = MsgPack::unserialize(wire);
			const std::size_t first = news([&] { CHECK(m.find("k0") != m.end()); });
			std::printf("decoded map of %zu keys: its first search makes %zu allocations\n", k, first);
			CHECK(first == 1);
			CHECK(news([&] { CHECK(m.find(std::string("k") + std::to_string(k - 1)) != m.end()); }) == 0);
			for (std::size_t i = 0; i < k; ++i) {
				CHECK(m.at(std::string("k") + std::to_string(i)).u64() == i);
			}
			CHECK(m.find("missing") == m.end());
			CHECK(m.size() == k);
			CHECK(m.serialize() == wire);
		});

		balanced("puts into a new map", [&] {
			MsgPack m = MsgPack::MAP();
			std::vector<std::string> keys;
			for (std::size_t i = 0; i < k; ++i) {
				keys.push_back(std::string("k") + std::to_string(i));
			}
			const std::size_t grown = news([&] {
				for (std::size_t i = 0; i < k; ++i) {
					m.put(keys[i], i);
				}
			});
			std::printf("%zu puts into a new map: %zu allocations, %zu blocks expected\n", k, grown, chained_blocks(k));
			CHECK(grown == chained_blocks(k));
			CHECK(m.size() == k);
			for (std::size_t i = 0; i < k; ++i) {
				CHECK(m.at(keys[i]).u64() == i);
			}
			CHECK(m.serialize() == wire);
		});
	}

	balanced("an empty map", [&] {
		MsgPack m = MsgPack::unserialize(keys_wire(0));
		CHECK(news([&] { CHECK(m.find("k0") == m.end()); }) == 0);
	});

	// A nested map changed after its search: one block per map searched, none for the change, and the root
	// serializes the new value.
	balanced("a nested map changed after a search", [&] {
		MsgPack m = MsgPack::unserialize(nested_wire(1, 3));
		CHECK(news([&] { CHECK(m.at("a").at("b").u64() == 1); }) == 2);
		CHECK(news([&] { m.at("a").put("b", 5); }) == 0);
		CHECK(m.at("a").at("b").u64() == 5);
		CHECK(m.serialize() == nested_wire(5, 3));
	});

	// A view changed after a search copies itself from its root, which the nested bodies reach through
	// their parents: the copy has the new values, the shared tree keeps the old ones.
	balanced("a view's nested map changed after a search", [&] {
		const std::string wire = nested_wire(1, 3);
		auto zone = std::make_shared<msgpack::zone>();
		MsgPack v = MsgPack::unserialize(wire, zone);
		MsgPack other = MsgPack::unserialize(wire, zone);
		CHECK(v.at("a").at("b").u64() == 1);
		CHECK(v.at("d").at(1).at("e").u64() == 3);
		try {
			v.at("a").put("b", 5);
			v.at("d").at(1).put("e", 7);
		} catch (const std::exception& exc) {
			std::fprintf(stderr, "a view's nested write threw: %s\n", exc.what());
			CHECK(false);
		}
		CHECK(v.serialize() == nested_wire(5, 7));
		CHECK(other.serialize() == wire);
	});

	// A key renamed in a nested map after a search: the key's parent is found, and its index follows.
	balanced("a nested key renamed after a search", [&] {
		MsgPack m = MsgPack::unserialize(nested_wire(1, 3));
		auto& inner = m.at("a");
		for (auto it = inner.begin(); it != inner.end(); ++it) {
			if (it->str() == "b") {
				*it = "x";
			}
		}
		CHECK(inner.find("b") == inner.end());
		CHECK(inner.find("x") != inner.end());
		CHECK(inner.at("x").u64() == 1);
		CHECK(inner.at("c").u64() == 2);
		CHECK(inner.size() == 2);
	});

	// Erasing and putting back reuses the erased key's place in the block.
	balanced("erase and put", [&] {
		MsgPack m = MsgPack::unserialize(keys_wire(9));
		CHECK(m.at("k0").u64() == 0);
		CHECK(news([&] {
			for (std::size_t i = 0; i < 100; ++i) {
				CHECK(m.erase("k3") == 1);
				m.put("k3", i);
			}
		}) == 0);
		CHECK(m.at("k3").u64() == 99);
		CHECK(m.size() == 9);
		for (std::size_t i = 0; i < 9; ++i) {
			CHECK(m.find(std::string("k") + std::to_string(i)) != m.end());
		}
	});

	// A handle moved out of a map keeps its block: readable after the map goes, and freed after it.
	balanced("a value and a key moved out of a map", [&] {
		std::vector<MsgPack> kept;
		{
			MsgPack m = MsgPack::unserialize(nested_wire(1, 3));
			auto it = m.begin();
			kept.emplace_back(std::move(*it));   // the key first: the iterator reads it through its value
			kept.emplace_back(std::move(m.at("a")));
		}
		CHECK(kept[0].str() == "a");
		CHECK(kept[1].at("b").u64() == 1);
		CHECK(kept[1].at("c").u64() == 2);
	});

	std::printf("map blocks OK\n");
}


static constexpr bool counted = true;
static long live_count() { return g_live_news; }   // a map's zone keeps what its writes copied in, as an arena
#include "map_ownership.h"


// What the ownership rules cost (docs/mechanisms/map-blocks.md): a handle moved out of a map makes its control
// block, one allocation, and a move back into its place frees it; an array that lives in a block makes its
// anchor on its first search.
static void ownership_costs() {
	balanced("the cost of a move out and back", [&] {
		MsgPack m = MsgPack::unserialize(nested_wire(1, 3));
		CHECK(m.at("a").at("b").u64() == 1);
		std::vector<MsgPack> held;
		held.reserve(1);
		CHECK(news([&] { held.emplace_back(std::move(m.at("a"))); }) == 1);
		const long live = g_live;
		m.at("a") = std::move(held[0]);
		CHECK(g_live == live - 1);
		CHECK(m.at("a").at("c").u64() == 2);
	});

	balanced("the cost of an array in a block", [&] {
		MsgPack m = MsgPack::unserialize(nested_wire(1, 3));
		CHECK(m.at("a").at("b").u64() == 1);
		MsgPack own = MsgPack::unserialize(MsgPack({ 1, { { "e", 3 } } }).serialize());
		const std::size_t own_search = news([&] { CHECK(own.at(1).size() == 1); });
		const std::size_t block_search = news([&] { CHECK(m.at("d").at(1).size() == 1); });
		std::printf("an array's first search: %zu allocations in a block, %zu of its own\n", block_search, own_search);
		CHECK(block_search == own_search + 1);   // the anchor
	});
}


// Rule 11: a move out whose control block cannot be allocated (the move is noexcept) holds the chain as an
// alias, and its slot keeps a count nothing gives back: erased, the slot is never reused while the block lives.
static void ownership_out_of_memory() {
	balanced("a move out whose control block cannot be allocated", [&] {
		MsgPack m = MsgPack::unserialize(keys_wire(9));
		CHECK(m.at("k3").u64() == 3);
		g_fail_in = 0;
		MsgPack h(std::move(m.at("k3")));
		const bool failed = g_fail_in.exchange(-1) < 0;
		CHECK(failed);
		CHECK(h.u64() == 3);
		CHECK(m.erase("k3") == 1);
		for (std::size_t i = 0; i < 4; ++i) {
			m.put("k3", 30 + i);   // the free slots, never h's
			m.put(std::string("n") + std::to_string(i), i);
		}
		CHECK(h.u64() == 3);
		CHECK(m.at("k3").u64() == 33);
		CHECK(m.size() == 13);
	});
}


// A record of 0.5 KB: 15 keys, nested maps and arrays.
static std::string record_wire() {
	MsgPack doc = {
		{ "id", 123456 }, { "name", "a record with a name" }, { "active", true }, { "score", 0.75 },
		{ "tags", { "alpha", "beta", "gamma", "delta" } },
		{ "address", { { "street", "1 Main Street" }, { "city", "Springfield" }, { "zip", "12345" }, { "geo", { { "lat", 12.5 }, { "lon", -7.25 } } } } },
		{ "history", { { { "at", 1 }, { "what", "created" } }, { { "at", 2 }, { "what", "changed" } } } },
		{ "note", "short" }, { "none", nullptr }, { "ratio", 3 }, { "level", 7 }, { "kind", "x" },
		{ "flags", { 1, 2, 3, 4, 5, 6, 7, 8 } }, { "owner", "someone@example.com" }, { "rank", -5 },
	};
	return doc.serialize();
}


int main() {
	const std::string wire = record_wire();

	{ MsgPackOld warm = MsgPackOld::unserialize(wire); MsgPack warm2 = MsgPack::unserialize(wire); }
	(void)MsgPack::undefined();   // a static, made on the first `operator[]` of a missing key

	// unserialize: one zone, not two (the second zone is an operator new and an 8 KB chunk), and the root
	// object in the zone, not in an allocation of its own
	std::size_t old_read = count([&] { MsgPackOld v = MsgPackOld::unserialize(wire); });
	std::size_t new_read = count([&] { MsgPack v = MsgPack::unserialize(wire); });
	std::printf("unserialize: %zu allocations, was %zu\n", new_read, old_read);
	CHECK(new_read + 3 == old_read);
	CHECK(new_read <= 4);

	MsgPackOld old_doc = MsgPackOld::unserialize(wire);
	MsgPack new_doc = MsgPack::unserialize(wire);

	// hash(): none when every key is a string, no key repeats and no value packs to more than 256 bytes
	std::size_t old_hash = count([&] { MsgPackOld v = MsgPackOld::unserialize(wire); v.hash(); }) - old_read;
	std::size_t new_hash = count([&] { MsgPack v = MsgPack::unserialize(wire); v.hash(); }) - new_read;
	std::printf("hash: %zu allocations, was %zu\n", new_hash, old_hash);
	CHECK(old_hash > 20);
	CHECK(new_hash == 0);
	CHECK(old_doc.hash() == new_doc.hash());

	// to_string(): the text goes to the writer from the tree, with no Document
	std::size_t old_json = count([&] { old_doc.to_string(); });
	std::size_t new_json = count([&] { new_doc.to_string(); });
	std::size_t old_pretty = count([&] { old_doc.to_string(2); });
	std::size_t new_pretty = count([&] { new_doc.to_string(2); });
	std::size_t old_json_bytes = bytes([&] { old_doc.to_string(); });
	std::size_t new_json_bytes = bytes([&] { new_doc.to_string(); });
	std::printf("to_string: %zu allocations (%zu bytes), was %zu (%zu); indented %zu, was %zu\n", new_json, new_json_bytes, old_json, old_json_bytes, new_pretty, old_pretty);
	CHECK(new_json < old_json);
	CHECK(new_pretty < old_pretty);
	CHECK(new_json_bytes * 8 < old_json_bytes);
	CHECK(old_doc.to_string() == new_doc.to_string());
	CHECK(old_doc.to_string(2) == new_doc.to_string(2));

	map_blocks();
	map_ownership();
	ownership_costs();
	ownership_out_of_memory();

	std::printf("msgpack allocations OK\n");
	return 0;
}
