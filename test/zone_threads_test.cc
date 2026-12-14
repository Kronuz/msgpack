// Threads that each view their own roots of one zone and read every node share nothing but the tree they
// read (O2, O7 in docs/mechanisms/zone-decode.md): run under ThreadSanitizer, a write to shared memory is a
// report. Each thread's reads must equal the owned values decoded from the same text.
#include <cstdio>
#include <cstdlib>
#include <memory>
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

int main() {
	constexpr int documents = 64;
	constexpr int threads = 8;
	auto zone = std::make_shared<msgpack::zone>();
	msgpack_wrapper::json_unpacker unpacker;
	std::vector<msgpack::object> roots(documents);
	std::vector<std::string> expected(documents);
	for (int i = 0; i < documents; ++i) {
		// Every fourth document repeats a key at the top and in a nested map: its index folds them (O7).
		const std::string text = "{\"id\":" + std::to_string(i) + ",\"tags\":[\"x\",\"y\",{\"k\":" + std::to_string(i) +
			(i % 4 == 0 ? ",\"k\":-1" : "") + "}],\"s\":\"a string longer than a small buffer " + std::to_string(i) + "\"" +
			(i % 4 == 0 ? ",\"id\":" + std::to_string(i + 1000) : std::string()) + "}";
		CHECK(unpacker.unpack(*zone, text, roots[i]));
		MsgPack owned = MsgPack::unserialize(MsgPack(std::make_shared<msgpack::zone>(), roots[i]).serialize());
		(void)owned.at("tags").at(2).at("k");
		expected[i] = owned.to_string();
	}
	char* const before = static_cast<char*>(zone->allocate_no_align(1));
	std::vector<std::thread> workers;
	std::vector<int> failures(threads);
	for (int t = 0; t < threads; ++t) {
		workers.emplace_back([&, t] {
			for (int rep = 0; rep < 50; ++rep) {
				for (int i = t; i < documents; i += threads) {
					const MsgPack v(zone, roots[i]);
					const bool ok = v.at("tags").at(2).at("k").i64() == (i % 4 == 0 ? -1 : i) &&
						v.at("id").i64() == (i % 4 == 0 ? i + 1000 : i) && v.to_string() == expected[i] &&
						v.hash() == v.hash() && v.serialize() == v.serialize();
					failures[t] += !ok;
				}
			}
		});
	}
	for (auto& w : workers) {
		w.join();
	}
	for (int t = 0; t < threads; ++t) {
		CHECK(failures[t] == 0);
	}
	char* const after = static_cast<char*>(zone->allocate_no_align(1));
	CHECK(after == before + 1);
	std::printf("zone threads OK\n");
	return 0;
}
