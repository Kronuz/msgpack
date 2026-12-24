// Reviewer probe (msgpack-map-blocks, correctness): a deterministic random sequence of map operations whose trace
// (serialize bytes as hex, find results, sizes, iteration keys) is diffed between main and the branch. Also times
// growth-heavy and erase-heavy use at two sizes to show the complexity class.
#include <chrono>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "msgpack.h"

static std::string hex(const std::string& s) {
	static const char* d = "0123456789abcdef";
	std::string o;
	for (unsigned char c : s) { o += d[c >> 4]; o += d[c & 15]; }
	return o;
}

static void trace(std::mt19937& rng, int ops) {
	MsgPack m = MsgPack::MAP();
	std::vector<std::string> keys;
	for (int i = 0; i < 64; ++i) keys.push_back("k" + std::to_string(i));
	for (int op = 0; op < ops; ++op) {
		auto& k = keys[rng() % keys.size()];
		switch (rng() % 9) {
			case 0: case 1: m[k] = int(rng() % 1000); break;
			case 2: m[k] = MsgPack({ { "n", int(rng() % 10) }, { "s", k } }); break;
			case 3: std::printf("erase %s %zu\n", k.c_str(), m.erase(k)); break;
			case 4: { auto it = m.find(k); std::printf("find %s %d\n", k.c_str(), it != m.end()); break; }
			case 5: { auto it = m.find(k); if (it != m.end() && it.value().is_map()) it.value()[keys[rng() % 8]] = op; break; }
			case 6: { auto it = m.find(k); auto& nk = keys[rng() % keys.size()]; if (it != m.end() && m.find(nk) == m.end()) *it = nk; break; }
			case 7: { auto wire = m.serialize(); m = MsgPack::unserialize(wire); break; }
			case 8: { std::string ks; for (auto& key : m) ks += key.str() + ","; std::printf("iter %s\n", ks.c_str()); break; }
		}
		if (op % 7 == 0) std::printf("ser %zu %s hash %zu\n", m.size(), hex(m.serialize()).c_str(), m.hash());
	}
	std::printf("final %s %s\n", hex(m.serialize()).c_str(), m.to_string().c_str());
}

static double secs(std::chrono::steady_clock::time_point t0) {
	return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

static void timing(int n) {
	auto t0 = std::chrono::steady_clock::now();
	MsgPack m = MsgPack::MAP();
	for (int i = 0; i < n; ++i) m["key" + std::to_string(i)] = i;
	double grow = secs(t0);
	t0 = std::chrono::steady_clock::now();
	size_t found = 0;
	for (int r = 0; r < 4; ++r) for (int i = 0; i < n; ++i) found += m.find("key" + std::to_string(i)) != m.end();
	double find = secs(t0);
	t0 = std::chrono::steady_clock::now();
	for (int i = n - 1; i >= 0; --i) m.erase("key" + std::to_string(i));   // from the back: no memmove cost
	double erase = secs(t0);
	t0 = std::chrono::steady_clock::now();
	MsgPack c = MsgPack::MAP();
	c["keep"] = 1;
	for (int i = 0; i < n; ++i) { c["t" + std::to_string(i % 16)] = i; c.erase("t" + std::to_string((i + 8) % 16)); }
	double churn = secs(t0);
	std::fprintf(stderr, "timing n=%d: grow %.4f find %.4f erase-back %.4f churn %.4f (found %zu, churn size %zu)\n", n, grow, find, erase, churn, found, c.size());
}

int main(int argc, char** argv) {
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	if (argc > 1 && std::string(argv[1]) == "time") {
		timing(20000);
		timing(160000);
		return 0;
	}
	for (unsigned seed = 1; seed <= 40; ++seed) {
		std::mt19937 rng(seed);
		std::printf("seed %u\n", seed);
		trace(rng, 400);
	}
	return 0;
}
