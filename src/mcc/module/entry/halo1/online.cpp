#include "halo1.h"

#include "common.h"
#include "mcc/CGameManager.h"
#include "mcc/online/Halo1PlayerProbe.h"
#include "mcc/online/Online.h"
#include "mcc/online/TickLink.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace Halo1::Entry::Online {
    EntryFeature("Halo CE online co-op with more than 2 players",
                 OFFSET_HALO1_PF_4PLAYERS,
                 OFFSET_HALO1_PF_SCRIPT_EVENT_ID,
                 OFFSET_HALO1_PF_SCRIPT_EVENT_FIRE,
                 OFFSET_HALO1_PV_COOP_CLIENT_QUEUE,
                 OFFSET_HALO1_PV_COOP_HOST_QUEUE,
                 OFFSET_HALO1_PV_COOP_TICKS,
                 OFFSET_HALO1_PV_COOP_NEXT_TICK,
                 OFFSET_HALO1_PV_COOP_SEND_SKIN,
                 OFFSET_HALO1_PV_COOP_PARTNER,
                 OFFSET_HALO1_PV_COOP_HOST_ID,
                 OFFSET_HALO1_PV_COOP_SESSION,
                 OFFSET_HALO1_PV_COOP_SESSIONS,
                 OFFSET_HALO1_PV_COOP_OWNED_PLAYER,
                 OFFSET_HALO1_PV_COOP_TICK_MESSAGE,
                 OFFSET_HALO1_PV_COOP_INPUT,
                 OFFSET_HALO1_PV_COOP_GAME_OPTIONS,
                 OFFSET_HALO1_PV_COOP_READY,
                 OFFSET_HALO1_PV_COOP_FLOW,
                 OFFSET_HALO1_PV_COOP_QUIT,
                 OFFSET_HALO1_PV_PLAYER_COUNT,
                 OFFSET_HALO1_PV_GAME_TIME,
                 OFFSET_HALO1_PV_RANDOM_SEED);

    namespace TickLink = MCC::Online::TickLink;
    namespace Halo1Probe = MCC::Online::Halo1Probe;

    namespace {
        constexpr int kChannel = 1102;
        constexpr int kMaxRecvPerService = 64;
        constexpr int kMaxFeedPerFrame = 30;
        constexpr uint64_t kStatusIntervalMs = 5000;
        constexpr uint64_t kSilenceWarnMs = 5000;
        constexpr uint64_t kStartDelayMs = 1000;
        constexpr uint64_t kStartTimeoutMs = 20000; // the engine's own limit for client 1
        constexpr uint64_t kPauseLogMs = 250;

        using EventIdFn = int(__fastcall*)(uintptr_t, const char*);
        using FireEventFn = int64_t(__fastcall*)(uintptr_t, int, void*);

        struct OutPacket {
            uint64_t to = 0;
            uint8_t data[TickLink::kMaxPacket]{};
            int size = 0;
        };

        struct InPacket {
            uint64_t from = 0;
            uint8_t data[TickLink::kMaxPacket]{};
            int size = 0;
        };

        std::atomic<uint64_t> s_generation{0};
        std::atomic<uint64_t> s_matchmake_done_ms{0};
        std::atomic<bool> s_start_fired{false};

        struct Extras {
            uint32_t mask = 0;
            uint8_t actions[2][48]{};
        };

        std::mutex s_mutex;
        uint64_t s_seen_gen = 0;
        uintptr_t s_seen_base = 0;
        TickLink::Host s_host_link;
        TickLink::Client s_client_link;
        // Client: extras keyed by tick index for ticks sitting in the engine queue (no room in its 108-byte records).
        std::map<int, Extras> s_extras;
        // Extras belonging to the tick being simulated right now.
        Extras s_tick_extras;
        uint32_t s_nonce = 1;
        uint64_t s_first_recv_ms = 0;
        uint64_t s_last_status_ms = 0;
        uint64_t s_last_silence_ms = 0;
        uint64_t s_last_reject_ms = 0;
        int s_desync_count = 0;
        int s_desync_tick = -1;
        int s_last_sum_tick = -1;
        bool s_logged_first_push = false;
        bool s_logged_first_recv = false;
        bool s_logged_first_ack[TickLink::kMaxClients]{};
        bool s_logged_first_input[TickLink::kMaxPlayers]{};
        bool s_logged_caught_up = false;
        bool s_logged_index_mismatch = false;
        bool s_logged_partner_warn = false;
        bool s_start_done = false;
        uint64_t s_start_wait_since = 0;
        uint64_t s_pause_since = 0;
        bool s_left_with_host = false;

        template<class T>
        T pre_read(uintptr_t address, T fallback) {
            T value{};
            SIZE_T done = 0;
            return address && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address),
                                                &value, sizeof(value), &done) && done == sizeof(value)
                ? value
                : fallback;
        }

        // How many players this mission has when the mod takes over, else 0. MCC gives every machine the same list of machines
        // before the mission is set up. One player per machine, until split-screen works online too.
        int Players(uintptr_t base) {
            if (!base)
                return 0;
            int ov = MCC::Online::Halo1Override();
            if (ov != 0)
                return (ov == 2) ? 0 : ov;
            uint32_t mode = pre_read<uint32_t>(base + OFFSET_HALO1_PV_COOP_GAME_OPTIONS + 12, 0);
            if (mode != 1) // campaign
                return 0;
            uint32_t machines = pre_read<uint32_t>(base + OFFSET_HALO1_PV_COOP_GAME_OPTIONS + 232, 0);
            return (machines == 3 || machines == 4) ? static_cast<int>(machines) : 0;
        }

        bool Active();

        uint32_t MakeNonce() {
            static std::atomic<uint32_t> counter{1};
            uint64_t t = GetTickCount64();
            uint32_t n = static_cast<uint32_t>(t ^ (t >> 32))
                       ^ (GetCurrentProcessId() * 2654435761u)
                       ^ (GetCurrentThreadId() * 40503u)
                       ^ (counter.fetch_add(1, std::memory_order_relaxed) * 1664525u);
            return n ? n : 1u;
        }

        // Caller must hold s_mutex.
        void SyncGenerationLocked(uintptr_t base) {
            uint64_t gen = s_generation.load(std::memory_order_acquire);
            // EntrySet::update can re-hook at a new base without calling on_remove.
            if (gen == s_seen_gen && base == s_seen_base)
                return;
            s_seen_gen = gen;
            s_seen_base = base;
            s_host_link.Reset();
            s_nonce = MakeNonce();
            s_client_link.Reset(s_nonce, 1);
            s_extras.clear();
            s_tick_extras = {};
            s_first_recv_ms = 0;
            s_last_status_ms = 0;
            s_last_silence_ms = 0;
            s_last_reject_ms = 0;
            s_desync_count = 0;
            s_desync_tick = -1;
            s_last_sum_tick = -1;
            s_logged_first_push = false;
            s_logged_first_recv = false;
            for (bool& b : s_logged_first_ack)
                b = false;
            for (bool& b : s_logged_first_input)
                b = false;
            s_logged_caught_up = false;
            s_logged_index_mismatch = false;
            s_logged_partner_warn = false;
            s_start_done = false;
            s_start_wait_since = 0;
            s_pause_since = 0;
            s_left_with_host = false;
            s_start_fired = false;
            s_matchmake_done_ms = 0;
        }

        int ClientId(uintptr_t base) {
            if (!base)
                return -1;
            uintptr_t holder = pre_read<uintptr_t>(base + OFFSET_HALO1_PV_COOP_SESSIONS, 0);
            int32_t n = holder ? pre_read<int32_t>(holder + 24, 0) : 0;
            if (n <= 0)
                return -1;
            uintptr_t list = pre_read<uintptr_t>(holder + 16, 0);
            uintptr_t session = list ? pre_read<uintptr_t>(list, 0) : 0;
            uintptr_t transport = session ? pre_read<uintptr_t>(session + 48, 0) : 0;
            uintptr_t peers = transport ? pre_read<uintptr_t>(transport + 72, 0) : 0;
            int32_t local = transport ? pre_read<int32_t>(transport + 48, -1) : -1;
            if (!peers || local < 0)
                return -1;
            return pre_read<int32_t>(peers + 280ull * static_cast<size_t>(local) + 8, -1);
        }

        std::string FormatPos(uintptr_t base, unsigned player_index) {
            auto reader = [](uintptr_t address, void* output, size_t size) {
                SIZE_T done = 0;
                return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address),
                                         output, size, &done) && done == size;
            };
            float p[3] = {};
            if (!Halo1Probe::PlayerPosition(base, reader, player_index, p))
                return "null";
            char buf[64];
            std::snprintf(buf, sizeof(buf), "(%.3f,%.3f,%.3f)", p[0], p[1], p[2]);
            return buf;
        }

        void ApplyPlayerCount(uintptr_t base, const char* where) {
            int target = Players(base);
            // Offline (no client number) an override must not add players to a solo or split-screen game.
            if (!base || target < 3 || target > 4 || ClientId(base) < 0)
                return;
            auto* count = reinterpret_cast<uint16_t*>(base + OFFSET_HALO1_PV_PLAYER_COUNT);
            uint16_t was = *count;
            if (was == 0 || was >= static_cast<uint16_t>(target))
                return;
            *count = static_cast<uint16_t>(target);
            LOG_INFO("[CR] force-count at {}: {} -> {}", where, was, target);
        }

        void ApplyOwnedPlayer(uintptr_t base, const char* where) {
            int idx = ClientId(base);
            if (!base || idx < 0 || idx > 3)
                return;
            auto* role = reinterpret_cast<int32_t*>(base + OFFSET_HALO1_PV_COOP_OWNED_PLAYER);
            if (*role == idx)
                return;
            int32_t was = *role;
            *role = idx;
            LOG_INFO("[CR] owner-index at {}: role {} -> {}", where, was, idx);
        }

        void Service(uintptr_t base);
    }

    Halo1Entry(entry_tick_append, OFFSET_HALO1_PF_TICK_APPEND, uintptr_t, tick_append, uintptr_t array, const void* record) {
        uintptr_t ret = ((tick_append_t)entry_tick_append.m_pOriginal)(array, record);
        if (!Active())
            return ret;

        uintptr_t base = entry_tick_append.m_target ? static_cast<uintptr_t>(entry_tick_append.m_target - entry_tick_append.m_offset) : 0;
        if (!base || !record || array != base + OFFSET_HALO1_PV_COOP_HOST_QUEUE)
            return ret;
        if (ClientId(base) != 0)
            return ret;

        TickLink::Tick tick{};
        std::memcpy(&tick, record, TickLink::kRecordSize);
        tick.seed = *reinterpret_cast<uint32_t*>(base + OFFSET_HALO1_PV_RANDOM_SEED);

        bool ok = true;
        bool log_first = false;
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            SyncGenerationLocked(base);
            // State ticks (checkpoint, restart, cutscene) carry no player actions.
            if (tick.state == 0) {
                tick.mask = s_tick_extras.mask;
                std::memcpy(tick.extra, s_tick_extras.actions, sizeof(tick.extra));
            }
            ok = s_host_link.Push(tick);
            if (!s_logged_first_push) {
                s_logged_first_push = true;
                log_first = true;
            }
        }
        if (log_first)
            LOG_INFO("[CT] first tick pushed index={} seed={:#x}", tick.index, tick.seed);
        if (!ok)
            LOG_INFO("[CT] host tick index jump; restarted at index={}", tick.index);
        return ret;
    }

    static uintptr_t ModuleBase() {
        // Entry::remove clears m_target but leaves m_offset untouched.
        return entry_tick_append.m_target ? static_cast<uintptr_t>(entry_tick_append.m_target - entry_tick_append.m_offset) : 0;
    }

    namespace {
        bool Active() {
            return Players(ModuleBase()) != 0;
        }
    }

    Halo1Entry(entry_coop_frame, OFFSET_HALO1_PF_COOP_FRAME, char, coop_frame, uintptr_t a1, uintptr_t a2, uintptr_t a3) {
        uintptr_t base = ModuleBase();
        int players = Players(base);
        if (players == 0)
            return ((coop_frame_t)entry_coop_frame.m_pOriginal)(a1, a2, a3);

        auto append_orig = (tick_append_t)entry_tick_append.m_pOriginal;
        int id = base ? ClientId(base) : -1;
        bool session_exists = base && (*reinterpret_cast<uintptr_t*>(base + OFFSET_HALO1_PV_COOP_SESSION) != 0);
        if (id == 0 && session_exists) {
            uint64_t now = GetTickCount64();
            bool pause = false;
            uint64_t paused_ms = 0;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                SyncGenerationLocked(base);
                pause = s_host_link.ShouldWait(now);
                if (pause && s_pause_since == 0) {
                    s_pause_since = now;
                } else if (!pause && s_pause_since != 0) {
                    paused_ms = now - s_pause_since;
                    s_pause_since = 0;
                }
            }
            // The engine clears this byte itself when client 1 is too far behind, and then runs no ticks this frame.
            if (pause)
                *reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_FLOW) = 0;
            // A machine that is a bit too slow causes many short pauses.
            if (paused_ms >= kPauseLogMs)
                LOG_INFO("[CT] host waited {} ms for a client that fell behind", paused_ms);

            auto* ready_ptr = reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_READY);
            uint8_t ready_before = *ready_ptr;
            char ret = ((coop_frame_t)entry_coop_frame.m_pOriginal)(a1, a2, a3);
            uint8_t ready_after = *ready_ptr;

            // The engine only waits for client 1. Taking its byte back makes it wait for the others too; it sets it again next frame.
            // Once per load: after a restart or checkpoint a slower machine catches up instead.
            bool hold_start = false;
            bool log_start_ready = false;
            bool log_start_timeout = false;
            uint64_t waited_ms = 0;
            int ready_count = 0;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                SyncGenerationLocked(base);
                if (!s_start_done && ready_before == 0) {
                    if (s_start_wait_since == 0)
                        s_start_wait_since = now;
                    if (ready_after != 0) {
                        uint64_t after_now = GetTickCount64();
                        ready_count = s_host_link.ReadyCount(after_now);
                        waited_ms = (after_now >= s_start_wait_since) ? (after_now - s_start_wait_since) : 0;
                        if (ready_count >= players - 1) {
                            s_start_done = true;
                            log_start_ready = true;
                        } else if (waited_ms >= kStartTimeoutMs) {
                            s_start_done = true;
                            log_start_timeout = true;
                        } else {
                            hold_start = true;
                        }
                    }
                }
            }
            if (hold_start)
                *ready_ptr = 0;
            if (log_start_ready)
                LOG_INFO("[CT] start: all {} machines ready after {} ms", players, waited_ms);
            if (log_start_timeout)
                LOG_INFO("[CT] start: gave up after {} ms, {} of {} clients ready", waited_ms, ready_count, players - 1);
            return ret;
        }
        if (base && append_orig && id >= 1 && session_exists) {
            // Prevent the extra client from sending the skin message to peer -1.
            if (id >= 2)
                *reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_SEND_SKIN) = 0;

            int queue_count = *reinterpret_cast<int*>(base + OFFSET_HALO1_PV_COOP_CLIENT_QUEUE + 8);
            int to_pop = kMaxFeedPerFrame - queue_count;
            std::vector<TickLink::Tick> popped;
            bool log_caught_up = false;
            uint64_t caught_up_ms = 0;
            int cu_next = 0;
            int cu_queue = queue_count;

            if (to_pop > 0) {
                popped.reserve(static_cast<size_t>(to_pop));
                std::lock_guard<std::mutex> lock(s_mutex);
                SyncGenerationLocked(base);
                for (int i = 0; i < to_pop && !s_logged_index_mismatch; ++i) {
                    TickLink::Tick t{};
                    if (!s_client_link.Pop(t))
                        break;
                    popped.push_back(t);
                }
            }

            bool mismatch = false;
            int mismatch_got = 0;
            int mismatch_expected = 0;
            int fed = 0;
            for (const auto& t : popped) {
                int expected = *reinterpret_cast<int*>(base + OFFSET_HALO1_PV_COOP_NEXT_TICK);
                if (t.index != expected) {
                    mismatch = true;
                    mismatch_got = t.index;
                    mismatch_expected = expected;
                    break;
                }
                // Only the first 108 bytes are the engine's record.
                append_orig(base + OFFSET_HALO1_PV_COOP_CLIENT_QUEUE, &t);
                ++(*reinterpret_cast<int*>(base + OFFSET_HALO1_PV_COOP_TICKS));
                ++(*reinterpret_cast<int*>(base + OFFSET_HALO1_PV_COOP_NEXT_TICK));
                ++fed;
            }

            if (mismatch) {
                bool log_once = false;
                {
                    std::lock_guard<std::mutex> lock(s_mutex);
                    if (!s_logged_index_mismatch) {
                        s_logged_index_mismatch = true;
                        log_once = true;
                    }
                }
                if (log_once)
                    LOG_INFO("[CT] tick index mismatch got={} expected={}; stopped feeding",
                             mismatch_got, mismatch_expected);
            }

            cu_queue = *reinterpret_cast<int*>(base + OFFSET_HALO1_PV_COOP_CLIENT_QUEUE + 8);
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                SyncGenerationLocked(base);
                for (int i = 0; i < fed; ++i) {
                    const auto& t = popped[static_cast<size_t>(i)];
                    if (t.mask == 0)
                        continue;
                    Extras ex{};
                    ex.mask = t.mask;
                    std::memcpy(ex.actions, t.extra, sizeof(ex.actions));
                    s_extras[t.index] = ex;
                }
                if (s_first_recv_ms != 0 && !s_logged_caught_up &&
                    s_client_link.waiting() == 0 && cu_queue < 16) {
                    s_logged_caught_up = true;
                    log_caught_up = true;
                    caught_up_ms = GetTickCount64() - s_first_recv_ms;
                    cu_next = s_client_link.next();
                }
            }
            if (log_caught_up)
                LOG_INFO("[CT] caught up after {} ms (next={} queue={} fed={})",
                         caught_up_ms, cu_next, cu_queue, fed);
        }

        return ((coop_frame_t)entry_coop_frame.m_pOriginal)(a1, a2, a3);
    }

    Halo1Entry(entry_coop_send_input, OFFSET_HALO1_PF_COOP_SEND_INPUT, void, coop_send_input) {
        if (!Active()) {
            ((coop_send_input_t)entry_coop_send_input.m_pOriginal)();
            return;
        }
        uintptr_t base = ModuleBase();
        int id = ClientId(base);
        if (base && id >= 1) {
            uint8_t action[TickLink::kActionSize]{};
            std::memcpy(action, reinterpret_cast<const void*>(base + OFFSET_HALO1_PV_COOP_INPUT), sizeof(action));
            // Drop the leftover byte and menu/back buttons, matching the engine.
            action[24] = 0;
            action[30] = 0;
            action[31] = 0;
            std::lock_guard<std::mutex> lock(s_mutex);
            SyncGenerationLocked(base);
            s_client_link.SetAction(id, action);
        }
        // Client 1 must still call the original: its message carries flow-control confirmations to the host.
        if (id >= 2)
            return;
        ((coop_send_input_t)entry_coop_send_input.m_pOriginal)();
    }

    Halo1Entry(entry_coop_message, OFFSET_HALO1_PF_COOP_MESSAGE, void, coop_message,
               uintptr_t self, uintptr_t a2, int message, uintptr_t a4, uintptr_t a5) {
        if (Active()) {
            uintptr_t base = ModuleBase();
            // Engine tick messages only carry two players; every client receives ticks on the mod's channel instead.
            if (base && message == *reinterpret_cast<int*>(base + OFFSET_HALO1_PV_COOP_TICK_MESSAGE) &&
                ClientId(base) >= 1)
                return;
        }
        ((coop_message_t)entry_coop_message.m_pOriginal)(self, a2, message, a4, a5);
    }

    Halo1Entry(entry_coop_tick_pop, OFFSET_HALO1_PF_COOP_TICK_POP, int64_t, coop_tick_pop, void* out) {
        if (!Active())
            return ((coop_tick_pop_t)entry_coop_tick_pop.m_pOriginal)(out);

        uintptr_t base = ModuleBase();
        if (base && ClientId(base) >= 1) {
            int count = *reinterpret_cast<int*>(base + OFFSET_HALO1_PV_COOP_CLIENT_QUEUE + 8);
            if (count > 0) {
                uintptr_t data = *reinterpret_cast<uintptr_t*>(base + OFFSET_HALO1_PV_COOP_CLIENT_QUEUE);
                TickLink::Tick front{};
                SIZE_T done = 0;
                if (data && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(data),
                                              &front, TickLink::kRecordSize, &done) &&
                    done == TickLink::kRecordSize) {
                    if (front.state == 0) {
                        uint32_t seed = *reinterpret_cast<uint32_t*>(base + OFFSET_HALO1_PV_RANDOM_SEED);
                        if (front.seed != seed) {
                            bool first = false;
                            {
                                std::lock_guard<std::mutex> lock(s_mutex);
                                SyncGenerationLocked(base);
                                ++s_desync_count;
                                if (s_desync_tick < 0) {
                                    s_desync_tick = front.index;
                                    first = true;
                                }
                            }
                            if (first)
                                LOG_INFO("[CT] DESYNC tick={} expected_seed={:#x} actual_seed={:#x}",
                                         front.index, front.seed, seed);
                        }
                    }

                    std::lock_guard<std::mutex> lock(s_mutex);
                    SyncGenerationLocked(base);
                    auto it = s_extras.find(front.index);
                    s_tick_extras = (it != s_extras.end()) ? it->second : Extras{};
                    // State ticks leave the queue elsewhere, so older entries can remain.
                    s_extras.erase(s_extras.begin(), s_extras.upper_bound(front.index));
                }
            }
        }

        return ((coop_tick_pop_t)entry_coop_tick_pop.m_pOriginal)(out);
    }

    Halo1Entry(entry_coop_tick_actions, OFFSET_HALO1_PF_COOP_TICK_ACTIONS, char, coop_tick_actions, char* slots, uint32_t* mask) {
        if (!Active())
            return ((coop_tick_actions_t)entry_coop_tick_actions.m_pOriginal)(slots, mask);

        {
            std::lock_guard<std::mutex> lock(s_mutex);
            s_tick_extras = {};
        }

        // On a client this calls coop_tick_pop, so do not hold s_mutex across it.
        char ret = ((coop_tick_actions_t)entry_coop_tick_actions.m_pOriginal)(slots, mask);

        uintptr_t base = ModuleBase();
        if (!base)
            return ret;

        uintptr_t time_ptr = *reinterpret_cast<uintptr_t*>(base + OFFSET_HALO1_PV_GAME_TIME);
        int tick = time_ptr ? pre_read<int>(time_ptr + 12, -1) : -1;

        int id = ClientId(base);
        bool log_first_input[TickLink::kMaxPlayers]{};
        if (id == 0) {
            uint64_t now = GetTickCount64();
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                SyncGenerationLocked(base);
                for (int player = 1; player < TickLink::kMaxPlayers; ++player) {
                    const uint8_t* action = s_host_link.Action(player, now);
                    if (!action)
                        continue;
                    std::memcpy(slots + TickLink::kActionSize * player, action, TickLink::kActionSize);
                    *mask |= (1u << player);
                    if (player >= 2) {
                        s_tick_extras.mask |= (1u << player);
                        std::memcpy(s_tick_extras.actions[player - 2], action, TickLink::kActionSize);
                    }
                    if (!s_logged_first_input[player]) {
                        s_logged_first_input[player] = true;
                        log_first_input[player] = true;
                    }
                }
            }
            for (int player = 1; player < TickLink::kMaxPlayers; ++player) {
                if (log_first_input[player])
                    LOG_INFO("[CT] first input applied for player={} tick={}", player, tick);
            }
        } else if (id >= 1) {
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                SyncGenerationLocked(base);
                for (int player = 2; player < TickLink::kMaxPlayers; ++player) {
                    if ((s_tick_extras.mask & (1u << player)) == 0)
                        continue;
                    std::memcpy(slots + TickLink::kActionSize * player, s_tick_extras.actions[player - 2],
                                TickLink::kActionSize);
                    *mask |= (1u << player);
                    if (!s_logged_first_input[player]) {
                        s_logged_first_input[player] = true;
                        log_first_input[player] = true;
                    }
                }
            }
            for (int player = 2; player < TickLink::kMaxPlayers; ++player) {
                if (log_first_input[player])
                    LOG_INFO("[CT] first input applied for player={} tick={}", player, tick);
            }
        }

        if (tick < 0 || (tick % 150) != 0)
            return ret;

        {
            std::lock_guard<std::mutex> lock(s_mutex);
            SyncGenerationLocked(base);
            if (tick == s_last_sum_tick)
                return ret;
            s_last_sum_tick = tick;
        }

        uint32_t seed = *reinterpret_cast<uint32_t*>(base + OFFSET_HALO1_PV_RANDOM_SEED);
        LOG_INFO("[CT] sum tick={} seed={:#x} p0={} p1={} p2={}",
                 tick, seed, FormatPos(base, 0), FormatPos(base, 1), FormatPos(base, 2));
        return ret;
    }

    Halo1Entry(entry_coop_setup, OFFSET_HALO1_PF_COOP_SETUP, void, coop_setup, uintptr_t a1, uintptr_t a2, int a3, char a4, char a5) {
        ((coop_setup_t)entry_coop_setup.m_pOriginal)(a1, a2, a3, a4, a5);
        if (!Active())
            return;
        uintptr_t base = ModuleBase();
        // The engine has just written its hard 2; raise it and bind the owned player before creation.
        ApplyPlayerCount(base, "setup");
        ApplyOwnedPlayer(base, "setup");
    }

    Halo1Entry(entry_coop_create_players, OFFSET_HALO1_PF_COOP_CREATE_PLAYERS, void, coop_create_players) {
        if (Active()) {
            uintptr_t base = ModuleBase();
            ApplyPlayerCount(base, "campaign-create");
            ApplyOwnedPlayer(base, "campaign-create");
        }
        ((coop_create_players_t)entry_coop_create_players.m_pOriginal)();
    }

    Halo1Entry(entry_transport_pump, OFFSET_HALO1_PF_TRANSPORT_PUMP, void, transport_pump, uintptr_t self) {
        ((transport_pump_t)entry_transport_pump.m_pOriginal)(self);
        if (!Active())
            return;
        Service(ModuleBase());
    }

    Halo1Entry(entry_matchmake, OFFSET_HALO1_PF_MATCHMAKE, void, matchmake, uintptr_t a1, uintptr_t a2) {
        if (Active()) {
            // A new load resets first, so that it can't wipe the time noted below.
            std::lock_guard<std::mutex> lock(s_mutex);
            SyncGenerationLocked(ModuleBase());
        }
        ((matchmake_t)entry_matchmake.m_pOriginal)(a1, a2);
        if (!Active())
            return;
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            SyncGenerationLocked(ModuleBase());
        }
        s_start_fired.store(false);
        s_matchmake_done_ms.store(GetTickCount64(), std::memory_order_release);
    }

    namespace {
        void Service(uintptr_t base) {
            auto* manager = GameManager();
            if (!manager || !manager->table || !manager->table->network_recv || !manager->table->network_send)
                return;
            if (!base)
                return;

            std::vector<InPacket> incoming;
            incoming.reserve(8);
            for (int i = 0; i < kMaxRecvPerService; ++i) {
                char buf[TickLink::kMaxPacket]{};
                __int64 from = 0;
                __int64 len = manager->table->network_recv(
                    manager, buf, static_cast<int>(sizeof(buf)), &from, kChannel);
                if (len <= 0)
                    break;
                if (len <= TickLink::kMaxPacket) {
                    InPacket pkt{};
                    pkt.from = static_cast<uint64_t>(from);
                    pkt.size = static_cast<int>(len);
                    std::memcpy(pkt.data, buf, static_cast<size_t>(len));
                    incoming.push_back(pkt);
                }
            }

            int id = ClientId(base);
            int count = Players(base);
            uint64_t now = GetTickCount64();
            bool session_exists = (*reinterpret_cast<uintptr_t*>(base + OFFSET_HALO1_PV_COOP_SESSION) != 0);
            std::vector<OutPacket> outgoing;

            if (id == 0) {
                bool leaving = (*reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_QUIT) != 0);
                bool log_partner_warn = false;
                int partner = *reinterpret_cast<int*>(base + OFFSET_HALO1_PV_COOP_PARTNER);
                bool log_first_ack[TickLink::kMaxClients]{};
                int first_ack_next[TickLink::kMaxClients]{};
                bool log_status = false;
                int st_end = 0;
                TickLink::Ack rejected{};
                struct PeerSnap { bool connected; int next; uint64_t age_ms; };
                PeerSnap peer_snaps[TickLink::kMaxClients]{};

                {
                    std::lock_guard<std::mutex> lock(s_mutex);
                    SyncGenerationLocked(base);

                    if (session_exists && !s_logged_partner_warn && partner != 1) {
                        s_logged_partner_warn = true;
                        log_partner_warn = true;
                    }

                    for (const auto& pkt : incoming) {
                        TickLink::Ack ack{};
                        if (pkt.size >= static_cast<int>(sizeof(ack)))
                            std::memcpy(&ack, pkt.data, sizeof(ack));
                        if (!s_host_link.OnAck(pkt.from, pkt.data, static_cast<size_t>(pkt.size), count, now)) {
                            if (now - s_last_reject_ms >= kStatusIntervalMs) {
                                s_last_reject_ms = now;
                                rejected = ack;
                            }
                        } else {
                            if (ack.client < TickLink::kMaxClients && !s_logged_first_ack[ack.client]) {
                                s_logged_first_ack[ack.client] = true;
                                log_first_ack[ack.client] = true;
                                first_ack_next[ack.client] = ack.next;
                            }
                        }
                    }

                    s_host_link.Service(now, session_exists, leaving, [&](uint64_t to, const void* data, int size) {
                        if (size <= 0 || size > TickLink::kMaxPacket)
                            return;
                        OutPacket out{};
                        out.to = to;
                        out.size = size;
                        std::memcpy(out.data, data, static_cast<size_t>(size));
                        outgoing.push_back(out);
                    });

                    if (now >= s_last_status_ms && now - s_last_status_ms >= kStatusIntervalMs) {
                        s_last_status_ms = now;
                        log_status = true;
                        st_end = s_host_link.end();
                        for (int c = 1; c < TickLink::kMaxClients; ++c) {
                            const auto& p = s_host_link.peer(c);
                            peer_snaps[c].connected = p.connected;
                            peer_snaps[c].next = p.next;
                            peer_snaps[c].age_ms = (p.connected && now >= p.heard) ? (now - p.heard) : 0;
                        }
                    }
                }

                for (const auto& out : outgoing) {
                    manager->table->network_send(
                        manager, static_cast<__int64>(out.to),
                        reinterpret_cast<CGameManager::NetworkDataHeader*>(const_cast<uint8_t*>(out.data)),
                        static_cast<unsigned int>(out.size), kChannel);
                }

                if (rejected.magic)
                    LOG_INFO("[CT] ignored a packet: magic={:#x} version={} client={} count={} (ours: version={} count={})",
                             rejected.magic, rejected.version, rejected.client, rejected.count, TickLink::kVersion, count);

                if (log_partner_warn)
                    LOG_INFO("[CT] engine partner is client {}; every client gets its ticks from the mod's channel, so this makes no difference",
                             partner);

                for (int c = 1; c < TickLink::kMaxClients; ++c) {
                    if (log_first_ack[c])
                        LOG_INFO("[CT] first ack from client={} next={}", c, first_ack_next[c]);
                }

                if (log_status) {
                    std::string peers_str;
                    for (int c = 1; c < TickLink::kMaxClients; ++c) {
                        if (!peer_snaps[c].connected)
                            continue;
                        char buf[64];
                        std::snprintf(buf, sizeof(buf), " c%d=(next=%d,age=%llums)",
                                      c, peer_snaps[c].next, static_cast<unsigned long long>(peer_snaps[c].age_ms));
                        peers_str += buf;
                    }
                    LOG_INFO("[CT] status host end={}{}", st_end, peers_str);
                }
                return;
            }

            if (id >= 1) {
                uint64_t host_id = *reinterpret_cast<uint64_t*>(base + OFFSET_HALO1_PV_COOP_HOST_ID);
                uint64_t mm_done = s_matchmake_done_ms.load(std::memory_order_acquire);
                int engine_queue = *reinterpret_cast<int*>(base + OFFSET_HALO1_PV_COOP_CLIENT_QUEUE + 8);
                bool ready = session_exists && (*reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_READY) != 0);
                bool quit_zero = (*reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_QUIT) == 0);

                bool log_first_recv = false;
                uint32_t first_recv_nonce = 0;
                bool log_silence = false;
                uint64_t silence_ms = 0;
                bool fire_start = false;
                bool leave_now = false;
                uint64_t first_recv_ms_snap = 0;
                bool log_status = false;
                bool st_started = false;
                int st_next = 0;
                int st_waiting = 0;
                int st_desync = 0;
                uint64_t st_age_ms = 0;

                {
                    std::lock_guard<std::mutex> lock(s_mutex);
                    SyncGenerationLocked(base);

                    for (const auto& pkt : incoming)
                        s_client_link.OnTicks(pkt.data, static_cast<size_t>(pkt.size), now);
                    // The host's keepalives carry no ticks and arrive earlier.
                    if (!s_logged_first_recv && s_client_link.waiting() > 0) {
                        s_logged_first_recv = true;
                        s_first_recv_ms = now;
                        log_first_recv = true;
                        first_recv_nonce = s_nonce;
                    }

                    if (host_id != 0) {
                        s_client_link.Service(now, id, count, ready, [&](const void* data, int size) {
                            if (size <= 0 || size > TickLink::kMaxPacket)
                                return;
                            OutPacket out{};
                            out.to = host_id;
                            out.size = size;
                            std::memcpy(out.data, data, static_cast<size_t>(size));
                            outgoing.push_back(out);
                        });
                    }

                    uint64_t heard = s_client_link.heard();
                    if (heard != 0 && now >= heard && now - heard > kSilenceWarnMs &&
                        now >= s_last_silence_ms && now - s_last_silence_ms >= kSilenceWarnMs) {
                        s_last_silence_ms = now;
                        log_silence = true;
                        silence_ms = now - heard;
                    }

                    // Client 1 is started by the engine; only extra clients need Request_StartGame.
                    if (id >= 2 && s_client_link.started() && !session_exists && mm_done != 0 &&
                        now >= mm_done && now - mm_done >= kStartDelayMs && !s_start_fired.load()) {
                        s_start_fired = true;
                        fire_start = true;
                        first_recv_ms_snap = s_first_recv_ms;
                    }

                    // The host's quit event is sent once and sometimes misses a client, which then stays until its connection times out.
                    if (session_exists && quit_zero && s_client_link.leaving() && !s_left_with_host) {
                        s_left_with_host = true;
                        leave_now = true;
                    }

                    if (now >= s_last_status_ms && now - s_last_status_ms >= kStatusIntervalMs) {
                        s_last_status_ms = now;
                        log_status = true;
                        st_started = s_client_link.started();
                        st_next = s_client_link.next();
                        st_waiting = static_cast<int>(s_client_link.waiting());
                        st_desync = s_desync_count;
                        st_age_ms = (heard != 0 && now >= heard) ? (now - heard) : 0;
                    }
                }

                for (const auto& out : outgoing) {
                    manager->table->network_send(
                        manager, static_cast<__int64>(out.to),
                        reinterpret_cast<CGameManager::NetworkDataHeader*>(const_cast<uint8_t*>(out.data)),
                        static_cast<unsigned int>(out.size), kChannel);
                }

                if (log_first_recv)
                    LOG_INFO("[CT] first tick received from host (client={} nonce={:#x})", id, first_recv_nonce);

                if (log_silence)
                    LOG_INFO("[CT] silence from host: {} ms since last packet", silence_ms);

                if (fire_start) {
                    int ev = reinterpret_cast<EventIdFn>(base + OFFSET_HALO1_PF_SCRIPT_EVENT_ID)(0, "Request_StartGame");
                    struct { int count; int pad; void* items; } none{0, 0, nullptr};
                    reinterpret_cast<FireEventFn>(base + OFFSET_HALO1_PF_SCRIPT_EVENT_FIRE)(0, ev, &none);
                    uint64_t since_first = first_recv_ms_snap ? (now - first_recv_ms_snap) : 0;
                    LOG_INFO("[CT] fired Request_StartGame event={} ms_since_first_tick={}", ev, since_first);
                }

                if (leave_now) {
                    *reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_QUIT) = 1;
                    LOG_INFO("[CT] host left the mission, leaving too");
                }

                if (log_status) {
                    LOG_INFO("[CT] status client={} started={} next={} waiting={} queue={} age={}ms desync={}",
                             id, st_started ? 1 : 0, st_next, st_waiting, engine_queue, st_age_ms, st_desync);
                }
            }
        }
    }

    // halo1.dll goes away: the next use starts clean. (A restart or checkpoint within one load keeps the stream.)
    void Reset() { s_generation.fetch_add(1, std::memory_order_acq_rel); }
    const bool s_reset = (Halo1EntrySet()->on_remove(&Reset), true);

    Status GetStatus() {
        Status st{};
        uintptr_t base = ModuleBase();
        st.players = Players(base);
        st.active = (st.players != 0);
        st.client = ClientId(base);
        uint64_t now = GetTickCount64();
        std::lock_guard<std::mutex> lock(s_mutex);
        SyncGenerationLocked(base);
        st.end = s_host_link.end();
        st.next = s_client_link.next();
        st.waiting = static_cast<int>(s_client_link.waiting());
        st.started = s_client_link.started();
        st.desync_tick = s_desync_tick;
        st.ready = (st.client == 0) ? s_host_link.ReadyCount(now) : 0;
        return st;
    }
}
