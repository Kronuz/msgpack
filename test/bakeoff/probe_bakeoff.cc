// Map-ownership bake-off (docs/design/map-ownership.md): the design review's paths D1-D4 and the churn of a
// moved-out key (D3), each checked for values and, built with -DCOUNTING, for allocations equal to frees and
// live bytes that stay bounded. Built with ASan (lifetimes) or TSan (the `thread` case) without -DCOUNTING.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>
#include <thread>
#include <utility>

#ifdef COUNTING
static std::atomic<long> g_live{0};   // d4 frees on a second thread
static std::atomic<long> g_live_bytes{0};

void* operator new(std::size_t n) {
	++g_live;
	auto p = static_cast<std::size_t*>(std::malloc(n + 16));
	if (!p) {
		throw std::bad_alloc();
	}
	p[0] = n;
	g_live_bytes += long(n);
	return reinterpret_cast<char*>(p) + 16;
}
void operator delete(void* p) noexcept {
	if (!p) {
		return;
	}
	auto q = reinterpret_cast<std::size_t*>(static_cast<char*>(p) - 16);
	--g_live;
	g_live_bytes -= long(q[0]);
	std::free(q);
}
void operator delete(void* p, std::size_t) noexcept { operator delete(p); }
void* operator new[](std::size_t n) { return operator new(n); }
void operator delete[](void* p) noexcept { operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { operator delete(p); }
#else
static long g_live = 0;
static long g_live_bytes = 0;
#endif

#include "msgpack.h"

static int g_fail = 0;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
			++g_fail; \
		} \
	} while (0)

// Runs one step; an exception is part of the outcome (compared with main's), never a crash.
template <typename F>
static void step(const char* what, F&& f) {
	try {
		f();
	} catch (const std::exception& e) {
		std::printf("  %s threw %s\n", what, e.what());
	}
}

static void balanced(const char* name, long live_before) {
#ifdef COUNTING
	const long leaked = g_live - live_before;
	std::printf("%s %s: live allocations after = %ld\n", leaked ? "FAIL" : "PASS", name, leaked);
	if (leaked) {
		++g_fail;
	}
#else
	(void)live_before;
	std::printf("RAN %s\n", name);
#endif
}

// D1: a map's index dropped while a block of it is held; a moved-out grandchild walks its parents.
static void d1() {
	const long l0 = g_live;
	{
		const auto wire = MsgPack({ { "m", { { "s", 1 }, { "c", { { "g", { { "k", 1 } } } } } } }, { "t", 2 } }).serialize();
		for (bool view : {true, false}) {
			auto zone = std::make_shared<msgpack::zone>();
			MsgPack R = view ? MsgPack::unserialize(wire, zone) : MsgPack::unserialize(wire);
			MsgPack hs = std::move(R["m"]["s"]);
			MsgPack hg = std::move(R["m"]["c"]["g"]);
			R.erase("m");
			for (int round = 0; round < 2; ++round) {
				const char* outcome = "wrote";
				try {
					hg["k"] = 2 + round;
				} catch (const msgpack::const_error&) {
					outcome = "const_error";
				} catch (const std::exception& e) {
					outcome = e.what();
				}
				std::printf("d1 %s round %d: write through the grandchild: %s; hg %s; R %s\n", view ? "view" : "owned", round,
					outcome, hg.to_string().c_str(), R.to_string().c_str());
				CHECK(R.find("m") == R.end());
				CHECK(R.at("t").u64() == 2);
				R["n"] = round;   // reuses the erased entry's place
			}
			CHECK(hs.u64() == 1);
			CHECK(R.size() == 2);
		}
	}
	balanced("d1 index dropped while a block is held", l0);
}

// D2 (a): a store into a sibling's subtree after its handle was moved out; (b) into an array place, then growth.
static void d2() {
	long l0 = g_live;
	{
		auto m = MsgPack::unserialize(MsgPack({ { "a", { { "x", { { "q", 1 } } }, { "y", { { "z", 1 } } } } } }).serialize());
		MsgPack hz = std::move(m["a"]["y"]["z"]);
		step("d2a store", [&] { m.at("a").at("y").at("z") = std::move(m.at("a").at("x")); });
		step("d2a read", [&] { std::printf("  d2a: m %s, hz %s\n", m.to_string().c_str(), hz.to_string().c_str()); });
	}
	balanced("d2a store into a sibling's subtree", l0);
	l0 = g_live;
	{
		auto m = MsgPack::unserialize(MsgPack({ { "arr", { 1, 2, 3 } }, { "v", { { "q", 1 } } } }).serialize());
		MsgPack he = std::move(m.at("arr").at(0));
		step("d2b store", [&] { m.at("arr").at(0) = std::move(m.at("v")); });
		step("d2b growth", [&] {
			for (int i = 0; i < 100; ++i) {
				m.at("arr").push_back(i);
			}
		});
		step("d2b read", [&] { std::printf("  d2b: arr size %zu, arr[0] %s, he %s\n", m.at("arr").size(), m.at("arr").at(0).to_string().c_str(), he.to_string().c_str()); });
	}
	balanced("d2b store into an array place, then 100 push_backs", l0);
}

