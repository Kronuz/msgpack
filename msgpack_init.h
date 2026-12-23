/*
 * Copyright © 2026 Germán Méndez Bravo (Kronuz)
 * Copyright (c) 2015-2019 Dubalu LLC
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

// Initializing, deinitializing and reserving a value of each type.
#pragma once

#include "msgpack_class.h"

inline MsgPack* MsgPack::_init_map(size_t pos) {
	if (_body->_lock) {
		assert(!_body->_lock);
		THROW(msgpack::const_error, "Locked object");
	}
	MsgPack* ret = nullptr;
	// A key that is not a string cannot be indexed. It is found before anything changes, so that
	// a fill that throws leaves the map as it was: with the keys already indexed, the next fill
	// would take them for repeats and drop them from the tree.
	for (auto k = &_body->_obj->via.map.ptr[pos], kend = &_body->_obj->via.map.ptr[_body->_obj->via.map.size]; k < kend; ++k) {
		if (k->key.type != msgpack::type::STR) {
			THROW(msgpack::type_error, "MAP keys must be of type STR");
		}
	}
	auto pend = &_body->_obj->via.map.ptr[_body->_obj->via.map.size];
	auto first = &_body->_obj->via.map.ptr[pos];
	auto p = first;
	// The index's one allocation, before anything changes: a block for every key from `pos`.
	_body->map.reserve(static_cast<size_t>(pend - first), _body->_capacity);
	// The children's parent link: an alias of the chain this map lives in, if it lives in one; a dropped
	// index cuts the links of the children it keeps (Index::clear).
	const auto parent = _link(_body);
	try {
		for (; p < pend; ++p) {
			assert(p->key.type == msgpack::type::STR);
			std::string_view str_key(p->key.via.str.ptr, p->key.via.str.size);
			const auto hash = Index::hash(str_key);
			auto pit = _body->map.find(str_key, hash);
			if (pit == _body->map.end()) {
				pit = _body->map.emplace(str_key, hash, _body->_zone, parent, pos++, p);
			} else {
				// A repeated key: the last value wins, in the position of the first. The entry
				// moves into the value of the first one, and the entries after it move up by one.
				// A view folds in entries of its own, so the shared tree stays as decoded (O7).
				if (_body->_view && !_body->_own) {
					const auto old = _body->_obj->via.map.ptr;
					_own_entries(*_body);
					const auto kv = _body->_own->kv.get();
					first = kv + (first - old);
					p = kv + (p - old);
					pend = kv + (pend - old);
				}
				auto& value_body = *pit->second.second._body;
				value_body._initialized = false;
				value_body.drop_children();
				*value_body._obj = p->val;
				value_body._capacity = value_body.size();
				--pend;
				--_body->_obj->via.map.size;
				for (auto q = p; q < pend; ++q) {
					*q = *(q + 1);
				}
				--p;  // the entry that moved into this position is next
			}
			ret = &pit->second.second;
		}
	} catch (...) {
		// An allocation failed: what this call indexed goes again, so the index is as it was.
		for (auto q = first; q < p; ++q) {
			auto it = _body->map.find(std::string_view(q->key.via.str.ptr, q->key.via.str.size));
			if (it != _body->map.end()) {
				_body->map.erase(it);
			}
		}
		throw;
	}
	assert(_body->_obj->via.map.size == _body->map.size());
	_body->_initialized = true;
	return ret;
}


inline void MsgPack::_update_map(size_t pos) {
	if (_body->_lock) {
		assert(!_body->_lock);
		THROW(msgpack::const_error, "Locked object");
	}
	const auto pend = &_body->_obj->via.map.ptr[_body->_obj->via.map.size];
	for (auto p = &_body->_obj->via.map.ptr[pos]; p < pend; ++p, ++pos) {
		std::string_view str_key(p->key.via.str.ptr, p->key.via.str.size);
		auto it = _body->map.find(str_key);
		assert(it != _body->map.end());
		auto& value = it.value();   // the slot's bodies: a handle moved out of the entry still reads it
		it.key()._obj = &p->key;
		value._obj = &p->val;
		value._capacity = value.size();
		value._pos = pos;
	}
}


inline MsgPack* MsgPack::_init_array(size_t pos) {
	if (_body->_lock) {
		assert(!_body->_lock);
		THROW(msgpack::const_error, "Locked object");
	}
	if (pos < _body->array.size()) {
		// Destroy the previous objects to update
		_body->drop_elements(pos);
	}

	MsgPack* ret = nullptr;
	const size_t start = pos;
	// An element moves out without a trace, so in a block its link is to the array's anchor, which expires
	// with the array.
	if (_body->_home && !_body->_anchor) {
		_body->_anchor = std::shared_ptr<Body>(_body.get(), [](Body*) noexcept { });
	}
	const auto& parent = _body->_home ? _body->_anchor : _body;
	try {
		_body->array.reserve(_body->_capacity);
		const auto pend = &_body->_obj->via.array.ptr[_body->_obj->via.array.size];
		for (auto p = &_body->_obj->via.array.ptr[pos]; p < pend; ++p, ++pos) {
			auto last_val = MsgPack(std::make_shared<Body>(_body->_zone, parent, false, pos, nullptr, p));
			ret = &*_body->array.emplace(_body->array.end(), std::move(last_val));
		}
	} catch (...) {
		// An allocation failed: what this call indexed goes again, so the index is as it was.
		_body->array.resize(start);
		throw;
	}
	assert(_body->_obj->via.array.size == _body->array.size());
	_body->_initialized = true;
	return ret;
}


inline void MsgPack::_update_array(size_t pos, bool other_objects) {
	if (_body->_lock) {
		assert(!_body->_lock);
		THROW(msgpack::const_error, "Locked object");
	}
	const auto pend = &_body->_obj->via.array.ptr[_body->_obj->via.array.size];
	for (auto p = &_body->_obj->via.array.ptr[pos]; p < pend; ++p, ++pos) {
		auto& mobj = _body->at(pos);
		if (other_objects) {
			// The element stands for the object now at this position (an erase moved the later ones
			// up), so what it indexed of the object that was here is stale: it rebuilds the index of
			// its children when next used. When the array only moved to a larger buffer the elements
			// are the same objects, and references to their children stay valid.
			mobj._body->_initialized = false;
			mobj._body->drop_children();
			mobj._body->_capacity = mobj._body->size();
		}
		mobj._body->_pos = pos;
		mobj._body->_obj = p;
	}
}


inline void MsgPack::_initialize() {
	if (_body->_lock) {
		assert(!_body->_lock);
		THROW(msgpack::const_error, "Locked object");
	}
	switch (_body->get_type()) {
		case Type::MAP:
			_init_map(0);
			break;
		case Type::ARRAY:
			_init_array(0);
			break;
		default:
			_body->_initialized = true;
			break;
	}
}


inline void MsgPack::_deinitialize() {
	if (_body->_view) {
		THROW(msgpack::const_error, "A view's write before its copy");
	}
	if (_body->_lock) {
		assert(!_body->_lock);
		THROW(msgpack::const_error, "Locked object");
	}
	_body->_initialized = false;
	_body->drop_children();   // a map's index or an array's elements; a scalar has neither
}


inline void MsgPack::_init_nil() {
	if (_body->_view) {
		THROW(msgpack::const_error, "A view's write before its copy");
	}
	_body->_obj->type = msgpack::type::NIL;
}


inline void MsgPack::_init_negative_integer() {
	if (_body->_view) {
		THROW(msgpack::const_error, "A view's write before its copy");
	}
	_body->_obj->type = msgpack::type::NEGATIVE_INTEGER;
	_body->_obj->via.i64 = 0;
}


inline void MsgPack::_init_positive_integer() {
	if (_body->_view) {
		THROW(msgpack::const_error, "A view's write before its copy");
	}
	_body->_obj->type = msgpack::type::POSITIVE_INTEGER;
	_body->_obj->via.u64 = 0;
}


inline void MsgPack::_init_float() {
	if (_body->_view) {
		THROW(msgpack::const_error, "A view's write before its copy");
	}
	_body->_obj->type = msgpack::type::FLOAT;
	_body->_obj->via.f64 = 0;
}


inline void MsgPack::_init_boolean() {
	if (_body->_view) {
		THROW(msgpack::const_error, "A view's write before its copy");
	}
	_body->_obj->type = msgpack::type::NEGATIVE_INTEGER;
	_body->_obj->via.i64 = 0;
}


inline void MsgPack::_init_str() {
	if (_body->_view) {
		THROW(msgpack::const_error, "A view's write before its copy");
	}
	_body->_obj->type = msgpack::type::STR;
	_body->_obj->via.str.ptr = nullptr;
	_body->_obj->via.str.size = 0;
}


inline void MsgPack::_init_bin() {
	if (_body->_view) {
		THROW(msgpack::const_error, "A view's write before its copy");
	}
	_body->_obj->type = msgpack::type::BIN;
	_body->_obj->via.bin.ptr = nullptr;
	_body->_obj->via.bin.size = 0;
}


inline void MsgPack::_init_array() {
	if (_body->_view) {
		THROW(msgpack::const_error, "A view's write before its copy");
	}
	_body->_obj->type = msgpack::type::ARRAY;
	_body->_obj->via.array.ptr = nullptr;
	_body->_obj->via.array.size = 0;
}


inline void MsgPack::_init_map() {
	if (_body->_view) {
		THROW(msgpack::const_error, "A view's write before its copy");
	}
	_body->_obj->type = msgpack::type::MAP;
	_body->_obj->via.map.ptr = nullptr;
	_body->_obj->via.map.size = 0;
}


inline void MsgPack::_init_undefined() {
	if (_body->_view) {
		THROW(msgpack::const_error, "A view's write before its copy");
	}
	_body->_obj->type = msgpack::type::EXT;
	_body->_obj->via.ext.ptr = ::undefined;
	_body->_obj->via.ext.size = 1;
}


inline void MsgPack::_init_type(const int&) {
	_init_negative_integer();
}


inline void MsgPack::_init_type(const long&) {
	_init_negative_integer();
}


inline void MsgPack::_init_type(const long long&) {
	_init_negative_integer();
}


inline void MsgPack::_init_type(const unsigned&) {
	_init_positive_integer();
}


inline void MsgPack::_init_type(const unsigned long&) {
	_init_positive_integer();
}


inline void MsgPack::_init_type(const unsigned long long&) {
	_init_positive_integer();
}


inline void MsgPack::_init_type(const float&) {
	_init_float();
}


inline void MsgPack::_init_type(const double&) {
	_init_float();
}


inline void MsgPack::_init_type(const long double&) {
	_init_float();
}


inline void MsgPack::_init_type(const bool&) {
	_init_boolean();
}


inline void MsgPack::_init_type(const MsgPack& val) {
	switch (val.get_type()) {
		case Type::NIL:
			_init_nil();
			break;
		case Type::NEGATIVE_INTEGER:
			_init_negative_integer();
			break;
		case Type::POSITIVE_INTEGER:
			_init_positive_integer();
			break;
		case Type::FLOAT:
			_init_float();
			break;
		case Type::BOOLEAN:
			_init_boolean();
			break;
		case Type::STR:
			_init_str();
			break;
		case Type::BIN:
			_init_bin();
			break;
		case Type::ARRAY:
			_init_array();
			break;
		case Type::MAP:
			_init_map();
			break;
		case Type::UNDEFINED:
			_init_undefined();
			break;
		default:
			THROW(msgpack::type_error, "Invalid type");
	}
}


inline void MsgPack::_init_type(std::string_view) {
	_init_str();
}


inline void MsgPack::_reserve_str(size_t rsize) {
	if (_body->_view) {
		THROW(msgpack::const_error, "A view's write before its copy");
	}
	if (_body->_lock) {
		assert(!_body->_lock);
		THROW(msgpack::const_error, "Locked object");
	}
	if (_body->_capacity <= rsize) {
		size_t nsize = _body->_capacity < MSGPACK_STR_INIT_SIZE ? MSGPACK_STR_INIT_SIZE : _body->_capacity * MSGPACK_GROWTH_FACTOR;
		while (nsize < rsize) {
			nsize *= MSGPACK_GROWTH_FACTOR;
		}
		auto ptr = static_cast<char*>(_body->_zone->allocate_align(nsize));
		if (_body->_obj->via.str.ptr != nullptr && _body->_capacity > 0) {
			std::memcpy(ptr, _body->_obj->via.str.ptr, _body->_obj->via.str.size);
			// std::memset(_body->_obj->via.str.ptr, 0, _body->_obj->via.str.size * sizeof(msgpack::object_kv));  // clear memory for debugging
		}
		_body->_obj->via.str.ptr = ptr;
		_body->_capacity = nsize;
	}
}


inline void MsgPack::_reserve_map(size_t rsize) {
	if (_body->_view) {
		THROW(msgpack::const_error, "A view's write before its copy");
	}
	if (_body->_lock) {
		assert(!_body->_lock);
		THROW(msgpack::const_error, "Locked object");
	}
	if (_body->_capacity <= rsize) {
		size_t nsize = _body->_capacity < MSGPACK_MAP_INIT_SIZE ? MSGPACK_MAP_INIT_SIZE : _body->_capacity * MSGPACK_GROWTH_FACTOR;
		while (nsize < rsize) {
			nsize *= MSGPACK_GROWTH_FACTOR;
		}
		auto ptr = static_cast<msgpack::object_kv*>(_body->_zone->allocate_align(nsize * sizeof(msgpack::object_kv)));
		if (_body->_obj->via.map.ptr != nullptr && _body->_capacity > 0) {
			std::memcpy(ptr, _body->_obj->via.map.ptr, _body->_obj->via.map.size * sizeof(msgpack::object_kv));
			// std::memset(_body->_obj->via.map.ptr, 0, _body->_obj->via.map.size * sizeof(msgpack::object_kv));  // clear memory for debugging
		}
		_body->_obj->via.map.ptr = ptr;
		_body->_capacity = nsize;
		if (_body->_initialized) {
			_update_map(0);   // the children point into the new buffer before anything can fail
			_init_map(_body->map.size());
		}
	}
}


inline void MsgPack::_reserve_array(size_t rsize) {
	if (_body->_view) {
		THROW(msgpack::const_error, "A view's write before its copy");
	}
	if (_body->_lock) {
		assert(!_body->_lock);
		THROW(msgpack::const_error, "Locked object");
	}
	if (_body->_capacity <= rsize) {
		size_t nsize = _body->_capacity >= MSGPACK_ARRAY_INIT_SIZE ? _body->_capacity * MSGPACK_GROWTH_FACTOR : MSGPACK_ARRAY_INIT_SIZE;
		while (nsize < rsize) {
			nsize *= MSGPACK_GROWTH_FACTOR;
		}
		auto ptr = static_cast<msgpack::object*>(_body->_zone->allocate_align(nsize * sizeof(msgpack::object)));
		if (_body->_obj->via.array.ptr != nullptr && _body->_capacity > 0) {
			std::memcpy(ptr, _body->_obj->via.array.ptr, _body->_obj->via.array.size * sizeof(msgpack::object));
			// std::memset(_body->_obj->via.array.ptr, 0, _body->_obj->via.array.size * sizeof(msgpack::object));  // clear memory for debugging
		}
		_body->_obj->via.array.ptr = ptr;
		_body->_capacity = nsize;
		if (_body->_initialized) {
			_update_array(0, false);   // the children point into the new buffer before anything can fail
			_init_array(_body->array.size());
		}
	}
}


// The position of a map entry in `map`: its value's, or, for a value moved out of the index (a null body),
// the key's, found by its bytes.
inline size_t MsgPack::_entry_pos(const msgpack::object& map, std::string_view key, const MsgPack& val) {
	if (val._body) {
		return val._body->_pos;
	}
	for (size_t i = 0; i < map.via.map.size; ++i) {
		const auto& k = map.via.map.ptr[i].key;
		if (std::string_view(k.via.str.ptr, k.via.str.size) == key) {
			return i;
		}
	}
	THROW(msgpack::const_error, "A view's node outside its tree");
}


// A view's entries, and its ancestors', in storage of the value's own (O7): the shared tree is not written.
inline void MsgPack::_own_entries(Body& b) {
	if (b._own) {
		return;
	}
	auto own = std::make_unique<Body::Own>();
	const bool is_map = b.get_type() == Type::MAP;
	if (is_map) {
		const auto n = b._obj->via.map.size;
		own->kv.reset(new msgpack::object_kv[n]);
		std::copy(b._obj->via.map.ptr, b._obj->via.map.ptr + n, own->kv.get());
	} else {
		const auto n = b._obj->via.array.size;
		own->items.reset(new msgpack::object[n]);
		std::copy(b._obj->via.array.ptr, b._obj->via.array.ptr + n, own->items.get());
	}
	if (b._pos != static_cast<size_t>(-1)) {
		// A node's header is an entry of its parent: the parent's entries become its own first, which
		// moves this body's header there.
		auto parent = b._parent.lock();
		if (!parent) {
			THROW(msgpack::const_error, "A view's node outside its tree");
		}
		_own_entries(*parent);
		const auto slot = parent->get_type() == Type::MAP ? &parent->_own->kv[b._pos].val : &parent->_own->items[b._pos];
		if (b._obj != slot) {
			THROW(msgpack::const_error, "A view's node outside its tree");
		}
	}
	if (is_map) {
		b._obj->via.map.ptr = own->kv.get();
		for (auto& entry : b.map) {
			auto& kv = own->kv[_entry_pos(*b._obj, entry.first, entry.second.second)];
			if (entry.second.first._body) {
				entry.second.first._body->_obj = &kv.key;
			}
			if (entry.second.second._body) {
				entry.second.second._body->_obj = &kv.val;
			}
		}
	} else {
		b._obj->via.array.ptr = own->items.get();
		for (size_t i = 0; i < b.array.size(); ++i) {
			if (b.array[i]._body) {
				b.array[i]._body->_obj = &own->items[i];
			}
		}
	}
	b._own = std::move(own);
}


// Copy on write (O6): a view's first write copies its tree into a zone of its own, and the bodies of this
// value (the root, and every node and sub-value taken from it, as its indexes hold them) move to the copy;
// other values over the root and the root itself still read the tree as decoded. Every allocation and every
// check is made first, so a failure leaves the view as it was.
struct MsgPack::CopyPlan {
	std::shared_ptr<msgpack::zone> zone;
	msgpack::object root;
};


inline void MsgPack::_plan_copy(const Body& b, CopyPlan& plan) {
	if (!b._initialized) {
		return;
	}
	if (b.get_type() == Type::MAP) {
		for (const auto& entry : b.map) {
			(void)_entry_pos(*b._obj, entry.first, entry.second.second);
			for (const auto* node : {&entry.second.first, &entry.second.second}) {
				if (node->_body) {   // null: moved out of the index, not repointed
					_plan_copy(*node->_body, plan);
				}
			}
		}
	} else if (b.get_type() == Type::ARRAY) {
		for (const auto& item : b.array) {
			if (item._body) {
				_plan_copy(*item._body, plan);
			}
		}
	}
}


inline void MsgPack::_commit_copy(Body& b, msgpack::object* obj, CopyPlan& plan) noexcept {
	b._own.reset();
	b._obj = obj;
	b._zone = plan.zone;
	b._view = false;
	b._capacity = b.size();
	if (!b._initialized) {
		return;
	}
	if (b.get_type() == Type::MAP) {
		for (auto& entry : b.map) {
			auto& kv = obj->via.map.ptr[_entry_pos(*obj, entry.first, entry.second.second)];   // found by _plan_copy
			entry.first = std::string_view(kv.key.via.str.ptr, kv.key.via.str.size);   // the same bytes: the same hash
			if (entry.second.first._body) {
				_commit_copy(*entry.second.first._body, &kv.key, plan);
			}
			if (entry.second.second._body) {   // null: moved out of the index, not repointed
				_commit_copy(*entry.second.second._body, &kv.val, plan);
			}
		}
	} else if (b.get_type() == Type::ARRAY) {
		for (size_t i = 0; i < b.array.size(); ++i) {
			if (b.array[i]._body) {
				_commit_copy(*b.array[i]._body, &obj->via.array.ptr[i], plan);
			}
		}
	}
}


inline void MsgPack::_writable() {
	if (!_body->_view) {
		return;
	}
	auto root = _body;
	while (auto parent = root->_parent.lock()) {
		root = std::move(parent);
	}
	if (root->_pos != static_cast<size_t>(-1)) {
		THROW(msgpack::const_error, "A view's node outside its tree");
	}
	CopyPlan plan;
	plan.zone = std::make_shared<msgpack::zone>();
	plan.root = msgpack::object(*root->_obj, *plan.zone);   // the value's tree, its own entries included
	_plan_copy(*root, plan);
	// The copy's zone keeps the shared one until the value drops: what was read from the view stays valid.
	plan.zone->allocate<std::shared_ptr<msgpack::zone>>(root->_zone);
	root->_root = plan.root;
	root->_obj = &root->_root;
	_commit_copy(*root, &root->_root, plan);
	if (_body->_view) {
		THROW(msgpack::const_error, "A view's node outside its tree");
	}
}
