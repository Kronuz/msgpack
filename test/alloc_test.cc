// Allocation counts of unserialize, hash() and to_string() against the frozen implementation, and of a
// map's index and a scalar (docs/mechanisms/map-pool.md).
//
// The counts are deterministic, unlike a timing, and they are where the cost was: an unpacker
// zone copied into a second zone, a Body per node and an 8 KB buffer per leaf for hash(), a
// RapidJSON Document for to_string(), two bodies and a hash node per key of an indexed map, and a
// zone per scalar.
// It counts global operator new calls and RapidJSON's allocations, and the malloc calls of
// msgpack::zone (its chunks and its operator new), and what of them is not freed yet.
#ifndef NDEBUG
#define NDEBUG
#endif

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <list>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

static std::atomic<std::size_t> g_allocations{0};
static std::atomic<std::size_t> g_bytes{0};
static std::atomic<std::size_t> g_news{0};   // operator new calls alone: bodies, hash nodes, pools
static std::atomic<long> g_new_bytes{0};     // operator new's bytes not freed yet: a pool's, not a zone's
static std::atomic<long> g_live{0};          // allocations not freed yet
static std::atomic<long> g_new_live{0};      // operator new's alone: a pool's chunks, not a zone's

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

// Each operator new keeps its size in a header before the block, so a delete takes its bytes back.
static constexpr std::size_t new_header = alignof(std::max_align_t);

void* operator new(std::size_t n) {
	++g_allocations;
	++g_news;
	g_bytes += n;
	if (void* p = std::malloc(new_header + n)) {
		++g_live;
		++g_new_live;
		g_new_bytes += long(n);
		*static_cast<std::size_t*>(p) = n;
		return static_cast<char*>(p) + new_header;
	}
	throw std::bad_alloc();
}

