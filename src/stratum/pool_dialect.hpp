// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "json.hpp"
#include "tst/coin.hpp"

namespace tst::stratum {

enum class PoolRequest { login, job, submit, keepalive };
enum class PoolOutcome { accepted, stale, rejected, no_work, capacity };

struct PoolReply {
    std::string id, method, error_code = "null", error_message;
    yyjson_val* result = nullptr;
    yyjson_val* params = nullptr;
    yyjson_val* error = nullptr;
    bool failed = false;
    bool push = false;
    bool login_notice = false;
};

// Reply views borrow from the caller's JSON frame and are used synchronously.
// Correlation, retry timers and job generations belong to Protocol.
class PoolDialect {
public:
    virtual ~PoolDialect() = default;
    virtual std::string encode(PoolRequest, std::string_view id, std::string_view params) const = 0;
    virtual std::string login(const Credentials&) const = 0;
    virtual std::string submit(const PoolJob&, const solver::Candidate&) const = 0;
    virtual PoolReply decode(yyjson_val* root, bool live) const = 0;
    virtual bool is_job(const PoolReply&, std::optional<PoolRequest> pending, bool live) const = 0;
    virtual PoolJob job(const PoolReply&, const Coin&, const Algo&, bool live) const = 0;
    virtual PoolOutcome outcome(const PoolReply&, PoolRequest) const = 0;
};

struct PoolPlugin {
    const Algo& algo;
    const Coin& coin;
    const PoolDialect& dialect;
};

PoolPlugin pool_plugin(CoinId);
const PoolDialect& swap_pool_dialect() noexcept;

} // namespace tst::stratum
