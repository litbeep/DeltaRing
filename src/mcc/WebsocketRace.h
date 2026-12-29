#pragma once

namespace MCC::WebsocketRace {
    void Initialize(); // from MCC::Initialize: waits for connect_impl to store the websocket thread before shutdown checks it
}
