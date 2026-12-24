// Map blocks against main (docs/mechanisms/map-blocks.md, "Proof"): an indexing-shaped walk over C-logs-like and
// C-wiki-like documents. Each document is decoded, every map and array is iterated and every value read
// (Xapiand's index_item walk), the document's map takes 5 (logs) or 2 (wiki) puts (indexing-allocations D2:
// 5 and 2 puts per C-logs document land on indexed maps), and everything is dropped.
//
// Built with -DCOUNTING: operator new calls and bytes per document, and the live bytes of a batch of
// 1,000 indexed documents held at once. Built without: ns per document, best of the rounds.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <random>
#include <string>
#include <vector>

#ifdef COUNTING
static long g_news = 0;
static long g_live = 0;
static long g_live_bytes = 0;
static long g_peak_bytes = 0;

void* operator new(std::size_t n) {
	++g_news;
	++g_live;
	auto p = static_cast<std::size_t*>(std::malloc(n + 16));
	if (!p) {
		throw std::bad_alloc();
	}
	p[0] = n;
	g_live_bytes += long(n);
	g_peak_bytes = std::max(g_peak_bytes, g_live_bytes);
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
#endif

#include "msgpack.h"

static std::string word(std::mt19937& rng) {
	static const char* w[] = {"the", "search", "engine", "index", "shard", "replica", "term", "posting",
		"document", "field", "value", "query", "cluster", "node", "segment", "merge"};
	return w[rng() % 16];
}

static std::string words(std::mt19937& rng, int n) {
	std::string s;
	for (int i = 0; i < n; ++i) {
		s += word(rng);
		s += ' ';
	}
	return s;
}

// 13 keys in 3 maps and an array of two strings: main's index is 3 * 13 + 3 allocations, as C-logs' 40.0.
static std::string logs_doc(std::mt19937& rng, int i) {
	MsgPack d = MsgPack::MAP();
	d["@timestamp"] = 1798000000 + i;
	d["clientip"] = std::to_string(rng() % 256) + "." + std::to_string(rng() % 256) + ".0.1";
	d["request"] = MsgPack({ { "method", "GET" }, { "url", "/" + word(rng) + "/" + word(rng) }, { "version", "HTTP/1.1" } });
	d["status"] = int(200 + rng() % 4 * 100);
	d["size"] = int(rng() % 100000);
	d["agent"] = words(rng, 6);
	d["geo"] = MsgPack({ { "country", "MX" }, { "city", word(rng) }, { "tags", { word(rng), word(rng) } } });
	return d.serialize();
}

// 9 keys in 3 maps and a body of a few KB: main's index is 3 * 9 + 3 allocations, as C-wiki's 30.1.
static std::string wiki_doc(std::mt19937& rng, int i) {
	MsgPack d = MsgPack::MAP();
	d["url"] = "https://en.wikipedia.org/wiki/" + word(rng) + std::to_string(i);
	d["title"] = words(rng, 3);
	d["body"] = words(rng, 300 + int(rng() % 600));
	d["meta"] = MsgPack({ { "id", i }, { "revision", int(rng() % 1000000) }, { "contributor", { { "id", int(rng() % 5000) }, { "name", word(rng) } } } });
	return d.serialize();
}

static std::size_t g_sink = 0;

static void walk(MsgPack& o) {
	switch (o.get_type()) {
		case MsgPack::Type::MAP:
			for (auto it = o.begin(); it != o.end(); ++it) {
				g_sink += it->str_view().size();
				walk(it.value());
			}
			break;
		case MsgPack::Type::ARRAY:
			for (auto& v : o) {
				walk(v);
			}
			break;
		case MsgPack::Type::STR:
			g_sink += o.str_view().size();
			break;
		case MsgPack::Type::POSITIVE_INTEGER:
			g_sink += o.u64();
			break;
		default:
			break;
	}
}

// One document indexed: decoded, walked, a few direct lookups, and `puts` entries put into its map.
static MsgPack index_doc(const std::string& wire, int puts) {
	MsgPack d = MsgPack::unserialize(wire);
	walk(d);
	g_sink += d.find("meta") != d.end();
	g_sink += d.find("_id") != d.end();
	static const char* names[] = {"_id", "_version", "_type", "_slot", "_shard"};
	for (int p = 0; p < puts; ++p) {
		d.put(names[p], p);
	}
	return d;
}

struct Corpus {
	const char* name;
	int puts;
	std::vector<std::string> wires;
};

int main(int argc, char** argv) {
	const int docs = argc > 1 ? std::atoi(argv[1]) : 20000;
	const int rounds = argc > 2 ? std::atoi(argv[2]) : 7;
	std::mt19937 rng(7);
	Corpus corpora[2] = { { "C-logs", 5, {} }, { "C-wiki", 2, {} } };
	for (int i = 0; i < docs; ++i) {
		corpora[0].wires.push_back(logs_doc(rng, i));
		corpora[1].wires.push_back(wiki_doc(rng, i));
	}
	(void)MsgPack::undefined();
	for (auto& c : corpora) {
#ifdef COUNTING
		// Allocations per document, all of them freed after each one.
		const long n0 = g_news, l0 = g_live;
		for (auto& w : c.wires) {
			MsgPack d = index_doc(w, c.puts);
		}
		const double per_doc = double(g_news - n0) / double(c.wires.size());
		// Only the index: the same documents decoded and dropped, not walked.
		const long u0 = g_news;
		for (auto& w : c.wires) {
			MsgPack d = MsgPack::unserialize(w);
		}
		const double decode_per_doc = double(g_news - u0) / double(c.wires.size());
		// A batch held at once: the live bytes of 1,000 indexed documents (their decoded zones are malloc's,
		// not counted), and the peak.
		long held, peak;
		{
			std::vector<MsgPack> batch;
			batch.reserve(1000);
			const long b0 = g_live_bytes;
			g_peak_bytes = g_live_bytes;
			for (int i = 0; i < 1000; ++i) {
				batch.push_back(index_doc(c.wires[std::size_t(i)], c.puts));
			}
			held = g_live_bytes - b0;
			peak = g_peak_bytes - b0;
		}
		std::printf("%s: %.2f allocations per document (%.2f decode, %.2f index), batch of 1000 holds %ld bytes "
			"(%.0f per document), peak %ld; live after %ld\n", c.name, per_doc, decode_per_doc, per_doc - decode_per_doc,
			held, double(held) / 1000.0, peak, g_live - l0);
		if (g_live != l0) {
			std::printf("FAIL %s: %ld allocations not freed\n", c.name, g_live - l0);
			return 1;
		}
#else
		std::vector<double> ns;
		for (int r = 0; r < rounds; ++r) {
			auto t0 = std::chrono::steady_clock::now();
			for (auto& w : c.wires) {
				MsgPack d = index_doc(w, c.puts);
			}
			ns.push_back(std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / double(c.wires.size()));
		}
		std::sort(ns.begin(), ns.end());
		std::printf("%s: ns per document min %.1f median %.1f max %.1f (%d rounds of %d)\n", c.name, ns.front(),
			ns[ns.size() / 2], ns.back(), rounds, docs);
#endif
	}
	std::fprintf(stderr, "sink %zu\n", g_sink);
	return 0;
}
