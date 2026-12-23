// Reviewer probe (msgpack-map-blocks, correctness): allocations equal frees across lifetime paths, and memory
// held by a long-lived map under churn. Built without ASan (replaces global operator new).
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>
#include <utility>

#include "msgpack.h"

static long g_live = 0;
static long g_live_bytes = 0;
static long g_news = 0;

void* operator new(std::size_t n) {
	++g_live; ++g_news;
	auto p = static_cast<std::size_t*>(std::malloc(n + 16));
	if (!p) throw std::bad_alloc();
	p[0] = n;
	g_live_bytes += long(n);
	return reinterpret_cast<char*>(p) + 16;
}
void operator delete(void* p) noexcept {
	if (!p) return;
	auto q = reinterpret_cast<std::size_t*>(static_cast<char*>(p) - 16);
	--g_live;
	g_live_bytes -= long(q[0]);
	std::free(q);
}
void operator delete(void* p, std::size_t) noexcept { operator delete(p); }
void* operator new[](std::size_t n) { return operator new(n); }
void operator delete[](void* p) noexcept { operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { operator delete(p); }

static int g_fail = 0;
static void report(const char* name, long live_before) {
	long leaked = g_live - live_before;
	std::printf("%s %s: live allocations after = %ld\n", leaked ? "FAIL" : "PASS", name, leaked);
	if (leaked) ++g_fail;
}

static MsgPack doc() {
	return MsgPack({
		{ "a", { { "x", { { "y", 1 } } }, { "w", { 1, 2, { { "q", 3 } } } } } },
		{ "b", 2 },
		{ "c", { { "d", "dee" } } },
	});
}
static MsgPack decoded() {
	auto wire = doc().serialize();
	return MsgPack::unserialize(wire);
}

int main() {
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	(void)MsgPack::undefined();
	{
		long l0 = g_live;
		{
			auto m = decoded();
			MsgPack h = std::move(m["a"]["x"]);
			m.erase("a");
			m["a"] = 1;
		}
		report("move-out, erase, put again", l0);
	}
	{
		long l0 = g_live;
		{
			auto m = decoded();
			MsgPack h = std::move(m["a"]);
			m.at("a") = std::move(h);   // back into its empty place (at() returns the empty handle)
		}
		report("move out then back in", l0);
	}
	{
		long l0 = g_live;
		{
			auto m = decoded();
			std::swap(m.at("b"), m.at("c"));
		}
		report("std::swap of two entries", l0);
	}
	{
		long l0 = g_live;
		{
			auto m = decoded();
			MsgPack k = std::move(*m.find("b"));
			k = "bb";
		}
		report("key moved out and renamed", l0);
	}
	{
		long l0 = g_live;
		{
			auto m = decoded();
			m["a"]["x"] = m;
			m = m["a"];
		}
		report("assignments within one tree", l0);
	}
	// A long-lived map under churn: put a nested value, hold its child briefly while the value is overwritten
	// (lent), drop the child, erase the entry. Memory the map holds should stay bounded.
	{
		long l0 = g_live;
		{
			MsgPack m = MsgPack::MAP();
			m["base"] = 0;
			long bytes_at[3] = {0, 0, 0};
			for (int i = 0; i < 30000; ++i) {
				m["v"] = { { "x", { { "y", i } } } };
				{
					MsgPack h = std::move(m["v"]["x"]);
					m["v"] = 5;   // drops the index while x is held: lent
				}
				m.erase("v");
				if (i == 999) bytes_at[0] = g_live_bytes;
				if (i == 9999) bytes_at[1] = g_live_bytes;
				if (i == 29999) bytes_at[2] = g_live_bytes;
			}
			std::printf("lent churn: live bytes after 1k / 10k / 30k iterations: %ld / %ld / %ld\n", bytes_at[0], bytes_at[1], bytes_at[2]);
			// the same churn without a held child
			long plain0 = 0, plain1 = 0;
			for (int i = 0; i < 30000; ++i) {
				m["v"] = { { "x", { { "y", i } } } };
				(void)m["v"]["x"]["y"];
				m.erase("v");
				if (i == 999) plain0 = g_live_bytes;
				if (i == 29999) plain1 = g_live_bytes;
			}
			std::printf("plain churn: live bytes after 1k / 30k iterations: %ld / %ld\n", plain0, plain1);
		}
		report("churn maps freed", l0);
	}
	// Erase while a child is held, then let the child go: the slot is KEPT; is it ever reused?
	{
		long l0 = g_live;
		{
			MsgPack m = MsgPack::MAP();
			m["base"] = 0;
			long b0 = 0, b1 = 0;
			for (int i = 0; i < 30000; ++i) {
				m["v"] = { { "x", { { "y", i } } } };
				{
					MsgPack h = std::move(m["v"]["x"]);
					m.erase("v");
				}
				if (i == 999) b0 = g_live_bytes;
				if (i == 29999) b1 = g_live_bytes;
			}
			std::printf("held-at-erase churn: live bytes after 1k / 30k iterations: %ld / %ld\n", b0, b1);
		}
		report("held-at-erase churn freed", l0);
	}
	return g_fail ? 1 : 0;
}
