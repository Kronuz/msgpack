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

// The MsgPack class, its nested Iterator and Body, and its msgpack adaptors.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <new>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>
#include "msgpack_types.h"

class MsgPack {
	struct Body;
	struct Block;
	struct Pair;
	struct Entry;
	class Index;

	template <typename T>
	class Iterator;

	std::shared_ptr<Body> _body;
	const Body* _const_body;

	MsgPack(const std::shared_ptr<Body>& b);
	MsgPack(std::shared_ptr<Body>&& b);

	// A body in a block, out of its own place (docs/mechanisms/map-blocks.md, "Ownership").
	struct Away;
	enum class Place { OUTSIDE, MAP, ARRAY };
	// The handle `b` becomes outside its chain's tree: it holds the chain and counts the slot.
	static std::shared_ptr<Body> _leave(std::shared_ptr<Body> b) noexcept;
	// The handle `b` becomes in this empty place: its own place's alias, a count, a copy or `_leave`'s.
	std::shared_ptr<Body> _store(std::shared_ptr<Body> b) const;
	Place _place_in(Block* head) const;
	// A child's parent link to `b`: the chain's first block for a body in a block, else `b`.
	static std::shared_ptr<Body> _link(const std::shared_ptr<Body>& b) noexcept;

	void _initializer_array(std::initializer_list<MsgPack> list);
	void _initializer_map(std::initializer_list<MsgPack> list);
	void _initializer(std::initializer_list<MsgPack> list);

	struct CopyPlan;
	void _writable();
	static size_t _entry_pos(const msgpack::object& map, std::string_view key, const MsgPack& val);
	static void _own_entries(Body& b);
	static void _plan_copy(const Body& b, CopyPlan& plan);
	static void _commit_copy(Body& b, msgpack::object* obj, CopyPlan& plan) noexcept;
	static MsgPack _unserialize(const char* data, std::size_t len, std::size_t& off, std::shared_ptr<msgpack::zone> zone, bool view);

	template <typename T>
	void _assignment(T&& v);

	static msgpack::object _undefined() {
		msgpack::object obj;
		obj.type = msgpack::type::EXT;
		obj.via.ext.ptr = ::undefined;
		obj.via.ext.size = 1;
		return obj;
	}

	struct undefined_ctor {};
	MsgPack(undefined_ctor);

public:
	struct Data {};

	using Type = MsgPackType;

	using out_of_range = OutOfRange;
	using invalid_argument = InvalidArgument;

	using iterator = Iterator<MsgPack>;
	using const_iterator = Iterator<const MsgPack>;

	iterator begin();
	const_iterator begin() const;
	const_iterator cbegin() const;
	iterator end();
	const_iterator end() const;
	const_iterator cend() const;

	MsgPack();
	MsgPack(const MsgPack& other);
	MsgPack(MsgPack&& other) noexcept;
	MsgPack(std::initializer_list<MsgPack> list);

	// A view over the tree under `root`, which lives in `zone` (or longer): no copy, nothing written to the
	// zone. The value keeps the zone alive; its first write copies the tree into a zone of its own and the
	// zone, the other values over it and `root` never see it. Use parentheses: braces make an array.
	MsgPack(std::shared_ptr<msgpack::zone> zone, const msgpack::object& root);

	template <typename T, typename = std::enable_if_t<not std::is_same<std::decay_t<T>, std::shared_ptr<Body>>::value>>
	MsgPack(T&& v);

	MsgPack& operator=(const MsgPack& other);
	MsgPack& operator=(MsgPack&& other);
	MsgPack& operator=(std::initializer_list<MsgPack> list);

	template <typename T>
	MsgPack& operator=(T&& v);

	// Shortcuts:
	static MsgPack NIL() { return MsgPack(Type::NIL); }
	static MsgPack BOOLEAN() { return MsgPack(Type::BOOLEAN); }
	static MsgPack POSITIVE_INTEGER() { return MsgPack(Type::POSITIVE_INTEGER); }
	static MsgPack NEGATIVE_INTEGER() { return MsgPack(Type::NEGATIVE_INTEGER); }
	static MsgPack FLOAT() { return MsgPack(Type::FLOAT); }
	static MsgPack STR() { return MsgPack(Type::STR); }
	static MsgPack ARRAY() { return MsgPack(Type::ARRAY); }
	static MsgPack MAP() { return MsgPack(Type::MAP); }
	static MsgPack BIN() { return MsgPack(Type::BIN); }

	static MsgPack& undefined() {
		// MsgPack::undefined() always returns a reference to the const "undefined" object
		static MsgPack undefined(undefined_ctor{});
		return undefined;
	}

private:
	MsgPack(Type type);

	MsgPack* _init_map(size_t pos);
	void _update_map(size_t pos);

	MsgPack* _init_array(size_t pos);
	void _update_array(size_t pos, bool other_objects = true);

	void _initialize();
	void _deinitialize();

	void _init_nil();
	void _init_negative_integer();
	void _init_positive_integer();
	void _init_float();
	void _init_boolean();
	void _init_str();
	void _init_bin();
	void _init_array();
	void _init_map();
	void _init_undefined();

	void _init_type(const int&);
	void _init_type(const long&);
	void _init_type(const long long&);
	void _init_type(const unsigned&);
	void _init_type(const unsigned long&);
	void _init_type(const unsigned long long&);
	void _init_type(const float&);
	void _init_type(const double&);
	void _init_type(const long double&);
	void _init_type(const bool&);
	void _init_type(const MsgPack& val);
	void _init_type(std::string_view val);

	void _reserve_str(size_t rsize);
	void _reserve_map(size_t rsize);
	void _reserve_array(size_t rsize);

	MsgPack::iterator _find(std::string_view key);
	MsgPack::const_iterator _find(std::string_view key) const;
	MsgPack::iterator _find(size_t pos);
	MsgPack::const_iterator _find(size_t pos) const;

	template <typename M, typename = std::enable_if_t<std::is_same<std::decay_t<M>, MsgPack>::value>>
	std::pair<size_t, MsgPack::iterator> _erase(M&& o);
	std::pair<size_t, MsgPack::iterator> _erase(std::string_view key);
	std::pair<size_t, MsgPack::iterator> _erase(size_t pos);

	void _clear();

