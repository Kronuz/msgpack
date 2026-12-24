// Reviewer probe (msgpack-map-blocks, correctness): lifetimes the mutants do not cover. Run under ASan+UBSan.
// Usage: probe_lifetime CASE   (or "all"); each case prints PASS/FAIL lines.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "msgpack.h"

static int g_fail = 0;
#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
			++g_fail; \
		} \
	} while (0)

static MsgPack doc() {
	return MsgPack({
		{ "a", { { "x", { { "y", 1 }, { "z", "a string longer than any small buffer holds" } } }, { "w", { 1, 2, { { "q", 3 } } } } } },
		{ "b", 2 },
		{ "c", { { "d", "dee" } } },
	});
}

static MsgPack decoded() {
	auto wire = doc().serialize();
	return MsgPack::unserialize(wire);
}

// 1. Copy of a map and of a value extracted from a map, original gone.
static void copy_cases() {
	MsgPack cm, cv;
	{
		auto m = decoded();
		(void)m["a"]["x"]["y"];
		cm = MsgPack(m);
		MsgPack tmp(m["a"]["x"]);
		cv = tmp;
	}
	CHECK(cm["a"]["x"]["y"].as_u64() == 1);
	CHECK(cv["z"].str() == "a string longer than any small buffer holds");
	cv["y"] = 5;
	CHECK(cv["y"].as_u64() == 5);
	CHECK(cm.serialize() == doc().serialize());
}

// 2. Move a value out of a map, map gone; read and write it, and its children and key.
static void move_out_cases() {
	MsgPack v;
	MsgPack k;
	{
		auto m = decoded();
		v = std::move(m["a"]);
		auto it = m.find("c");
		k = std::move(*it);   // the key handle of "c"
	}
	CHECK(v["x"]["y"].as_u64() == 1);
	CHECK(v["w"].at(2)["q"].as_u64() == 3);
	v["x"]["y"] = 7;
	v["x"]["new"] = "n";
	for (int i = 0; i < 50; ++i) {
		v["x"]["k" + std::to_string(i)] = i;
	}
	CHECK(v["x"]["y"].as_u64() == 7);
	CHECK(v["x"]["k49"].as_u64() == 49);
	CHECK(k.str() == "c");
	k = "renamed";   // a key with its map gone: the parent link must not lock to freed memory
	CHECK(k.str() == "renamed");
}

// 3. Nested map erased while a child is held; key put again; map destroyed; child used.
static void nested_erase_held() {
	MsgPack child;
	MsgPack grand;
	{
		auto m = decoded();
		child = std::move(m["a"]["x"]);
		grand = std::move(m["c"]["d"]);
		CHECK(m.erase("a") == 1);
		CHECK(m.erase("c") == 1);
		m["a"] = { { "fresh", 1 } };
		m["c"] = 3;
		for (int i = 0; i < 40; ++i) {   // reuse and grow the block that held the erased slots
			m["p" + std::to_string(i)] = { { "i", i } };
		}
		for (int i = 0; i < 40; i += 2) {
			m.erase("p" + std::to_string(i));
		}
		child["y"] = 9;   // _assignment: key path, parent link
		CHECK(child["y"].as_u64() == 9);
		CHECK(m["a"]["fresh"].as_u64() == 1);
		CHECK(m["p1"]["i"].as_u64() == 1);
	}
	CHECK(child["z"].str() == "a string longer than any small buffer holds");
	CHECK(grand.str() == "dee");
	auto it = child.find("y");
	MsgPack key = std::move(*it);
	key = "yy";
	child["y2"] = 1;
}

