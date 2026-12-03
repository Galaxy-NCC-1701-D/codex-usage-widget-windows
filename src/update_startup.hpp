#pragma once

namespace uw::updates {
struct StartupCheck {
    bool started = false;
    bool offered = false;
    bool begin() {
        if (started) return false;
        started = true;
        return true;
    }
    bool canOffer(bool startup, bool releaseFound) {
        if (!startup || !started || offered || !releaseFound) return false;
        offered = true;
        return true;
    }
    static bool shouldInstall(bool dialogSucceeded, int choice, int installChoice) {
        return dialogSucceeded && choice == installChoice;
    }
};
}