	template <typename T, std::enable_if_t<std::is_arithmetic<std::remove_reference_t<T>>::value or std::is_same<std::decay_t<T>, MsgPack>::value, int> = 0>
	inline void _append(T&& o);
	template <typename T, std::enable_if_t<std::is_convertible<T, MsgPack>::value and not std::is_arithmetic<std::remove_reference_t<T>>::value and not std::is_same<std::decay_t<T>, MsgPack>::value, int> = 0>
	inline void _append(T&& o);
	inline void _append(std::string_view val);

	template <typename M, typename T, typename = std::enable_if_t<std::is_same<std::decay_t<M>, MsgPack>::value>>
	std::pair<MsgPack*, bool> _put(M&& o, T&& val, bool overwrite);
	template <typename T>
	std::pair<MsgPack*, bool> _put(std::string_view key, T&& val, bool overwrite);
	template <typename T>
	std::pair<MsgPack*, bool> _put(size_t pos, T&& val, bool overwrite);

	template <typename M, typename T, typename = std::enable_if_t<std::is_same<std::decay_t<M>, MsgPack>::value>>
	std::pair<MsgPack*, bool> _emplace(M&& o, T&& val, bool overwrite);
	template <typename T>
	std::pair<MsgPack*, bool> _insert(size_t pos, T&& val, bool overwrite);

	void _fill(bool recursive, bool lock);
	void _fill(bool recursive, bool lock) const;

	// update() makes the changes of `_update_apply()` only after `_update_check()` has made the calls
	// that can throw for a reason other than memory, without changing anything.
	void _update_check(const MsgPack& o);
	void _update_apply(const MsgPack& o);

	template <typename M, typename = std::enable_if_t<std::is_same<std::decay_t<M>, MsgPack>::value>>
	MsgPack::iterator _find(M&& o);
	template <typename M, typename = std::enable_if_t<std::is_same<std::decay_t<M>, MsgPack>::value>>
	MsgPack::const_iterator _find(M&& o) const;

public:
	template <typename T>
	auto external(std::function<T(const msgpack::object&)>) const;

	void lock() const;
	bool locked() const;

	template <typename M, typename = std::enable_if_t<std::is_same<std::decay_t<M>, MsgPack>::value>>
	size_t erase(M&& o);
	size_t erase(std::string_view s);
	size_t erase(size_t pos);
	iterator erase(iterator it);

	void clear();

	template <typename M, typename T, typename = std::enable_if_t<std::is_same<std::decay_t<M>, MsgPack>::value>>
	MsgPack::iterator replace(M&& o, T&& val);
	template <typename T>
	MsgPack::iterator replace(std::string_view s, T&& val);
	template <typename T>
	MsgPack::iterator replace(size_t pos, T&& val);

	template <typename M, typename T, typename = std::enable_if_t<std::is_same<std::decay_t<M>, MsgPack>::value>>
	std::pair<MsgPack::iterator, bool> emplace(M&& o, T&& val);
	template <typename T>
	std::pair<MsgPack::iterator, bool> emplace(std::string_view s, T&& val);
	template <typename T>
	std::pair<MsgPack::iterator, bool> emplace(size_t pos, T&& val);

	template <typename K, typename V>
	std::pair<MsgPack::iterator, bool> insert(const std::pair<K&&, V&&>& val);
	std::pair<MsgPack::iterator, bool> insert(std::string_view s);

	template <typename T>
	void push_back(T&& v);

	template <typename M, std::enable_if_t<std::is_same<std::decay_t<M>, MsgPack>::value, int> = 0>
	void update(M&& o);
	template <typename M, std::enable_if_t<std::is_convertible<M, MsgPack>::value and not std::is_same<std::decay_t<M>, MsgPack>::value, int> = 0>
	void update(M&& o);

	// Same as replace(), but returning a reference:
	template <typename M, typename T, typename = std::enable_if_t<std::is_same<std::decay_t<M>, MsgPack>::value>>
	MsgPack& put(M&& o, T&& val);
	template <typename T>
	MsgPack& put(std::string_view s, T&& val);
	template <typename T>
	MsgPack& put(size_t pos, T&& val);

	// Same as emplace(), but returning a reference:
	template <typename M, typename T, typename = std::enable_if_t<std::is_same<std::decay_t<M>, MsgPack>::value>>
	MsgPack& add(M&& o, T&& val);
	template <typename T>
	MsgPack& add(std::string_view s, T&& val);
	template <typename T>
	MsgPack& add(size_t pos, T&& val);

	// Same as push_back(), but returning a reference:
	template <typename T>
	MsgPack& append(T&& v);

	template <typename M, typename = std::enable_if_t<std::is_same<std::decay_t<M>, MsgPack>::value>>
	MsgPack& get(M&& o);
	template <typename M, typename = std::enable_if_t<std::is_same<std::decay_t<M>, MsgPack>::value>>
	const MsgPack& get(M&& o) const;
	MsgPack& get(std::string_view s);
	const MsgPack& get(std::string_view s) const;
	MsgPack& get(size_t pos);
	const MsgPack& get(size_t pos) const;

	template <typename M, typename = std::enable_if_t<std::is_same<std::decay_t<M>, MsgPack>::value>>
	MsgPack& at(M&& o);
	template <typename M, typename = std::enable_if_t<std::is_same<std::decay_t<M>, MsgPack>::value>>
	const MsgPack& at(M&& o) const;
	MsgPack& at(std::string_view s);
	const MsgPack& at(std::string_view s) const;
	MsgPack& at(size_t pos);
	const MsgPack& at(size_t pos) const;

	template <typename T>
	MsgPack& operator[](T&& o);
	template <typename T>
	const MsgPack& operator[](T&& o) const;

	template <typename T>
	MsgPack& path(const std::vector<T>& path);
	template <typename T>
	const MsgPack& path(const std::vector<T>& path) const;

	MsgPack select(std::string_view selector) const;

	template <typename M, typename = std::enable_if_t<std::is_same<std::decay_t<M>, MsgPack>::value>>
	iterator find(M&& o);
	template <typename M, typename = std::enable_if_t<std::is_same<std::decay_t<M>, MsgPack>::value>>
	const_iterator find(M&& o) const;
	iterator find(std::string_view s);
	const_iterator find(std::string_view s) const;
	iterator find(size_t pos);
	const_iterator find(size_t pos) const;

	template <typename T>
	size_t count(T&& v) const;

	std::size_t hash() const;

