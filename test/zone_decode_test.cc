// Decoding into a caller's zone (docs/mechanisms/zone-decode.md).
//
// Identity: json_unpacker and the DOM adaptor (which now runs through the same handler) give the objects the
// conversion they replace gave (test/frozen_dom.h), type for type, on hand-written texts, on random ones and on
// random ones with a byte changed, with one unpacker reused across all of them and the failures among them; a
// text the DOM refuses is refused with the same code at the same offset. Depth: a container past the limit stops
// the parse, and a deep text does not reach the reader's recursion. Ownership: rules O1 to O3 (the zone lives as
// long as a value over it, the root's header is the zone's, a copy owns a zone of its own), which hold under
// AddressSanitizer too; O4 and O5 count allocations and are in zone_alloc_test.cc. Packing: a value packs the
// bytes serialize() gives.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "msgpack.h"
#include "frozen_dom.h"

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
			std::exit(1); \
		} \
	} while (0)

namespace {

msgpack_wrapper::json_unpacker shared_unpacker;   // reused by every identity check, failures included
std::size_t checked = 0;
std::size_t refused = 0;

void identity(const std::string& text) {
	rapidjson::Document doc;
	doc.Parse(text.data(), text.size());

	msgpack::zone zone;
	msgpack::object root;
	root.type = msgpack::type::BOOLEAN;   // a value the unpacker must leave alone on an error
	const rapidjson::ParseResult result = shared_unpacker.unpack(zone, text, root);

	if (doc.HasParseError()) {
		if (result || result.Code() != doc.GetParseError() || result.Offset() != doc.GetErrorOffset()) {
			std::fprintf(stderr, "refusal differs on %s: DOM %d at %zu, unpacker %d at %zu\n", text.c_str(),
				int(doc.GetParseError()), doc.GetErrorOffset(), int(result.Code()), result.Offset());
			std::exit(1);
		}
		CHECK(root.type == msgpack::type::BOOLEAN);
		++refused;
		return;
	}
	if (!result) {
		std::fprintf(stderr, "unpacker refused what the DOM read: %s (%d at %zu)\n", text.c_str(), int(result.Code()), result.Offset());
		std::exit(1);
	}
	msgpack::zone frozen_zone;
	const msgpack::object expected = frozen_dom::to_object(doc, frozen_zone);
	if (!frozen_dom::same(root, expected)) {
		std::fprintf(stderr, "unpacker differs from the DOM conversion on %s\n", text.c_str());
		std::exit(1);
	}
	// The adaptor, through MsgPack's constructor from a Document.
	const MsgPack adapted(doc);
	msgpack::object adapted_obj;
	adapted_obj = msgpack::object(adapted, frozen_zone);
	if (!frozen_dom::same(adapted_obj, expected)) {
		std::fprintf(stderr, "DOM adaptor differs from the DOM conversion on %s\n", text.c_str());
		std::exit(1);
	}
	++checked;
}

const char* const hand_written[] = {
	"null", "true", "false", "0", "-0", "1", "-1", "0.0", "-0.0", "1.5", "1e2", "1E-2", "-1.25e+3",
	"2147483647", "2147483648", "-2147483648", "-2147483649", "4294967295", "4294967296",
	"9223372036854775807", "9223372036854775808", "-9223372036854775808", "-9223372036854775809",
	"18446744073709551615", "18446744073709551616", "1e308", "1e309", "-1e309", "1e-400", "123456789012345678901234567890",
	"NaN", "-NaN", "Infinity", "-Infinity", "Inf", "-Inf", "nan", "infinity",
	R"("")", R"("a")", R"("\u0000")", R"("a\u0000b")", R"("\uD83D\uDE00")", R"("\uD83D")", R"("\n\t\"\\\/")",
	R"("a string longer than the twenty-one bytes a short string holds inline in the DOM")",
	"[]", "{}", "[[]]", "[{}]", R"({"":{}})", "[1,]", R"({"a":1,})", "[1,,2]", "[,]", "{,}",
	R"({"a":1,"a":2,"b":3,"a":4})", R"({"k":[1,{"k":[2,{"k":[3]}]}]})",
	"/* comment */ [1, // line\n 2]", "[1] // trailing", "[1] /* open", "// only",
	R"({"@timestamp": 893964617, "clientip":"40.135.0.0", "request": "GET /images/hm_bg.jpg HTTP/1.0", "status": 200, "size": 24736})",
	R"({"id": "https://en.wikipedia.org/wiki?curid=48687903", "text": " jeon hye jin actress born", "sort_field": 2746317213})",
	"", " ", "[", "]", "{", "}", "[1 2]", R"({"a" 1})", R"({1:2})", "tru", "nul", "01", "-", "1.", ".5", "1e", "+1",
	"[1] [2]", "\"unterminated", "\"\\x\"", "\"\\u12\"", "\"\x01\"", "[\"\xff\"]",
};

