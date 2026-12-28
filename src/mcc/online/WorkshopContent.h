#pragma once

namespace MCC::Online::WorkshopContent {
    void Initialize();

    // Whether everybody has what the map with this GUID needs. If not, MCC has told the player, and the launch has to stop.
    bool Ready(void* ui, const void* map);
}