	explicit operator bool() const;
	explicit operator unsigned char() const;
	explicit operator unsigned short() const;
	explicit operator unsigned int() const;
	explicit operator unsigned long() const;
	explicit operator unsigned long long() const;
	explicit operator char() const;
	explicit operator short() const;
	explicit operator int() const;
	explicit operator long() const;
	explicit operator long long() const;
	explicit operator float() const;
	explicit operator double() const;
	explicit operator std::string() const;

	void reserve(size_t n);

	size_t capacity() const noexcept;

	size_t size() const noexcept;

	bool empty() const noexcept;

	uint64_t u64() const;
	int64_t i64() const;
	double f64() const;
	std::string_view str_view() const;
	std::string str() const;
	bool boolean() const;

	uint64_t as_u64() const;
	int64_t as_i64() const;
	double as_f64() const;
	std::string as_str() const;
	bool as_boolean() const;

#ifndef WITHOUT_RAPIDJSON
	rapidjson::Document as_document() const;
#endif

	bool is_undefined() const noexcept;
	bool is_null() const noexcept;
	bool is_boolean() const noexcept;
	bool is_number() const noexcept;
	bool is_integer() const noexcept;
	bool is_float() const noexcept;
	bool is_map() const noexcept;
	bool is_array() const noexcept;
	bool is_string() const noexcept;

	MsgPack::Type get_type() const noexcept;

	bool operator==(const MsgPack& other) const;
	bool operator!=(const MsgPack& other) const;

	MsgPack& operator++();
	MsgPack operator++(int);

	MsgPack& operator--();
	MsgPack operator--(int);

	template <typename T>
	MsgPack operator+(T&& o) const;

	template <typename T, std::enable_if_t<std::is_arithmetic<std::remove_reference_t<T>>::value or std::is_same<std::decay_t<T>, MsgPack>::value, int> = 0>
	MsgPack& operator+=(T&& o);
	template <typename T, std::enable_if_t<std::is_convertible<T, MsgPack>::value and not std::is_arithmetic<std::remove_reference_t<T>>::value and not std::is_same<std::decay_t<T>, MsgPack>::value, int> = 0>
	MsgPack& operator+=(T&& o);

	MsgPack& operator+=(std::string_view o);


	template <typename T>
	MsgPack operator-(T&& o) const;

	template <typename T, std::enable_if_t<std::is_arithmetic<std::remove_reference_t<T>>::value or std::is_same<std::decay_t<T>, MsgPack>::value, int> = 0>
	MsgPack& operator-=(T&& o);
	template <typename T, std::enable_if_t<std::is_convertible<T, MsgPack>::value and not std::is_arithmetic<std::remove_reference_t<T>>::value and not std::is_same<std::decay_t<T>, MsgPack>::value, int> = 0>
	MsgPack& operator-=(T&& o);


	template <typename T>
	MsgPack operator*(T&& o) const;

	template <typename T, std::enable_if_t<std::is_arithmetic<std::remove_reference_t<T>>::value or std::is_same<std::decay_t<T>, MsgPack>::value, int> = 0>
	MsgPack& operator*=(T&& o);
	template <typename T, std::enable_if_t<std::is_convertible<T, MsgPack>::value and not std::is_arithmetic<std::remove_reference_t<T>>::value and not std::is_same<std::decay_t<T>, MsgPack>::value, int> = 0>
	MsgPack& operator*=(T&& o);


	template <typename T>
	MsgPack operator/(T&& o) const;

	template <typename T, std::enable_if_t<std::is_arithmetic<std::remove_reference_t<T>>::value or std::is_same<std::decay_t<T>, MsgPack>::value, int> = 0>
	MsgPack& operator/=(T&& o);
	template <typename T, std::enable_if_t<std::is_convertible<T, MsgPack>::value and not std::is_arithmetic<std::remove_reference_t<T>>::value and not std::is_same<std::decay_t<T>, MsgPack>::value, int> = 0>
	MsgPack& operator/=(T&& o);


	std::ostream& operator<<(std::ostream& s) const;

	std::string to_string(int indent=-1) const;

	template <typename B=msgpack::sbuffer>
	std::string serialize() const;
	// Reads one object. Without a zone the value owns one; into a caller's zone the value is a view over it
	// (see the zone constructor).
	static MsgPack unserialize(const char* data, std::size_t len, std::size_t& off);
	static MsgPack unserialize(const char* data, std::size_t len);
	static MsgPack unserialize(std::string_view s, std::size_t& off);
	static MsgPack unserialize(std::string_view s);
	static MsgPack unserialize(const char* data, std::size_t len, std::size_t& off, std::shared_ptr<msgpack::zone> zone);
	static MsgPack unserialize(const char* data, std::size_t len, std::shared_ptr<msgpack::zone> zone);
	static MsgPack unserialize(std::string_view s, std::size_t& off, std::shared_ptr<msgpack::zone> zone);
	static MsgPack unserialize(std::string_view s, std::shared_ptr<msgpack::zone> zone);

	void set_data(const std::shared_ptr<const Data>& new_data) const;
	const std::shared_ptr<const Data> get_data() const;
	void clear_data() const;

	unsigned long long get_flags() const;
	unsigned long long set_flags(unsigned long long flags) const;

	friend msgpack::adaptor::convert<MsgPack>;
	friend msgpack::adaptor::pack<MsgPack>;
	friend msgpack::adaptor::object<MsgPack>;
	friend msgpack::adaptor::object_with_zone<MsgPack>;
};


template <typename T>
class MsgPack::Iterator : public std::iterator<std::input_iterator_tag, MsgPack> {
	friend MsgPack;

	T* _mobj;
	mutable off_t _off;

	Iterator(T* o, off_t off)
		: _mobj(o),
		  _off(off)
	{
		switch (_mobj->_const_body->get_type()) {
			case MsgPack::Type::MAP:
			case MsgPack::Type::ARRAY:
			case MsgPack::Type::UNDEFINED:
				return;
			default:
				THROW(msgpack::type_error, "{} is not iterable", enum_name(_mobj->_const_body->get_type()));
		}
	}

public:
	Iterator(const Iterator& it)
		: _mobj(it._mobj),
		  _off(it._off)	{ }

	Iterator& operator++() {
		++_off;
		return *this;
	}

	const Iterator& operator++() const {
		++_off;
		return *this;
	}