// A random JSON text: nested containers, the integer boundaries the typing rule turns on, floats, strings with
// escapes, repeated keys, comments and trailing commas.
std::string random_text(std::mt19937_64& rng, int depth) {
	static const char* const numbers[] = {
		"0", "-0", "7", "-7", "2147483647", "2147483648", "-2147483648", "-2147483649", "4294967295", "4294967296",
		"9223372036854775807", "9223372036854775808", "-9223372036854775808", "-9223372036854775809",
		"18446744073709551615", "18446744073709551616", "0.5", "-0.0", "1e300", "2.5e-310", "NaN", "-Infinity",
	};
	static const char* const strings[] = {
		R"("")", R"("k")", R"("key")", R"("\u00e9\u4e2d")", R"("tab\tnew\nline")", R"("\ud83d\ude00")",
		R"("a value long enough to be stored outside the inline short string")",
	};
	auto pick = [&](std::size_t n) { return std::size_t(rng() % n); };
	const auto kind = depth >= 5 ? pick(4) : pick(7);
	switch (kind) {
		case 0: return numbers[pick(std::size(numbers))];
		case 1: return strings[pick(std::size(strings))];
		case 2: { static const char* const lits[] = {"null", "true", "false"}; return lits[pick(3)]; }
		case 3: return std::to_string(std::int64_t(rng()) >> pick(64));
		case 4:
		case 5: {
			std::string s = "[";
			const auto n = pick(6);
			for (std::size_t i = 0; i < n; ++i) {
				if (i) s += pick(4) ? "," : " ,\n";
				s += random_text(rng, depth + 1);
			}
			if (n && !pick(5)) s += ",";
			return s + (pick(8) ? "]" : " /* c */ ]");
		}
		default: {
			std::string s = "{";
			const auto n = pick(6);
			for (std::size_t i = 0; i < n; ++i) {
				if (i) s += ",";
				s += pick(3) ? strings[pick(std::size(strings))] : std::string("\"k") + char('0' + pick(3)) + "\"";
				s += pick(2) ? ":" : " : ";
				s += random_text(rng, depth + 1);
			}
			if (n && !pick(5)) s += ",";
			return s + (pick(8) ? "}" : "// c\n}");
		}
	}
}

void test_identity() {
	for (const char* text : hand_written) {
		identity(text);
	}
	identity(std::string("[\"a\0b\"]", 7));    // a NUL in the text ends what the DOM reads
	std::mt19937_64 rng(20261209);
	for (int i = 0; i < 20000; ++i) {
		std::string text = random_text(rng, 0);
		identity(text);
		if (!text.empty()) {
			// One byte changed, removed or cut: most are refused, both ways alike.
			std::string bad = text;
			const std::size_t at = rng() % bad.size();
			switch (rng() % 3) {
				case 0: bad[at] = "[]{},:\"\\ 1en-/*"[rng() % 16]; break;
				case 1: bad.erase(at, 1); break;
				default: bad.resize(at); break;
			}
			identity(bad);
		}
	}
	std::printf("identity: %zu texts read alike, %zu refused alike\n", checked, refused);
	CHECK(checked > 15000);
	CHECK(refused > 10000);
}

