// SPDX-License-Identifier: GPL-3.0-or-later
#include "tst/stratum.hpp"
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
unsigned checks = 0;
void check(bool ok, const char* why) { ++checks; if (!ok) throw std::runtime_error(why); }
template<class F> void rejects(F f) {
    bool threw = false;
    try { f(); } catch (const std::invalid_argument&) { threw = true; }
    check(threw, "invalid cpu worker count accepted");
}
}
int main() {
    try {
        using tst::stratum::parse_cpu_workers;
        check(parse_cpu_workers("1") == 1, "worker 1");
        check(parse_cpu_workers("2") == 2, "worker 2");
        check(parse_cpu_workers("3") == 3, "worker 3");
        for (std::string_view text : {"", "0", "4", "-1", "01", " 3", "3x", "auto", "10"})
            rejects([&] { (void)parse_cpu_workers(text); });
        auto endpoint = tst::stratum::parse_pool_endpoint("192.168.1.189:14650");
        check(endpoint.host == "192.168.1.189" && endpoint.port == 14650, "IPv4 endpoint");
        endpoint = tst::stratum::parse_pool_endpoint("pool.example.org:8443");
        check(endpoint.host == "pool.example.org" && endpoint.port == 8443, "DNS endpoint");
        for (std::string_view text : {"", "host", ":14650", "host:", "host:0", "host:19950",
                                      "host:65536", "host:1x", "host:1:2", "bad host:14650", "-:14650"})
            rejects([&] { (void)tst::stratum::parse_pool_endpoint(text); });
        check(tst::stratum::parse_failover_after("1") == 1 &&
              tst::stratum::parse_failover_after("10") == 10, "failover threshold bounds");
        for (std::string_view text : {"", "0", "11", "abc", "-1", "1x"})
            rejects([&] { (void)tst::stratum::parse_failover_after(text); });
        using namespace std::literals;
        static_assert(tst::coin_registry.size() == 1);
        static_assert(tst::find_coin(L"xwp"sv) == &tst::default_coin);
        static_assert(tst::find_coin("unknown"sv) == nullptr);
        static_assert(tst::default_coin.algo.edge_bits == 29 && tst::default_coin.algo.cycle_length == 32);
        tst::stratum::RunConfig config;
        check(config.protocol.coin == tst::default_coin.id, "release default coin is not XWP");
        check(config.cpu_workers == 3, "release default is not three workers");
        check(config.failover_after == 3 && config.pools.empty(), "pool failover defaults");
        std::cout << "PASS: " << checks << " CPU-worker option assertions\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
