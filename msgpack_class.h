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
#include <bit>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>
#include "msgpack_types.h"

class MsgPack {
	struct Body;

	template <typename T>
	class Iterator;

	std::shared_ptr<Body> _body;
	const Body* _const_body;

	MsgPack(const std::shared_ptr<Body>& b);
	MsgPack(std::shared_ptr<Body>&& b);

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


namespace msgpack_detail {

// A map's index memory (docs/mechanisms/map-pool.md): its children's control blocks, hash nodes and
// buckets come from chunks of its own, sized for the map's capacity: the first at its first key, one more
// for each growth of that capacity. The pool lives while its map holds it or any allocation from it is
// live, so the chunks go with the last of them, on whichever thread releases it; frees push onto per-size
// free lists that later allocations pop, so churn reuses.
class Pool {
	struct Chunk {
		Chunk* next;
	};
	struct FreeList {
		std::size_t size;
		void* head;
	};
	static constexpr std::size_t align = alignof(std::max_align_t);
	static constexpr std::size_t lists = 6;
	static constexpr std::size_t header = (sizeof(Chunk) + align - 1) / align * align;

	std::atomic_flag _busy = ATOMIC_FLAG_INIT;   // frees may come from another thread
	long _live;                                  // allocations not freed yet, under the lock
	bool _held;                                  // the map holds it (PoolIndex)
	Chunk* _chunks;                              // chained chunks, newest first; the first is this one's
	char* _bump;
	char* _end;
	std::size_t _keys;                           // the map capacity its chunks are sized for
	std::size_t _next;                           // bytes of the next chunk, for the capacity's growth
	FreeList _free[lists];

	static std::size_t round(std::size_t n) noexcept {
		return (n + align - 1) / align * align;
	}

	void lock() noexcept {
		while (_busy.test_and_set(std::memory_order_acquire)) { }
	}

	void unlock() noexcept {
		_busy.clear(std::memory_order_release);
	}

	Pool(char* first, std::size_t bytes, std::size_t keys) noexcept
		: _live(0), _held(true), _chunks(nullptr), _bump(first), _end(first + bytes), _keys(keys), _next(0), _free{} { }

	// A chunk of `bytes` on the chain, under the lock.
	char* chain(std::size_t bytes) {
		auto c = static_cast<Chunk*>(::operator new(header + bytes));
		c->next = _chunks;
		_chunks = c;
		return reinterpret_cast<char*>(c) + header;
	}

	~Pool() {
		for (auto c = _chunks; c; ) {
			auto next = c->next;
			::operator delete(c);
			c = next;
		}
	}

public:
	// The bytes `entries` children of a container take: `bodies` control blocks of `body` bytes (a key's and
	// a value's) and a node each, and a bucket array of `buckets` pointers with half again for a library that
	// rounds the count up to a prime.
	static std::size_t estimate(std::size_t entries, std::size_t bodies, std::size_t body, std::size_t node, std::size_t buckets) noexcept {
		return entries * (bodies * round(body) + round(node)) + round(buckets * sizeof(void*) * 3 / 2);
	}

	// One allocation: this header and the first chunk, of `bytes` for a map of capacity `keys`.
	static Pool* create(std::size_t keys, std::size_t bytes) {
		bytes = round(bytes);
		const std::size_t self = round(sizeof(Pool));
		auto mem = static_cast<char*>(::operator new(self + bytes));
		return ::new (mem) Pool(mem + self, bytes, keys);
	}

	std::size_t keys() const noexcept {
		return _keys;
	}

	// The map's capacity grew to `keys`: the next chunk, made when the room left runs out, also takes `bytes`
	// for the keys and buckets it adds. Until then the free lists and the room left serve.
	void grow(std::size_t keys, std::size_t bytes) noexcept {
		lock();
		_keys = keys;
		_next += round(bytes);
		unlock();
	}

	void destroy() noexcept {
		this->~Pool();
		::operator delete(static_cast<void*>(this));
	}

