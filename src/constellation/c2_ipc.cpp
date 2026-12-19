// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/constellation_c2.hpp"
#include "yyjson.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <system_error>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <process.h>
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace tst::constellation::c2 {
namespace {

constexpr std::string_view kStateMagic = "TST-CONSTELLATION-C2-STATE";
constexpr int kStateVersion = 2;

std::string_view kind_name(IpcKind kind) {
    switch (kind) {
    case IpcKind::hello: return "hello";
    case IpcKind::assign: return "assign";
    case IpcKind::heartbeat: return "heartbeat";
    case IpcKind::liveness: return "liveness";
    case IpcKind::candidate: return "candidate";
    case IpcKind::exhausted: return "exhausted";
    case IpcKind::pause: return "pause";
    case IpcKind::resume: return "resume";
    case IpcKind::stop: return "stop";
    case IpcKind::fault: return "fault";
    }
    return "unknown";
}

bool parse_kind(std::string_view text, IpcKind& out) {
    if (text == "hello") { out = IpcKind::hello; return true; }
    if (text == "assign") { out = IpcKind::assign; return true; }
    if (text == "heartbeat") { out = IpcKind::heartbeat; return true; }
    if (text == "liveness") { out = IpcKind::liveness; return true; }
    if (text == "candidate") { out = IpcKind::candidate; return true; }
    if (text == "exhausted") { out = IpcKind::exhausted; return true; }
    if (text == "pause") { out = IpcKind::pause; return true; }
    if (text == "resume") { out = IpcKind::resume; return true; }
    if (text == "stop") { out = IpcKind::stop; return true; }
    if (text == "fault") { out = IpcKind::fault; return true; }
    return false;
}

void add_str(yyjson_mut_doc* doc, yyjson_mut_val* obj, const char* key, std::string_view val) {
    if (!val.empty()) yyjson_mut_obj_add_strncpy(doc, obj, key, val.data(), val.size());
}

std::string get_str(yyjson_val* obj, const char* key) {
    auto* v = yyjson_obj_get(obj, key);
    if (!yyjson_is_str(v)) return {};
    return std::string(yyjson_get_str(v), yyjson_get_len(v));
}

std::uint64_t get_u64(yyjson_val* obj, const char* key, std::uint64_t def = 0) {
    auto* v = yyjson_obj_get(obj, key);
    return yyjson_is_uint(v) ? yyjson_get_uint(v) : def;
}

std::int64_t get_i64(yyjson_val* obj, const char* key, std::int64_t def = 0) {
    auto* v = yyjson_obj_get(obj, key);
    if (yyjson_is_sint(v)) return yyjson_get_sint(v);
    if (yyjson_is_uint(v)) return static_cast<std::int64_t>(yyjson_get_uint(v));
    return def;
}

bool get_bool(yyjson_val* obj, const char* key, bool def = false) {
    auto* v = yyjson_obj_get(obj, key);
    return yyjson_is_bool(v) ? yyjson_get_bool(v) : def;
}

bool get_u32_checked(yyjson_val* obj, const char* key, std::uint32_t& out,
                     std::uint32_t max_val = std::numeric_limits<std::uint32_t>::max()) {
    auto* v = yyjson_obj_get(obj, key);
    if (!v) {
        out = 0;
        return true;
    }
    if (!yyjson_is_uint(v)) return false;
    const auto val = yyjson_get_uint(v);
    if (val > max_val) return false;
    out = static_cast<std::uint32_t>(val);
    return true;
}

std::string serialize_payload(const PersistedState& state) {
    std::ostringstream out;
    out << "epoch_state " << std::quoted(state.pre_pow_hex) << ' '
        << state.difficulty_words[0] << ' ' << state.difficulty_words[1] << ' '
        << state.difficulty_words[2] << ' ' << state.difficulty_words[3] << '\n';
    out << "procs " << state.processes.size() << '\n';
    for (const auto& p : state.processes) {
        out << "proc " << std::quoted(p.device_id) << ' ' << p.pid << ' ' << p.start_time_ticks << ' '
            << p.attempt << ' ' << std::quoted(p.worker_token) << ' ' << std::quoted(p.executable) << '\n';
    }
    out << "proofs " << state.canonical_proofs.size() << '\n';
    for (const auto& cp : state.canonical_proofs) {
        out << "proof " << std::quoted(cp.header_hash) << ' ' << cp.nonce << ' ' << std::quoted(cp.digest_hex) << '\n';
    }
    out << "c1_begin\n" << state.c1_snapshot << "c1_end\n";
    return out.str();
}

} // namespace

std::uint64_t compute_proof_hash(std::span<const std::uint32_t> edges) {
    const auto encoded = c29s::encode_proof(edges);
    const auto digest = c29s::blake2b256(encoded);
    std::uint64_t hash = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        hash |= static_cast<std::uint64_t>(digest[i]) << (i * 8);
    }
    return hash;
}

