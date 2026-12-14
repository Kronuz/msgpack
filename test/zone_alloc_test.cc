// Allocation counts of decoding into a zone (docs/mechanisms/zone-decode.md): no decode path allocates per node.
//
// - json_unpacker, warm, into a zone with room: 0 allocations for 10 nodes and for 10,000 (O5).
// - unserialize into a caller's zone with room: 2 allocations (the value's body and the parser's stack of open
//   containers, msgpack-c's) for 10 nodes and for 10,000;
//   a value over a root already decoded: 1, its body; making and reading it takes nothing from the zone (O2).
// - a view's first write: the zone it copies into, the copy's bookkeeping and its hold on the shared zone; its
//   second write is an owned value's (O6).
// - unserialize with the default zone: what it allocates is freed with the value, two values share nothing, and
//   freeing one leaves the other intact (O4).
// It replaces global operator new and counts ::malloc, ::realloc and ::free of msgpack::zone, so it is not built
// under the address, thread or memory sanitizers.
#ifndef NDEBUG
#define NDEBUG
#endif

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <list>
#include <memory>
#include <new>
#include <string>
#include <vector>

static std::size_t g_allocations = 0;   // calls to operator new, malloc and realloc
static long long g_live = 0;            // blocks allocated and not yet freed

static void* counted_malloc(std::size_t n) {
	++g_allocations;
	++g_live;
	return std::malloc(n);
}

static void* counted_realloc(void* p, std::size_t n) {
	++g_allocations;
	if (!p) ++g_live;
	return std::realloc(p, n);
}

static void counted_free(void* p) {
	if (p) --g_live;
	std::free(p);
}

void* operator new(std::size_t n) {
	if (void* p = counted_malloc(n ? n : 1)) {
		return p;
	}
	throw std::bad_alloc();
}

void operator delete(void* p) noexcept { counted_free(p); }
void operator delete(void* p, std::size_t) noexcept { counted_free(p); }

// msgpack::zone allocates and frees with ::malloc and ::free: count those calls too.
#define malloc(size) counted_malloc(size)
#define realloc(ptr, size) counted_realloc(ptr, size)
#define free(ptr) counted_free(ptr)
#include "msgpack/zone.hpp"
#undef malloc
#undef realloc
#undef free

#define RAPIDJSON_MALLOC(size) counted_malloc(size)
#define RAPIDJSON_REALLOC(ptr, new_size) counted_realloc(ptr, new_size)
#define RAPIDJSON_FREE(ptr) counted_free(ptr)

#include "msgpack.h"

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
			std::exit(1); \
		} \
	} while (0)


template <typename F>
static std::size_t count(F&& f) {
	const std::size_t before = g_allocations;
	f();
	return g_allocations - before;
}

// A document of about `nodes` nodes: a map of records with strings, numbers and a nested array each.
static std::string json_document(std::size_t nodes) {
	std::string s = "{";
	for (std::size_t i = 0; i * 10 < nodes; ++i) {
		if (i) s += ",";
		s += "\"record" + std::to_string(i) + "\":{\"name\":\"a name longer than a short string " + std::to_string(i) +
			"\",\"n\":" + std::to_string(i * 7919) + ",\"x\":" + std::to_string(i) + ".5,\"tags\":[\"a\",\"b\"]}";
	}
	return s + "}";
}