	Iterator operator++(int) {
		Iterator tmp(*this);
		++_off;
		return tmp;
	}

	const Iterator operator++(int) const {
		Iterator tmp(*this);
		++_off;
		return tmp;
	}

	Iterator& operator+=(int off) {
		_off += off;
		return *this;
	}

	const Iterator& operator+=(int off) const {
		_off += off;
		return *this;
	}

	Iterator operator+(int off) {
		Iterator tmp(*this);
		tmp._off += off;
		return tmp;
	}

	const Iterator operator+(int off) const {
		Iterator tmp(*this);
		tmp._off += off;
		return tmp;
	}

	Iterator operator=(const Iterator& other) {
		_mobj = other._mobj;
		_off = other._off;
		return *this;
	}

	T& operator*() {
		if (_mobj->_const_body->get_type() == MsgPack::Type::MAP) {
			return _mobj->at(_off)._body->_key;
		} else {
			return _mobj->at(_off);
		}
	}

	T* operator->() {
		return &operator*();
	}

	T& operator*() const {
		if (_mobj->_const_body->get_type() == MsgPack::Type::MAP) {
			return _mobj->at(_off)._const_body->_key;
		} else {
			return _mobj->at(_off);
		}
	}

	T* operator->() const {
		return &operator*();
	}

	T& value() {
		return _mobj->at(_off);
	}

	T& value() const {
		return _mobj->at(_off);
	}

	bool operator==(const Iterator& other) const {
		return this == &other || (*_mobj == *other._mobj && _off == other._off);
	}

	bool operator!=(const Iterator& other) const {
		return !operator==(other);
	}
};


// A key and its value as a map's index holds them.
struct MsgPack::Pair {
	MsgPack first;
	MsgPack second;
};


// An entry of a map's index: the key's bytes in the tree, and its handles.
struct MsgPack::Entry {
	std::string_view first;
	Pair second;
};


// A map's index (docs/mechanisms/map-blocks.md): the bodies of its keys and values live in blocks, the first
// of at least 8 keys and each one after it twice the size of the one before, and an open-addressing table of
// slot numbers finds them by key. A body never moves. The handles inside a block own nothing; the map's body
// owns the first block, which owns the next, and a handle that leaves a block owns that block.
class MsgPack::Index {
	friend MsgPack;

	std::shared_ptr<Block> _first;

	void _insert(std::uint32_t n, std::size_t hash) noexcept;
	void _remove(std::uint32_t n, std::size_t hash) noexcept;
	void _free(Block* block, std::uint32_t i) noexcept;
	void _reclaim() noexcept;

public:
	class iterator;

	Index() = default;
	~Index() { clear(); }
	Index(const Index&) = delete;
	Index& operator=(const Index&) = delete;

	static std::size_t hash(std::string_view key) noexcept;

	iterator begin() const noexcept;
	iterator end() const noexcept;
	iterator find(std::string_view key) const noexcept;
	iterator find(std::string_view key, std::size_t hash) const noexcept;
	Pair& at(std::string_view key) const;
	std::size_t size() const noexcept;
	bool empty() const noexcept;

	// Room for n more keys without allocating; a first block takes at least max(8, n, hint) keys. The block
	// is the only allocation: when it fails nothing changed.
	void reserve(std::size_t n, std::size_t hint);
	// A key and its value in a slot that reserve() made room for. `parent` is the map's owning handle.
	iterator emplace(std::string_view key, std::size_t hash, const std::shared_ptr<msgpack::zone>& zone,
		const std::shared_ptr<Body>& parent, std::size_t pos, msgpack::object_kv* kv) noexcept;
	void erase(iterator it) noexcept;
	void rekey(iterator it, std::string_view key) noexcept;
	// Drops the index. Slots a handle still reaches stay with their blocks, their parent links cut.
	void clear() noexcept;
};


class MsgPack::Index::iterator {
	friend Index;

	Block* _block;
	std::uint32_t _i;

	iterator(Block* block, std::uint32_t i) noexcept : _block(block), _i(i) { }
	void _skip() noexcept;

public:
	Entry& operator*() const noexcept;
	Entry* operator->() const noexcept { return &operator*(); }
	// The entry's bodies, in their slot whatever its handles hold.
	Body& key() const noexcept;
	Body& value() const noexcept;
	iterator& operator++() noexcept;
	bool operator==(const iterator& other) const noexcept { return _block == other._block && _i == other._i; }
	bool operator!=(const iterator& other) const noexcept { return !operator==(other); }
};


struct MsgPack::Body {
	Index map;
	std::vector<MsgPack> array;

	mutable atomic_shared_ptr<const Data> _data;
	mutable std::atomic<unsigned long long> _flags;

	std::atomic_bool _lock;
	bool _initialized;
	bool _const;
	bool _is_key;
	bool _view;

	// Every body is a node of a tree in a zone it shares (docs/mechanisms/zone-decode.md). A view's tree is
	// read-only: its first write copies the tree into a zone of its own (O6).
	std::shared_ptr<msgpack::zone> _zone;
	msgpack::object _root;   // a root's header, never in the zone (O2); unused by a child
	std::weak_ptr<Body> _parent;
	size_t _pos;
	MsgPack _key;
	msgpack::object* _obj;
	size_t _capacity;
	Block* _home;   // the block this body lives in; null for a body of its own
	// An array's elements link to it when the array lives in a block: it expires with the body.
	std::shared_ptr<Body> _anchor;

	// A view's entries in storage of its own: a map whose index met a repeated key folds here, and so its
	// ancestors hold their entries here too, so the value's tree differs from the shared one (O7).
	struct Own {
		std::unique_ptr<msgpack::object_kv[]> kv;
		std::unique_ptr<msgpack::object[]> items;
	};
	std::unique_ptr<Own> _own;

	// A root over `root`'s tree in `zone`: a view, or owned when the zone is the value's alone.
	Body(std::shared_ptr<msgpack::zone> zone, const msgpack::object& root, bool view)
		: _flags(0),
		  _lock(false),
		  _initialized(false),
		  _const(false),
		  _is_key(false),
		  _view(view),
		  _zone(std::move(zone)),
		  _root(root),
		  _parent(std::shared_ptr<Body>()),
		  _pos(-1),
		  _key(std::shared_ptr<Body>()),
		  _obj(&_root),
		  _capacity(size()),
		  _home(nullptr) { }