	// The map lets go: the pool goes now, or with its last live allocation.
	void release() noexcept {
		lock();
		_held = false;
		const bool dead = _live == 0;
		unlock();
		if (dead) {
			destroy();
		}
	}

	void* allocate(std::size_t n) {
		n = round(n);
		lock();
		for (auto& f : _free) {
			if (f.size == n && f.head) {
				void* p = f.head;
				f.head = *static_cast<void**>(p);
				++_live;
				unlock();
				return p;
			}
		}
		if (static_cast<std::size_t>(_end - _bump) < n) {
			char* p;
			try {
				p = chain(std::max(_next, n));
			} catch (...) {
				unlock();
				throw;
			}
			++_live;
			if (_next < n) {
				// What the estimate did not foresee takes a chunk of its own size, and the room left stays.
				unlock();
				return p;
			}
			_bump = p + n;
			_end = p + _next;
			_next = 0;
			unlock();
			return p;
		}
		void* p = _bump;
		_bump += n;
		++_live;
		unlock();
		return p;
	}

	// Single objects (control blocks, nodes) go on their size's free list. An array (a bucket array outgrown
	// by a rehash) stays in its chunk until the pool goes: buckets only grow, doubling, so that is under the peak.
	void deallocate(void* p, std::size_t n, bool single) noexcept {
		n = round(n);
		lock();
		if (single) {
			for (auto& f : _free) {
				if (f.size == n || f.size == 0) {
					f.size = n;
					*static_cast<void**>(p) = f.head;
					f.head = p;
					break;
				}
			}
		}
		const bool dead = --_live == 0 && !_held;
		unlock();
		if (dead) {
			destroy();
		}
	}
};


// An allocator over a Pool; without one (a container not indexed yet), the global heap.
template <typename T>
struct PoolAllocator {
	using value_type = T;
	using propagate_on_container_copy_assignment = std::true_type;
	using propagate_on_container_move_assignment = std::true_type;
	using propagate_on_container_swap = std::true_type;

	Pool* pool;

	PoolAllocator() noexcept : pool(nullptr) { }

	explicit PoolAllocator(Pool* p) noexcept : pool(p) { }

	template <typename U>
	PoolAllocator(const PoolAllocator<U>& o) noexcept : pool(o.pool) { }

	T* allocate(std::size_t n) {
		if (pool) {
			return static_cast<T*>(pool->allocate(n * sizeof(T)));
		}
		return std::allocator<T>().allocate(n);
	}

	void deallocate(T* p, std::size_t n) noexcept {
		if (pool) {
			pool->deallocate(p, n * sizeof(T), n == 1);
		} else {
			std::allocator<T>().deallocate(p, n);
		}
	}

	template <typename U>
	bool operator==(const PoolAllocator<U>& o) const noexcept {
		return pool == o.pool;
	}

	template <typename U>
	bool operator!=(const PoolAllocator<U>& o) const noexcept {
		return pool != o.pool;
	}
};


// A map's index, holding the pool its allocator names: its nodes and buckets go first, then the hold.
template <typename Table>
struct PoolIndex : Table {
	using Table::Table;
	using Table::operator=;

	PoolIndex() = default;
	PoolIndex(const PoolIndex&) = delete;
	PoolIndex& operator=(const PoolIndex&) = delete;

	~PoolIndex() {
		if (auto pool = this->get_allocator().pool) {
			{
				Table gone(std::move(static_cast<Table&>(*this)));   // leaves this one empty, owning nothing
			}
			pool->release();
		}
	}
};

// The C++ types whose msgpack object keeps no storage, so a value of one needs no zone (docs/mechanisms/map-pool.md).
template <typename T, typename... U>
inline constexpr bool one_of = (std::is_same_v<T, U> || ...);

template <typename T>
inline constexpr bool inline_type = one_of<T, std::nullptr_t, bool, float, double, char, signed char, unsigned char,
	short, unsigned short, int, unsigned, long, unsigned long, long long, unsigned long long>;

}  // namespace msgpack_detail


struct MsgPack::Body {
	using Entry = std::pair<const std::string_view, std::pair<MsgPack, MsgPack>>;
	using Table = std::unordered_map<std::string_view, std::pair<MsgPack, MsgPack>, std::hash<std::string_view>,
		std::equal_to<std::string_view>, msgpack_detail::PoolAllocator<Entry>>;
	using Map = msgpack_detail::PoolIndex<Table>;