std::string nested(std::size_t levels, const char* open, const char* inner, const char* close) {
	std::string s;
	for (std::size_t i = 0; i < levels; ++i) s += open;
	s += inner;
	for (std::size_t i = 0; i < levels; ++i) s += close;
	return s;
}

void test_depth() {
	msgpack_wrapper::json_unpacker unpacker(3);
	msgpack::zone zone;
	msgpack::object root;
	CHECK(unpacker.unpack(zone, nested(3, "[", "1", "]"), root));
	CHECK(!unpacker.unpack(zone, nested(3, "{\"a\":", "{}", "}"), root));   // the inner {} is a fourth level
	CHECK(unpacker.unpack(zone, nested(2, "{\"a\":", "[]", "}"), root));
	const rapidjson::ParseResult deep = unpacker.unpack(zone, nested(4, "[", "1", "]"), root);
	CHECK(!deep && deep.Code() == rapidjson::kParseErrorTermination && deep.Offset() == 4);
	// Far past what the reader's recursion could take: stopped at the fourth level.
	CHECK(unpacker.unpack(zone, nested(1000000, "[", "", "]"), root).Code() == rapidjson::kParseErrorTermination);
	// The unpacker is whole after each refusal.
	CHECK(unpacker.unpack(zone, R"({"a":[1,{"b":2}]})", root));
	CHECK(MsgPack(std::make_shared<msgpack::zone>(), root).to_string() == R"({"a":[1,{"b":2}]})");
	std::printf("depth OK\n");
}

const char* const document = R"({"a":[1,"two",{"three":3.5}],"b":"a string longer than any small buffer holds"})";

// O1: a value over a zone keeps the zone alive, and the last one releases it.
void test_value_keeps_its_zone() {
	auto zone = std::make_shared<msgpack::zone>();
	const std::weak_ptr<msgpack::zone> watch = zone;
	msgpack_wrapper::json_unpacker unpacker;
	msgpack::object root;
	CHECK(unpacker.unpack(*zone, document, root));
	{
		MsgPack view(zone, root);
		MsgPack second(zone, root);
		zone.reset();
		CHECK(!watch.expired());
		CHECK(view.at("a").at(1).str() == "two");
		{
			MsgPack moved = std::move(view);
			CHECK(moved.at("a").at(2).at("three").f64() == 3.5);
		}
		CHECK(!watch.expired());
		CHECK(second.at("b").str_view().size() == 43);
	}
	CHECK(watch.expired());
	std::printf("O1 OK\n");
}

// O2: the root's header is copied into the zone: the caller's object can go at once.
void test_root_header_is_the_zones() {
	auto zone = std::make_shared<msgpack::zone>();
	msgpack_wrapper::json_unpacker unpacker;
	MsgPack view = [&] {
		msgpack::object local;
		CHECK(unpacker.unpack(*zone, document, local));
		MsgPack v(zone, local);
		local = msgpack::object();   // the caller's header is reused or gone
		CHECK(v.is_map());
		CHECK(v.size() == 2);
		return v;
	}();
	CHECK(view.at("a").size() == 3);
	// unserialize into a caller's zone: the same.
	const std::string wire = view.serialize();
	MsgPack read = MsgPack::unserialize(wire, zone);
	CHECK(read == view);
	std::printf("O2 OK\n");
}

