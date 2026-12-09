// The DOM conversion that json_unpacker and the Accept-based adaptor replace: object_with_zone of a
// rapidjson::GenericValue as xchange/rapidjson.hpp had it before the zone decode (msgpack:b7fc78c), as a
// function, frozen as the identity oracle. Not edited by hand.
#pragma once

#include <cstring>

#include "msgpack.hpp"
#include "rapidjson/document.h"

namespace frozen_dom {

inline msgpack::object to_object(const rapidjson::Value& v, msgpack::zone& zone) {
	msgpack::object o;
	switch (v.GetType()) {
		case rapidjson::kNullType:
			o.type = msgpack::type::NIL;
			break;
		case rapidjson::kFalseType:
			o.type = msgpack::type::BOOLEAN;
			o.via.boolean = false;
			break;
		case rapidjson::kTrueType:
			o.type = msgpack::type::BOOLEAN;
			o.via.boolean = true;
			break;
		case rapidjson::kObjectType: {
			o.type = msgpack::type::MAP;
			if (v.ObjectEmpty()) {
				o.via.map.ptr = nullptr;
				o.via.map.size = 0;
			} else {
				unsigned sz = v.MemberCount();
				msgpack::object_kv* p = (msgpack::object_kv*)zone.allocate_align(sizeof(msgpack::object_kv) * sz);
				msgpack::object_kv* const pend = p + sz;
				o.via.map.ptr = p;
				o.via.map.size = sz;
				rapidjson::Value::ConstMemberIterator it(v.MemberBegin());
				do {
					p->key = to_object(it->name, zone);
					p->val = to_object(it->value, zone);
					++p;
					++it;
				} while (p < pend);
			}
			break;
		}
		case rapidjson::kArrayType: {
			o.type = msgpack::type::ARRAY;
			if (v.Empty()) {
				o.via.array.ptr = nullptr;
				o.via.array.size = 0;
			} else {
				msgpack::object* p = (msgpack::object*)zone.allocate_align(sizeof(msgpack::object) * v.Size());
				msgpack::object* const pend = p + v.Size();
				o.via.array.ptr = p;
				o.via.array.size = v.Size();
				rapidjson::Value::ConstValueIterator it(v.Begin());
				do {
					*p = to_object(*it, zone);
					++p;
					++it;
				} while (p < pend);
			}
			break;
		}
		case rapidjson::kStringType: {
			o.type = msgpack::type::STR;
			unsigned size = v.GetStringLength();
			char* ptr = (char*)zone.allocate_align(size);
			std::memcpy(ptr, v.GetString(), size);
			o.via.str.ptr = ptr;
			o.via.str.size = size;
			break;
		}
		case rapidjson::kNumberType:
			if (v.IsInt()) {
				o.type = msgpack::type::NEGATIVE_INTEGER;
				o.via.i64 = v.GetInt();
			} else if (v.IsUint()) {
				o.type = msgpack::type::POSITIVE_INTEGER;
				o.via.u64 = v.GetUint();
			} else if (v.IsInt64()) {
				o.type = msgpack::type::NEGATIVE_INTEGER;
				o.via.i64 = v.GetInt64();
			} else if (v.IsUint64()) {
				o.type = msgpack::type::POSITIVE_INTEGER;
				o.via.u64 = v.GetUint64();
			} else if (v.IsDouble()) {
				o.type = msgpack::type::FLOAT;
				o.via.f64 = v.GetDouble();
			}
			break;
		default:
			break;
	}
	return o;
}

// Equal objects, type for type: a NaN equals itself bit for bit, and an empty string's pointer is not compared.
inline bool same(const msgpack::object& a, const msgpack::object& b) {
	if (a.type != b.type) return false;
	switch (a.type) {
		case msgpack::type::NIL: return true;
		case msgpack::type::BOOLEAN: return a.via.boolean == b.via.boolean;
		case msgpack::type::POSITIVE_INTEGER: return a.via.u64 == b.via.u64;
		case msgpack::type::NEGATIVE_INTEGER: return a.via.i64 == b.via.i64;
		case msgpack::type::FLOAT: return std::memcmp(&a.via.f64, &b.via.f64, sizeof(double)) == 0;
		case msgpack::type::STR: return a.via.str.size == b.via.str.size && (a.via.str.size == 0 || std::memcmp(a.via.str.ptr, b.via.str.ptr, a.via.str.size) == 0);
		case msgpack::type::BIN: return a.via.bin.size == b.via.bin.size && (a.via.bin.size == 0 || std::memcmp(a.via.bin.ptr, b.via.bin.ptr, a.via.bin.size) == 0);
		case msgpack::type::ARRAY:
			if (a.via.array.size != b.via.array.size) return false;
			for (std::uint32_t i = 0; i < a.via.array.size; ++i) {
				if (!same(a.via.array.ptr[i], b.via.array.ptr[i])) return false;
			}
			return true;
		case msgpack::type::MAP:
			if (a.via.map.size != b.via.map.size) return false;
			for (std::uint32_t i = 0; i < a.via.map.size; ++i) {
				if (!same(a.via.map.ptr[i].key, b.via.map.ptr[i].key) || !same(a.via.map.ptr[i].val, b.via.map.ptr[i].val)) return false;
			}
			return true;
		default:
			return a.via.ext.size == b.via.ext.size && std::memcmp(a.via.ext.ptr, b.via.ext.ptr, a.via.ext.size) == 0;
	}
}

}  // namespace frozen_dom