	// A node of the parent's tree, of the parent's kind; `home` is its block, if it lives in one.
	Body(const std::shared_ptr<msgpack::zone>& zone,
		 const std::shared_ptr<Body>& parent,
		 bool is_key,
		 size_t pos,
		 const std::shared_ptr<Body>& key,
		 msgpack::object* obj,
		 Block* home = nullptr
		) : _flags(0),
			_lock(false),
			_initialized(false),
			_const(false),
			_is_key(is_key),
			_view(parent && parent->_view),
			_zone(zone),
			_parent(parent),
			_pos(pos),
			_key(key),
			_obj(obj),
			_capacity(size()),
			_home(home) { }

	// A root over a deep copy of `v` in a zone of its own.
	template <typename T>
	Body(T&& v)
		: _flags(0),
		  _lock(false),
		  _initialized(false),
		  _const(false),
		  _is_key(false),
		  _view(false),
		  _zone(std::make_shared<msgpack::zone>()),
		  _root(std::forward<T>(v), *_zone),
		  _parent(std::shared_ptr<Body>()),
		  _pos(-1),
		  _key(std::shared_ptr<Body>()),
		  _obj(&_root),
		  _capacity(size()),
		  _home(nullptr) { }

	// Drops the index of the elements past `from`, or of the children.
	void drop_elements(size_t from) noexcept {
		array.resize(from);
	}

	void drop_children() noexcept {
		map.clear();
		array.clear();
	}

	MsgPack& at(size_t pos) {
		return array.at(pos);
	}

	const MsgPack& at(size_t pos) const {
		return array.at(pos);
	}

	MsgPack& at(std::string_view key) {
		return map.at(key).second;
	}

	const MsgPack& at(std::string_view key) const {
		return map.at(key).second;
	}

	size_t size() const noexcept {
		switch (_obj->type) {
			case msgpack::type::MAP:
				return _obj->via.map.size;
			case msgpack::type::ARRAY:
				return _obj->via.array.size;
			case msgpack::type::STR:
				return _obj->via.str.size;
			default:
				return 0;
		}
	}

	Type get_type() const noexcept {
		return _obj->type == msgpack::type::EXT ? (Type)(_obj->via.ext.type() | MSGPACK_EXT_BEGIN) : (Type)_obj->type;
	}
};


// One allocation (allocate_shared's control block, then this block's slots, their states and a table) holding
// the bodies of `cap` keys, slots numbered from `base` in the map's chain. The first block of a chain keeps the
// chain's state; the newest block's table is the chain's.
struct MsgPack::Block : std::enable_shared_from_this<Block> {
	struct Slot {
		Body key;
		Body value;
		Entry entry;
		std::size_t hash;

		Slot(std::string_view k, std::size_t h, const std::shared_ptr<msgpack::zone>& zone,
			const std::shared_ptr<Body>& parent, std::size_t pos, msgpack::object_kv* kv, Block* home) noexcept
			: key(zone, parent, true, 0, std::shared_ptr<Body>(), &kv->key, home),
			  value(zone, parent, false, pos, std::shared_ptr<Body>(std::shared_ptr<Body>(), &key), &kv->val, home),
			  entry{k, Pair{MsgPack(std::shared_ptr<Body>(std::shared_ptr<Body>(), &key)), MsgPack(std::shared_ptr<Body>(std::shared_ptr<Body>(), &value))}},
			  hash(h) { }

		// The handles to this slot's bodies out of their own places (Away control blocks), and KEPT_BIT once
		// erased. The release that takes a KEPT slot to 0 hands it to the owner (`reclaim`).
		std::atomic<std::uint32_t> away{0};
		std::uint32_t reclaim_next = 0;

		// Releases what this slot's places hold besides its own bodies' aliases: handles stored here.
		void release_stored() noexcept {
			for (auto [place, own] : {std::pair<MsgPack*, Body*>{&entry.second.first, &key}, {&entry.second.second, &value}, {&value._key, &key}}) {
				if (place->_body.get() != own) {
					place->_body.reset();
				}
			}
		}

		// Erased while held: the bodies keep their objects in headers of their own, since the map's entries move
		// over the erased one, and lose their parent links, as a dropped index's kept slots do.
		void detach() noexcept {
			for (Body* b : {&key, &value}) {
				b->_root = *b->_obj;
				b->_obj = &b->_root;
				b->_parent.reset();
			}
		}
	};

	enum State : unsigned char { FREE, LIVE, KEPT };   // KEPT: erased while a handle reaches it
	static constexpr std::uint32_t KEPT_BIT = std::uint32_t(1) << 31;

	static constexpr std::size_t FIRST_KEYS = 8;

	// Allocates through allocate_shared with room for `extra` bytes after the control block.
	template <typename T>
	struct Allocator {
		using value_type = T;
		std::size_t extra;
		void** storage;

		Allocator(std::size_t e, void** s) noexcept : extra(e), storage(s) { }
		template <typename U>
		Allocator(const Allocator<U>& other) noexcept : extra(other.extra), storage(other.storage) { }

		T* allocate(std::size_t n) {
			constexpr std::size_t align = alignof(std::max_align_t);
			const std::size_t head = (n * sizeof(T) + align - 1) & ~(align - 1);
			auto p = static_cast<unsigned char*>(::operator new(head + extra));
			*storage = p + head;
			return reinterpret_cast<T*>(p);
		}
		void deallocate(T* p, std::size_t) noexcept { ::operator delete(p); }

		template <typename U>
		bool operator==(const Allocator<U>& other) const noexcept { return extra == other.extra; }
		template <typename U>
		bool operator!=(const Allocator<U>& other) const noexcept { return extra != other.extra; }
	};

	unsigned char* const raw;   // the slots
	State* const state;
	std::uint32_t* const own_table;
	const std::size_t own_mask;
	const std::uint32_t base;
	const std::uint32_t cap;
	std::uint32_t used = 0;     // slots handed out, in order
	std::shared_ptr<Block> next;
	Block* const head;          // the chain's first block, the only one a handle holds

	// The chain's, in its first block:
	Block* fill = this;         // the block new slots come from
	Block* tail = this;
	std::uint32_t* table = own_table;
	std::size_t mask = own_mask;
	std::size_t count = 0;      // live keys
	std::size_t free_count = 0;
	std::uint32_t free_head = 0;   // a free slot's number + 1; its storage holds the next one's
	std::atomic<std::uint32_t> reclaim{0};   // KEPT slots released to 0: number + 1, linked by reclaim_next

