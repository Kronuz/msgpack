// Decoding NDJSON batches the way Xapiand's RESTORE does, before and after the zone decode: allocations per
// document, decode time per document, and a type-exact digest of what each path decoded.
//
//   before       a rapidjson::Document per line and a MsgPack per document (Request::append today)
//   after        one json_unpacker, one zone per batch, the roots kept by value
//   after+view   as after, and a MsgPack over each root
//   +write       before and after+view, and one write per document (a key set): the view's first write copies
//
// usage: msgpack_zone_decode_corpus [--rounds N] [--batch N] [--chunk BYTES] FILE...
// With no file it reads a small built-in corpus, checks identity and prints nothing else of note (ctest).
// Built with ZONE_DECODE_BEFORE_ONLY against an older checkout (CMake's MSGPACK_BEFORE_DIR), it has the before
// path only: its digest must equal the after paths' digest of the current build. The current build also checks
// every document against the conversion it replaces (test/frozen_dom.h).
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <vector>

static std::size_t g_allocations = 0;   // operator new, malloc and realloc calls of msgpack, its zone and RapidJSON

static void* counted_malloc(std::size_t n) {
	++g_allocations;
	return std::malloc(n);
}

static void* counted_realloc(void* p, std::size_t n) {
	++g_allocations;
	return std::realloc(p, n);
}

void* operator new(std::size_t n) {
	if (void* p = counted_malloc(n ? n : 1)) {
		return p;
	}
	throw std::bad_alloc();
}

void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

#define malloc(size) counted_malloc(size)
#include "msgpack/zone.hpp"
#undef malloc

#define RAPIDJSON_MALLOC(size) counted_malloc(size)
#define RAPIDJSON_REALLOC(ptr, new_size) counted_realloc(ptr, new_size)
#define RAPIDJSON_FREE(ptr) std::free(ptr)

#include "msgpack.h"
#ifndef ZONE_DECODE_BEFORE_ONLY
#include "frozen_dom.h"
#endif

