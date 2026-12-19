// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace tst::observatory {
class Store;
struct ApiOptions {
    std::function<std::string()> history_json;
    std::function<std::string()> history_csv;
    std::function<std::string()> statistics_json;
    std::function<std::string()> coordinator_json;
    std::function<std::string()> export_json;
    std::optional<double> electricity_rate_per_kwh;
    std::string currency = "USD";
};
class MonitorApi {
public:
    MonitorApi(unsigned port, const Store&, std::filesystem::path worker_file = {},
               ApiOptions options = {});
    ~MonitorApi();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace tst::observatory