	static std::size_t table_size(std::size_t keys) noexcept {
		std::size_t n = 16;
		while (n < 2 * keys) {
			n *= 2;
		}
		return n;
	}

	static std::size_t table_offset(std::size_t cap) noexcept {
		return (cap * sizeof(Slot) + cap + alignof(std::uint32_t) - 1) & ~(alignof(std::uint32_t) - 1);
	}

	static std::shared_ptr<Block> make(std::size_t base, std::size_t cap, std::size_t keys, Block* head = nullptr) {
		static_assert(alignof(Slot) <= alignof(std::max_align_t));
		const std::size_t tsize = table_size(keys);
		void* storage = nullptr;
		return std::allocate_shared<Block>(Allocator<Block>(table_offset(cap) + tsize * sizeof(std::uint32_t), &storage),
			&storage, static_cast<std::uint32_t>(base), static_cast<std::uint32_t>(cap), tsize, head);
	}

	Block(void** storage, std::uint32_t b, std::uint32_t c, std::size_t tsize, Block* h) noexcept
		: raw(static_cast<unsigned char*>(*storage)),
		  state(reinterpret_cast<State*>(raw + c * sizeof(Slot))),
		  own_table(reinterpret_cast<std::uint32_t*>(raw + table_offset(c))),
		  own_mask(tsize - 1),
		  base(b),
		  cap(c),
		  head(h ? h : this) {
		std::memset(state, FREE, c);
		std::memset(own_table, 0, tsize * sizeof(std::uint32_t));
	}

	~Block() {
		for (std::uint32_t i = 0; i < used; ++i) {
			if (state[i] != FREE) {
				std::destroy_at(&slot(i));
			}
		}
	}

	Block(const Block&) = delete;
	Block& operator=(const Block&) = delete;

	Slot& slot(std::uint32_t i) noexcept {
		return *std::launder(reinterpret_cast<Slot*>(raw + i * sizeof(Slot)));
	}

	// The slot `b` lives in.
	std::uint32_t slot_of(const Body* b) const noexcept {
		return static_cast<std::uint32_t>((reinterpret_cast<const unsigned char*>(b) - raw) / sizeof(Slot));
	}

	// An Away handle to a body of slot i went (the chain's first block is alive). A dropped index never drains
	// the list, so a release after it only links the slot there.
	void release(std::uint32_t i) noexcept {
		auto& s = slot(i);
		if (s.away.fetch_sub(1, std::memory_order_acq_rel) == (KEPT_BIT | 1)) {
			auto& list = head->reclaim;
			s.reclaim_next = list.load(std::memory_order_relaxed);
			while (!list.compare_exchange_weak(s.reclaim_next, base + i + 1, std::memory_order_release, std::memory_order_relaxed)) { }
		}
	}

	// The block of the chain's slot number n, and its place there.
	std::pair<Block*, std::uint32_t> locate(std::uint32_t n) noexcept {
		Block* b = this;
		while (n >= b->base + b->cap) {
			b = b->next.get();
		}
		return {b, n - b->base};
	}
};


// The control block of a handle to a body in a block, out of its own place: it counts the slot's `away`. Outside
// the chain's tree it holds the chain's first block (`hold`); inside it, it only links to it, so it owns nothing
// it lives in.
struct MsgPack::Away {
	std::shared_ptr<Block> hold;
	std::weak_ptr<Block> link;
	Block* block;
	std::uint32_t i;

	void operator()(Body*) noexcept {
		if (auto head = hold ? std::move(hold) : link.lock()) {
			block->release(i);
		}
	}
};


inline MsgPack::Entry& MsgPack::Index::iterator::operator*() const noexcept {
	return _block->slot(_i).entry;
}


inline MsgPack::Body& MsgPack::Index::iterator::key() const noexcept {
	return _block->slot(_i).key;
}


inline MsgPack::Body& MsgPack::Index::iterator::value() const noexcept {
	return _block->slot(_i).value;
}


inline void MsgPack::Index::iterator::_skip() noexcept {
	while (_block) {
		if (_i < _block->used) {
			if (_block->state[_i] == Block::LIVE) {
				return;
			}
			++_i;
		} else {
			_block = _block->next.get();
			_i = 0;
		}
	}
}


inline MsgPack::Index::iterator& MsgPack::Index::iterator::operator++() noexcept {
	++_i;
	_skip();
	return *this;
}


inline std::size_t MsgPack::Index::hash(std::string_view key) noexcept {
	return std::hash<std::string_view>{}(key);
}


inline MsgPack::Index::iterator MsgPack::Index::begin() const noexcept {
	iterator it(_first.get(), 0);
	it._skip();
	return it;
}


inline MsgPack::Index::iterator MsgPack::Index::end() const noexcept {
	return iterator(nullptr, 0);
}


inline MsgPack::Index::iterator MsgPack::Index::find(std::string_view key) const noexcept {
	return find(key, hash(key));
}


inline MsgPack::Index::iterator MsgPack::Index::find(std::string_view key, std::size_t hash) const noexcept {
	if (!_first) {
		return end();
	}
	auto& chain = *_first;
	for (std::size_t j = hash & chain.mask; chain.table[j]; j = (j + 1) & chain.mask) {
		const auto [block, i] = chain.locate(chain.table[j] - 1);
		const auto& s = block->slot(i);
		if (s.hash == hash && s.entry.first == key) {
			return iterator(block, i);
		}
	}
	return end();
}


inline MsgPack::Pair& MsgPack::Index::at(std::string_view key) const {
	auto it = find(key);
	if (it == end()) {
		throw std::out_of_range("MsgPack::Index::at");
	}
	return it->second;
}


inline std::size_t MsgPack::Index::size() const noexcept {
	return _first ? _first->count : 0;
}


inline bool MsgPack::Index::empty() const noexcept {
	return size() == 0;
}


inline void MsgPack::Index::_insert(std::uint32_t n, std::size_t hash) noexcept {
	auto& chain = *_first;
	std::size_t j = hash & chain.mask;
	while (chain.table[j]) {
		j = (j + 1) & chain.mask;
	}
	chain.table[j] = n + 1;
}


