// SPDX-License-Identifier: GPL-3.0-or-later
// Audit probe (TST-UI-001-AUDIT-001): BLOCK event column alignment across lifecycle states.
#include "tst/micropool/console.hpp"
#include "tst/micropool/telemetry.hpp"
#include <fstream>
#include <iostream>
#include <regex>
#include <sstream>
#include <string>

using namespace tst::micropool;
using namespace tst::micropool::console;

static std::string strip(const std::string& s) {
    static const std::regex re("\x1b\\[[0-9;]*m");
    return std::regex_replace(s, re, "");
}
static std::size_t cells(const std::string& s, std::size_t byte_offset) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < byte_offset && i < s.size(); ++i)
        if ((static_cast<unsigned char>(s[i]) & 0xc0) != 0x80) ++n;
    return n;
}

int main(int argc, char** argv) {
    std::ifstream in(argv[1]);
    std::stringstream buf; buf << in.rdbuf();
    PoolTelemetrySnapshot base; std::string error;
    if (!parse_pool_telemetry_json(buf.str(), base, error)) { std::cerr << error << "\n"; return 2; }

    struct Case { const char* label; const char* from; const char* to; std::uint64_t conf; unsigned attempts; bool archived; };
    const Case cases[] = {
        {"accepted",              "submitting", "accepted",  0,   1, false},
        {"confirmed 1",           "accepted",   "confirmed", 1,   1, false},
        {"confirmed 25",          "accepted",   "confirmed", 25,  1, false},
        {"matured 60",            "confirmed",  "matured",   60,  1, false},
        {"matured 61",            "confirmed",  "matured",   61,  1, false},
        {"matured 100",           "confirmed",  "matured",   100, 1, false},
        {"rejected",              "accepted",   "rejected",  0,   2, false},
        {"orphaned",              "confirmed",  "orphaned",  0,   1, false},
        {"confirmed 100 (lagged)","accepted",   "confirmed", 100, 1, false},
        {"confirmed 1, 3 retries","accepted",   "confirmed", 1,   4, false},
    };
    for (unsigned width : {80u, 100u, 120u}) {
        std::cout << "=== width " << width << "\n";
        Options o; o.width = width; o.color = false; o.unicode = true; o.compact = false;
        std::size_t ref_age = 0, ref_hash = 0;
        for (const auto& c : cases) {
            auto before = base; auto after = base;
            auto& b = before.blocks.candidates.front();
            auto& a = after.blocks.candidates.front();
            b.state = c.from; a.state = c.to;
            a.confirmations = c.conf; a.matured = std::string(c.to) == "matured";
            a.submission_attempts = c.attempts; b.submission_attempts = c.attempts;
            a.archived = c.archived;
            EventTracker t; t.prime(before);
            const auto ev = t.diff(after, o, "12:00:00");
            for (const auto& e : ev) {
                const auto line = strip(e);
                const auto hash_pos = line.find("1dc8f007b3da26b6"), alt = line.find("fc5cc399");
                const auto h = hash_pos != std::string::npos ? hash_pos : alt;
                const auto age = line.find("age ");
                std::cout << "  [" << c.label << "] hashcol=" << (h == std::string::npos ? -1 : (int)cells(line, h))
                          << " agecol=" << (age == std::string::npos ? -1 : (int)cells(line, age))
                          << " cells=" << cells(line, line.size()) << "\n    " << line << "\n";
                (void)ref_age; (void)ref_hash;
            }
            if (ev.empty()) std::cout << "  [" << c.label << "] (no event)\n";
        }
    }
    return 0;
}
