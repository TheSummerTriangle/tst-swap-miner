// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
// Deterministic, bounded Sentinel fuzz smoke for the protocol and configuration
// parsers. It is not a coverage-guided fuzzer; it mutates known-good fixtures
// and random bytes to catch crashes, hangs, unbounded state and leaked
// exceptions without any socket, GPU or external service.
#include "tst/config.hpp"
#include "tst/solver.hpp"
#include "tst/stratum.hpp"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tst;

namespace {
int checks = 0;
void check(bool ok, const char* why) {
    ++checks;
    if (!ok) throw std::runtime_error(why);
}

struct Random {
    std::uint64_t state;
    std::uint64_t next() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    }
    std::size_t below(std::size_t n) { return n ? static_cast<std::size_t>(next() % n) : 0; }
};

std::string request_id(const std::string& frame) {
    const auto start = frame.find("\"id\":\"");
    if (start == std::string::npos) throw std::runtime_error("login response id missing");
    const auto first = start + 6;
    return frame.substr(first, frame.find('"', first) - first);
}

std::string response(std::string id, std::string method, std::string result) {
    return "{\"jsonrpc\":\"2.0\",\"id\":\"" + id + "\",\"method\":\"" + method +
        "\",\"result\":" + result + ",\"error\":null}";
}

std::string valid_job(std::string id = "\"fuzz-A\"") {
    return "{\"algo\":\"cuckaroo\",\"edgebits\":10,\"proofsize\":32,\"noncebytes\":4,"
        "\"job_id\":" + id + ",\"height\":9007199254740993,\"difficulty\":1,"
        "\"pre_pow\":\"" + c29s::hex(solver::synthetic_job(0, 18).pre_pow) + "\","
        "\"tst_synthetic\":true,\"tst_seed\":0,\"tst_nonce\":18}";
}

std::string mutate(Random& rng, std::string text) {
    const auto operations = 1 + rng.below(3);
    for (std::size_t operation = 0; operation < operations; ++operation) {
        if (text.empty()) text = "{}";
        switch (rng.below(6)) {
        case 0: text[rng.below(text.size())] = static_cast<char>(rng.next() & 0xff); break;
        case 1: text.insert(text.begin() + static_cast<std::ptrdiff_t>(rng.below(text.size())),
                            static_cast<char>(rng.next() & 0xff)); break;
        case 2:
            if (text.size() > 1) text.erase(text.begin() + static_cast<std::ptrdiff_t>(rng.below(text.size())));
            break;
        case 3: text.resize(rng.below(text.size() + 1)); break;
        case 4: {
            const auto at = rng.below(text.size());
            const auto length = 1 + rng.below(std::min<std::size_t>(24, text.size() - at));
            text.insert(at, text.substr(at, length));
            break;
        }
        default: {
            static const std::vector<std::string> tokens{
                "null", "true", "[]", "{}", "-1", "1e9999", "\\uD800", "\"id\":1,\"id\":2", "NaN"};
            const auto& token = tokens[rng.below(tokens.size())];
            text.insert(text.begin() + static_cast<std::ptrdiff_t>(rng.below(text.size())),
                        token.begin(), token.end());
        }
        }
        if (text.size() > 4096) text.resize(4096);
    }
    return text;
}

