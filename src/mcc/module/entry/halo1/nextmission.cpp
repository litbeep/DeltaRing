// Halo CE runs no game frames while no level is loaded. In split screen on one PC it then never gets to the next mission
// and stays frozen, so AlphaRing removes that test (https://github.com/WinterSquire/AlphaRing/issues/19).
// Online the test has to stay. Without it the game loads the next mission before the Anniversary engine has unloaded the
// last level, which then closes the new map's file (crash at the next level section, at once in mission 5), and with
// Anniversary graphics the loading and the drawing thread wait for each other forever.
#include "halo1.h"

#include "mcc/module/patch/CPatch.h"

#include <cstring>

namespace Halo1::Entry::NextMission {
    const AlphaRing::Feature s_offsets{"Halo CE split-screen next mission", {OFFSET_HALO1_PF_IDK}};

    void Start(__int64 module, bool online) {
        static const unsigned char removed[6] = {0x90, 0x90, 0x90, 0x90, 0x90, 0x90};
        static unsigned char original[6];

        if (!s_offsets.Available()) return;
        auto test = (void*)(module + OFFSET_HALO1_PF_IDK);
        const bool is_removed = std::memcmp(test, removed, sizeof(removed)) == 0;
        if (is_removed != online) return;
        if (!online) std::memcpy(original, test, sizeof(original));
        CPatch::apply(test, online ? original : removed, sizeof(original));
    }
}