// O3: a copy (constructed or assigned) has a zone of its own; writing to it leaves the source as it was.
void test_copy_owns_its_zone() {
	auto zone = std::make_shared<msgpack::zone>();
	const std::weak_ptr<msgpack::zone> watch = zone;
	msgpack_wrapper::json_unpacker unpacker;
	msgpack::object root;
	CHECK(unpacker.unpack(*zone, document, root));
	MsgPack copy;
	MsgPack assigned = MsgPack::MAP();
	{
		MsgPack view(zone, root);
		zone.reset();
		copy = MsgPack(view);
		assigned = view;
		copy["a"].push_back("four");
		assigned["b"] = "changed";
		CHECK(view.at("a").size() == 3);
		CHECK(view.at("b").str() == "a string longer than any small buffer holds");
	}
	CHECK(watch.expired());
	CHECK(copy.at("a").size() == 4);
	CHECK(copy.at("a").at(1).str() == "two");
	CHECK(assigned.at("b").str() == "changed");
	CHECK(assigned.at("a").at(2).at("three").f64() == 3.5);
	std::printf("O3 OK\n");
}

// A batch: many documents in one zone, each a value over its own root; writes through one value land in the
// zone and leave the others as they were.
void test_batch() {
	auto zone = std::make_shared<msgpack::zone>();
	const std::weak_ptr<msgpack::zone> watch = zone;
	msgpack_wrapper::json_unpacker unpacker;
	std::vector<msgpack::object> roots(100);
	for (int i = 0; i < 100; ++i) {
		CHECK(unpacker.unpack(*zone, "{\"id\":" + std::to_string(i) + ",\"tags\":[\"x\",\"y\"]}", roots[i]));
	}
	std::vector<MsgPack> docs;
	for (const auto& root : roots) {
		docs.emplace_back(zone, root);
	}
	roots.clear();
	zone.reset();
	docs[7]["tags"].push_back("z");
	docs[7]["extra"] = "added";
	for (int i = 0; i < 100; ++i) {
		CHECK(docs[i].at("id").i64() == i);
		CHECK(docs[i].at("tags").size() == (i == 7 ? 3u : 2u));
	}
	CHECK(docs[7].to_string() == R"({"id":7,"tags":["x","y","z"],"extra":"added"})");
	docs.clear();
	CHECK(watch.expired());
	std::printf("batch OK\n");
}

// Packing a value (pk.pack, msgpack::pack, inside a container) writes the bytes serialize() gives, for an owned
// value, a view over a zone's root and a member of either: pack<MsgPack> packs the value's object.
void test_pack_writes_serialize() {
	auto zone = std::make_shared<msgpack::zone>();
	msgpack_wrapper::json_unpacker unpacker;
	msgpack::object root;
	CHECK(unpacker.unpack(*zone, document, root));
	const MsgPack view(zone, root);
	const MsgPack owned = {{"name", "Neo"}, {"items", {1, -2, 3.5, nullptr, true}}};
	for (const MsgPack* v : {&view, &owned, &view.at("a"), &owned.at("items")}) {
		const std::string wire = v->serialize();
		CHECK(wire.size() > 1);
		msgpack::sbuffer a;
		msgpack::packer<msgpack::sbuffer> pk(&a);
		pk.pack(*v);
		CHECK(std::string(a.data(), a.size()) == wire);
		msgpack::sbuffer b;
		msgpack::pack(b, *v);
		CHECK(std::string(b.data(), b.size()) == wire);
		msgpack::sbuffer c;
		msgpack::pack(c, std::vector<MsgPack>{*v, *v});
		CHECK(std::string(c.data(), c.size()) == "\x92" + wire + wire);
		const MsgPack both = MsgPack::unserialize(std::string_view(c.data(), c.size()));
		CHECK(both.size() == 2u && both.at(0) == *v && both.at(1) == *v);
	}
	std::printf("pack OK\n");
}

}  // namespace

int main() {
	test_identity();
	test_depth();
	test_value_keeps_its_zone();
	test_root_header_is_the_zones();
	test_copy_owns_its_zone();
	test_batch();
	test_pack_writes_serialize();
	std::printf("zone decode OK\n");
	return 0;
}