void operator delete(void* p) noexcept {
	if (p) {
		--g_new_live;
		p = static_cast<char*>(p) - new_header;
		g_new_bytes -= long(*static_cast<std::size_t*>(p));
	}
	counted_free(p);
}
void operator delete(void* p, std::size_t) noexcept { operator delete(p); }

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
static long new_bytes(F&& f) {
	const long before = g_new_bytes;
	f();
	return g_new_bytes - before;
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
	f();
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


// A map's index is one pool chunk (two bodies a key, its nodes and buckets) sized for the map's capacity, so a
// search of a decoded map of k keys allocates once; puts into a new map take at most one chunk each time the
// map's capacity grows (as its entries' storage does); and every chunk goes when the map goes.
static void map_pool() {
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
			std::size_t capacities = 0;
			const std::size_t grown = news([&] {
				for (std::size_t i = 0, capacity = 0; i < k; ++i) {
					m.put(keys[i], i);
					if (m.capacity() != capacity) {
						capacity = m.capacity();
						++capacities;
					}
				}
			});
			// The first put also makes the map's zone, one operator new (its chunks are malloc's). A capacity step
			// takes a chunk only when the room left runs out: libstdc++'s prime bucket counts can leave a step
			// its room (9 puts: 3 chunks there, 4 with libc++).
			std::printf("%zu puts into a new map: %zu allocations, the zone and at most %zu chunks expected\n", k, grown, capacities);
			CHECK(grown >= 2 && grown <= 1 + capacities);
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

	// A nested map changed after its search: one chunk per map searched, none for the change, and the root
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

	// Erasing and putting back reuses the erased key's control blocks and node from the free lists.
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

	// A long-lived map's value refilled with maps of alternating sizes and searched each time: its index
	// keeps its largest buckets, so no refill takes a chunk (a shrink would strand an array per cycle).
	balanced("a value refilled with maps of alternating sizes", [&] {
		const MsgPack big = MsgPack::unserialize(keys_wire(512));
		const MsgPack small = MsgPack::unserialize(keys_wire(1));
		MsgPack m = MsgPack::MAP();
		const auto refill = [&] {
			m.put("v", small);
			CHECK(m.at("v").find("k0") != m.at("v").end());
			m.put("v", big);
			CHECK(m.at("v").find("k0") != m.at("v").end());
		};
		refill();
		const long before = g_new_live;
		for (std::size_t i = 0; i < 1000; ++i) {
			refill();
		}
		std::printf("1000 refills of a map's value: %ld allocations kept\n", long(g_new_live - before));
		CHECK(g_new_live == before);
		CHECK(m.at("v").size() == 512);
	});

	// A part moved out of a map keeps its pool: readable after the map goes, its memory freed only with the
	// last part, then every allocation.
	balanced("a value and a key moved out of a map", [&] {
		const long before = g_live;
		std::optional<MsgPack> key, value;   // a move assignment into a MsgPack assigns its value: no vector
		{
			MsgPack m = MsgPack::unserialize(nested_wire(1, 3));
			auto it = m.begin();
			key.emplace(std::move(*it));   // the key first: the iterator reads it through its value
			value.emplace(std::move(m.at("a")));
		}
		CHECK(key->str() == "a");
		CHECK(value->at("b").u64() == 1);
		CHECK(value->at("c").u64() == 2);
		key.reset();
		CHECK(g_live > before);
		CHECK(value->at("c").u64() == 2);
		value.reset();
		CHECK(g_live == before);
	});

	std::printf("map pool OK\n");
}


// The most a map's pool may hold for a map of capacity c: per key what a key costs in a decoded map of 1,024
// keys (its two bodies, its node and its share of the buckets), a bucket array of bit_ceil(max(4, c))
// pointers with half again for a library that takes the next prime, and 256 bytes for the pool's header. A
// small map costs per key what a large one does: nothing is held for keys the map does not have.
static std::size_t pool_bound(std::size_t c) {
	static const std::size_t per_key = [] {
		MsgPack big = MsgPack::unserialize(keys_wire(1024));
		return new_bytes([&] { CHECK(big.find("k0") != big.end()); }) / 1024;
	}();
	return c * std::size_t(per_key) + std::bit_ceil(std::max<std::size_t>(4, c)) * sizeof(void*) * 3 / 2 + 256;
}


// A document's pool after the document is destroyed: nothing when no part of it is kept, and at most
// pool_bound(capacity) while a part keeps it, for decoded maps of 1 to 16 keys and 100, searched as they were
// decoded and after one put (an index's own field, as Xapiand puts into a decoded document).
static void pool_bound_after_document() {
	// A part keeps its document's zone object and, through its weak parent link, the document's control block:
	// the bytes a decoded document holds before any search, its storage and not the pool's.
	const long root = [] {
		const long before = g_new_bytes;
		MsgPack doc = MsgPack::unserialize(keys_wire(1));
		return g_new_bytes - before;
	}();
	for (std::size_t k = 1; k <= 101; k += (k < 16 ? 1 : 84)) {
		const std::string wire = keys_wire(k);
		for (const bool put : {false, true}) {
			balanced("a document's pool after the document", [&] {
				std::optional<MsgPack> part;
				std::size_t capacity = 0;
				const long before = g_new_bytes;
				{
					MsgPack doc = MsgPack::unserialize(wire);
					CHECK(doc.find("k0") != doc.end());
					if (put) {
						doc.put("extra", 1);
					}
					capacity = doc.capacity();
					part.emplace(std::move(doc.at("k0")));
				}
				// The document is gone; what operator new still holds past `root` is the pool its part keeps.
				const std::size_t held = std::size_t(g_new_bytes - before - root);
				std::printf("a document of %zu keys%s, capacity %zu: its pool holds %zu bytes past it, at most %zu\n",
					k, put ? " and one put" : "", capacity, held, pool_bound(capacity));
				if (held > pool_bound(capacity)) {
					std::printf("FAIL: the pool of a document of %zu keys%s holds %zu bytes, over %zu\n", k, put ? " and one put" : "",
						held, pool_bound(capacity));
				}
				CHECK(held <= pool_bound(capacity));
				CHECK(part->u64() == 0);
				part.reset();
			});
			balanced("a document's pool, nothing kept", [&] {
				MsgPack doc = MsgPack::unserialize(wire);
				CHECK(doc.find("k0") != doc.end());
				if (put) {
					doc.put("extra", 1);
				}
			});
		}
	}
	std::printf("pool bound OK\n");
}


// A value born a scalar (nil, a boolean, a number, undefined, and so an empty map or array) has no zone: its
// body is its one allocation until a write needs storage, which makes the zone then.
static void scalars() {
	(void)MsgPack::undefined();   // operator[]'s placeholder, a static made at its first use
	CHECK(count([] { MsgPack v(5); CHECK(v.u64() == 5); }) == 1);
	CHECK(count([] { MsgPack v(-5); CHECK(v.i64() == -5); }) == 1);
	CHECK(count([] { MsgPack v(2.5); CHECK(v.f64() == 2.5); }) == 1);
	CHECK(count([] { MsgPack v(true); CHECK(v.boolean()); }) == 1);
	CHECK(count([] { MsgPack v(nullptr); CHECK(v.is_null()); }) == 1);
	CHECK(count([] { MsgPack v; CHECK(v.is_undefined()); }) == 1);
	CHECK(count([] { MsgPack v = MsgPack::MAP(); CHECK(v.empty()); }) == 1);
	CHECK(count([] { MsgPack v = MsgPack::ARRAY(); CHECK(v.empty()); }) == 1);

	// Undefined from another translation unit points at that unit's marker, not this one's: it is found by
	// its bytes, and the value points at the static marker, not at the source.
	balanced("undefined with another unit's marker", [&] {
		char other[2] = { 0, 0 };
		msgpack::object o;
		o.type = msgpack::type::EXT;
		o.via.ext.ptr = other;
		o.via.ext.size = 1;
		std::optional<MsgPack> v;
		CHECK(count([&] { v.emplace(o); }) == 1);
		other[0] = 5;
		CHECK(v->is_undefined());
		CHECK(count([&] { MsgPack c = *v; CHECK(c.is_undefined()); }) == 1);
		MsgPack m = MsgPack::unserialize(keys_wire(2));
		CHECK(m.at("k0").u64() == 0);
		other[0] = 0;
		CHECK(news([&] { m.put("k0", *v); m.put("k1", o); }) == 0);
		other[0] = 5;
		CHECK(m.at("k0").is_undefined());
		CHECK(m.at("k1").is_undefined());
		CHECK(m.serialize() == MsgPack({ { "k0", MsgPack() }, { "k1", MsgPack() } }).serialize());
	});

	balanced("a scalar copied and assigned scalars", [&] {
		MsgPack v(7);
		CHECK(count([&] {
			MsgPack c = v;
			c = 8;
			c = 1.5;
			c = nullptr;
			v = c;
			CHECK(c.is_null());
		}) == 1);   // the copy's body
		CHECK(v.is_null());
	});

	// A scalar put into a map or an array keeps nothing of its own in the tree's zone.
	balanced("scalars put into a map", [&] {
		MsgPack m = MsgPack::unserialize(keys_wire(4));
		const MsgPack five(5);
		CHECK(m.at("k0").u64() == 0);
		CHECK(news([&] { m.put("k0", five); m.put("k1", 6); }) == 0);
		CHECK(m.at("k0").u64() == 5);
		CHECK(m.at("k1").u64() == 6);
	});

	// The first write that needs storage makes the zone: one operator new and its first chunk.
	balanced("a scalar assigned a string and a map", [&] {
		MsgPack v(5);
		CHECK(count([&] { v = "a string longer than any small string buffer"; }) == 2);
		CHECK(v.str() == "a string longer than any small string buffer");
		v = 5;
		CHECK(v.u64() == 5);
		MsgPack w;
		const std::size_t first = news([&] { w["a"] = 1; });
		std::printf("a value born undefined, its first key: %zu allocations\n", first);
		CHECK(first == 2);   // the zone and the map's pool
		CHECK(w.at("a").u64() == 1);
	});

	std::printf("scalars OK\n");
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

	pool_bound_after_document();
	map_pool();
	scalars();

	std::printf("msgpack allocations OK\n");
	return 0;
}