int main() {
	const std::string small = json_document(10);
	const std::string large = json_document(10000);

	// O5: the unpacker writes the zone and its own stacks only; warm, it allocates nothing per document.
	{
		msgpack_wrapper::json_unpacker unpacker;
		msgpack::zone zone(64 << 20);
		msgpack::object root;
		CHECK(unpacker.unpack(zone, large, root));   // warms the stacks
		const std::size_t small_count = count([&] { CHECK(unpacker.unpack(zone, small, root)); });
		const std::size_t large_count = count([&] { CHECK(unpacker.unpack(zone, large, root)); });
		std::printf("json_unpacker: %zu allocations for %zu bytes, %zu for %zu bytes\n", small_count, small.size(), large_count, large.size());
		CHECK(small_count == 0);
		CHECK(large_count == 0);

		// O2's count: a value over a decoded root is its body and nothing else.
		auto shared = std::make_shared<msgpack::zone>(64 << 20);
		CHECK(unpacker.unpack(*shared, large, root));
		const std::size_t view_count = count([&] { MsgPack view(shared, root); });
		std::printf("value over a decoded root: %zu allocations\n", view_count);
		CHECK(view_count == 1);

		// O2: making a view and reading it writes nothing into the zone: it hands out the next byte it would have.
		char* const before = static_cast<char*>(shared->allocate_no_align(1));
		{
			const MsgPack view(shared, root);
			CHECK(view.at("record7").at("tags").size() == 2);
			(void)view.to_string();
			(void)view.hash();
		}
		char* const after = static_cast<char*>(shared->allocate_no_align(1));
		CHECK(after == before + 1);

		// O6's cost: a view's first write copies its tree into a zone of its own; a second write does not.
		CHECK(unpacker.unpack(*shared, small, root));
		MsgPack view(shared, root);
		MsgPack twin = MsgPack::unserialize(view.serialize());
		(void)view.at("record0").at("name");
		(void)twin.at("record0").at("name");
		const std::size_t first_write = count([&] { view["record0"]["n"] = 1; });
		const std::size_t owned_write = count([&] { twin["record0"]["n"] = 1; });
		const std::size_t second_write = count([&] { view["record0"]["n"] = 2; });
		std::printf("a view's first write (%zu bytes): %zu allocations; the same write on an owned value: %zu; the view's second: %zu\n",
			small.size(), first_write, owned_write, second_write);
		CHECK(second_write == owned_write);
		CHECK(first_write <= owned_write + 7);   // + the zone, its chunk, the walk's vectors, the hold's finalizer
	}

	// unserialize into a caller's zone: the body and the parser's stack, whatever the size.
	{
		msgpack::zone scratch;
		msgpack::object root;
		msgpack_wrapper::json_unpacker unpacker;
		CHECK(unpacker.unpack(scratch, small, root));
		const std::string small_wire = MsgPack(std::make_shared<msgpack::zone>(), root).serialize();
		CHECK(unpacker.unpack(scratch, large, root));
		const std::string large_wire = MsgPack(std::make_shared<msgpack::zone>(), root).serialize();

		auto zone = std::make_shared<msgpack::zone>(64 << 20);
		const std::size_t small_count = count([&] { MsgPack v = MsgPack::unserialize(small_wire, zone); });
		const std::size_t large_count = count([&] { MsgPack v = MsgPack::unserialize(large_wire, zone); });
		std::printf("unserialize into a zone: %zu allocations for %zu bytes, %zu for %zu bytes\n", small_count, small_wire.size(), large_count, large_wire.size());
		CHECK(small_count == 2);
		CHECK(large_count == 2);

		// O4: the default zone is the value's own: everything it allocated goes with it.
		const long long live = g_live;
		{
			MsgPack a = MsgPack::unserialize(small_wire);
			MsgPack b = MsgPack::unserialize(small_wire);
			CHECK(g_live > live);
			a["record0"]["name"] = "changed";
			CHECK(b.at("record0").at("name").str() != "changed");
		}
		std::printf("default zone: %lld blocks live after the values went\n", g_live - live);
		CHECK(g_live == live);

		// O4, one after another, past a zone chunk: freeing the second frees all it took and leaves the first intact.
		{
			MsgPack a = MsgPack::unserialize(large_wire);
			const std::string a_text = a.to_string();
			const long long with_a = g_live;
			{
				MsgPack b = MsgPack::unserialize(large_wire);
				CHECK(g_live > with_a);
				b["record0"]["name"] = "changed";
			}
			std::printf("default zone, a second large value gone: %lld blocks left of it\n", g_live - with_a);
			CHECK(g_live == with_a);
			CHECK(a.to_string() == a_text);
		}
		CHECK(g_live == live);
	}

	std::printf("zone allocations OK\n");
	return 0;
}
