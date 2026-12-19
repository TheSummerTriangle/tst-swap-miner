// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tst/stratum.hpp"
#include "yyjson.h"
#include <charconv>
#include <cstddef>
#include <set>

namespace tst::stratum::json {
inline std::string_view text(yyjson_val* value) {
    if (yyjson_is_str(value)) return {yyjson_get_str(value), yyjson_get_len(value)};
    if (yyjson_is_raw(value)) return {yyjson_get_raw(value), yyjson_get_len(value)};
    throw ProtocolError("expected string or exact integer");
}
inline std::string string(yyjson_val* value, std::size_t limit = 128) {
    if (!yyjson_is_str(value)) throw ProtocolError("expected string");
    const auto s = text(value);
    if (s.size() > limit || s.find('\0') != std::string_view::npos) throw ProtocolError("string exceeds field bound or contains NUL");
    return std::string(s);
}
inline std::string decimal(yyjson_val* value) {
    const auto s = text(value);
    if (s.empty() || s.size() > 39 || s.find_first_not_of("0123456789") != s.npos)
        throw ProtocolError("expected exact unsigned decimal integer");
    return std::string(s);
}
inline std::uint64_t u64(yyjson_val* value) {
    const auto s = decimal(value);
    std::uint64_t result{};
    const auto [end, ec] = std::from_chars(s.data(), s.data()+s.size(), result);
    if (ec != std::errc{} || end != s.data()+s.size()) throw ProtocolError("integer exceeds uint64");
    return result;
}
inline WireId wire_id(yyjson_val* value) {
    if (yyjson_is_str(value)) {
        auto s = string(value);
        if (s.empty()) throw ProtocolError("empty job id");
        return {std::move(s), false};
    }
    auto s = decimal(value);
    if (s.size() > 20) throw ProtocolError("numeric job id exceeds uint64");
    (void)u64(value);
    return {std::move(s), true};
}
inline std::string quote(std::string_view s) {
    std::string out = "\"";
    constexpr char digits[] = "0123456789abcdef";
    for (unsigned char c : s) {
        if (c == '\"' || c == '\\') { out += '\\'; out += static_cast<char>(c); }
        else if (c < 32) { out += "\\u00"; out += digits[c >> 4]; out += digits[c & 15]; }
        else out += static_cast<char>(c);
    }
    return out + '\"';
}
inline std::string encode(const WireId& id) { return id.numeric ? id.text : quote(id.text); }
inline yyjson_val* get(yyjson_val* object, const char* name) { return yyjson_obj_get(object, name); }
inline void validate(yyjson_val* value, unsigned depth, unsigned& count) {
    if (depth > 16 || ++count > 1024) throw ProtocolError("JSON depth/token bound exceeded");
    if (yyjson_is_obj(value)) {
        std::set<std::string_view> keys;
        yyjson_obj_iter iterator = yyjson_obj_iter_with(value);
        while (auto* key = yyjson_obj_iter_next(&iterator)) {
            if (!keys.emplace(text(key)).second) throw ProtocolError("duplicate JSON key");
            if (keys.size() > 64) throw ProtocolError("too many object fields");
            validate(yyjson_obj_iter_get_val(key), depth+1, count);
        }
    } else if (yyjson_is_arr(value)) {
        std::size_t i, n; yyjson_val* item;
        yyjson_arr_foreach(value, i, n, item) { validate(item, depth+1, count); }
    }
}
struct Document {
    static constexpr std::size_t arena_bytes = 256*1024;
    std::unique_ptr<std::max_align_t[]> arena{new std::max_align_t[arena_bytes/sizeof(std::max_align_t)]};
    yyjson_doc* document = nullptr;
    explicit Document(std::string_view frame) {
        if (frame.empty() || frame.size() > max_frame_bytes) throw ProtocolError("frame bound exceeded");
        yyjson_alc allocator{};
        if (!yyjson_alc_pool_init(&allocator, arena.get(), arena_bytes)) throw ProtocolError("JSON allocator failed");
        document = yyjson_read_opts(const_cast<char*>(frame.data()), frame.size(), YYJSON_READ_NUMBER_AS_RAW, &allocator, nullptr);
        if (!document) throw ProtocolError("malformed JSON or parser memory limit");
        try {
            unsigned count = 0; validate(root(), 0, count);
            if (!yyjson_is_obj(root())) throw ProtocolError("RPC frame must be an object");
        } catch (...) { yyjson_doc_free(document); throw; }
    }
    ~Document() { if (document) yyjson_doc_free(document); }
    yyjson_val* root() const { return yyjson_doc_get_root(document); }
};
} // namespace
