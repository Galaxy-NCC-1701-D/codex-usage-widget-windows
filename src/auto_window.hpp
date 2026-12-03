#pragma once

#include "model.hpp"

#include <cmath>
#include <cstdint>

namespace uw::auto_window {

// A successful, explicitly requested account quota reply only. Notifications,
// UI caches, and inferred percentages must never be marked fresh.
struct Snapshot {
    bool fresh = false;
    bool fiveKnown = false;            // Explicit usage for the 300-minute window.
    double fiveUsedPercent = 0;
    std::int64_t fiveResetsAt = 0;      // Epoch seconds; 0 = no reset reported.
    bool weekExhausted = false;        // Only mark if the same reply confirms it.
    bool ordinaryUsageAllowed = false; // Explicit server true only; never inferred.
    std::string accountId;            // Account associated with this quota response.
};

// The caller must additionally match the request id and check its deadline.
inline Snapshot readSnapshot(const Json& response) {
    const auto& id = response.at("id");
    const auto& result = response.at("result");
    const auto& account = result.at("accountId");
    const bool validId = (id.type == Json::Number && std::isfinite(id.number) &&
                          std::floor(id.number) == id.number) ||
                         (id.type == Json::String && !id.str.empty());
    if (!validId || response.has("error") ||
        response.has("method") || result.type != Json::Object ||
        account.type != Json::String || account.str.empty() || account.str.size() > 256)
        return {};
    for (unsigned char c : account.str) {
        if (c <= 32 || c == 127) return {};
    }

    Snapshot s;
    s.fresh = true;
    s.accountId = account.str;
    const auto& allowed = result.at("ordinaryUsageAllowed");
    s.ordinaryUsageAllowed = allowed.type == Json::Boolean && allowed.number == 1;

    const Json* bucket = &result.at("rateLimits");
    const auto& all = result.at("rateLimitsByLimitId");
    if (all.has("codex")) bucket = &all.at("codex");
    if (bucket->type != Json::Object) return s;
    const auto& limitId = bucket->at("limitId");
    if (limitId.type != Json::Null &&
        (limitId.type != Json::String || limitId.str != "codex")) return s;

    auto parseUsage = [](const Json& window, int duration, double& used) {
        const auto& actualDuration = window.at("windowDurationMins");
        const auto& percent = window.at("usedPercent");
        if (window.type != Json::Object || actualDuration.type != Json::Number ||
            actualDuration.number != duration || percent.type != Json::Number ||
            !std::isfinite(percent.number) || std::floor(percent.number) != percent.number ||
            percent.number < 0 || percent.number > 100) return false;
        used = percent.number;
        return true;
    };

    double weekUsed = 0;
    s.weekExhausted = parseUsage(bucket->at("secondary"), 10080, weekUsed) &&
                      weekUsed == 100;
    const auto& primary = bucket->at("primary");
    if (!parseUsage(primary, 300, s.fiveUsedPercent)) return s;
    const auto& resets = primary.at("resetsAt");
    if (resets.type != Json::Null) {
        // The existing JSON model stores numbers as doubles. Reject values
        // outside its safe integer range before converting to epoch seconds.
        if (resets.type != Json::Number || !std::isfinite(resets.number) ||
            std::floor(resets.number) != resets.number ||
            resets.number <= 0 || resets.number > 9007199254740991.0)
            return s;
        s.fiveResetsAt = static_cast<std::int64_t>(resets.number);
    }
    s.fiveKnown = true;
    return s;
}

enum class Decision { Wait, AlreadyStarted, BlockedWeekly, Duplicate, Start };

inline bool valid(const Snapshot& s) {
    return s.fresh && s.fiveKnown && s.fiveResetsAt >= 0 &&
           std::isfinite(s.fiveUsedPercent) &&
           s.fiveUsedPercent >= 0 && s.fiveUsedPercent <= 100;
}

// Persist only a currently active baseline, never the expired or idle reply.
// The caller partitions both baseline and attempt deadlines by verified account.
inline std::int64_t activeDeadline(const Snapshot& s, std::int64_t now) {
    return valid(s) && now > 0 && s.fiveUsedPercent > 0 &&
                   s.fiveResetsAt > now ? s.fiveResetsAt : 0;
}

inline Decision decide(const Snapshot& s, std::int64_t now,
                       std::int64_t previousDeadline, std::int64_t lastAttemptedDeadline) {
    if (!valid(s) || now <= 0 || previousDeadline <= 0 || now < previousDeadline)
        return Decision::Wait;
    // A newer server deadline takes precedence, even if usage rounds to zero.
    if (s.fiveResetsAt > now) return Decision::AlreadyStarted;
    if (s.weekExhausted) return Decision::BlockedWeekly;
    if (lastAttemptedDeadline >= previousDeadline) return Decision::Duplicate;
    if (!s.ordinaryUsageAllowed || s.fiveUsedPercent != 0 ||
        (s.fiveResetsAt != 0 && s.fiveResetsAt != previousDeadline))
        return Decision::Wait;
    return Decision::Start;
}

// This confirms the observed window state, not causality. The caller should
// only describe its own turn as successful when the backend also completed it.
inline bool confirmed(const Snapshot& s, std::int64_t oldDeadline, std::int64_t now) {
    return oldDeadline > 0 && now >= oldDeadline && valid(s) &&
           s.fiveResetsAt > now && s.fiveResetsAt > oldDeadline;
}

} // namespace uw::auto_window
