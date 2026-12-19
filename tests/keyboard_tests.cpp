// SPDX-License-Identifier: GPL-3.0-or-later
#include "keyboard.hpp"
#include <iostream>
#include <stdexcept>
#include <vector>

using namespace tst::console;
namespace {
int checks = 0;
void check(bool ok, const char* why) { ++checks; if (!ok) throw std::runtime_error(why); }
}

int main() {
    try {
        check(key_for('H') == Key::graph && key_for('h') == Key::graph, "graph key");
        check(key_for('G') == Key::gpu && key_for('E') == Key::energy, "gpu/energy keys");
        check(key_for('S') == Key::shares && key_for('N') == Key::network, "share/network keys");
        check(key_for('T') == Key::tuning && key_for('P') == Key::pause, "tuning/pause keys");
        check(key_for('R') == Key::resume && key_for('?') == Key::help && key_for('Q') == Key::quit, "resume/help/quit keys");
        check(!key_for('x') && !key_for('\n'), "unknown keys ignored");

        KeyDecoder decoder;
        check(!decoder.feed(0x1b), "escape starts sequence");
        check(!decoder.feed('['), "CSI start ignored");
        check(!decoder.feed('A'), "arrow key ignored");
        check(decoder.feed('h') == Key::graph, "normal key after arrow");
        check(!decoder.feed(0x1b) && !decoder.feed('O') && !decoder.feed('H'), "SS3 sequence ignored");
        check(decoder.feed('?') == Key::help, "help after SS3");
        check(!decoder.feed('x'), "unknown character ignored");
        check(decoder.feed('\r') == std::nullopt, "carriage return ignored");

        std::vector<Key> received;
        Keyboard keyboard([&](Key key) { received.push_back(key); });
        check(!keyboard.active(), "keyboard inactive before start");
        check(keyboard.feed('h') && keyboard.feed('g'), "stand-in feed dispatches");
        const std::string sequence = "esntpr?q";
        for (const char c : sequence) check(keyboard.feed(c), "stand-in sequence accepted");
        check(!keyboard.feed('x') && !keyboard.feed('\n'), "stand-in ignores unknown");
        check(!keyboard.feed(0x1b) && !keyboard.feed('[') && !keyboard.feed('A'), "stand-in ignores escape");
        check(received.size() == 10, "stand-in dispatch count");
        check(received[0] == Key::graph && received[1] == Key::gpu, "stand-in mapping");
        check(received[8] == Key::help && received.back() == Key::quit, "stand-in control mapping");
        std::cout << "PASS: " << checks << " keyboard decoder and stand-in assertions\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