c29s::Hash compute_canonical_proof_digest(std::uint64_t nonce, std::span<const std::uint32_t> edges) {
    const auto encoded = c29s::encode_proof(edges);
    std::vector<std::uint8_t> buf;
    buf.reserve(8 + encoded.size());
    for (std::size_t i = 0; i < 8; ++i) {
        buf.push_back(static_cast<std::uint8_t>((nonce >> (i * 8)) & 0xffU));
    }
    buf.insert(buf.end(), encoded.begin(), encoded.end());
    return c29s::blake2b256(buf);
}

std::uint64_t compute_canonical_proof_id(std::uint64_t nonce, std::span<const std::uint32_t> edges) {
    const auto digest = compute_canonical_proof_digest(nonce, edges);
    std::uint64_t hash = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        hash |= static_cast<std::uint64_t>(digest[i]) << (i * 8);
    }
    return hash;
}

std::string encode_ipc(const IpcMessage& msg) {
    std::unique_ptr<yyjson_mut_doc, decltype(&yyjson_mut_doc_free)> doc(
        yyjson_mut_doc_new(nullptr), yyjson_mut_doc_free);
    auto* root = yyjson_mut_obj(doc.get());
    yyjson_mut_doc_set_root(doc.get(), root);

    yyjson_mut_obj_add_int(doc.get(), root, "schema_version", msg.schema_version);
    const auto type = kind_name(msg.kind);
    yyjson_mut_obj_add_strncpy(doc.get(), root, "type", type.data(), type.size());

    add_str(doc.get(), root, "device_id", msg.device_id);
    add_str(doc.get(), root, "uuid", msg.uuid);
    add_str(doc.get(), root, "worker_token", msg.worker_token);
    if (msg.pid != 0) yyjson_mut_obj_add_sint(doc.get(), root, "pid", msg.pid);

    add_str(doc.get(), root, "header_hash", msg.header_hash);
    add_str(doc.get(), root, "pre_pow_hex", msg.pre_pow_hex);
    if (msg.epoch != 0) yyjson_mut_obj_add_uint(doc.get(), root, "epoch", msg.epoch);
    if (msg.job_generation != 0) yyjson_mut_obj_add_uint(doc.get(), root, "job_generation", msg.job_generation);
    if (msg.attempt != 0 || msg.kind == IpcKind::hello || msg.kind == IpcKind::assign ||
        msg.kind == IpcKind::heartbeat || msg.kind == IpcKind::candidate || msg.kind == IpcKind::exhausted) {
        yyjson_mut_obj_add_uint(doc.get(), root, "attempt", msg.attempt);
    }

    if (msg.kind == IpcKind::assign) {
        yyjson_mut_obj_add_uint(doc.get(), root, "first", msg.first);
        yyjson_mut_obj_add_uint(doc.get(), root, "stride", msg.stride);
        yyjson_mut_obj_add_uint(doc.get(), root, "limit", msg.limit);
        yyjson_mut_obj_add_uint(doc.get(), root, "next_nonce", msg.next_nonce);
    }
    if (msg.kind == IpcKind::heartbeat) {
        yyjson_mut_obj_add_uint(doc.get(), root, "next_nonce", msg.next_nonce);
        yyjson_mut_obj_add_uint(doc.get(), root, "graphs_completed", msg.graphs_completed);
        if (msg.discarded_graphs != 0)
            yyjson_mut_obj_add_uint(doc.get(), root, "discarded_graphs", msg.discarded_graphs);
        yyjson_mut_obj_add_uint(doc.get(), root, "board_joules", msg.board_joules);
        yyjson_mut_obj_add_bool(doc.get(), root, "energy_valid", msg.energy_valid);
    }
    if (msg.kind == IpcKind::candidate) {
        yyjson_mut_obj_add_uint(doc.get(), root, "nonce", msg.nonce);
        yyjson_mut_obj_add_uint(doc.get(), root, "proof_hash", msg.proof_hash);
        if (!msg.edges.empty()) {
            auto* arr = yyjson_mut_arr(doc.get());
            for (const auto e : msg.edges) yyjson_mut_arr_add_uint(doc.get(), arr, e);
            yyjson_mut_obj_add_val(doc.get(), root, "edges", arr);
        }
    }
    add_str(doc.get(), root, "code", msg.code);
    add_str(doc.get(), root, "message", msg.message);

    const std::unique_ptr<char, decltype(&std::free)> raw(
        yyjson_mut_write(doc.get(), 0, nullptr), std::free);
    if (!raw) return {};
    return std::string(raw.get());
}

