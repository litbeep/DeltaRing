#pragma once

namespace MCC::Online {
    bool Initialize();            // from MCC::Initialize: resolve the two MCC offsets; Windows Store build or missing offset: everything here stays off
    void Tick();                  // from Render::ImGui::Render, every frame, before the overlay's early return
    int  Halo1Players();          // 0 = leave the game alone, else 3 or 4
    bool SetHalo1Players(int n);  // 0, 3 or 4; refused in a mission and when off
    void ImGuiContext();          // small window "Online Co-op", menu entry next to the others in CMCCContext
}