namespace {

// FNV-1a over a walk that keeps each object's type, so a 5 typed NEGATIVE_INTEGER differs from one typed POSITIVE_INTEGER.
struct Digest {
	std::uint64_t h = 1469598103934665603ULL;
	void bytes(const void* p, std::size_t n) {
		auto c = static_cast<const unsigned char*>(p);
		for (std::size_t i = 0; i < n; ++i) {
			h = (h ^ c[i]) * 1099511628211ULL;
		}
	}
	void object(const msgpack::object& o) {
		const auto type = static_cast<unsigned char>(o.type);
		bytes(&type, 1);
		switch (o.type) {
			case msgpack::type::BOOLEAN: bytes(&o.via.boolean, sizeof(o.via.boolean)); break;
			case msgpack::type::POSITIVE_INTEGER:
			case msgpack::type::NEGATIVE_INTEGER:
			case msgpack::type::FLOAT: bytes(&o.via.u64, sizeof(o.via.u64)); break;
			case msgpack::type::STR: bytes(&o.via.str.size, sizeof(o.via.str.size)); bytes(o.via.str.ptr, o.via.str.size); break;
			case msgpack::type::ARRAY:
				bytes(&o.via.array.size, sizeof(o.via.array.size));
				for (std::uint32_t i = 0; i < o.via.array.size; ++i) object(o.via.array.ptr[i]);
				break;
			case msgpack::type::MAP:
				bytes(&o.via.map.size, sizeof(o.via.map.size));
				for (std::uint32_t i = 0; i < o.via.map.size; ++i) { object(o.via.map.ptr[i].key); object(o.via.map.ptr[i].val); }
				break;
			default: break;
		}
	}
};

struct Run {
	std::size_t docs = 0;
	std::size_t refused = 0;
	std::size_t allocations = 0;
	double seconds = 0;
	std::uint64_t digest = 0;
};

using Lines = std::vector<std::string_view>;

// Request::append today: a Document per line, a MsgPack per document, the batch's values freed at its end.
Run before(const Lines& lines, std::size_t batch, bool write, bool digest) {
	Run run;
	Digest d;
	const std::size_t a0 = g_allocations;
	const auto t0 = std::chrono::steady_clock::now();
	for (std::size_t start = 0; start < lines.size(); start += batch) {
		std::vector<MsgPack> objects;
		for (std::size_t i = start; i < std::min(lines.size(), start + batch); ++i) {
			rapidjson::Document rdoc;
			rdoc.Parse(lines[i].data(), lines[i].size());
			if (rdoc.HasParseError()) {
				++run.refused;
				continue;
			}
			objects.emplace_back(rdoc);
			if (write) {
				objects.back()["_write"] = 1;
			}
		}
		run.docs += objects.size();
		if (digest) {
			msgpack::zone zone;
			for (const auto& o : objects) d.object(msgpack::object(o, zone));
		}
	}
	run.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	run.allocations = g_allocations - a0;
	run.digest = d.h;
	return run;
}

#ifndef ZONE_DECODE_BEFORE_ONLY
// One unpacker, one zone per batch freed at its end; with `view`, a MsgPack over each root as well, and with
// `write`, one write through each (the digest is then the written values').
Run after(const Lines& lines, std::size_t batch, std::size_t chunk, bool view, bool write, bool digest) {
	Run run;
	Digest d;
	const std::size_t a0 = g_allocations;
	const auto t0 = std::chrono::steady_clock::now();
	msgpack_wrapper::json_unpacker unpacker;
	std::vector<msgpack::object> roots;
	std::vector<MsgPack> docs;
	roots.reserve(batch);
	if (view) docs.reserve(batch);
	for (std::size_t start = 0; start < lines.size(); start += batch) {
		auto zone = std::make_shared<msgpack::zone>(chunk);
		roots.clear();
		for (std::size_t i = start; i < std::min(lines.size(), start + batch); ++i) {
			msgpack::object root;
			if (!unpacker.unpack(*zone, lines[i], root)) {
				++run.refused;
				continue;
			}
			roots.push_back(root);
			if (view) {
				docs.emplace_back(zone, root);
				if (write) {
					docs.back()["_write"] = 1;
				}
			}
		}
		run.docs += roots.size();
		if (digest && write) {
			msgpack::zone written;
			for (const auto& o : docs) d.object(msgpack::object(o, written));
		} else if (digest) {
			for (const auto& o : roots) d.object(o);
		}
		docs.clear();
	}
	run.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	run.allocations = g_allocations - a0;
	run.digest = d.h;
	return run;
}

// Every document of `lines` as the conversion it replaces made it.
std::size_t mismatches(const Lines& lines) {
	msgpack_wrapper::json_unpacker unpacker;
	std::size_t bad = 0;
	for (auto line : lines) {
		rapidjson::Document rdoc;
		rdoc.Parse(line.data(), line.size());
		msgpack::zone zone;
		msgpack::object root;
		const auto result = unpacker.unpack(zone, line, root);
		if (rdoc.HasParseError() || !result) {
			bad += bool(rdoc.HasParseError()) != !result;
			continue;
		}
		msgpack::zone frozen_zone;
		if (!frozen_dom::same(root, frozen_dom::to_object(rdoc, frozen_zone))) {
			if (bad++ < 3) std::fprintf(stderr, "differs: %.*s\n", int(line.size()), line.data());
		}
	}
	return bad;
}
#endif

double median(std::vector<double> v) {
	std::sort(v.begin(), v.end());
	return v[v.size() / 2];
}

void report(const char* path, const std::vector<Run>& runs, std::uint64_t digest) {
	std::vector<double> ns;
	std::string all;
	for (const auto& r : runs) {
		ns.push_back(r.seconds * 1e9 / double(r.docs));
		char b[32];
		std::snprintf(b, sizeof(b), "%s%.1f", all.empty() ? "" : " ", ns.back());
		all += b;
	}
	const Run& r = runs.front();
	std::printf("path %-10s docs %zu refused %zu allocations/doc %.3f ns/doc median %.1f [%s] digest %016llx\n", path, r.docs, r.refused,
		double(r.allocations) / double(r.docs), median(ns), all.c_str(), static_cast<unsigned long long>(digest));
}

const char* const builtin =
	R"({"@timestamp": 893964617, "clientip":"40.135.0.0", "request": "GET /images/hm_bg.jpg HTTP/1.0", "status": 200, "size": 24736})" "\n"
	R"({"id": "https://en.wikipedia.org/wiki?curid=48687903", "text": " jeon hye jin actress born jeon hye jin born june", "sort_field": 2746317213})" "\n"
	R"({"a": [1, -1, 2147483648, 4294967296, 9223372036854775808, 1.5, null, true, "é"], "b": {}, "c": []})" "\n"
	"not json\n";

}  // namespace