bool decode_ipc(std::string_view line, IpcMessage& out, std::string& error) {
    if (line.empty() || line.size() > kMaxIpcFrameBytes) {
        error = "IPC frame empty or exceeds size limit";
        return false;
    }
    std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(
        yyjson_read(line.data(), line.size(), 0), yyjson_doc_free);
    if (!doc) {
        error = "invalid JSON in IPC frame";
        return false;
    }
    auto* root = yyjson_doc_get_root(doc.get());
    if (!yyjson_is_obj(root)) {
        error = "IPC frame root must be an object";
        return false;
    }
    auto* ver = yyjson_obj_get(root, "schema_version");
    if (!yyjson_is_int(ver) || yyjson_get_int(ver) != kIpcSchemaVersion) {
        error = "unsupported IPC schema_version";
        return false;
    }
    const auto type = get_str(root, "type");
    if (!parse_kind(type, out.kind)) {
        error = "unknown IPC message type";
        return false;
    }
    out.schema_version = kIpcSchemaVersion;
    out.device_id = get_str(root, "device_id");
    out.uuid = get_str(root, "uuid");
    out.worker_token = get_str(root, "worker_token");
    out.pid = get_i64(root, "pid");
    out.header_hash = get_str(root, "header_hash");
    out.pre_pow_hex = get_str(root, "pre_pow_hex");
    out.epoch = get_u64(root, "epoch");
    out.job_generation = get_u64(root, "job_generation");
    if (!get_u32_checked(root, "attempt", out.attempt)) {
        error = "attempt out of uint32 range";
        return false;
    }
    out.first = get_u64(root, "first");
    out.stride = get_u64(root, "stride");
    out.limit = get_u64(root, "limit");
    out.next_nonce = get_u64(root, "next_nonce");
    out.nonce = get_u64(root, "nonce");
    out.graphs_completed = get_u64(root, "graphs_completed");
    out.discarded_graphs = get_u64(root, "discarded_graphs");
    out.board_joules = get_u64(root, "board_joules");
    out.energy_valid = get_bool(root, "energy_valid");
    out.proof_hash = get_u64(root, "proof_hash");
    out.code = get_str(root, "code");
    out.message = get_str(root, "message");

    out.edges.clear();
    if (auto* edges = yyjson_obj_get(root, "edges"); edges != nullptr) {
        if (!yyjson_is_arr(edges)) {
            error = "edges must be an array";
            return false;
        }
        const auto len = yyjson_arr_size(edges);
        if (len != 32) {
            error = "edges array must contain exactly 32 edges";
            return false;
        }
        out.edges.reserve(len);
        yyjson_val* item = nullptr;
        size_t idx = 0, max = 0;
        yyjson_arr_foreach(edges, idx, max, item) {
            if (!yyjson_is_uint(item)) {
                error = "edge entry must be unsigned integer";
                return false;
            }
            const auto edge_val = yyjson_get_uint(item);
            if (edge_val > c29s::edge_mask) {
                error = "edge entry exceeds 29-bit edge range";
                return false;
            }
            out.edges.push_back(static_cast<std::uint32_t>(edge_val));
        }
    }

    switch (out.kind) {
    case IpcKind::hello:
        if (out.device_id.empty() || out.worker_token.empty()) {
            error = "hello requires device_id and worker_token";
            return false;
        }
        break;
    case IpcKind::candidate:
        if (out.header_hash.empty() || out.epoch == 0) {
            error = "candidate requires header_hash and positive epoch";
            return false;
        }
        break;
    case IpcKind::heartbeat:
        if (out.epoch == 0) {
            error = "heartbeat requires positive epoch";
            return false;
        }
        break;
    case IpcKind::liveness:
        if (out.device_id.empty() || out.worker_token.empty()) {
            error = "liveness requires device_id and worker_token";
            return false;
        }
        break;
    case IpcKind::assign:
        if (out.header_hash.empty() || out.epoch == 0 || out.first == 0 || out.stride == 0 || out.limit == 0) {
            error = "assign requires header_hash, positive epoch, and valid nonce class";
            return false;
        }
        break;
    default:
        break;
    }
    return true;
}

