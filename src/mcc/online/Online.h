#pragma once

namespace MCC::Online {
    bool Initialize();            // from MCC::Initialize: resolve the two MCC offsets; Windows Store build or missing offset: everything here stays off
    void Tick();                  // from Render::ImGui::Render, every frame, before the overlay's early return
    int  Halo1Override();          // for the bench: 0 = automatic (default), 2 = leave the game alone, 3 or 4 = that many players
    bool SetHalo1Override(int n);  // 0, 2, 3 or 4; refused in a mission and when off
    void Notice(const char* text, int ms); // any thread: shows a short message near the top of the screen
    bool NoticeShown();                    // render thread: whether a notice is currently active
    void DrawNotice();                     // render thread: draws the active notice
}
