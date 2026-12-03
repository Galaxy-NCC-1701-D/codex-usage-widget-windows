#include "../src/update_startup.hpp"
#include "../src/update_release.hpp"
#include <cassert>
using namespace uw::updates;
int main() {
    StartupCheck noUpdate;
    assert(noUpdate.begin());
    assert(!noUpdate.begin());
    assert(!noUpdate.canOffer(true, false));
    assert(!noUpdate.canOffer(false, true)); // Later/manual replies must not become startup prompts.
    StartupCheck update;
    assert(!update.canOffer(true, true)); // No run started.
    assert(update.begin());
    assert(update.canOffer(true, true));
    assert(!update.canOffer(true, true));
    assert(!StartupCheck::shouldInstall(true, 101, 100)); // Later/dismissed.
    assert(!StartupCheck::shouldInstall(false, 100, 100)); // Dialog error.
    assert(StartupCheck::shouldInstall(true, 100, 100));
    assert(parseVersion("1.8.0") > parseVersion("1.7.10"));
    assert(!parseVersion("1.8.0-rc.1"));
    auto fakeRelease = [&](const std::string& tag, bool preview, bool digest) {
        std::string response = "{\"tag_name\":\"" + tag + "\",\"draft\":false,\"prerelease\":" +
            (preview ? "true" : "false") + ",\"assets\":[{\"state\":\"uploaded\",\"size\":1900123,"
            "\"name\":\"UsageWidget-Setup-" + tag.substr(1) + "-x64.exe\",\"digest\":" +
            (digest ? "\"sha256:" + std::string(64, 'a') + "\"" : "null") + "}]}";
        return newerRelease(uw::Parser(response).parse(), {1,7,4});
    };
    assert(!fakeRelease("v1.7.4", false, true));
    assert(!fakeRelease("v1.7.3", false, true));
    assert(!fakeRelease("v1.8.0", true, true));
    auto published = fakeRelease("v1.7.10", false, true);
    assert(published && published->digest && published->assetName == "UsageWidget-Setup-1.7.10-x64.exe");
    auto unsignedAsset = fakeRelease("v1.7.10", false, false);
    assert(unsignedAsset && !unsignedAsset->digest); // Notice only; no in-app installer launch.
    StartupCheck failedLookup; assert(failedLookup.begin());
    assert(!failedLookup.canOffer(true, false)); // HTTP/parse errors carry no release.

}
