#include "../src/chat_protocol.hpp"

#include <array>
#include <cassert>
#include <ctime>
#include <cwchar>

using ULONGLONG = unsigned long long;
using DWORD = unsigned long;
#define ARRAYSIZE(a) (sizeof(a) / sizeof((a)[0]))

// Fake Win32 settings and hash funcs; script the app-server transport below.
std::wstring configPath = L"test-only";
std::map<std::wstring, std::wstring> stored;
bool failStore = false;
bool autoWindowEnabled = false;
bool wantRefresh = false;
std::wstring autoStatus;
void setAutoWindowStatus(const std::wstring& s) { autoStatus = s; }
bool WritePrivateProfileStringW(const wchar_t*, const wchar_t* key, const wchar_t* value, const wchar_t*) {
    if (failStore) return false;
    if (key) stored[key] = value;
    return true;
}
void GetPrivateProfileStringW(const wchar_t*, const wchar_t* key, const wchar_t* fallback,
                              wchar_t* buffer, size_t n, const wchar_t*) {
    std::wcsncpy(buffer, stored.count(key) ? stored[key].c_str() : fallback, n - 1);
    buffer[n-1] = 0;
}
namespace uw::updates {
struct Sha256 {
    std::array<unsigned char,32> bytes{};
    void add(unsigned char* s, DWORD n) { for (DWORD i=0;i<n;++i) bytes[i%32] ^= s[i]; }
    auto finish() const { return bytes; }
};
}
#include "../src/auto_window_windows.hpp"
using namespace uw::auto_window;
struct MockChild {
    std::vector<uw::Json> sent;
    bool send(const std::string& message) { sent.push_back(uw::Parser(message).parse()); return true; }
    auto last() -> uw::Json& { assert(!sent.empty()); return sent.back(); }
    size_t count(const std::string& method) const {
        return std::count_if(sent.begin(), sent.end(), [&](auto& r){return r.at("method").str == method;});
    }
};
static uw::Json parse(const std::string& s) { return uw::Parser(s).parse(); }
static std::string quote(const std::string& s) { return uw::chat::quote(s); }
static uw::Json rate(const std::string& id, int64_t resets, int used, bool allowed = true,
                     std::string account = "test-user") {
    auto s = "{\"id\":" + id + ",\"result\":{\"accountId\":" + quote(account) +
      ",\"ordinaryUsageAllowed\":" + (allowed ? "true" : "false") +
      ",\"rateLimits\":{\"limitId\":\"codex\",\"primary\":{\"windowDurationMins\":300,"
      "\"usedPercent\":" + std::to_string(used) + ",\"resetsAt\":" +
      (resets ? std::to_string(resets) : "null") + "}}}}";
    return parse(s);
}
static void seedExpired(Worker& w, MockChild& c) {
    // Record an active account baseline, then simulate passage of time without sleeping.
    const auto now = std::time(nullptr);
    w.quota(c, rate("1201", now+120, 40), true, "{}", "test", 100);
    bool found = false;
    for (auto& pair : stored) if (pair.first.find(L"-baseline") != std::wstring::npos) {
        pair.second = std::to_wstring(now-1);
        found = true;
    }
    assert(found);
}
static uw::Json open(const std::string& id, const std::string& temporary) {
    return parse("{\"id\":" + quote(id) +
                 ",\"result\":{\"thread\":{\"id\":\"temporary\",\"ephemeral\":" + temporary + "}}}");
}
int main() {
    auto deadline = static_cast<int64_t>(std::time(nullptr))+600;
    {
        Worker w; MockChild c;
        w.quota(c, rate("1001", 0, 0), true, "{}", "test", 100);
        assert(c.sent.empty() && stored.empty()); // Default is off.
        autoWindowEnabled = true;
        seedExpired(w,c);
        w.quota(c, rate("1002", 0, 0, false), true, "{}", "test", 200);
        assert(c.sent.empty()); // Service must explicitly allow the request.
        failStore = true;
        w.quota(c, rate("1003", 0, 0), true, "{}", "test", 300);
        assert(c.sent.empty()); // Persist dedupe guard before sending anything.
        failStore = false;
        w.quota(c, rate("1004", 0, 0), true, "{}", "test", 400);
        assert(c.last().at("method").str == "thread/start");
        assert(c.last().at("params").at("ephemeral").number == 1);
        auto id = c.last().at("id").str;
        w.handle(c, open(id,"true"), true, 420);
        auto quotaId = quote(c.last().at("id").str);
        assert(c.last().at("method").str == "account/rateLimits/read");
        w.handle(c, rate(quotaId, 0, 0), true, 440);
        assert(c.count("turn/start") == 1);
        auto turnId = c.last().at("id").str;
        w.handle(c, parse("{\"id\":" + quote(turnId) +
                          ",\"result\":{\"turn\":{\"id\":\"T1\"}}}"), true, 450);
        w.handle(c, parse(R"({"method":"turn/completed","params":{"threadId":"temporary","turn":{"id":"T1","status":"completed"}}})"),
                 true, 460);
        assert(wantRefresh);
        w.quota(c, rate("1005", deadline, 0), true, "{}", "test", 470);
        assert(c.last().at("method").str == "thread/unsubscribe");
        assert(autoStatus.find(L"Started:") == 0);
    }
    for (int scenario = 0; scenario < 5; ++scenario) {
        stored.clear(); autoWindowEnabled = true;
        Worker w; MockChild c;
        seedExpired(w,c);
        w.quota(c, rate("1004", 0, 0), true, "{}", "test", 400);
        auto id = c.last().at("id").str;
        if (scenario == 3) autoWindowEnabled = false;
        w.handle(c, open(id, scenario == 0 ? "false" : "true"), true, 420);
        if (scenario == 1 || scenario == 2 || scenario == 4) {
            auto quotaId = quote(c.last().at("id").str);
            if (scenario == 4) w.tick(c, 50000); // Late response cannot start a turn.
            w.handle(c, rate(quotaId, scenario == 2 ? deadline : 0, 0, true,
                             scenario == 1 ? "different-account" : "test-user"), true, scenario == 4 ? 50001 : 450);
        }
        assert(c.count("turn/start") == 0); // False ephemeral, switched account, already restarted, disabled, or late.
        autoWindowEnabled = true;
        Worker restarted; MockChild other;
        for (auto& [k,value] : stored) if (k.find(L"-baseline") != std::wstring::npos)
            value = std::to_wstring(std::time(nullptr)-1);
        restarted.quota(other, rate("1005", 0, 0), true, "{}", "test", 600);
        assert(other.sent.empty()); // Persisted guard survives restart.
    }
}