// 4. A reference and an iterator held across _put growth (1,000 puts).
static void growth_with_live_ref() {
	auto m = decoded();
	MsgPack& r = m["a"]["x"];
	auto it = m.find("b");
	MsgPack& rk = *m.find("c");
	for (int i = 0; i < 1000; ++i) {
		m["g" + std::to_string(i)] = i;
	}
	CHECK(r["y"].as_u64() == 1);
	CHECK(it.value().as_u64() == 2);
	CHECK(rk.str() == "c");
	r["y"] = 11;
	CHECK(m["a"]["x"]["y"].as_u64() == 11);
	CHECK(m["g999"].as_u64() == 999);
	CHECK(m.size() == 1003);
	// growth of a nested map while a reference into it is live
	MsgPack& n = m["a"]["x"];
	MsgPack& ny = n["y"];
	for (int i = 0; i < 300; ++i) {
		n["h" + std::to_string(i)] = i;
	}
	CHECK(ny.as_u64() == 11);
}

// 5. clear() and assignment of a map whose bodies are held outside.
static void clear_and_assign_held() {
	MsgPack h1, h2, h3;
	auto m = decoded();
	h1 = std::move(m["a"]["x"]);
	h2 = std::move(m["c"]);
	m.clear();
	CHECK(m.size() == 0);
	CHECK(h1["y"].as_u64() == 1);
	CHECK(h2["d"].str() == "dee");
	m["a"] = 1;
	m = decoded();
	h3 = std::move(m["a"]["w"]);
	m = MsgPack({ { "only", 1 } });   // assignment drops the old index
	CHECK(h3.at(2)["q"].as_u64() == 3);
	m = MsgPack(5);
	CHECK(m.as_u64() == 5);
	h1["y"] = 2;
	h2["d"] = "e";
	h3.push_back(4);
	CHECK(h3.size() == 4);
	auto m2 = decoded();
	MsgPack h4 = std::move(m2["a"]["x"]);
	m2["a"] = 5;   // the value of "a" drops its index with a child held: lent
	CHECK(m2.erase("a") == 1);   // kept until the block goes
	m2["a"] = { { "again", 1 } };
	h4["y"] = 3;   // parent link of h4 locks to the old value of "a"
	CHECK(h4["y"].as_u64() == 3);
}

// 6. Self-assignment and assignment within one tree.
static void self_assign() {
	auto m = decoded();
	(void)m["a"]["x"]["y"];
	m = m;
	CHECK(m.serialize() == doc().serialize());
	m = std::move(m);
	CHECK(m.serialize() == doc().serialize());
	m["a"] = m["a"];
	CHECK(m["a"]["x"]["y"].as_u64() == 1);
	m["c"] = m["a"]["x"];   // a sibling's child into another entry
	CHECK(m["c"]["y"].as_u64() == 1);
	m = m["a"];   // a child into its own parent
	CHECK(m["x"]["y"].as_u64() == 1);
	auto m2 = decoded();
	m2 = std::move(m2["a"]["x"]);   // a moved child into its own root
	CHECK(m2["y"].as_u64() == 1);
	auto m3 = decoded();
	m3["a"]["x"] = m3;   // a root into its own child
	CHECK(m3["a"]["x"]["b"].as_u64() == 2);
}

// 7. Key rename through the iterator: to a new key, and to an existing key.
static void rename_keys() {
	auto m = decoded();
	for (auto it = m.begin(); it != m.end(); ++it) {
		if (it->str() == "b") {
			*it = "bb";
		}
	}
	CHECK(m.find("b") == m.end());
	CHECK(m["bb"].as_u64() == 2);
	CHECK(m.size() == 3);
	std::printf("rename-new: %s\n", m.to_string().c_str());
}

static void rename_to_existing() {
	auto m = decoded();
	auto it = m.find("b");
	*it = "c";   // "c" exists
	std::printf("rename-existing: %s size=%zu\n", m.to_string().c_str(), m.size());
}

