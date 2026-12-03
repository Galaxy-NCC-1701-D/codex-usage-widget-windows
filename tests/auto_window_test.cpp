#include "../src/auto_window.hpp"
#include <cassert>
#include <initializer_list>
#include <limits>

int main() {
    using namespace uw::auto_window;
    constexpr std::int64_t expired = 20000;
    const auto from = [](const std::string& json) { return readSnapshot(uw::Parser(json).parse()); };
    const auto raw = [](const std::string& five, const std::string& account = R"("account-A")",
                        const std::string& allowed = "true") {
        return "{\"id\":44,\"result\":{\"accountId\":" + account +
               ",\"ordinaryUsageAllowed\":" + allowed +
               ",\"rateLimits\":{\"primary\":" + five + "}}}";
    };
    const std::string primary = R"({"windowDurationMins":300,"usedPercent":0,"resetsAt":null})";
    const auto parsed = from(raw(primary));
    auto stringId = raw(primary);
    stringId.replace(stringId.find("44"), 2, R"("uw-window-quota")");
    assert(from(stringId).fiveKnown);
    stringId = raw(primary);
    stringId.replace(stringId.find("44"), 2, R"("")");
    assert(!from(stringId).fresh);
    assert(parsed.accountId == "account-A" && parsed.fiveKnown && parsed.fresh);
    assert(decide(parsed, expired, expired, 0) == Decision::Start);
    assert(!from(raw(primary, "null")).fresh);
    assert(!from(raw(primary, R"("")")).fresh);
    assert(!from(raw(primary, R"("account\nA")")).fresh);
    for (const auto& permission : {"null", "false", "1"}) {
        assert(decide(from(raw(primary, R"("account-A")", permission)),
                      expired, expired, 0) == Decision::Wait);
    }
    assert(!from(R"({"method":"account/rateLimits/updated","params":{"accountId":"A"}})").fresh);
    assert(!from(R"({"id":44,"error":{},"result":{"accountId":"A"}})").fresh);
    for (const auto& invalidWindow : {
            R"({"windowDurationMins":300,"usedPercent":"0"})",
            R"({"windowDurationMins":300,"usedPercent":0.5})",
            R"({"windowDurationMins":300,"usedPercent":0,"resetsAt":"20000"})",
            R"({"windowDurationMins":300,"usedPercent":0,"resetsAt":20000.5})",
            R"({"windowDurationMins":300,"usedPercent":0,"resetsAt":0})",
            R"({"windowDurationMins":300,"usedPercent":0,"resetsAt":9007199254740992})",
            R"({"windowDurationMins":10080,"usedPercent":0})"}) {
        assert(!from(raw(invalidWindow)).fiveKnown);
    }
    const auto multi = from(R"({"id":5,"result":{"accountId":"A","ordinaryUsageAllowed":true,"rateLimits":{"primary":{"windowDurationMins":300,"usedPercent":100}},"rateLimitsByLimitId":{"codex":{"primary":{"windowDurationMins":300,"usedPercent":0,"resetsAt":20000},"secondary":{"windowDurationMins":10080,"usedPercent":100}}}}})");
    assert(multi.fiveKnown && multi.fiveUsedPercent == 0 && multi.fiveResetsAt == expired);
    assert(multi.weekExhausted && decide(multi, expired, expired, 0) == Decision::BlockedWeekly);
    assert(!from(R"({"id":5,"result":{"accountId":"A","ordinaryUsageAllowed":true,"rateLimits":{"limitId":"other","primary":{"windowDurationMins":300,"usedPercent":0}}}})").fiveKnown);
    Snapshot idle{true, true, 0, 0, false, true, "account-A"};
    Snapshot atDeadline = idle;
    atDeadline.fiveResetsAt = expired;

    assert(decide(idle, expired, expired, 0) == Decision::Start);
    Snapshot noAuthorization = idle;
    noAuthorization.ordinaryUsageAllowed = false;
    assert(decide(noAuthorization, expired, expired, 0) == Decision::Wait);
    assert(decide(atDeadline, expired + 10, expired, 0) == Decision::Start);
    assert(decide(idle, expired, expired, expired - 100) == Decision::Start);
    assert(decide(idle, expired - 1, expired, 0) == Decision::Wait);
    assert(decide(idle, expired + 1, 0, 0) == Decision::Wait);
    assert(decide(idle, expired + 1, expired, expired) == Decision::Duplicate);
    assert(decide(idle, expired + 1, expired, expired + 1) == Decision::Duplicate);

    Snapshot newWindow{true, true, 0, expired + 18000, false, true, "account-A"};
    assert(decide(newWindow, expired + 1, expired, 0) == Decision::AlreadyStarted);
    assert(confirmed(newWindow, expired, expired + 1));
    newWindow.fiveUsedPercent = 1;
    assert(confirmed(newWindow, expired, expired + 1));
    assert(!confirmed(newWindow, expired, expired - 1));
    assert(!confirmed(newWindow, 0, expired + 1));
    assert(activeDeadline(newWindow, expired + 1) == expired + 18000);
    assert(activeDeadline(newWindow, expired + 18000) == 0);
    assert(activeDeadline(idle, expired + 1) == 0);

    Snapshot weekly = idle;
    weekly.weekExhausted = true;
    assert(decide(weekly, expired + 1, expired, 0) == Decision::BlockedWeekly);
    Snapshot stale = idle;
    stale.fresh = false;
    assert(decide(stale, expired, expired, 0) == Decision::Wait);
    Snapshot missing = idle;
    missing.fiveKnown = false;
    assert(decide(missing, expired, expired, 0) == Decision::Wait);
    Snapshot mismatch = idle;
    mismatch.fiveResetsAt = expired - 1;
    assert(decide(mismatch, expired, expired, 0) == Decision::Wait);
    for (double invalid : {-1.0, 101.0, std::numeric_limits<double>::quiet_NaN(),
                           std::numeric_limits<double>::infinity(), 0.1}) {
        Snapshot anomalous = idle;
        anomalous.fiveUsedPercent = invalid;
        assert(decide(anomalous, expired, expired, 0) == Decision::Wait);
    }
}