int main(int argc, char** argv) {
	std::size_t rounds = 1, batch = 1000, chunk = MSGPACK_ZONE_CHUNK_SIZE;
	std::vector<std::string> files;
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		if (arg == "--rounds" && i + 1 < argc) rounds = std::strtoul(argv[++i], nullptr, 10);
		else if (arg == "--batch" && i + 1 < argc) batch = std::strtoul(argv[++i], nullptr, 10);
		else if (arg == "--chunk" && i + 1 < argc) chunk = std::strtoul(argv[++i], nullptr, 10);
		else files.push_back(arg);
	}
	(void)chunk;
	std::vector<std::pair<std::string, std::string>> corpora;
	if (files.empty()) {
		corpora.emplace_back("builtin", builtin);
	}
	for (const auto& f : files) {
		std::ifstream in(f, std::ios::binary);
		if (!in) {
			std::fprintf(stderr, "cannot read %s\n", f.c_str());
			return 2;
		}
		corpora.emplace_back(f, std::string(std::istreambuf_iterator<char>(in), {}));
	}
	int status = 0;
	for (const auto& [name, text] : corpora) {
		Lines lines;
		for (std::size_t p = 0; p < text.size();) {
			std::size_t e = text.find('\n', p);
			if (e == std::string::npos) e = text.size();
			if (e > p) lines.emplace_back(text.data() + p, e - p);
			p = e + 1;
		}
		std::printf("corpus %s lines %zu batch %zu chunk %zu rounds %zu\n", name.c_str(), lines.size(), batch, chunk, rounds);
		// Timed rounds, the order turned each round so neither path always runs on a warm heap; then one
		// untimed run per path for its digest.
		std::vector<Run> b, bw, a, v, w;
		for (std::size_t r = 0; r < rounds; ++r) {
#ifndef ZONE_DECODE_BEFORE_ONLY
			if (r % 2) {
				w.push_back(after(lines, batch, chunk, true, true, false));
				v.push_back(after(lines, batch, chunk, true, false, false));
				a.push_back(after(lines, batch, chunk, false, false, false));
				bw.push_back(before(lines, batch, true, false));
				b.push_back(before(lines, batch, false, false));
			} else {
				b.push_back(before(lines, batch, false, false));
				bw.push_back(before(lines, batch, true, false));
				a.push_back(after(lines, batch, chunk, false, false, false));
				v.push_back(after(lines, batch, chunk, true, false, false));
				w.push_back(after(lines, batch, chunk, true, true, false));
			}
#else
			b.push_back(before(lines, batch, false, false));
			bw.push_back(before(lines, batch, true, false));
#endif
		}
		const std::uint64_t before_digest = before(lines, batch, false, true).digest;
		const std::uint64_t before_write_digest = before(lines, batch, true, true).digest;
		report("before", b, before_digest);
		report("before+write", bw, before_write_digest);
#ifndef ZONE_DECODE_BEFORE_ONLY
		const std::uint64_t after_digest = after(lines, batch, chunk, false, false, true).digest;
		const std::uint64_t view_digest = after(lines, batch, chunk, true, false, true).digest;
		const std::uint64_t write_digest = after(lines, batch, chunk, true, true, true).digest;
		report("after", a, after_digest);
		report("after+view", v, view_digest);
		report("after+write", w, write_digest);
		const std::size_t bad = mismatches(lines);
		std::printf("identity %s: %zu of %zu documents differ from the DOM conversion\n", bad ? "FAIL" : "ok", bad, lines.size());
		if (bad || after_digest != before_digest || view_digest != before_digest || write_digest != before_write_digest) {
			std::printf("FAIL: the paths decoded different documents\n");
			status = 1;
		}
#endif
	}
	return status;
}