// D3: the key moved out and back into its own slot's empty value place, then the entry erased; a long-lived
// map under that churn keeps the same live bytes.
static void d3() {
	const long l0 = g_live;
	{
		MsgPack m = MsgPack::MAP();
		m["base"] = 0;
		long at1k = 0, at4k = 0;
		for (int i = 0; i < 4000; ++i) {
			const bool first = i == 0;
			auto quiet = [&](const char* what, auto&& f) {
				if (first) {
					step(what, f);
				} else {
					try { f(); } catch (const std::exception&) { }
				}
			};
			MsgPack k, v;
			quiet("d3 put", [&] { m["a"] = MsgPack({ { "x", i } }); });
			quiet("d3 key out", [&] { k = std::move(*m.find("a")); });
			quiet("d3 value out", [&] { v = std::move(m.at("a")); });
			quiet("d3 key into the value place", [&] { m.at("a") = std::move(k); });
			v = MsgPack();
			quiet("d3 erase", [&] { m.erase("a"); });
			if (first) {
				std::printf("  d3 after one round: m %s\n", m.to_string().c_str());
			}
			if (i == 999) {
				at1k = g_live_bytes;
			}
			if (i == 3999) {
				at4k = g_live_bytes;
			}
		}
		std::printf("d3 key-into-value churn: live bytes after 1k / 4k iterations: %ld / %ld\n", at1k, at4k);
#ifdef COUNTING
		CHECK(at1k == at4k);
#endif
	}
	balanced("d3 churn freed", l0);
}

// D4: parts of a map released on another thread while the map's thread churns its other entries (main's
// contract, ARCHITECTURE.md: a part taken out is a value of its own). With `erase_parts`, the moved-out
// entries are erased first (a KEPT slot in the block model); main cannot erase a moved-out entry (its
// _erase reads the entry's body), so that variant is informational. Meant for TSan.
static void d4(bool erase_parts) {
	const long l0 = g_live;
	{
		MsgPack m = MsgPack::unserialize(MsgPack({ { "base", 0 } }).serialize());
		for (int round = 0; round < 50; ++round) {
			for (int i = 0; i < 8; ++i) {
				m["p" + std::to_string(i)] = MsgPack({ { "x", i } });
			}
			for (int i = 0; i < 8; ++i) {
				m["c" + std::to_string(i)] = i;
			}
			std::vector<MsgPack> parts;
			for (int i = 0; i < 8; ++i) {
				parts.push_back(std::move(m["p" + std::to_string(i)]));
				CHECK(parts.back().at("x").u64() == unsigned(i));
			}
			if (erase_parts) {
				for (int i = 0; i < 8; ++i) {
					m.erase("p" + std::to_string(i));
				}
			}
			std::thread t([parts = std::move(parts)]() mutable {
				parts.clear();   // released, not assigned: an assignment writes into the map's tree
			});
			// Erase one entry and put it back, after the parts: no entry before a moved-out one moves.
			for (int i = 0; i < 200; ++i) {
				m.erase("c" + std::to_string((i + 4) % 8));
				m["c" + std::to_string((i + 4) % 8)] = i;
			}
			t.join();
			if (!erase_parts) {
				m = MsgPack::unserialize(MsgPack({ { "base", 0 } }).serialize());   // main cannot erase them
			}
		}
		CHECK(m.at("base").u64() == 0);
	}
	balanced(erase_parts ? "d4k erased parts released on another thread" : "d4 parts released on another thread", l0);
}

int main(int argc, char** argv) {
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	(void)MsgPack::undefined();
	const std::string which = argc > 1 ? argv[1] : "all";
	if (which == "all" || which == "d1") {
		d1();
	}
	if (which == "all" || which == "d2") {
		d2();
	}
	if (which == "all" || which == "d3") {
		d3();
	}
	if (which == "all" || which == "d4") {
		d4(false);
	}
	if (which == "d4k") {
		d4(true);
	}
	std::printf("%s\n", g_fail ? "FAILED" : "ALL PASS");
	return g_fail ? 1 : 0;
}