// Backward-shift deletion: the entries after the removed one move back into the gap, so no probe crosses a
// hole and the table needs no tombstones.
inline void MsgPack::Index::_remove(std::uint32_t n, std::size_t hash) noexcept {
	auto& chain = *_first;
	std::size_t i = hash & chain.mask;
	while (chain.table[i] != n + 1) {
		i = (i + 1) & chain.mask;
	}
	for (std::size_t k = (i + 1) & chain.mask; chain.table[k]; k = (k + 1) & chain.mask) {
		const auto [block, at] = chain.locate(chain.table[k] - 1);
		const std::size_t home = block->slot(at).hash & chain.mask;
		if (((k - home) & chain.mask) >= ((k - i) & chain.mask)) {
			chain.table[i] = chain.table[k];
			i = k;
		}
	}
	chain.table[i] = 0;
}


inline void MsgPack::Index::reserve(std::size_t n, std::size_t hint) {
	if (!_first) {
		if (n) {
			const std::size_t cap = std::max({Block::FIRST_KEYS, n, hint});
			if (cap >= UINT32_MAX) {
				throw std::length_error("MsgPack map too large");
			}
			_first = Block::make(0, cap, cap);
		}
		return;
	}
	_reclaim();
	auto& chain = *_first;
	std::size_t room = chain.free_count;
	for (Block* b = chain.fill; b; b = b->next.get()) {
		room += b->cap - b->used;
	}
	if (room >= n) {
		return;
	}
	Block* tail = chain.tail;
	const std::size_t total = std::size_t(tail->base) + tail->cap;
	const std::size_t cap = std::max(2 * std::size_t(tail->cap), n - room);
	if (total + cap >= UINT32_MAX) {
		throw std::length_error("MsgPack map too large");
	}
	auto block = Block::make(total, cap, total + cap, &chain);   // nothing changed before it
	for (auto it = begin(); it != end(); ++it) {
		const auto& s = it._block->slot(it._i);
		std::size_t j = s.hash & block->own_mask;
		while (block->own_table[j]) {
			j = (j + 1) & block->own_mask;
		}
		block->own_table[j] = it._block->base + it._i + 1;
	}
	chain.table = block->own_table;
	chain.mask = block->own_mask;
	tail->next = std::move(block);
	chain.tail = tail->next.get();
}


inline MsgPack::Index::iterator MsgPack::Index::emplace(std::string_view key, std::size_t hash, const std::shared_ptr<msgpack::zone>& zone,
	const std::shared_ptr<Body>& parent, std::size_t pos, msgpack::object_kv* kv) noexcept {
	auto& chain = *_first;
	Block* block;
	std::uint32_t i;
	if (chain.free_head) {
		std::tie(block, i) = chain.locate(chain.free_head - 1);
		std::memcpy(&chain.free_head, block->raw + i * sizeof(Block::Slot), sizeof(chain.free_head));
		--chain.free_count;
	} else {
		while (chain.fill->used == chain.fill->cap) {
			chain.fill = chain.fill->next.get();
		}
		block = chain.fill;
		i = block->used++;
	}
	::new (block->raw + i * sizeof(Block::Slot)) Block::Slot(key, hash, zone, parent, pos, kv, block);
	block->state[i] = Block::LIVE;
	++chain.count;
	_insert(block->base + i, hash);
	return iterator(block, i);
}


// An erase releases what its places hold besides its own bodies; the slot is free if no handle reaches it, else
// KEPT and detached: the release that takes its count to 0 hands it back (`_reclaim`). It runs before the map's
// entries move over the erased one.
inline void MsgPack::Index::erase(iterator it) noexcept {
	auto& chain = *_first;
	Block* block = it._block;
	const std::uint32_t i = it._i;
	auto& s = block->slot(i);
	_remove(block->base + i, s.hash);
	--chain.count;
	s.release_stored();
	if (s.away.fetch_or(Block::KEPT_BIT, std::memory_order_acq_rel) == 0) {
		_free(block, i);
	} else {
		block->state[i] = Block::KEPT;
		s.detach();
	}
}


inline void MsgPack::Index::_free(Block* block, std::uint32_t i) noexcept {
	auto& chain = *_first;
	std::destroy_at(&block->slot(i));
	block->state[i] = Block::FREE;
	std::memcpy(block->raw + i * sizeof(Block::Slot), &chain.free_head, sizeof(chain.free_head));
	chain.free_head = block->base + i + 1;
	++chain.free_count;
}


// The owner frees the KEPT slots whose last handle went, on any thread, since it last looked.
inline void MsgPack::Index::_reclaim() noexcept {
	auto& chain = *_first;
	while (chain.reclaim.load(std::memory_order_relaxed)) {
		for (auto n = chain.reclaim.exchange(0, std::memory_order_acquire); n;) {
			const auto [block, i] = chain.locate(n - 1);
			n = block->slot(i).reclaim_next;
			_free(block, i);
		}
	}
}


inline void MsgPack::Index::rekey(iterator it, std::string_view key) noexcept {
	auto& s = it._block->slot(it._i);
	const std::uint32_t n = it._block->base + it._i;
	_remove(n, s.hash);
	s.entry.first = key;
	s.hash = hash(key);
	_insert(n, s.hash);
}


// A chain that a handle still holds keeps the slots it reaches (`away` above 0, or KEPT) and destroys the rest
// now. The slots it keeps lose their parent links, which would outlive the map they point to.
inline void MsgPack::Index::clear() noexcept {
	if (!_first) {
		return;
	}
	if (_first.use_count() > 1) {
		auto& chain = *_first;
		for (Block* b = &chain; b; b = b->next.get()) {
			for (std::uint32_t i = 0; i < b->used; ++i) {
				auto& s = b->slot(i);
				if (b->state[i] == Block::LIVE && s.away.load(std::memory_order_acquire) == 0) {
					std::destroy_at(&s);
					b->state[i] = Block::FREE;
				} else if (b->state[i] != Block::FREE) {
					s.key._parent.reset();
					s.value._parent.reset();
				}
			}
		}
	}
	_first.reset();
}


inline std::shared_ptr<MsgPack::Body> MsgPack::_link(const std::shared_ptr<Body>& b) noexcept {
	if (b->_home) {
		return std::shared_ptr<Body>(b->_home->head->weak_from_this().lock(), b.get());
	}
	return b;
}


