#pragma once
#include "auto_window.hpp"

// Used only by the backend worker. Keep automation RPCs separate from chat
// history, and never log or forward the temporary session's content.
namespace uw::auto_window {
class Worker {
    enum Phase { Idle, Creating, Rechecking, Sending, Confirming } phase = Idle;
    std::string thread, turn, account;
    int64_t old = 0;
    ULONGLONG deadline = 0, nextPoll = 0;
    bool completed = false, freshAfterTurn = false;
    unsigned sequence = 0;
    std::string openId, quotaId, sendId;
    static constexpr const char* closeId = "uw-window-close";

    static std::wstring accountKey(const std::string& accountId) {
        try {
            auto input = std::string("UsageWidget/auto-window/v1:") + accountId;
            uw::updates::Sha256 sha;
            sha.add(reinterpret_cast<unsigned char*>(input.data()), static_cast<DWORD>(input.size()));
            auto digest = sha.finish();
            std::wstring result;
            constexpr const wchar_t* hex = L"0123456789abcdef";
            for (auto byte : digest) { result += hex[byte >> 4]; result += hex[byte & 15]; }
            return result;
        } catch (...) { return {}; }
    }
    static int64_t load(const std::wstring& k) {
        if (k.empty()) return 0;
        wchar_t b[32]{}, *end = nullptr;
        GetPrivateProfileStringW(L"AutoWindowState", k.c_str(), L"0", b, ARRAYSIZE(b), configPath.c_str());
        auto result = std::wcstoll(b, &end, 10);
        return end && !*end && result > 0 ? result : 0;
    }
    static bool save(const std::wstring& k, int64_t value) {
        if (k.empty() || !WritePrivateProfileStringW(L"AutoWindowState", k.c_str(),
                std::to_wstring(value).c_str(), configPath.c_str())) return false;
        WritePrivateProfileStringW(nullptr, nullptr, nullptr, configPath.c_str());
        return load(k) == value;
    }
    template<class Child>
    static bool call(Child& c, const std::string& id, const char* method, const std::string& params = "{}") {
        return c.send("{\"id\":" + chat::quote(id) + ",\"method\":" + chat::quote(method) +
                      ",\"params\":" + params + "}");
    }
    template<class Child>
    void close(Child& child, const std::wstring& status) {
        if (!thread.empty()) call(child, closeId, "thread/unsubscribe",
            "{\"threadId\":" + chat::quote(thread) + "}");
        phase = Idle;
        thread.clear(); turn.clear(); account.clear(); old = 0;
        completed = freshAfterTurn = false;
        if (!status.empty() && autoWindowEnabled) setAutoWindowStatus(status);
    }
    template<class Child>
    void confirmIfReady(Child& c) {
        if (completed && freshAfterTurn) close(c, L"Started: Codex confirmed the next 5-hour window.");
    }
public:
    bool polling(ULONGLONG now) const { return autoWindowEnabled && now >= nextPoll; }
    void notePoll(ULONGLONG now) { if (nextPoll <= now) nextPoll = now + 60000; }
    template<class Child>
    void tick(Child& c, ULONGLONG now) {
        if (phase == Idle) return;
        if (!autoWindowEnabled && phase < Sending) close(c, {});
        else if (now >= deadline)
            close(c, phase >= Sending ? L"Unconfirmed. No automatic resend for this window." :
                                        L"Skipped: temporary session could not be verified.");
    }
    template<class Child>
    void disconnected(Child& c) {
        if (phase != Idle) close(c, phase >= Sending ?
            L"Connection lost. No automatic resend for this window." : L"Skipped: connection lost.");
    }
    template<class Child>
    void quota(Child& c, const Json& response, bool ready, const std::string& config,
               const std::string& cwd, ULONGLONG ticks) {
        if (!autoWindowEnabled || !ready) return;
        auto s = readSnapshot(response);
        if (s.accountId.empty()) {
            if (phase == Idle) setAutoWindowStatus(L"Waiting for a verified Codex account.");
            return;
        }
        const auto now = static_cast<int64_t>(std::time(nullptr));
        const auto k = accountKey(s.accountId);
        if (k.empty()) return;
        const auto base = load(k + L"-baseline");
        const auto active = activeDeadline(s, now);
        if (active > 0) {
            if (active != base) save(k + L"-baseline", active);
            const auto seconds = std::min<int64_t>(active - now, 18000);
            nextPoll = ticks + static_cast<ULONGLONG>(seconds * 1000);
        }
        if (phase == Confirming && s.accountId == account && confirmed(s, old, now)) {
            if (active <= 0) save(k + L"-baseline", s.fiveResetsAt);
            freshAfterTurn = true;
            confirmIfReady(c);
            return;
        }
        if (phase != Idle) return;
        const auto decision = decide(s, now, base, load(k + L"-attempt"));
        if (decision == Decision::AlreadyStarted)
            setAutoWindowStatus(L"Skipped: the new 5-hour window is already active.");
        else if (decision == Decision::BlockedWeekly)
            setAutoWindowStatus(L"Skipped: weekly quota is exhausted.");
        if (decision == Decision::Wait && base > 0 && now >= base && !s.ordinaryUsageAllowed)
            setAutoWindowStatus(L"Waiting for Codex to confirm included usage is available.");
        if (decision != Decision::Start) return;
        if (!save(k + L"-attempt", base)) {
            setAutoWindowStatus(L"Skipped: could not save the duplicate-send guard.");
            return;
        }
        account = s.accountId; old = base;
        const auto suffix = std::to_string(++sequence);
        openId = "uw-window-open-" + suffix;
        quotaId = "uw-window-quota-" + suffix;
        sendId = "uw-window-send-" + suffix;
        phase = Creating;
        deadline = ticks + 20000;
        setAutoWindowStatus(L"Checking a temporary Codex session...");
        if (!call(c, openId, "thread/start", "{\"ephemeral\":true,\"approvalPolicy\":\"never\","
            "\"sandbox\":\"read-only\",\"cwd\":" + chat::quote(cwd) +
            ",\"config\":" + config +
            ",\"baseInstructions\":\"Reply only with OK. Do not call tools.\","
            "\"developerInstructions\":\"Reply only with OK. Do not call tools.\"}"))
            close(c, L"Skipped: could not request a temporary session.");
    }
    template<class Child>
    bool handle(Child& c, const Json& root, bool ready, ULONGLONG ticks) {
        tick(c, ticks);
        const auto& id = root.at("id").str;
        const auto& method = root.at("method").str;
        const auto& params = root.at("params");
        if (method == "account/updated" || method == "account/login/completed") {
            if (phase != Idle) close(c, L"Skipped: the Codex account changed.");
            return false;
        }
        if (id == closeId) return true;
        if (id.rfind("uw-window-open-", 0) == 0) {
            const auto& t = root.at("result").at("thread");
            const auto& temp = t.at("ephemeral");
            if (id != openId || phase != Creating) {
                if (!t.at("id").str.empty() && temp.type == Json::Boolean && temp.number == 1)
                    call(c, closeId, "thread/unsubscribe", "{\"threadId\":" + chat::quote(t.at("id").str) + "}");
                return true;
            }
            if (!root.has("error") && temp.type == Json::Boolean && temp.number == 1)
                thread = t.at("id").str;
            if (thread.empty() || !autoWindowEnabled || !ready) {
                close(c, L"Skipped: Codex did not confirm a temporary session.");
                return true;
            }
            phase = Rechecking;
            deadline = ticks + 20000;
            if (!call(c, quotaId, "account/rateLimits/read")) close(c, L"Skipped: quota check failed.");
            return true;
        }
        if (id.rfind("uw-window-quota-", 0) == 0) {
            if (id != quotaId || phase != Rechecking) return true;
            const auto s = readSnapshot(root);
            const auto now = static_cast<int64_t>(std::time(nullptr));
            if (!autoWindowEnabled || !ready || s.accountId != account ||
                decide(s, now, old, 0) != Decision::Start) {
                close(c, s.accountId == account && s.fiveResetsAt > now ?
                    L"Skipped: the new 5-hour window is already active." :
                    L"Skipped: fresh quota could not confirm that sending is allowed.");
                return true;
            }
            phase = Sending;
            deadline = ticks + 60000;
            if (!call(c, sendId, "turn/start", "{\"threadId\":" + chat::quote(thread) +
                ",\"input\":[{\"type\":\"text\",\"text\":\"Reply with OK.\"}],"
                "\"approvalPolicy\":\"never\",\"sandboxPolicy\":{\"type\":\"readOnly\"}}"))
                close(c, L"Unconfirmed. No automatic resend for this window.");
            return true;
        }
        if (id.rfind("uw-window-send-", 0) == 0) {
            if (id == sendId && (phase == Sending || phase == Confirming)) {
                auto responseTurn = root.at("result").at("turn").at("id").str;
                if (!responseTurn.empty() && turn.empty()) turn = std::move(responseTurn);
                if (root.has("error") || turn.empty())
                    close(c, L"Could not confirm the short message. It will not be resent.");
            }
            return true;
        }
        if (!thread.empty() && (params.at("threadId").str == thread ||
            params.at("thread").at("id").str == thread)) {
            if (root.has("id")) { // No approval, tooling or user input in this private session.
                const auto& requestId = root.at("id");
                auto rid = requestId.type == Json::String ? chat::quote(requestId.str) :
                    std::to_string(static_cast<int64_t>(requestId.number));
                c.send("{\"id\":" + rid +
                    ",\"error\":{\"code\":-32601,\"message\":\"Unavailable in auto-start session\"}}");
            }
            if (method == "turn/started" && phase == Sending)
                turn = params.at("turn").at("id").str;
            if (method == "turn/completed" && phase == Sending) {
                const auto& t = params.at("turn");
                if (!turn.empty() && t.at("id").str != turn) return true;
                if (t.at("status").str == "completed") {
                    completed = true;
                    phase = Confirming;
                    deadline = ticks + 55000;
                    wantRefresh = true;
                    nextPoll = 0;
                    setAutoWindowStatus(L"Message sent. Waiting for a fresh reset time...");
                } else close(c, L"Message did not finish. It will not be resent.");
            }
            return true;
        }
        return false;
    }
};
}
