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

// to_string, serialize, stream output and std::hash.
#pragma once

#include "msgpack_class.h"

inline std::string MsgPack::to_string([[maybe_unused]] int indent) const {
#ifdef WITHOUT_RAPIDJSON
	std::ostringstream oss;
	oss << *_const_body->_obj;
	return oss.str();
#else
	rapidjson::StringBuffer buffer;
	if (indent >= 0) {
		rapidjson::PrettyWriter<rapidjson::StringBuffer> writer(buffer);
		writer.SetIndent(' ', indent);
		msgpack_wrapper::accept(*_const_body->_obj, writer);
	} else {
		rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
		msgpack_wrapper::accept(*_const_body->_obj, writer);
	}
	return std::string(buffer.GetString(), buffer.GetSize());
#endif
}


inline std::ostream& MsgPack::operator<<(std::ostream& s) const {
	s << *_const_body->_obj;
	return s;
}


template <typename B>
inline std::string MsgPack::serialize() const {
	B buf;
	msgpack::pack(&buf, *_const_body->_obj);
	return std::string(buf.data(), buf.size());
}


inline MsgPack MsgPack::_unserialize(const char* data, std::size_t len, std::size_t& off, std::shared_ptr<msgpack::zone> zone, bool view) {
	const msgpack::object root = msgpack::unpack(*zone, data, len, off);
	return MsgPack(std::make_shared<Body>(std::move(zone), root, view));
}


inline MsgPack MsgPack::unserialize(const char* data, std::size_t len, std::size_t& off) {
	return _unserialize(data, len, off, std::make_shared<msgpack::zone>(), false);
}


inline MsgPack MsgPack::unserialize(const char* data, std::size_t len) {
	std::size_t off = 0;
	return unserialize(data, len, off);
}


inline MsgPack MsgPack::unserialize(std::string_view s, std::size_t& off) {
	return unserialize(s.data(), s.size(), off);
}


inline MsgPack MsgPack::unserialize(std::string_view s) {
	std::size_t off = 0;
	return unserialize(s.data(), s.size(), off);
}


inline MsgPack MsgPack::unserialize(const char* data, std::size_t len, std::size_t& off, std::shared_ptr<msgpack::zone> zone) {
	return _unserialize(data, len, off, std::move(zone), true);
}


inline MsgPack MsgPack::unserialize(const char* data, std::size_t len, std::shared_ptr<msgpack::zone> zone) {
	std::size_t off = 0;
	return unserialize(data, len, off, std::move(zone));
}


inline MsgPack MsgPack::unserialize(std::string_view s, std::size_t& off, std::shared_ptr<msgpack::zone> zone) {
	return unserialize(s.data(), s.size(), off, std::move(zone));
}


inline MsgPack MsgPack::unserialize(std::string_view s, std::shared_ptr<msgpack::zone> zone) {
	std::size_t off = 0;
	return unserialize(s.data(), s.size(), off, std::move(zone));
}


inline void MsgPack::set_data(const std::shared_ptr<const MsgPack::Data>& new_data) const {
	std::shared_ptr<const MsgPack::Data> old_data;
	while (!_body->_data.compare_exchange_weak(old_data, new_data));
}


inline const std::shared_ptr<const MsgPack::Data> MsgPack::get_data() const {
	return _body->_data.load();
}


inline void MsgPack::clear_data() const {
	set_data(nullptr);
}


inline unsigned long long MsgPack::get_flags() const {
	return _body->_flags.load();
}


inline unsigned long long MsgPack::set_flags(unsigned long long flags) const {
	return _body->_flags.exchange(flags);
}


inline std::ostream& operator<<(std::ostream& s, const MsgPack& o){
	return o.operator<<(s);
}


namespace std {
	template<>
	struct hash<MsgPack> {
		std::size_t operator()(const MsgPack &m) const {
			return m.hash();
		}
	};
}