bool save_state_atomic(const std::filesystem::path& path, const PersistedState& state, std::string& error) {
    if (path.empty()) {
        error = "state path is empty";
        return false;
    }
    const auto payload = serialize_payload(state);
    const auto digest = c29s::blake2b256(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size()));
    const auto digest_hex = c29s::hex(digest);

    std::error_code ec;
    const std::filesystem::path parent =
        path.has_parent_path() ? path.parent_path() : std::filesystem::path(".");
    if (path.has_parent_path()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            error = "cannot create state directory: " + ec.message();
            return false;
        }
    }
    std::ostringstream full;
    full << kStateMagic << ' ' << kStateVersion << ' ' << digest_hex << '\n' << payload;
    const auto bytes = full.str();

#ifdef _WIN32
    static std::atomic<std::uint64_t> temp_counter{1};
    const auto pid_str = std::to_wstring(_getpid());
    const auto seq_str = std::to_wstring(
        temp_counter.fetch_add(1, std::memory_order_relaxed));
    const std::wstring tmp = path.wstring() + L".tmp." + pid_str + L"." + seq_str;
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        error = "cannot open temp state file: " +
            std::system_category().message(static_cast<int>(GetLastError()));
        return false;
    }
    std::size_t off = 0;
    bool write_ok = true;
    while (off < bytes.size()) {
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>(
            std::min<std::size_t>(bytes.size() - off, 1u << 30));
        if (!WriteFile(h, bytes.data() + off, chunk, &written, nullptr) || written == 0) {
            write_ok = false;
            break;
        }
        off += written;
    }
    const BOOL fok = write_ok && FlushFileBuffers(h);
    const DWORD flush_error = fok ? 0 : GetLastError();
    CloseHandle(h);
    if (!fok) {
        DeleteFileW(tmp.c_str());
        error = "failed writing/flushing temp state file: " +
            std::system_category().message(static_cast<int>(flush_error));
        return false;
    }
#else
    const auto pid_str = std::to_string(static_cast<long long>(::getpid()));
    const auto tmp = path.string() + ".tmp." + pid_str;
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        error = "cannot open temp state file";
        return false;
    }
    std::size_t off = 0;
    bool write_ok = true;
    while (off < bytes.size()) {
        const ssize_t n = ::write(fd, bytes.data() + off, bytes.size() - off);
        if (n > 0) {
            off += static_cast<std::size_t>(n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            write_ok = false;
            break;
        }
    }
    if (write_ok && ::fsync(fd) != 0) write_ok = false;
    ::close(fd);
    if (!write_ok) {
        std::filesystem::remove(tmp, ec);
        error = "failed writing/fsyncing temp state file";
        return false;
    }
#endif
#ifdef _WIN32
    if (!MoveFileExW(tmp.c_str(), path.wstring().c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD move_error = GetLastError();
        DeleteFileW(tmp.c_str());
        error = "cannot replace state file: " +
            std::system_category().message(static_cast<int>(move_error));
        return false;
    }
#else
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        error = "cannot rename temp state file: " + ec.message();
        return false;
    }
#endif
#ifndef _WIN32
    // The rename has already happened. If the directory cannot be opened or
    // fsynced we must report failure even though the previous file may be gone.
    const int dfd = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY);
    if (dfd < 0) {
        error = std::string("cannot open state directory for sync: ") + std::strerror(errno);
        return false;
    }
    const int sync_rc = ::fsync(dfd);
    const int sync_errno = errno;
    ::close(dfd);
    if (sync_rc != 0) {
        error = std::string("failed to fsync state directory: ") + std::strerror(sync_errno);
        return false;
    }
#endif
    return true;
}