	Map map;
	std::vector<MsgPack> array;

	mutable atomic_shared_ptr<const Data> _data;
	mutable std::atomic<unsigned long long> _flags;

	std::atomic_bool _lock;
	bool _initialized;
	bool _const;
	bool _is_key;
	bool _view;

	// Every body is a node of a tree in a zone it shares (docs/mechanisms/zone-decode.md). A view's tree is
	// read-only: its first write copies the tree into a zone of its own (O6). A root born a scalar has none
	// until a write needs storage (zone(), make_object()); a node's is never empty: its parent has storage.
	std::shared_ptr<msgpack::zone> _zone;
	msgpack::object _root;   // a root's header, never in the zone (O2); unused by a child
	std::weak_ptr<Body> _parent;
	size_t _pos;
	MsgPack _key;
	msgpack::object* _obj;
	size_t _capacity;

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
		  _capacity(size()) { }

	// A node of the parent's tree, of the parent's kind.
	Body(const std::shared_ptr<msgpack::zone>& zone,
		 const std::shared_ptr<Body>& parent,
		 bool is_key,
		 size_t pos,
		 const std::shared_ptr<Body>& key,
		 msgpack::object* obj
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
			_capacity(size()) { }

	// A root over a deep copy of `v` in a zone of its own, or over `v` alone when it needs no storage.
	template <typename T>
	Body(T&& v)
		: _flags(0),
		  _lock(false),
		  _initialized(false),
		  _const(false),
		  _is_key(false),
		  _view(false),
		  _zone(),
		  _root(make_object(std::forward<T>(v))),
		  _parent(std::shared_ptr<Body>()),
		  _pos(-1),
		  _key(std::shared_ptr<Body>()),
		  _obj(&_root),
		  _capacity(size()) { }

	// Whether `o` keeps no storage: nil, a boolean, a number, or undefined, whose bytes are the static
	// marker's (_undefined()); checked by value, since each translation unit has its own `::undefined`.
	static bool is_inline(const msgpack::object& o) noexcept {
		switch (o.type) {
			case msgpack::type::NIL:
			case msgpack::type::BOOLEAN:
			case msgpack::type::POSITIVE_INTEGER:
			case msgpack::type::NEGATIVE_INTEGER:
			case msgpack::type::FLOAT:
				return true;
			case msgpack::type::EXT:
				return o.via.ext.size == 1 && o.via.ext.ptr[0] == 0 && o.via.ext.ptr[1] == 0;
			default:
				return false;
		}
	}

	// An inline `o` as it is; undefined re-pointed at the static marker, so nothing points into a zone.
	static msgpack::object inline_object(const msgpack::object& o) noexcept {
		return o.type == msgpack::type::EXT ? _undefined() : o;
	}

	// The tree's zone, made at the first write that needs storage.
	msgpack::zone& zone() {
		if (!_zone) {
			_zone = std::make_shared<msgpack::zone>();
		}
		return *_zone;
	}

	// `v` as an object of this tree: a scalar as it is, anything else copied into the zone.
	template <typename T>
	msgpack::object make_object(T&& v) {
		using D = std::decay_t<T>;
		if constexpr (msgpack_detail::inline_type<D>) {
			return msgpack::object(v);
		} else {
			if constexpr (std::is_same_v<D, msgpack::object>) {
				if (is_inline(v)) {
					return inline_object(v);
				}
			} else if constexpr (std::is_same_v<D, MsgPack>) {
				if (is_inline(*v._const_body->_obj)) {
					return inline_object(*v._const_body->_obj);
				}
			}
			return msgpack::object(std::forward<T>(v), zone());
		}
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