void protocol_fuzz(std::uint64_t& seeds) {
    const auto login_reply = [](stratum::Protocol& protocol) {
        protocol.connected(0);
        const auto outgoing = protocol.outgoing();
        check(outgoing.size() == 1, "login frame missing");
        return request_id(outgoing.front());
    };

    // Raw-byte frames, including NUL, UTF-8 fragments and oversized input.
    for (int iteration = 0; iteration < 900; ++iteration) {
        Random rng{0x9e3779b97f4a7c15ULL ^ (static_cast<std::uint64_t>(iteration) * 0x100000001b3ULL)};
        stratum::Statistics statistics;
        stratum::Protocol protocol({}, statistics);
        const auto id = login_reply(protocol);
        std::string frame;
        const auto length = rng.below(600);
        frame.resize(length);
        for (auto& character : frame) character = static_cast<char>(rng.next() & 0xff);
        try {
            protocol.receive(frame, static_cast<std::uint64_t>(iteration));
            ++seeds;
        } catch (const stratum::AuthenticationError&) {
            ++seeds;
        } catch (const stratum::DeadlineError&) {
            ++seeds;
        } catch (const stratum::ProtocolError&) {
            ++seeds;
        }
        check(protocol.pending_submissions() <= 8, "pending submission bound lost");
        check(protocol.outgoing().size() <= 16, "outgoing frame bound lost");
        if (iteration % 97 == 0) protocol.disconnected();
    }

    // Mutated login replies and job notifications after authentication.
    for (int iteration = 0; iteration < 900; ++iteration) {
        Random rng{0x123456789abcdef0ULL + static_cast<std::uint64_t>(iteration) * 7919ULL};
        stratum::Statistics statistics;
        stratum::Protocol protocol({}, statistics);
        const auto id = login_reply(protocol);
        const bool login_stage = iteration % 3 == 0;
        std::string base = login_stage
            ? response(id, "login", "\"ok\"")
            : (iteration % 3 == 1
                   ? response(id, "getjobtemplate", valid_job())
                   : "{\"method\":\"job\",\"params\":" + valid_job("\"fuzz-B\"") + "}");
        try {
            protocol.receive(mutate(rng, std::move(base)), 1);
            ++seeds;
        } catch (const std::exception&) {
            ++seeds;
        }
        try {
            protocol.tick(2 + static_cast<std::uint64_t>(rng.below(1000)));
        } catch (const std::exception&) {
        }
        if (const auto current = protocol.current(); current && current->work.graph.edge_bits == 10) {
            solver::CpuReferenceSolver solver;
            try {
                const auto solved = solver.solve(current->work);
                if (!solved.candidates.empty()) protocol.submit(solved.candidates.front(), 3);
            } catch (const std::exception&) {
            }
        }
        check(protocol.pending_submissions() <= 8, "mutated-job pending bound lost");
        check(protocol.outgoing().size() <= 16, "mutated-job outgoing bound lost");
    }

    // Difficulty and job-identity changes must invalidate old work rather than
    // silently mutating the active generation.
    {
        stratum::Statistics statistics;
        stratum::Protocol protocol({}, statistics);
        const auto id = login_reply(protocol);
        const auto job = valid_job();
        protocol.receive(response(id, "getjobtemplate", job), 1);
        check(protocol.current().has_value(), "initial fuzz job missing");
        const auto generation = protocol.current()->work.identity.generation;
        auto changed = job;
        changed.replace(changed.find("\"difficulty\":1"), 14, "\"difficulty\":2");
        try {
            protocol.receive("{\"method\":\"job\",\"params\":" + changed + "}", 2);
        } catch (const stratum::ProtocolError&) {
            // Rejecting the change is also fail-closed and acceptable.
        }
        check(statistics.replacements == 1 || statistics.protocol_errors == 1,
              "difficulty change neither replaced nor rejected");
        if (statistics.replacements == 1) {
            check(protocol.current()->work.identity.generation != generation,
                  "difficulty change kept the old generation");
            check(protocol.current()->difficulty.words != std::array<std::uint32_t, 4>{1, 0, 0, 0},
                  "difficulty change was not parsed");
        }
    }
}

void config_fuzz(std::uint64_t& seeds, const std::filesystem::path& root) {
    std::string template_text;
    {
        std::string error;
        const auto path = root / "template.json";
        check(config::write_template(path, "default", false, error), "fuzz template write failed");
        std::ifstream file(path, std::ios::binary);
        template_text.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    check(!template_text.empty(), "fuzz template empty");

    std::size_t accepted = 0;
    for (int iteration = 0; iteration < 400; ++iteration) {
        Random rng{0xd1b54a32d192ed03ULL + static_cast<std::uint64_t>(iteration) * 2654435761ULL};
        auto text = mutate(rng, template_text);
        if (iteration % 5 == 0) {
            text.resize(rng.below(2048));
            for (auto& character : text) character = static_cast<char>(rng.next() & 0xff);
        }
        const auto path = root / ("fuzz-" + std::to_string(iteration) + ".json");
        {
            std::ofstream file(path, std::ios::binary | std::ios::trunc);
            file.write(text.data(), static_cast<std::streamsize>(text.size()));
        }
        try {
            const auto settings = config::load_file(path);
            const auto json = config::settings_json(settings);
            const auto summary = config::redacted_summary(settings);
            check(json.find("\"pool\"") != std::string::npos, "serialized fuzz config incomplete");
            if (!settings.pool.login.empty())
                check(summary.find(settings.pool.login) == std::string::npos,
                      "fuzz config summary leaked the login");
            ++accepted;
        } catch (const config::Error&) {
        } catch (const std::exception& error) {
            throw std::runtime_error("configuration fuzz raised a non-config error: " +
                                     std::string(error.what()));
        }
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
        ++seeds;
    }
    std::cout << "config fuzz accepted " << accepted << " mutated documents\n";
}
} // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
        ("tst-sentinel-fuzz-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    std::uint64_t seeds = 0;
    try {
        protocol_fuzz(seeds);
        config_fuzz(seeds, root);
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
        throw;
    }
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    std::cout << "PASS: " << checks << " assertions across " << seeds
              << " deterministic protocol/configuration fuzz inputs\n";
    return 0;
}