bool load_state_verified(const std::filesystem::path& path, PersistedState& out, std::string& error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        error = "cannot open state file";
        return false;
    }
    std::string header;
    if (!std::getline(file, header)) {
        error = "empty state file";
        return false;
    }
    std::istringstream hs(header);
    std::string magic, digest_hex;
    int version = 0;
    if (!(hs >> magic >> version >> digest_hex) || magic != kStateMagic ||
        (version != 1 && version != kStateVersion)) {
        error = "invalid state file header";
        return false;
    }
    std::ostringstream rest;
    rest << file.rdbuf();
    const auto payload = rest.str();
    const auto actual_digest = c29s::blake2b256(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size()));
    if (c29s::hex(actual_digest) != digest_hex) {
        error = "state file integrity digest mismatch";
        return false;
    }

    std::istringstream in(payload);
    std::string line;
    if (!std::getline(in, line)) {
        error = "malformed process header";
        return false;
    }
    out.pre_pow_hex.clear();
    out.difficulty_words = {1, 0, 0, 0};
    if (version >= 2) {
        std::istringstream epoch_row(line);
        std::string epoch_tag;
        std::uint64_t words[4]{};
        if (!(epoch_row >> epoch_tag >> std::quoted(out.pre_pow_hex) >> words[0] >> words[1] >>
              words[2] >> words[3]) || epoch_tag != "epoch_state" ||
            words[0] > std::numeric_limits<std::uint32_t>::max() ||
            words[1] > std::numeric_limits<std::uint32_t>::max() ||
            words[2] > std::numeric_limits<std::uint32_t>::max() ||
            words[3] > std::numeric_limits<std::uint32_t>::max()) {
            error = "malformed epoch state header";
            return false;
        }
        for (std::size_t i = 0; i < 4; ++i)
            out.difficulty_words[i] = static_cast<std::uint32_t>(words[i]);
        if (!std::getline(in, line)) {
            error = "malformed process header";
            return false;
        }
    }
    std::string tag;
    std::size_t proc_count = 0;
    {
        std::istringstream procs_header(line);
        if (!(procs_header >> tag >> proc_count) || tag != "procs") {
            error = "malformed process header";
            return false;
        }
    }
    out.processes.clear();
    out.processes.reserve(proc_count);
    for (std::size_t i = 0; i < proc_count; ++i) {
        std::string line;
        if (!std::getline(in, line)) {
            error = "truncated process table";
            return false;
        }
        std::istringstream row(line);
        std::string ptag;
        PersistedWorkerProc p;
        if (!(row >> ptag >> std::quoted(p.device_id) >> p.pid >> p.start_time_ticks >> p.attempt >>
              std::quoted(p.worker_token) >> std::quoted(p.executable)) ||
            ptag != "proc") {
            error = "malformed process row";
            return false;
        }
        out.processes.push_back(std::move(p));
    }
    std::string marker;
    if (!std::getline(in, marker)) {
        error = "missing proofs/c1_begin marker";
        return false;
    }
    out.canonical_proofs.clear();
    if (marker.starts_with("proofs ")) {
        std::istringstream ps_hdr(marker);
        std::string ptag;
        std::size_t proof_count = 0;
        if (!(ps_hdr >> ptag >> proof_count) || ptag != "proofs") {
            error = "malformed proofs header";
            return false;
        }
        out.canonical_proofs.reserve(proof_count);
        for (std::size_t i = 0; i < proof_count; ++i) {
            std::string line;
            if (!std::getline(in, line)) {
                error = "truncated canonical proofs table";
                return false;
            }
            std::istringstream row(line);
            std::string rtag;
            PersistedCanonicalProof cp;
            if (!(row >> rtag >> std::quoted(cp.header_hash) >> cp.nonce >> std::quoted(cp.digest_hex)) ||
                rtag != "proof") {
                error = "malformed canonical proof row";
                return false;
            }
            out.canonical_proofs.push_back(std::move(cp));
        }
        if (!std::getline(in, marker)) {
            error = "missing c1_begin marker";
            return false;
        }
    }
    if (marker != "c1_begin") {
        error = "missing c1_begin marker";
        return false;
    }
    std::ostringstream c1;
    bool found_end = false;
    while (std::getline(in, line)) {
        if (line == "c1_end") {
            found_end = true;
            break;
        }
        c1 << line << '\n';
    }
    if (!found_end) {
        error = "missing c1_end marker";
        return false;
    }
    out.c1_snapshot = c1.str();
    return true;
}

} // namespace tst::constellation::c2