// 8. msgpack_modify paths: update, replace, emplace, insert, erase by iterator, with held children.
static void modify_paths() {
	auto m = decoded();
	MsgPack h = std::move(m["a"]["w"]);
	m.update(MsgPack({ { "a", { { "x", { { "y", 2 } } } } }, { "e", 5 } }));
	CHECK(m["e"].as_u64() == 5);
	m.replace("a", MsgPack({ { "r", 1 } }));
	CHECK(m["a"]["r"].as_u64() == 1);
	m.emplace("f", 6);
	auto it = m.find("b");
	m.erase(it);
	CHECK(m.find("b") == m.end());
	CHECK(h.at(2)["q"].as_u64() == 3);
	CHECK(m.serialize() == MsgPack({ { "a", { { "r", 1 } } }, { "c", { { "d", "dee" } } }, { "e", 5 }, { "f", 6 } }).serialize());
	// path() and select-style deep access, then the nested map modified after its search
	auto n = decoded();
	auto& y = n.path(std::vector<std::string>{ "a", "x", "y" });
	CHECK(y.as_u64() == 1);
	n["a"]["x"]["y"] = 4;
	CHECK(n.path(std::vector<std::string>{ "a", "x", "y" }).as_u64() == 4);
}

// 9. Views: a view's nested child moved out, then the view written (copy on write walks parent links).
static void view_cases() {
	auto wire = doc().serialize();
	auto zone = std::make_shared<msgpack::zone>();
	auto obj = msgpack::unpack(*zone, wire.data(), wire.size());
	MsgPack v(zone, obj);
	MsgPack& x = v["a"]["x"];
	CHECK(x["y"].as_u64() == 1);
	x["y"] = 8;   // first write of a view: the copy re-points the index
	CHECK(v["a"]["x"]["y"].as_u64() == 8);
	for (int i = 0; i < 30; ++i) {
		x["k" + std::to_string(i)] = i;
	}
	CHECK(v["a"]["x"]["k29"].as_u64() == 29);
	MsgPack w(zone, obj);
	MsgPack moved = std::move(w["c"]);
	CHECK(moved["d"].str() == "dee");
	w["b"] = 3;   // a view's write with an entry moved out of its index
	CHECK(w["b"].as_u64() == 3);
}

// 10. Swap of two entries, and move out then back in (round trip).
static void swap_and_round_trip() {
	auto m = decoded();
	MsgPack h = std::move(m["a"]);
	m.at("a") = std::move(h);   // back into the empty place
	std::printf("round-trip: %s\n", m.to_string().c_str());
	auto m2 = decoded();
	std::swap(m2.at("b"), m2.at("c"));
	std::printf("swap: %s\n", m2.to_string().c_str());
}

// 11. Repeated keys in the wire, with the first value's child held.
static void repeated_keys() {
	// {"k": {"a": 1}, "k": {"b": 2}} built by hand
	msgpack::sbuffer sb;
	msgpack::packer<msgpack::sbuffer> pk(sb);
	pk.pack_map(3);
	pk.pack(std::string("k")); pk.pack_map(1); pk.pack(std::string("a")); pk.pack(1);
	pk.pack(std::string("o")); pk.pack(0);
	pk.pack(std::string("k")); pk.pack_map(1); pk.pack(std::string("b")); pk.pack(2);
	auto m = MsgPack::unserialize(std::string_view(sb.data(), sb.size()));
	CHECK(m.size() == 2);
	CHECK(m["k"]["b"].as_u64() == 2);
	CHECK(m.find("o") != m.end());
	MsgPack h = std::move(m["k"]["b"]);
	m.erase("k");
	m["k"] = 1;
	CHECK(h.as_u64() == 2);
}

int main(int argc, char** argv) {
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	std::string which = argc > 1 ? argv[1] : "all";
	struct { const char* name; void (*fn)(); } cases[] = {
		{ "copy", copy_cases }, { "move_out", move_out_cases }, { "nested_erase_held", nested_erase_held },
		{ "growth", growth_with_live_ref }, { "clear_assign", clear_and_assign_held }, { "self_assign", self_assign },
		{ "rename", rename_keys }, { "rename_existing", rename_to_existing }, { "modify", modify_paths },
		{ "view", view_cases }, { "swap_round_trip", swap_and_round_trip }, { "repeated", repeated_keys },
	};
	for (auto& c : cases) {
		if (which == "all" || which == c.name) {
			int before = g_fail;
			c.fn();
			std::printf("%s %s\n", g_fail == before ? "PASS" : "FAIL", c.name);
		}
	}
	return g_fail ? 1 : 0;
}