// A move out of a block body's place: a control block of its own, which holds the chain and counts the slot.
inline std::shared_ptr<MsgPack::Body> MsgPack::_leave(std::shared_ptr<Body> b) noexcept {
	if (!b || !b->_home) {
		return b;
	}
	if (auto away = std::get_deleter<Away>(b)) {
		if (!away->hold) {
			away->hold = away->link.lock();
		}
		return b;
	}
	if (b.use_count() != 0) {
		return b;   // it owns the chain already
	}
	Block* home = b->_home;
	const auto i = home->slot_of(b.get());
	auto head = home->head->weak_from_this().lock();
	home->slot(i).away.fetch_add(1, std::memory_order_relaxed);
	try {
		return std::shared_ptr<Body>(b.get(), Away{head, head, home, i});
	} catch (...) {
		// No control block (the failed constructor ran the deleter): an alias that holds the chain, and a
		// count nothing gives back, so the slot stays until its block goes.
		home->slot(i).away.fetch_add(1, std::memory_order_relaxed);
		return std::shared_ptr<Body>(std::move(head), b.get());
	}
}


// A store into this empty place of a block body `b`, by where the place is in the tree its chain owns.
inline std::shared_ptr<MsgPack::Body> MsgPack::_store(std::shared_ptr<Body> b) const {
	if (!b || !b->_home) {
		return b;
	}
	Block* home = b->_home;
	const auto i = home->slot_of(b.get());
	auto& s = home->slot(i);
	if (b.get() == &s.value ? this == &s.entry.second.second : (this == &s.entry.second.first || this == &s.value._key)) {
		return std::shared_ptr<Body>(std::shared_ptr<Body>(), b.get());   // its own place: `b`'s count goes
	}
	switch (_place_in(home->head)) {
		case Place::OUTSIDE:
			return _leave(std::move(b));
		case Place::ARRAY:
			return std::make_shared<Body>(*b->_obj);   // a vector moves its elements: a copy, never a link
		case Place::MAP:
			break;
	}
	if (auto away = std::get_deleter<Away>(b)) {
		if (away->hold.use_count() > 1) {
			away->hold.reset();   // the chain's last owner stays one: a cycle, as main's (R7)
		}
		return b;
	}
	std::weak_ptr<Block> link = home->head->weak_from_this();
	s.away.fetch_add(1, std::memory_order_relaxed);
	return std::shared_ptr<Body>(b.get(), Away{nullptr, std::move(link), home, i});   // a throw gives the count back
}


// Where this place is in the tree the chain `head` owns, through its slots and what their handles hold.
inline MsgPack::Place MsgPack::_place_in(Block* head) const {
	const auto at = reinterpret_cast<const unsigned char*>(this);
	std::vector<Block*> chains{head};
	std::vector<const Body*> bodies;
	auto owned = [&](const MsgPack& h) {
		if (!h._body) {
			return;
		}
		if (auto away = std::get_deleter<Away>(h._body)) {
			if (away->hold) {
				chains.push_back(away->hold.get());
			}
		} else if (h._body.use_count()) {
			if (h._body->_home) {
				chains.push_back(h._body->_home->head);
			} else {
				bodies.push_back(h._body.get());
			}
		}
	};
	for (std::size_t seen = 0;;) {
		if (!bodies.empty()) {
			const Body* body = bodies.back();
			bodies.pop_back();
			const auto* items = reinterpret_cast<const unsigned char*>(body->array.data());
			if (at >= items && at < items + body->array.size() * sizeof(MsgPack)) {
				return Place::ARRAY;
			}
			for (const auto& item : body->array) {
				owned(item);
			}
			if (body->map._first) {
				chains.push_back(body->map._first.get());
			}
			continue;
		}
		if (seen == chains.size()) {
			return Place::OUTSIDE;
		}
		Block* chain = chains[seen++];
		if (std::find(chains.begin(), chains.begin() + (seen - 1), chain) != chains.begin() + (seen - 1)) {
			continue;
		}
		for (Block* b = chain; b; b = b->next.get()) {
			if (at >= b->raw && at < b->raw + b->cap * sizeof(Block::Slot)) {
				return Place::MAP;
			}
			for (std::uint32_t i = 0; i < b->used; ++i) {
				if (b->state[i] != Block::FREE) {
					auto& s = b->slot(i);
					bodies.push_back(&s.key);
					bodies.push_back(&s.value);
					owned(s.entry.second.first);
					owned(s.entry.second.second);
					owned(s.value._key);
				}
			}
		}
	}
}


namespace msgpack {
	MSGPACK_API_VERSION_NAMESPACE(MSGPACK_DEFAULT_API_NS) {
		namespace adaptor {
			////////////////////////////////////////////////////////////////////
			// convert

			template <>
			struct convert<MsgPack> {
				const msgpack::object& operator()(const msgpack::object& o, MsgPack& v) const {
					v = MsgPack(o);
					return o;
				}
			};

			////////////////////////////////////////////////////////////////////
			// pack

			template <>
			struct pack<MsgPack> {
				template <typename Stream>
				msgpack::packer<Stream>& operator()(msgpack::packer<Stream>& o, const MsgPack& v) const {
					return o.pack(*v._const_body->_obj);
				}
			};

			////////////////////////////////////////////////////////////////////
			// object and object_with_zone

			template <>
			struct object<MsgPack> {
				void operator()(msgpack::object& o, const MsgPack& v) const {
					o = msgpack::object(*v._const_body->_obj);
				}
			};

			template <>
			struct object_with_zone<MsgPack> {
				void operator()(msgpack::object::with_zone& o, const MsgPack& v) const {
					msgpack::object obj(*v._const_body->_obj, o.zone);
					o.type = obj.type;
					o.via = obj.via;
				}
			};

			template <>
			struct object<std::nullptr_t> {
				void operator()(msgpack::object& o, std::nullptr_t) const {
					msgpack::object nil;
					o = msgpack::object(nil);
				}
			};

			template <>
			struct object_with_zone<std::nullptr_t> {
				void operator()(msgpack::object::with_zone& o, std::nullptr_t) const {
					msgpack::object nil;
					msgpack::object obj(nil, o.zone);
					o.type = obj.type;
					o.via = obj.via;
				}
			};
		} // namespace adaptor
	} // MSGPACK_API_VERSION_NAMESPACE(MSGPACK_DEFAULT_API_NS)
} // namespace msgpack
