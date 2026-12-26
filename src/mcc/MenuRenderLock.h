#pragma once

namespace MCC::MenuRenderLock {
    void Initialize(); // from MCC::Initialize: serializes Scaleform rendering and texture uploads on the shared deferred D3D11 context
}
