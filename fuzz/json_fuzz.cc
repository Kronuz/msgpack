// libFuzzer target for json_unpacker. The first byte picks a depth limit and whether the rest is one text or
// several (split at newlines); each text goes to one json_unpacker that lives across inputs, and to
// rapidjson::Document::Parse with the conversion the unpacker replaces (test/frozen_dom.h). Both must refuse alike
// (code and offset) or read the same objects, type for type; a value over the unpacker's root must serialize and
// print as the DOM's MsgPack does. With a depth limit, a refusal for depth comes no later than the DOM's own.
#include "msgpack.h"
#include "frozen_dom.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string_view>

namespace {

[[noreturn]] void fail(const char* what) {
	std::fprintf(stderr, "json_fuzz: %s\n", what);
	std::abort();
}

void check(msgpack_wrapper::json_unpacker& unpacker, bool limited, std::string_view text) {
	rapidjson::Document doc;
	doc.Parse(text.data(), text.size());
	auto zone = std::make_shared<msgpack::zone>();
	msgpack::object root;
	const rapidjson::ParseResult result = unpacker.unpack(*zone, text, root);
	if (limited && !result && result.Code() == rapidjson::kParseErrorTermination) {
		if (doc.HasParseError() && doc.GetErrorOffset() < result.Offset()) fail("depth refusal after the DOM's refusal");
		return;
	}
	if (doc.HasParseError()) {
		if (result) fail("unpacker read what the DOM refused");
		if (result.Code() != doc.GetParseError() || result.Offset() != doc.GetErrorOffset()) fail("refusals differ");
		return;
	}
	if (!result) fail("unpacker refused what the DOM read");
	msgpack::zone frozen_zone;
	if (!frozen_dom::same(root, frozen_dom::to_object(doc, frozen_zone))) fail("objects differ from the DOM conversion");
	const MsgPack view(zone, root);
	zone.reset();
	const MsgPack adapted(doc);
	if (view.serialize() != adapted.serialize()) fail("serialize differs");
	if (view.to_string() != adapted.to_string()) fail("to_string differs");
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
	static msgpack_wrapper::json_unpacker unlimited;
	static msgpack_wrapper::json_unpacker limits[] = {
		msgpack_wrapper::json_unpacker(1), msgpack_wrapper::json_unpacker(2), msgpack_wrapper::json_unpacker(4),
		msgpack_wrapper::json_unpacker(8), msgpack_wrapper::json_unpacker(32),
	};
	if (size < 1) return 0;
	const unsigned mode = data[0];
	const bool limited = (mode & 0x0e) != 0;
	msgpack_wrapper::json_unpacker& unpacker = limited ? limits[((mode >> 1) & 7) % 5] : unlimited;
	std::string_view rest(reinterpret_cast<const char*>(data) + 1, size - 1);
	if (mode & 1) {
		while (!rest.empty()) {
			const auto nl = rest.find('\n');
			check(unpacker, limited, rest.substr(0, nl));
			if (nl == std::string_view::npos) break;
			rest.remove_prefix(nl + 1);
		}
	} else {
		check(unpacker, limited, rest);
	}
	return 0;
}
