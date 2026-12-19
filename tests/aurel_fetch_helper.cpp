// SPDX-License-Identifier: GPL-3.0-or-later
// Test-only helper for the bounded curl downloader adversarial suite.
#include "aurel_installer.hpp"
#include <cstdlib>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    using namespace tst::aurel::installer;
    if (argc < 7) {
        std::cerr << "usage: tst-aurel-fetch-helper URL OUTPUT MAX_BYTES MAX_HEADERS TIMEOUT CURL [head]\n";
        return 2;
    }
    ResolverOptions options;
    options.curl_executable = argv[6];
    options.max_http_header_bytes = std::strtoull(argv[4], nullptr, 10);
    FetchRequest request;
    request.url = argv[1];
    request.output = argv[2];
    request.max_bytes = std::strtoull(argv[3], nullptr, 10);
    request.max_header_bytes = std::strtoull(argv[4], nullptr, 10);
    request.timeout_seconds = static_cast<unsigned>(std::strtoul(argv[5], nullptr, 10));
    request.head = argc >= 8 && std::string(argv[7]) == "head";
    request.kind = FetchKind::metadata;
    FetchResponse response;
    NetworkAccounting accounting;
    std::string reason, detail;
    const bool ok = detail::test_fetch_url(options, request, response, reason, detail, accounting);
    std::cout << "ok=" << (ok ? 1 : 0) << "\n"
              << "reason=" << reason << "\n"
              << "detail=" << detail << "\n"
              << "attempted=" << (response.request_attempted ? 1 : 0) << "\n"
              << "response_complete=" << (response.accounting_complete ? 1 : 0) << "\n"
              << "body=" << response.body_bytes_received << "\n"
              << "headers=" << response.header_bytes_received << "\n"
              << "content_length=" << response.content_length << "\n"
              << "requests=" << accounting.requests << "\n"
              << "accounting_complete=" << (accounting.complete ? 1 : 0) << "\n"
              << "failed_attempt_bytes=" << accounting.failed_attempt_bytes << "\n"
              << "transport=" << accounting.transport_bytes() << "\n";
    return 0;
}
