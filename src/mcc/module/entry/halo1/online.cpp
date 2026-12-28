#include "halo1.h"

#include "common.h"
#include "global/Global.h"
#include "mcc/CGameManager.h"
#include "mcc/online/Halo1PlayerProbe.h"
#include "mcc/online/Online.h"
#include "mcc/online/Roster.h"
#include "mcc/online/TickLink.h"
#include "mcc/splitscreen/Splitscreen.h"

#include <algorithm>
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
                 OFFSET_HALO1_PV_COOP_CONSUMED,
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
                 OFFSET_HALO1_PV_COOP_QUIT_EVENT,
                 OFFSET_HALO1_PV_COOP_SENT,
                 OFFSET_HALO1_PV_COOP_PARTNER_SKIP,
                 OFFSET_HALO1_PV_COOP_SKIP_HELD,
                 OFFSET_HALO1_PF_KEY_DOWN,
                 OFFSET_HALO1_PF_PAD_STATE,
                 OFFSET_HALO1_PV_PLAYER_COUNT,
                 OFFSET_HALO1_PV_SAVE_HEADER,
                 OFFSET_HALO1_PV_GAME_TIME,
                 OFFSET_HALO1_PV_RANDOM_SEED,
                 OFFSET_HALO1_PF_CREATE_PLAYER,
                 OFFSET_HALO1_PF_LOCAL_INPUT,
                 OFFSET_HALO1_PV_SABER_SPLIT,
                 OFFSET_HALO1_PV_SABER_SPLIT_STATE,
                 OFFSET_HALO1_PF_SABER_SET_SPLIT,
                 OFFSET_HALO1_PF_SCRIPT_ARG_INT,
                 OFFSET_HALO1_PV_SCRIPT_NAME_TIME,
                 OFFSET_HALO1_PV_COOP_WARNED,
                 OFFSET_HALO1_PF_LINK_STEP,
                 OFFSET_HALO1_PV_LINK_NUMBER,
                 OFFSET_HALO1_PF_TRANSPORT_UPDATE,
                 OFFSET_HALO1_PF_TRANSPORT_FLUSH,
                 OFFSET_HALO1_PV_TRANSPORT_TARGET);

    namespace Roster = MCC::Online::Roster;
    namespace TickLink = MCC::Online::TickLink;
    namespace Halo1Probe = MCC::Online::Halo1Probe;

    namespace {
        constexpr int kChannel = 1102;
        constexpr int kMaxRecvPerService = 256;
        constexpr int kMaxFeedPerFrame = 30;
        constexpr uint64_t kStatusIntervalMs = 5000;
        constexpr uint64_t kSilenceWarnMs = 5000;
        constexpr uint64_t kHostGoneMs = 20000; // the engine's own limit for a silent machine is about 14 s
        constexpr uint64_t kCallMs = 30000;
        constexpr uint64_t kSkipMs = 100;
        constexpr uint64_t kSkipBlockMs = 500;
        constexpr uint64_t kStartDelayMs = 1000;
        constexpr uint64_t kStartTimeoutMs = 20000; // the engine's own limit for client 1
        constexpr int kTicksBeforeWait = 5;
        constexpr uint64_t kPauseLogMs = 250;
        constexpr uint64_t kHostRosterWaitMs = 5000;
        constexpr uint64_t kClientRosterWaitMs = 15000;
        constexpr uint64_t kPumpStaleMs = 100;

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
        std::atomic<bool> s_engine_lost{false};
        std::atomic<bool> s_takeover{false};
        std::atomic<uint32_t> s_gone_now{0};  // decided by the host's pump
        std::atomic<uint32_t> s_tick_gone{0}; // for the tick being simulated
        std::atomic<uint64_t> s_skip_until{0}; // host: somebody pressed "skip cutscene", offered to the engine until then
        std::atomic<uint64_t> s_skip_block{0}; // host: just skipped; the same press may still arrive on the other way

        // Published roster table, read lock-free from several threads.
        std::atomic<int> s_roster_total{0};
        std::atomic<int> s_roster_locals{1};
        std::atomic<int> s_roster_guests[Roster::kMaxLocals - 1]{-1, -1, -1};

        std::atomic<DWORD> s_pump_thread_id{0};
        std::atomic<uint64_t> s_pump_last_ms{0};
        std::atomic<bool> s_logged_pump_tid{false};
        std::atomic<bool> s_logged_create_tid{false};

        thread_local bool t_in_create_players = false;
        thread_local int t_create_player_index = 0;
        thread_local int t_input_slot = 0;

        struct Extras {
            uint32_t mask = 0;
            uint8_t actions[14][48]{};
        };

        struct RosterOptions {
            uint64_t ids[Roster::kMaxMachines]{};
            int machines = 0;
            int self = -1;
            int host = -1;
        };

        struct RosterStartSnap {
            bool valid = false;
            int machines = 0;
            int self = -1;
            int host = -1;
            int locals = 1;
        };

        struct RosterCommitSnap {
            bool valid = false;
            int total = 0;
            int machines = 0;
            int locals = 1;
            int guests[Roster::kMaxLocals - 1]{-1, -1, -1};
        };

        // Lock order: s_service_mutex, then s_mutex.
        std::mutex s_service_mutex;
        std::mutex s_mutex;
        uint64_t s_seen_gen = 0;
        uintptr_t s_seen_base = 0;
        Roster::Agreement s_roster;
        RosterOptions s_roster_opts;
        bool s_logged_roster_commit = false;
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
        bool s_skip_held[Roster::kMaxLocals]{};
        bool s_logged_caught_up = false;
        bool s_logged_index_mismatch = false;
        bool s_logged_partner_warn = false;
        bool s_start_done = false;
        int s_start_ticks = 0;
        uint64_t s_start_wait_since = 0;
        uint64_t s_pause_since = 0;
        uint64_t s_host_now = 0;
        bool s_left_with_host = false;
        uint64_t s_session_since = 0; // client: when its mission was running

        template<class T>
        T pre_read(uintptr_t address, T fallback) {
            T value{};
            SIZE_T done = 0;
            return address && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address),
                                                &value, sizeof(value), &done) && done == sizeof(value)
                ? value
                : fallback;
        }

        void ClearPublishedRoster() {
            s_roster_total.store(0, std::memory_order_release);
            s_roster_locals.store(1, std::memory_order_release);
            for (auto& g : s_roster_guests)
                g.store(-1, std::memory_order_release);
        }

        // Caller must hold s_mutex.
        void PublishRosterLocked() {
            if (!s_roster.Usable()) {
                ClearPublishedRoster();
                return;
            }
            for (int s = 1; s < Roster::kMaxLocals; ++s)
                s_roster_guests[s - 1].store(s_roster.Guest(s), std::memory_order_release);
            s_roster_locals.store(s_roster.locals(), std::memory_order_release);
            s_roster_total.store(s_roster.total(), std::memory_order_release);
        }

        int LocalGuest(int slot) {
            if (slot < 1 || slot >= Roster::kMaxLocals)
                return -1;
            return s_roster_guests[slot - 1].load(std::memory_order_acquire);
        }

        bool HasLocalGuests() {
            return LocalGuest(1) >= 0;
        }

        bool SkipDown(uintptr_t base, int slot) {
            if (slot == 0 && ((char (*)(short))(base + OFFSET_HALO1_PF_KEY_DOWN))(72) != 0)
                return true;
            char* pad = ((char* (*)(int))(base + OFFSET_HALO1_PF_PAD_STATE))(slot);
            return pad != nullptr && pad[29] != 0;
        }

        int LocalPlayerCount() {
            auto* setting = AlphaRing::Global::MCC::Splitscreen();
            if (!setting || !setting->b_override)
                return 1;
            return std::clamp(MCC::Splitscreen::PlayerCount(), 1, Roster::kMaxLocals);
        }

        bool ReadRosterOptions(uintptr_t base, RosterOptions& out) {
            out = {};
            if (!base || MCC::Online::Halo1Override() != 0)
                return false;
            uintptr_t opts = base + OFFSET_HALO1_PV_COOP_GAME_OPTIONS;
            uint32_t mode = pre_read<uint32_t>(opts + 12, 0);
            uint32_t count = pre_read<uint32_t>(opts + 232, 0);
            if (mode != 1 || count < 2 || count > Roster::kMaxMachines)
                return false;
            uint64_t own_id = pre_read<uint64_t>(opts + 88, 0);
            uint64_t host_id = pre_read<uint64_t>(opts + 760, 0);
            if (own_id == 0)
                return false;
            out.machines = static_cast<int>(count);
            for (int i = 0; i < out.machines; ++i) {
                uint64_t id = pre_read<uint64_t>(opts + 96 + 8ull * static_cast<size_t>(i), 0);
                if (id == 0)
                    return false;
                out.ids[i] = id;
                if (id == own_id)
                    out.self = i;
                if (host_id != 0 && id == host_id)
                    out.host = i;
            }
            if (host_id == 0)
                out.host = out.self;
            return out.self >= 0 && out.host >= 0;
        }

        bool SameRosterOptions(const RosterOptions& a, const RosterOptions& b) {
            if (a.machines != b.machines || a.self != b.self || a.host != b.host)
                return false;
            for (int i = 0; i < a.machines; ++i) {
                if (a.ids[i] != b.ids[i])
                    return false;
            }
            return true;
        }

        RosterCommitSnap SnapshotCommitLocked() {
            RosterCommitSnap snap{};
            snap.valid = true;
            snap.total = s_roster.total();
            snap.machines = s_roster.machines();
            snap.locals = s_roster.locals();
            for (int s = 1; s < Roster::kMaxLocals; ++s)
                snap.guests[s - 1] = s_roster.Guest(s);
            return snap;
        }

        void LogCommit(const RosterCommitSnap& snap) {
            if (!snap.valid)
                return;
            LOG_INFO("[CR] roster committed total={} machines={} locals={} guests=[{},{},{}]",
                     snap.total, snap.machines, snap.locals,
                     snap.guests[0], snap.guests[1], snap.guests[2]);
        }

        // How many machines this campaign mission has (2..4), else 0.
        int Machines(uintptr_t base) {
            if (!base)
                return 0;
            int ov = MCC::Online::Halo1Override();
            if (ov != 0)
                return (ov == 2) ? 0 : ov;
            uint32_t mode = pre_read<uint32_t>(base + OFFSET_HALO1_PV_COOP_GAME_OPTIONS + 12, 0);
            if (mode != 1) // campaign
                return 0;
            uint32_t machines = pre_read<uint32_t>(base + OFFSET_HALO1_PV_COOP_GAME_OPTIONS + 232, 0);
            return (machines >= 2 && machines <= Roster::kMaxMachines) ? static_cast<int>(machines) : 0;
        }

        // How many players this mission has when the mod takes over, else 0.
        int Players(uintptr_t base) {
            if (!base)
                return 0;
            int ov = MCC::Online::Halo1Override();
            if (ov != 0)
                return (ov == 2) ? 0 : ov;
            int machines = Machines(base);
            if (machines == 0)
                return 0;
            int total = s_roster_total.load(std::memory_order_acquire);
            if (total != 0)
                return (total >= 3) ? total : 0;
            return (machines >= 3) ? machines : 0;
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
            s_roster.Clear();
            s_roster_opts = {};
            s_logged_roster_commit = false;
            ClearPublishedRoster();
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
            for (bool& b : s_skip_held)
                b = false;
            s_skip_until.store(0, std::memory_order_release);
            s_skip_block.store(0, std::memory_order_release);
            s_logged_caught_up = false;
            s_logged_index_mismatch = false;
            s_logged_partner_warn = false;
            s_start_done = false;
            s_start_ticks = 0;
            s_start_wait_since = 0;
            s_pause_since = 0;
            s_host_now = 0;
            s_left_with_host = false;
            s_session_since = 0;
            s_start_fired = false;
            s_matchmake_done_ms = 0;
            s_engine_lost.store(false, std::memory_order_release);
            s_takeover.store(false, std::memory_order_release);
            s_gone_now.store(0, std::memory_order_release);
            s_tick_gone.store(0, std::memory_order_release);
        }

        // Caller must hold s_mutex.
        void EnsureRosterLocked(const RosterOptions& opt, RosterStartSnap& start_snap) {
            if (s_roster.machines() != 0 && SameRosterOptions(s_roster_opts, opt))
                return;
            int locals = LocalPlayerCount();
            s_roster.Reset(opt.ids, opt.machines, opt.self, opt.host, locals, MakeNonce());
            s_roster_opts = opt;
            s_logged_roster_commit = false;
            PublishRosterLocked();
            start_snap.valid = true;
            start_snap.machines = opt.machines;
            start_snap.self = opt.self;
            start_snap.host = opt.host;
            start_snap.locals = locals;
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

        // Plain two-player co-op, which runs on the engine's own channel.
        bool PlainMachine(uintptr_t base, int id) {
            return Players(base) == 0 && Machines(base) == 2 && ClientId(base) == id;
        }

        // Shows the engine a kept press as client 1's while it decides about this frame.
        class SkipOffer {
        public:
            explicit SkipOffer(uintptr_t base) {
                if (!base || GetTickCount64() >= s_skip_until.load(std::memory_order_acquire))
                    return;
                auto* skip = reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_PARTNER_SKIP);
                if (*skip == 0) {
                    *skip = 1;
                    m_skip = skip;
                }
            }
            ~SkipOffer() {
                if (m_skip)
                    *m_skip = 0;
            }
            SkipOffer(const SkipOffer&) = delete;
            SkipOffer& operator=(const SkipOffer&) = delete;

        private:
            uint8_t* m_skip = nullptr;
        };

        void SkipQueued(const void* record) {
            TickLink::Tick tick{};
            std::memcpy(&tick, record, TickLink::kRecordSize);
            if (tick.state != 14)
                return;
            s_skip_block.store(GetTickCount64() + kSkipBlockMs, std::memory_order_release);
            if (s_skip_until.exchange(0, std::memory_order_acq_rel) != 0)
                LOG_INFO("[CT] cutscene skipped");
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
            if (!base || target < 3 || target > Roster::kMaxPlayers || ClientId(base) < 0)
                return;
            auto* count = reinterpret_cast<uint16_t*>(base + OFFSET_HALO1_PV_PLAYER_COUNT);
            uint16_t was = *count;
            if (was == 0 || was >= static_cast<uint16_t>(target))
                return;
            *count = static_cast<uint16_t>(target);
            LOG_INFO("[CR] force-count at {}: {} -> {}", where, was, target);
        }

        // The engine fills the header while the map loads, before the machines have agreed on the count, and refuses a
        // save whose count isn't the live one.
        void ApplySaveHeader(uintptr_t base) {
            constexpr size_t kSaveHeaderPlayerCount = 292;
            int target = Players(base);
            if (!base || target < 3 || target > Roster::kMaxPlayers || ClientId(base) < 0)
                return;
            auto* header = *reinterpret_cast<char**>(base + OFFSET_HALO1_PV_SAVE_HEADER);
            if (!header)
                return;
            uint16_t live = *reinterpret_cast<uint16_t*>(base + OFFSET_HALO1_PV_PLAYER_COUNT);
            if (live != static_cast<uint16_t>(target))
                return;
            auto* saved = reinterpret_cast<int16_t*>(header + kSaveHeaderPlayerCount);
            int16_t was = *saved;
            if (was == 0 || was == static_cast<int16_t>(live))
                return;
            *saved = static_cast<int16_t>(live);
            LOG_INFO("[CR] save header: {} -> {} players", was, live);
        }

        void ApplyOwnedPlayer(uintptr_t base, const char* where) {
            int idx = ClientId(base);
            if (!base || idx < 0 || idx >= Roster::kMaxPlayers)
                return;
            auto* role = reinterpret_cast<int32_t*>(base + OFFSET_HALO1_PV_COOP_OWNED_PLAYER);
            if (*role == idx)
                return;
            int32_t was = *role;
            *role = idx;
            LOG_INFO("[CR] owner-index at {}: role {} -> {}", where, was, idx);
        }

        void ServiceLocked(uintptr_t base);
    }

    Halo1Entry(entry_tick_append, OFFSET_HALO1_PF_TICK_APPEND, uintptr_t, tick_append, uintptr_t array, const void* record) {
        uintptr_t base = entry_tick_append.m_target ? static_cast<uintptr_t>(entry_tick_append.m_target - entry_tick_append.m_offset) : 0;
        uint8_t marked[TickLink::kRecordSize]{};
        const void* pass = record;
        if (base && record && array == base + OFFSET_HALO1_PV_COOP_HOST_QUEUE && ClientId(base) == 0 && Machines(base) >= 2) {
            int32_t state = 0;
            std::memcpy(&state, static_cast<const uint8_t*>(record) + 96, sizeof(state));
            if (state == 7) {
                std::memcpy(marked, record, sizeof(marked));
                Resume::Mark(marked);
                pass = marked;
            }
        }
        uintptr_t ret = ((tick_append_t)entry_tick_append.m_pOriginal)(array, pass);
        if (!base || !pass || array != base + OFFSET_HALO1_PV_COOP_HOST_QUEUE)
            return ret;
        if (!Active()) {
            if (PlainMachine(base, 0))
                SkipQueued(pass);
            return ret;
        }
        if (ClientId(base) != 0)
            return ret;

        TickLink::Tick tick{};
        std::memcpy(&tick, pass, TickLink::kRecordSize);
        tick.seed = *reinterpret_cast<uint32_t*>(base + OFFSET_HALO1_PV_RANDOM_SEED);

        bool ok = true;
        bool log_first = false;
        bool log_start = false;
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            SyncGenerationLocked(base);
            // State ticks (checkpoint, restart, cutscene) carry no player actions.
            if (tick.state == 0) {
                // The engine simulates one tick before it waits for the others. More of them: its own wait ended without
                // everybody.
                if (!s_start_done && ++s_start_ticks > kTicksBeforeWait) {
                    s_start_done = true;
                    log_start = true;
                }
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
        if (log_start)
            LOG_INFO("[CT] start: without everybody, the engine has stopped waiting");
        SkipQueued(pass);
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
        if (players == 0) {
            SkipOffer offer(PlainMachine(base, 0) ? base : 0);
            return ((coop_frame_t)entry_coop_frame.m_pOriginal)(a1, a2, a3);
        }

        auto append_orig = (tick_append_t)entry_tick_append.m_pOriginal;
        int id = base ? ClientId(base) : -1;
        bool session_exists = base && (*reinterpret_cast<uintptr_t*>(base + OFFSET_HALO1_PV_COOP_SESSION) != 0);
        if (id == 0 && session_exists) {
            uint64_t now = GetTickCount64();
            bool pause = false;
            bool start_done = false;
            int host_end = 0;
            uint32_t nonce = 0;
            uint64_t paused_ms = 0;
            uint32_t skip_pressed = 0;
            bool skip_now[Roster::kMaxLocals]{};
            for (int slot = 1; slot < Roster::kMaxLocals; ++slot) {
                if (LocalGuest(slot) >= 0)
                    skip_now[slot] = SkipDown(base, slot);
            }
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                SyncGenerationLocked(base);
                for (int slot = 1; slot < Roster::kMaxLocals; ++slot) {
                    if (skip_now[slot] && !s_skip_held[slot])
                        skip_pressed |= 1u << slot;
                    s_skip_held[slot] = skip_now[slot];
                }
                // The engine reads slot 0 itself.
                if ((s_host_link.TakeSkip() || skip_pressed != 0) && now >= s_skip_block.load(std::memory_order_acquire))
                    s_skip_until.store(now + kSkipMs, std::memory_order_release);
                uint32_t repairing = Repair::Clients(s_host_now);
                s_host_link.SetRepairing(repairing);
                // The engine waits for its partner, client 1, by itself. Taken over as when that machine is lost.
                if ((repairing & (1u << 1)) != 0 && s_start_done)
                    s_takeover.store(true, std::memory_order_release);
                pause = s_host_link.ShouldWait(s_host_now);
                start_done = s_start_done;
                host_end = s_host_link.end();
                nonce = s_nonce;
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
            if (start_done)
                Repair::HostFrame(base, nonce, host_end);

            for (int slot = 1; slot < Roster::kMaxLocals; ++slot) {
                if (skip_pressed & (1u << slot))
                    LOG_INFO("[CT] skip pressed (slot {})", slot);
            }
            auto* ready_ptr = reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_READY);
            uint8_t ready_before = *ready_ptr;
            char ret = 0;
            {
                SkipOffer offer(base);
                ret = ((coop_frame_t)entry_coop_frame.m_pOriginal)(a1, a2, a3);
            }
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
                        int machines = Machines(base);
                        uint64_t after_now = GetTickCount64();
                        ready_count = s_host_link.ReadyCount(s_host_now);
                        waited_ms = (after_now >= s_start_wait_since) ? (after_now - s_start_wait_since) : 0;
                        if (ready_count >= machines - 1) {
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
            int machines = Machines(base);
            if (log_start_ready)
                LOG_INFO("[CT] start: all {} machines ready after {} ms", machines, waited_ms);
            if (log_start_timeout)
                LOG_INFO("[CT] start: gave up after {} ms, {} of {} clients ready", waited_ms, ready_count, machines - 1);
            return ret;
        }
        if (base && append_orig && id >= 1 && session_exists) {
            // Prevent the extra client from sending the skin message to peer -1.
            if (id >= 2)
                *reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_SEND_SKIN) = 0;

            // Client 1 too: the engine's own message has its press only once, and the next message mostly clears it unseen.
            bool skip_now[Roster::kMaxLocals]{};
            for (int slot = 0; slot < Roster::kMaxLocals; ++slot) {
                if (slot == 0 || LocalGuest(slot) >= 0)
                    skip_now[slot] = SkipDown(base, slot);
            }
            uint32_t skip_pressed = 0;
            uint32_t nonce = 0;
            bool repair_ready = false;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                SyncGenerationLocked(base);
                for (int slot = 0; slot < Roster::kMaxLocals; ++slot) {
                    if (skip_now[slot] && !s_skip_held[slot])
                        skip_pressed |= 1u << slot;
                    s_skip_held[slot] = skip_now[slot];
                }
                if (skip_pressed != 0)
                    s_client_link.PressSkip();
                nonce = s_nonce;
                repair_ready = (*reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_READY) != 0) &&
                               s_client_link.started() && s_roster.Usable();
            }
            for (int slot = 0; slot < Roster::kMaxLocals; ++slot) {
                if (skip_pressed & (1u << slot))
                    LOG_INFO("[CT] skip pressed (slot {})", slot);
            }
            if (Repair::ClientFrame(base, id, nonce, repair_ready))
                return ((coop_frame_t)entry_coop_frame.m_pOriginal)(a1, a2, a3);

            int skip_until = Repair::SkipUntil();
            int queue_count = *reinterpret_cast<int*>(base + OFFSET_HALO1_PV_COOP_CLIENT_QUEUE + 8);
            int to_pop = kMaxFeedPerFrame - queue_count;
            std::vector<TickLink::Tick> popped;
            int skipped = 0;
            bool log_caught_up = false;
            uint64_t caught_up_ms = 0;
            int cu_next = 0;
            int cu_queue = queue_count;

            if (to_pop > 0 || skip_until > 0) {
                if (to_pop > 0)
                    popped.reserve(static_cast<size_t>(to_pop));
                std::lock_guard<std::mutex> lock(s_mutex);
                SyncGenerationLocked(base);
                int real_popped = 0;
                while (real_popped < to_pop && !s_logged_index_mismatch) {
                    TickLink::Tick t{};
                    if (!s_client_link.Pop(t))
                        break;
                    if (t.index < skip_until) {
                        ++skipped;
                        continue;
                    }
                    popped.push_back(t);
                    ++real_popped;
                }
            }
            if (skipped > 0) {
                *reinterpret_cast<int*>(base + OFFSET_HALO1_PV_COOP_TICKS) += skipped;
                *reinterpret_cast<int*>(base + OFFSET_HALO1_PV_COOP_NEXT_TICK) += skipped;
                *reinterpret_cast<int*>(base + OFFSET_HALO1_PV_COOP_CONSUMED) += skipped;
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

    Halo1Entry(entry_local_input, OFFSET_HALO1_PF_LOCAL_INPUT, char, local_input, uintptr_t a1, int ticks) {
        t_input_slot = 0;
        return ((local_input_t)entry_local_input.m_pOriginal)(a1, ticks);
    }

    Halo1Entry(entry_coop_send_input, OFFSET_HALO1_PF_COOP_SEND_INPUT, void, coop_send_input) {
        if (!Active()) {
            uintptr_t base = ModuleBase();
            if (PlainMachine(base, 1)) {
                // The engine puts a press into one message only, and one that is lost or overtaken counts for nothing.
                static bool s_down = false;
                static uint64_t s_repeat_until = 0;
                uint64_t now = GetTickCount64();
                bool down = SkipDown(base, 0);
                if (down && !s_down)
                    s_repeat_until = now + kSkipMs;
                s_down = down;
                if (down && now < s_repeat_until)
                    *reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_SKIP_HELD) = 0;
            }
            ((coop_send_input_t)entry_coop_send_input.m_pOriginal)();
            return;
        }
        int slot = t_input_slot++;
        uintptr_t base = ModuleBase();
        int id = ClientId(base);
        if (base && id >= 1) {
            int player = (slot == 0) ? id : LocalGuest(slot);
            if (player >= 0) {
                uint8_t action[TickLink::kActionSize]{};
                std::memcpy(action, reinterpret_cast<const void*>(base + OFFSET_HALO1_PV_COOP_INPUT), sizeof(action));
                // Drop the leftover byte and menu/back buttons, matching the engine.
                action[24] = 0;
                action[30] = 0;
                action[31] = 0;
                std::lock_guard<std::mutex> lock(s_mutex);
                SyncGenerationLocked(base);
                s_client_link.SetAction(player, action);
            }
        }
        // Client 1 must still call the original for slot 0: its message carries flow-control confirmations to the host.
        if (id >= 2 || slot >= 1)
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
        } else if (uintptr_t base = ModuleBase(); PlainMachine(base, 0)) {
            // The next message mostly clears the client's press before the engine looks, so it is kept for a moment.
            auto* skip = reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_PARTNER_SKIP);
            auto* number = reinterpret_cast<const int*>(skip - 8);
            int before = *number;
            ((coop_message_t)entry_coop_message.m_pOriginal)(self, a2, message, a4, a5);
            uint64_t now = GetTickCount64();
            if (*number != before && *skip != 0) {
                if (now < s_skip_block.load(std::memory_order_acquire))
                    *skip = 0; // the same press again
                else if (s_skip_until.exchange(now + kSkipMs, std::memory_order_acq_rel) <= now)
                    LOG_INFO("[CT] skip pressed by the other player");
            }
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
                            Repair::Drifted();
                        }
                    }

                    std::lock_guard<std::mutex> lock(s_mutex);
                    SyncGenerationLocked(base);
                    auto it = s_extras.find(front.index);
                    s_tick_extras = (it != s_extras.end()) ? it->second : Extras{};
                    if (front.state == 0)
                        s_tick_gone.store((s_tick_extras.mask >> TickLink::kGoneShift) & 0xFFFFu, std::memory_order_release);
                    // State ticks leave the queue elsewhere, so older entries can remain.
                    s_extras.erase(s_extras.begin(), s_extras.upper_bound(front.index));
                }
            }
        }

        return ((coop_tick_pop_t)entry_coop_tick_pop.m_pOriginal)(out);
    }

    Halo1Entry(entry_coop_tick_actions, OFFSET_HALO1_PF_COOP_TICK_ACTIONS, char, coop_tick_actions, char* slots, uint32_t* mask) {
        if (!Active()) {
            uintptr_t base = ModuleBase();
            uint32_t gone = (base && ClientId(base) == 0 && Machines(base) >= 2)
                ? s_gone_now.load(std::memory_order_acquire)
                : 0u;
            s_tick_gone.store(gone, std::memory_order_release);
            return ((coop_tick_actions_t)entry_coop_tick_actions.m_pOriginal)(slots, mask);
        }

        uintptr_t base = ModuleBase();
        int id = base ? ClientId(base) : -1;

        struct SavedLocal {
            int player = -1;
            bool set = false;
            uint8_t action[TickLink::kActionSize]{};
        };
        SavedLocal saved[Roster::kMaxLocals - 1]{};
        int saved_count = 0;

        if (id == 0 && slots && mask) {
            for (int j = 1; j < Roster::kMaxLocals; ++j) {
                int player = LocalGuest(j);
                if (player < 0)
                    continue;
                SavedLocal& sl = saved[saved_count++];
                sl.player = player;
                if ((*mask & (1u << j)) != 0) {
                    sl.set = true;
                    std::memcpy(sl.action, slots + TickLink::kActionSize * j, TickLink::kActionSize);
                    sl.action[24] = 0;
                    sl.action[30] = 0;
                    sl.action[31] = 0;
                }
            }
        }

        {
            std::lock_guard<std::mutex> lock(s_mutex);
            s_tick_extras = {};
        }

        // On a client this calls coop_tick_pop, so do not hold s_mutex across it.
        char ret = ((coop_tick_actions_t)entry_coop_tick_actions.m_pOriginal)(slots, mask);

        if (!base)
            return ret;

        uintptr_t time_ptr = *reinterpret_cast<uintptr_t*>(base + OFFSET_HALO1_PV_GAME_TIME);
        int tick = time_ptr ? pre_read<int>(time_ptr + 12, -1) : -1;

        // Clear any leftover local bits >= 2 before applying authoritative actions.
        if (mask)
            *mask &= 0x3u;

        bool log_first_input[TickLink::kMaxPlayers]{};
        if (id == 0) {
            uint32_t gone = s_gone_now.load(std::memory_order_acquire);
            s_tick_gone.store(gone, std::memory_order_release);
            bool player1_local = false;
            bool player1_applied = false;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                SyncGenerationLocked(base);
                s_tick_extras.mask |= (gone << TickLink::kGoneShift);
                for (int i = 0; i < saved_count; ++i) {
                    const SavedLocal& sl = saved[i];
                    if (sl.player == 1)
                        player1_local = true;
                    if (!sl.set || sl.player < 0 || sl.player >= TickLink::kMaxPlayers)
                        continue;
                    std::memcpy(slots + TickLink::kActionSize * sl.player, sl.action, TickLink::kActionSize);
                    *mask |= (1u << sl.player);
                    if (sl.player >= 2) {
                        s_tick_extras.mask |= (1u << sl.player);
                        std::memcpy(s_tick_extras.actions[sl.player - 2], sl.action, TickLink::kActionSize);
                    }
                    if (!s_logged_first_input[sl.player]) {
                        s_logged_first_input[sl.player] = true;
                        log_first_input[sl.player] = true;
                    }
                }
                for (int player = 1; player < TickLink::kMaxPlayers; ++player) {
                    const uint8_t* action = s_host_link.Action(player, s_host_now);
                    if (!action)
                        continue;
                    if (player == 1)
                        player1_applied = true;
                    uint8_t rested[TickLink::kActionSize];
                    if (s_host_link.Quiet(player, s_host_now)) {
                        std::memcpy(rested, action, sizeof(rested));
                        TickLink::Rest(rested);
                        action = rested;
                    }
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
            // The engine fills slot 1 with the last input it got when nobody replaced it.
            if (slots && s_takeover.load(std::memory_order_acquire) &&
                ((gone & (1u << 1)) != 0 || (!player1_applied && !player1_local))) {
                std::memset(slots + TickLink::kActionSize * 1, 0, TickLink::kActionSize);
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
        std::string extra_pos;
        int total = Players(base);
        for (int p = 4; p < total; ++p)
            extra_pos += " p" + std::to_string(p) + "=" + FormatPos(base, static_cast<unsigned>(p));
        LOG_INFO("[CT] sum tick={} seed={:#x} p0={} p1={} p2={} p3={}{}",
                 tick, seed, FormatPos(base, 0), FormatPos(base, 1), FormatPos(base, 2), FormatPos(base, 3), extra_pos);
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

    // The game's array has room for 4 inputs. With 5 to 16 players a machine that knew the count before its map loaded
    // wrote past it and crashed. The others are made at player creation.
    Halo1Entry(entry_players_setup, OFFSET_HALO1_PF_PLAYERS_SETUP, int64_t, players_setup, int count, char* options) {
        return ((players_setup_t)entry_players_setup.m_pOriginal)((std::min)(count, 4), options);
    }

    Halo1Entry(entry_create_player, OFFSET_HALO1_PF_CREATE_PLAYER, int, create_player,
               uintptr_t a1, int a2, int16_t local_slot, uintptr_t a4) {
        if (t_in_create_players) {
            int player = t_create_player_index++;
            if (local_slot == -1 && Active()) {
                for (int slot = 1; slot < Roster::kMaxLocals; ++slot) {
                    if (LocalGuest(slot) == player) {
                        LOG_INFO("[CR] guest created player={} local_slot={}", player, slot);
                        local_slot = static_cast<int16_t>(slot);
                        break;
                    }
                }
            }
        }
        return ((create_player_t)entry_create_player.m_pOriginal)(a1, a2, local_slot, a4);
    }

    Halo1Entry(entry_coop_create_players, OFFSET_HALO1_PF_COOP_CREATE_PLAYERS, void, coop_create_players) {
        uintptr_t base = ModuleBase();
        DWORD self_tid = GetCurrentThreadId();
        if (!s_logged_create_tid.exchange(true, std::memory_order_acq_rel))
            LOG_INFO("[CR] create_players thread={}", self_tid);

        bool client_leave = false;
        uint64_t waited_ms = 0;

        RosterOptions opt{};
        if (ReadRosterOptions(base, opt)) {
            RosterStartSnap start_snap{};
            RosterCommitSnap commit_snap{};
            bool is_host = false;
            bool need_wait = false;
            bool host_fallback = false;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                SyncGenerationLocked(base);
                EnsureRosterLocked(opt, start_snap);
                is_host = s_roster.is_host();
                if (is_host) {
                    if (s_roster.stage() != Roster::Stage::Committed) {
                        if (s_roster.guests_possible() || s_roster.heard()) {
                            need_wait = true;
                        } else {
                            s_roster.Settle();
                            PublishRosterLocked();
                            host_fallback = true;
                            if (!s_logged_roster_commit) {
                                s_logged_roster_commit = true;
                                commit_snap = SnapshotCommitLocked();
                            }
                        }
                    }
                } else {
                    if (!s_roster.Usable() && !s_roster.declined() && s_roster.heard())
                        need_wait = true;
                    else
                        s_roster.Decline(); // no effect with a table
                }
            }
            if (start_snap.valid)
                LOG_INFO("[CR] roster start machines={} self={} host={} locals={}",
                         start_snap.machines, start_snap.self, start_snap.host, start_snap.locals);
            if (host_fallback)
                LOG_INFO("[CR] roster fallback without guests after 0ms");
            LogCommit(commit_snap);

            if (need_wait) {
                const uint64_t wait_start = GetTickCount64();
                const uint64_t max_wait = is_host ? kHostRosterWaitMs : kClientRosterWaitMs;
                for (;;) {
                    uint64_t now = GetTickCount64();
                    if (now >= wait_start && now - wait_start >= max_wait)
                        break;
                    DWORD pump_tid = s_pump_thread_id.load(std::memory_order_acquire);
                    uint64_t pump_last = s_pump_last_ms.load(std::memory_order_acquire);
                    if (pump_tid == self_tid || pump_last == 0 ||
                        (now >= pump_last && now - pump_last >= kPumpStaleMs)) {
                        if (s_service_mutex.try_lock()) {
                            ServiceLocked(base);
                            s_service_mutex.unlock();
                        }
                    }
                    Sleep(10);
                    bool done = false;
                    {
                        std::lock_guard<std::mutex> lock(s_mutex);
                        SyncGenerationLocked(base);
                        done = is_host ? (s_roster.stage() == Roster::Stage::Committed)
                                       : s_roster.Usable();
                    }
                    if (done)
                        break;
                }
                waited_ms = GetTickCount64() - wait_start;
                LOG_INFO("[CR] waiting for roster at creation ({}ms, thread={})", waited_ms, self_tid);

                RosterCommitSnap post_commit{};
                bool post_fallback = false;
                {
                    std::lock_guard<std::mutex> lock(s_mutex);
                    SyncGenerationLocked(base);
                    if (is_host && s_roster.stage() != Roster::Stage::Committed) {
                        s_roster.Settle();
                        PublishRosterLocked();
                        post_fallback = true;
                        if (!s_logged_roster_commit) {
                            s_logged_roster_commit = true;
                            post_commit = SnapshotCommitLocked();
                        }
                    } else if (!is_host && !s_roster.Usable()) {
                        s_roster.Decline();
                        client_leave = true;
                    }
                }
                if (post_fallback)
                    LOG_INFO("[CR] roster fallback without guests after {}ms", waited_ms);
                LogCommit(post_commit);
            }
        }

        if (Active()) {
            ApplyPlayerCount(base, "campaign-create");
            ApplySaveHeader(base);
            ApplyOwnedPlayer(base, "campaign-create");
        }
        t_in_create_players = true;
        t_create_player_index = 0;
        ((coop_create_players_t)entry_coop_create_players.m_pOriginal)();
        t_in_create_players = false;

        if (client_leave && base) {
            *reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_QUIT) = 1;
            LOG_INFO("[CR] leaving mission: no committed roster after {}ms", waited_ms);
        } else if (base && HasLocalGuests()) {
            // The engine's online setup always turns the renderer's split screen off.
            *reinterpret_cast<bool*>(base + OFFSET_HALO1_PV_SABER_SPLIT) = true;
            auto* state = *reinterpret_cast<char**>(base + OFFSET_HALO1_PV_SABER_SPLIT_STATE);
            if (state && state[0x41] == 0)
                reinterpret_cast<void (*)(char*)>(base + OFFSET_HALO1_PF_SABER_SET_SPLIT)(state);
        }
    }

    // Three repairs to how the engine's machines connect. Lost packets and slow machines, rare with two on a good line, kept
    // somebody out of the mission in 1 of 12 starts with four machines and 6 % loss. All of it runs on the pump's thread.
    namespace {
        struct Call { // a connection's handshake, see entry_link_step
            int* link;
            int number;
            uint64_t since;
        };
        Call s_calls[16];
        int s_next_call = 0;
        uint64_t s_opened_gen = ~0ull;
        uintptr_t s_opened_base = 0;
        int s_last_number = 0;

        int& LinkNumber(uintptr_t base) { return *reinterpret_cast<int*>(base + OFFSET_HALO1_PV_LINK_NUMBER); }

        // Once per load, before the first connection. MCC keeps packets nobody has read, so a mission first gets what was
        // left of the one before.
        void OpenNetwork(uintptr_t base) {
            uint64_t gen = s_generation.load(std::memory_order_acquire);
            if (gen == s_opened_gen && base == s_opened_base)
                return;
            s_opened_gen = gen;
            s_opened_base = base;
            for (Call& call : s_calls)
                call = {};
            // The engine numbers its connections from 1 in every mission and ignores a call with a lower number than the
            // last one, so a call left over from before kept that machine out. Now the numbers only grow; the clock keeps
            // them growing when MCC was restarted.
            int clock = static_cast<int>(GetTickCount64() / 1000 & 0x3FFFFFFF);
            LinkNumber(base) = (std::max)(clock, s_last_number);
            // Old confirmations on the mod's channel said "ready" for machines that weren't.
            auto* manager = GameManager();
            if (!manager || !manager->table || !manager->table->network_recv)
                return;
            int dropped = 0;
            char buf[TickLink::kMaxPacket];
            __int64 from = 0;
            while (dropped < 10000 &&
                   manager->table->network_recv(manager, buf, static_cast<int>(sizeof(buf)), &from, kChannel) > 0)
                ++dropped;
            if (dropped)
                LOG_INFO("[CR] dropped {} packets left over from the last mission", dropped);
        }

        // A connection's request to join and the answer to it travel in one packet, whose number is kept to repeat them if
        // it gets lost. A keepalive, sent after 500 ms without other packets, overwrote that number: when it arrived, a lost
        // answer counted as delivered. So the number is put back.
        class KeepControlNumbers {
        public:
            explicit KeepControlNumbers(uintptr_t transport) : transport_(transport) {
                for (int i = 0; i < Count(); ++i) {
                    uint8_t* c = Connection(i);
                    if (Open(c) && *reinterpret_cast<int*>(c + 252) != 0)
                        saved_[i] = {true, c[198], *reinterpret_cast<int*>(c + 268)};
                }
            }
            ~KeepControlNumbers() {
                for (int i = 0; i < Count(); ++i) {
                    uint8_t* c = Connection(i);
                    const Saved& was = saved_[i];
                    // Still unconfirmed, and no newer request or answer (+268 counts them) took its place.
                    if (was.waiting && Open(c) && *reinterpret_cast<int*>(c + 252) != 0 &&
                        *reinterpret_cast<int*>(c + 268) == was.sent && c[198] != was.number) {
                        LOG_INFO("[CR] connection {}: request {} is still unconfirmed, kept it from being forgotten", i, was.sent);
                        c[198] = was.number;
                    }
                }
            }

        private:
            static constexpr int kMost = 16;
            struct Saved {
                bool waiting = false;
                uint8_t number = 0;
                int sent = 0;
            };
            int Count() const { return (std::min)(kMost, *reinterpret_cast<int*>(transport_ + 24)); }
            uint8_t* Connection(int i) const { return *reinterpret_cast<uint8_t**>(transport_ + 16) + 280 * i; }
            static bool Open(const uint8_t* c) { return (c[0] & 5) == 5; } // used and connected

            uintptr_t transport_;
            Saved saved_[kMost];
        };
    }

    // A caller gives up when five handshake packets in a row, 2.5 s, get no answer, and tries again 10 s later. A machine
    // that is loading answers late, and may then hold a connection the caller has already given up. So keep trying.
    Halo1Entry(entry_link_step, OFFSET_HALO1_PF_LINK_STEP, int, link_step, int* link, void* packet) {
        uintptr_t base = static_cast<uintptr_t>(entry_link_step.m_target - entry_link_step.m_offset);
        int state = link[0]; // 1 calling, 2 called, 4 accepted: these three wait for the other side
        if (link[5] > 1 && (state == 1 || state == 2 || state == 4) && Machines(base) >= 2) {
            int number = static_cast<uint16_t>(link[1]);
            uint64_t now = GetTickCount64();
            Call* call = nullptr;
            for (Call& c : s_calls)
                if (c.link == link && c.number == number)
                    call = &c;
            if (!call) {
                call = &s_calls[s_next_call++ % 16];
                *call = {link, number, now};
            }
            if (now - call->since < kCallMs)
                link[5] = 1; // packets sent without an answer
        }
        return ((link_step_t)entry_link_step.m_pOriginal)(link, packet);
    }

    namespace {
        // The engine counts down "Connection lost" while the other machine is silent (0x3F2740) and takes it off when that
        // one answers. It forgets it once the connection is gone, because its own mission ends then. Ours goes on.
        void ClearLostBanner(uintptr_t base) {
            auto* warned = reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_WARNED);
            if (*warned == 0)
                return;
            uintptr_t session = pre_read<uintptr_t>(base + OFFSET_HALO1_PV_COOP_SESSION, 0);
            uintptr_t transport = session ? pre_read<uintptr_t>(session + 48, 0) : 0;
            if (!transport)
                return;
            // The machine it watches: client 1 on the host, the host on a client.
            int index = pre_read<int>(transport + (ClientId(base) == 0 ? 92 : 88), -1);
            uintptr_t peers = pre_read<uintptr_t>(transport + 72, 0);
            if (index >= 0 && peers && (pre_read<uint32_t>(peers + 280ull * static_cast<size_t>(index), 0) & 2u) != 0)
                return;
            void* name = *reinterpret_cast<void**>(base + OFFSET_HALO1_PV_SCRIPT_NAME_TIME);
            if (!name)
                return;

            struct { void* name; void* value[2]; } arg{name, {}};
            struct { int count; int pad; void* items; } args{1, 0, &arg};
            const int none = 0;
            reinterpret_cast<void(__fastcall*)(void*, const int*)>(base + OFFSET_HALO1_PF_SCRIPT_ARG_INT)(arg.value, &none);
            int ev = reinterpret_cast<EventIdFn>(base + OFFSET_HALO1_PF_SCRIPT_EVENT_ID)(0, "uiConnectionTimeot"); // spelled so
            reinterpret_cast<FireEventFn>(base + OFFSET_HALO1_PF_SCRIPT_EVENT_FIRE)(0, ev, &args);
            *warned = 0;
            LOG_INFO("[CT] took the connection warning off the screen");
        }
    }

    Halo1Entry(entry_transport_pump, OFFSET_HALO1_PF_TRANSPORT_PUMP, void, transport_pump, uintptr_t self) {
        uintptr_t base = ModuleBase();
        auto original = (transport_pump_t)entry_transport_pump.m_pOriginal;
        if (Machines(base) >= 2) {
            OpenNetwork(base);
            KeepControlNumbers keep(self);
            original(self);
            s_last_number = LinkNumber(base);
        } else {
            original(self);
        }
        if (Machines(base) < 2)
            return;
        DWORD tid = GetCurrentThreadId();
        s_pump_thread_id.store(tid, std::memory_order_release);
        s_pump_last_ms.store(GetTickCount64(), std::memory_order_release);
        if (!s_logged_pump_tid.exchange(true, std::memory_order_acq_rel))
            LOG_INFO("[CR] pump thread={}", tid);
        ClearLostBanner(base);
        std::lock_guard<std::mutex> service_lock(s_service_mutex);
        ServiceLocked(base);
    }

    // Ten times a second the engine sends its queued messages to a single machine: the first in its list that got none for
    // 100 ms. Its partner gets them every frame another way, so with three machines the one left is always first. With four
    // the last one never had a turn, was never told its client number, and gave up after 20 s. Here everybody waiting gets one.
    Halo1Entry(entry_transport_update, OFFSET_HALO1_PF_TRANSPORT_UPDATE, int, transport_update, uintptr_t transport) {
        auto original = (transport_update_t)entry_transport_update.m_pOriginal;
        uintptr_t base = static_cast<uintptr_t>(entry_transport_update.m_target - entry_transport_update.m_offset);
        int served = original(transport);
        if (Machines(base) < 3)
            return served;
        // As the caller does after each; it does so itself for the last one.
        for (int n = 1; n < Roster::kMaxMachines && served != -1; ++n) {
            reinterpret_cast<void(__fastcall*)(uintptr_t)>(base + OFFSET_HALO1_PF_TRANSPORT_FLUSH)(transport);
            *reinterpret_cast<int*>(base + OFFSET_HALO1_PV_TRANSPORT_TARGET) = -1;
            served = original(transport);
        }
        return served;
    }

    Halo1Entry(entry_coop_lost_machine, OFFSET_HALO1_PF_COOP_LOST_MACHINE, char, coop_lost_machine) {
        uintptr_t base = ModuleBase();
        if (Machines(base) < 2)
            return ((coop_lost_machine_t)entry_coop_lost_machine.m_pOriginal)();

        int id = ClientId(base);
        if (id == 0) {
            bool active = Active();
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                SyncGenerationLocked(base);
                s_engine_lost.store(true, std::memory_order_release);
                s_takeover.store(true, std::memory_order_release);
                if (!active)
                    s_gone_now.store(1u << 1, std::memory_order_release);
            }
            LOG_INFO("[CT] engine reported a lost machine; host keeps going");
            return 1;
        }
        if (id >= 1 && Active()) {
            uintptr_t session = pre_read<uintptr_t>(base + OFFSET_HALO1_PV_COOP_SESSION, 0);
            uintptr_t transport = session ? pre_read<uintptr_t>(session + 48, 0) : 0;
            int index = transport ? pre_read<int>(transport + 88, -1) : -1;
            uintptr_t peers = transport ? pre_read<uintptr_t>(transport + 72, 0) : 0;
            bool connected = peers && index >= 0 &&
                             (pre_read<uint32_t>(peers + 280ull * static_cast<size_t>(index), 0) & 2u) != 0;
            uint64_t now = GetTickCount64();
            uint64_t heard = 0;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                SyncGenerationLocked(base);
                heard = s_client_link.heard();
            }
            bool mod_alive = (heard != 0 && now >= heard && now - heard < 2000);
            if (connected || mod_alive) {
                LOG_INFO("[CT] ignored lost machine on client {} (connected={} mod_alive={})",
                         id, connected ? 1 : 0, mod_alive ? 1 : 0);
                return 1;
            }
        }
        return ((coop_lost_machine_t)entry_coop_lost_machine.m_pOriginal)();
    }

    Halo1Entry(entry_coop_partner_there, OFFSET_HALO1_PF_COOP_PARTNER_THERE, bool, coop_partner_there) {
        uintptr_t base = ModuleBase();
        if (Machines(base) >= 2 && s_takeover.load(std::memory_order_acquire) && ClientId(base) == 0)
            return true;
        return ((coop_partner_there_t)entry_coop_partner_there.m_pOriginal)();
    }

    Halo1Entry(entry_coop_host_send, OFFSET_HALO1_PF_COOP_HOST_SEND, char, coop_host_send, uintptr_t a1) {
        uintptr_t base = ModuleBase();
        if (Machines(base) >= 2 && s_takeover.load(std::memory_order_acquire) && ClientId(base) == 0 &&
            *reinterpret_cast<uintptr_t*>(base + OFFSET_HALO1_PV_COOP_SESSION) != 0) {
            auto* sent = reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_SENT);
            if (*sent != 0)
                return 0;
            *sent = 1;
            *reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_FLOW) = 1;
            *reinterpret_cast<int*>(base + OFFSET_HALO1_PV_COOP_HOST_QUEUE + 8) = 0;
            bool clear_skip = !Active();
            if (!clear_skip) {
                std::lock_guard<std::mutex> lock(s_mutex);
                clear_skip = !s_host_link.Here(1, s_host_now);
            }
            if (clear_skip)
                *reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_PARTNER_SKIP) = 0;
            return 1;
        }
        return ((coop_host_send_t)entry_coop_host_send.m_pOriginal)(a1);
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
        void ServiceLocked(uintptr_t base) {
            auto* manager = GameManager();
            if (!manager || !manager->table || !manager->table->network_recv || !manager->table->network_send)
                return;
            if (!base)
                return;

            std::vector<InPacket> roster_in;
            std::vector<InPacket> tick_in;
            std::vector<InPacket> repair_in;
            std::vector<InPacket> resume_in;
            roster_in.reserve(4);
            tick_in.reserve(8);
            repair_in.reserve(16);
            resume_in.reserve(16);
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
                    if (Resume::IsPacket(pkt.data, static_cast<size_t>(pkt.size)))
                        resume_in.push_back(pkt);
                    else if (Repair::IsPacket(pkt.data, static_cast<size_t>(pkt.size)))
                        repair_in.push_back(pkt);
                    else if (Roster::Agreement::IsPacket(pkt.data, static_cast<size_t>(pkt.size)))
                        roster_in.push_back(pkt);
                    else
                        tick_in.push_back(pkt);
                }
            }

            uint64_t now = GetTickCount64();
            std::vector<OutPacket> outgoing;
            auto push_out = [&](uint64_t to, const void* data, int size) {
                if (size <= 0 || size > TickLink::kMaxPacket)
                    return;
                OutPacket out{};
                out.to = to;
                out.size = size;
                std::memcpy(out.data, data, static_cast<size_t>(size));
                outgoing.push_back(out);
            };

            auto send_outgoing = [&]() {
                for (const auto& out : outgoing) {
                    manager->table->network_send(
                        manager, static_cast<__int64>(out.to),
                        reinterpret_cast<CGameManager::NetworkDataHeader*>(const_cast<uint8_t*>(out.data)),
                        static_cast<unsigned int>(out.size), kChannel);
                }
            };

            RosterOptions opt{};
            bool has_roster_opts = ReadRosterOptions(base, opt);
            RosterStartSnap start_snap{};
            RosterCommitSnap commit_snap{};
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                SyncGenerationLocked(base);
                if (has_roster_opts) {
                    EnsureRosterLocked(opt, start_snap);
                    for (const auto& pkt : roster_in)
                        s_roster.OnPacket(pkt.from, pkt.data, static_cast<size_t>(pkt.size), now, push_out);
                    s_roster.Service(now, push_out);
                    PublishRosterLocked();
                    if (!s_logged_roster_commit && s_roster.stage() == Roster::Stage::Committed) {
                        s_logged_roster_commit = true;
                        commit_snap = SnapshotCommitLocked();
                    }
                }
            }

            if (start_snap.valid)
                LOG_INFO("[CR] roster start machines={} self={} host={} locals={}",
                         start_snap.machines, start_snap.self, start_snap.host, start_snap.locals);
            LogCommit(commit_snap);

            if (has_roster_opts) {
                Resume::Machines rm{};
                std::memcpy(rm.ids, opt.ids, sizeof(rm.ids));
                rm.count = opt.machines;
                rm.self = opt.self;
                rm.host = opt.host;
                rm.players = s_roster_total.load(std::memory_order_acquire);
                if (rm.self == rm.host && Players(base) > 0 && *reinterpret_cast<uintptr_t*>(base + OFFSET_HALO1_PV_COOP_SESSION) != 0) {
                    std::lock_guard<std::mutex> lock(s_mutex);
                    for (int i = 0; s_start_done && i < rm.count; ++i) {
                        bool here = i == rm.self;
                        for (int c = 1; c < TickLink::kMaxClients; ++c)
                            here |= s_host_link.peer(c).id == rm.ids[i] && s_host_link.Here(c, now);
                        if (!here)
                            rm.gone |= 1u << i;
                    }
                }
                std::vector<Resume::Packet> rpkts;
                rpkts.reserve(resume_in.size());
                for (const auto& pkt : resume_in)
                    rpkts.push_back({pkt.from, pkt.data, pkt.size});
                Resume::Service(now, rm, rpkts, push_out);
            }

            int count = Players(base);
            if (count == 0) {
                send_outgoing();
                return;
            }

            int id = ClientId(base);
            bool override_on = (MCC::Online::Halo1Override() != 0);
            bool session_exists = (*reinterpret_cast<uintptr_t*>(base + OFFSET_HALO1_PV_COOP_SESSION) != 0);

            if (id == 0) {
                bool leaving = (*reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_QUIT) != 0);
                bool log_partner_warn = false;
                int partner = *reinterpret_cast<int*>(base + OFFSET_HALO1_PV_COOP_PARTNER);
                bool log_first_ack[TickLink::kMaxClients]{};
                int first_ack_next[TickLink::kMaxClients]{};
                bool log_status = false;
                bool log_gone = false;
                uint32_t gone_snap = 0;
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

                    // Repair any stall gap before incoming packets refresh `heard`.
                    s_host_link.Advance(now);

                    for (const auto& pkt : tick_in) {
                        TickLink::Ack ack{};
                        if (pkt.size >= static_cast<int>(sizeof(ack)))
                            std::memcpy(&ack, pkt.data, sizeof(ack));
                        if (!override_on && !s_roster.Knows(pkt.from)) {
                            if (now - s_last_reject_ms >= kStatusIntervalMs) {
                                s_last_reject_ms = now;
                                rejected = ack;
                            }
                            continue;
                        }
                        uint32_t allowed = override_on
                            ? 0xFFFEu
                            : ((ack.client < TickLink::kMaxClients ? (1u << ack.client) : 0u) | s_roster.GuestMask(pkt.from));
                        if (!s_host_link.OnAck(pkt.from, pkt.data, static_cast<size_t>(pkt.size), count, now, allowed)) {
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

                    s_host_now = now;
                    uint32_t prev_gone = s_gone_now.load(std::memory_order_acquire);
                    uint32_t gone = 0;
                    if (session_exists && s_start_done) {
                        if (s_engine_lost.load(std::memory_order_acquire) || s_host_link.Silent(now))
                            s_takeover.store(true, std::memory_order_release);
                        uint32_t present = 1u;
                        for (int slot = 1; slot < Roster::kMaxLocals; ++slot) {
                            int g = LocalGuest(slot);
                            if (g >= 0 && g < count)
                                present |= (1u << g);
                        }
                        for (int c = 1; c < TickLink::kMaxClients && c < count; ++c) {
                            if (!s_host_link.Here(c, now))
                                continue;
                            present |= (1u << c);
                            present |= s_roster.GuestMask(s_host_link.peer(c).id);
                        }
                        uint32_t all = (count >= 32) ? ~0u : ((1u << count) - 1u);
                        gone = all & ~present;
                    }
                    s_gone_now.store(gone, std::memory_order_release);
                    if (gone != prev_gone) {
                        log_gone = true;
                        gone_snap = gone;
                    }

                    s_host_link.Service(now, session_exists, leaving, push_out);

                    for (const auto& pkt : repair_in) {
                        if (!s_roster.Knows(pkt.from))
                            continue;
                        for (int c = 1; c < TickLink::kMaxClients; ++c) {
                            const auto& p = s_host_link.peer(c);
                            if (p.connected && p.id == pkt.from) {
                                Repair::HostPacket(pkt.from, c, p.nonce, pkt.data, static_cast<size_t>(pkt.size), now);
                                break;
                            }
                        }
                    }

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

                Repair::ServiceHost(now, push_out);
                send_outgoing();

                if (log_gone)
                    LOG_INFO("[CT] players gone: mask={:#x}", gone_snap);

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
                bool host_gone = false;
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

                    for (const auto& pkt : tick_in)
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
                            push_out(host_id, data, size);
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
                    // Nor does the engine end a client's mission when it doesn't notice that the host is gone.
                    // While this machine still loads, the host may have stopped sending.
                    if (session_exists && s_session_since == 0)
                        s_session_since = now;
                    if (session_exists && quit_zero && s_client_link.started() && !s_left_with_host &&
                        heard != 0 && now >= heard && now - heard >= kHostGoneMs && now - s_session_since >= kHostGoneMs) {
                        s_left_with_host = true;
                        host_gone = true;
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

                for (const auto& pkt : repair_in)
                    if (pkt.from == host_id)
                        Repair::ClientPacket(pkt.data, static_cast<size_t>(pkt.size), now);
                Repair::ServiceClient(now, host_id, push_out);

                send_outgoing();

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

                if (leave_now || host_gone) {
                    // Its quit event would end the mission for the others if the line came back just then.
                    if (host_gone)
                        *reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_QUIT_EVENT) = 0;
                    *reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_QUIT) = 1;
                    LOG_INFO("[CT] {}, leaving too", leave_now ? "host left the mission" : "nothing heard from the host any more");
                }

                if (log_status) {
                    LOG_INFO("[CT] status client={} started={} next={} waiting={} queue={} age={}ms desync={}",
                             id, st_started ? 1 : 0, st_next, st_waiting, engine_queue, st_age_ms, st_desync);
                }
                return;
            }

            // Still send any queued roster packets before the engine session has a client id.
            send_outgoing();
        }
    }

    // halo1.dll goes away: the next use starts clean. (A restart or checkpoint within one load keeps the stream.)
    void Reset() {
        Repair::Reset();
        Resume::Reset();
        s_generation.fetch_add(1, std::memory_order_acq_rel);
        ClearPublishedRoster();
        s_pump_thread_id.store(0, std::memory_order_release);
        s_pump_last_ms.store(0, std::memory_order_release);
        s_logged_pump_tid.store(false, std::memory_order_release);
        s_logged_create_tid.store(false, std::memory_order_release);
        s_engine_lost.store(false, std::memory_order_release);
        s_takeover.store(false, std::memory_order_release);
        s_gone_now.store(0, std::memory_order_release);
        s_tick_gone.store(0, std::memory_order_release);
    }
    const bool s_reset = (Halo1EntrySet()->on_remove(&Reset), true);

    uint32_t Gone() {
        return s_tick_gone.load(std::memory_order_acquire);
    }

    bool IsClient() {
        return Active() && ClientId(ModuleBase()) >= 1;
    }

    int Client() {
        return ClientId(ModuleBase());
    }

    void Append(const void* record) {
        uintptr_t base = ModuleBase();
        auto append_orig = (tick_append_t)entry_tick_append.m_pOriginal;
        if (base && append_orig && record)
            append_orig(base + OFFSET_HALO1_PV_COOP_CLIENT_QUEUE, record);
    }

    void Resume(int tick, uint32_t gone) {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_extras.erase(s_extras.begin(), s_extras.lower_bound(tick));
        s_tick_extras = {};
        s_tick_gone.store(gone, std::memory_order_release);
        s_desync_tick = -1;
    }

    Status GetStatus() {
        Status st{};
        uintptr_t base = ModuleBase();
        st.machines = Machines(base);
        st.players = Players(base);
        st.locals = s_roster_locals.load(std::memory_order_acquire);
        st.active = (st.players != 0);
        st.client = ClientId(base);
        Repair::State repair = Repair::GetState();
        st.repairs = repair.repairs;
        st.holding = repair.holding;
        st.resume = Resume::Stage();
        std::lock_guard<std::mutex> lock(s_mutex);
        SyncGenerationLocked(base);
        st.end = s_host_link.end();
        st.next = s_client_link.next();
        st.waiting = static_cast<int>(s_client_link.waiting());
        st.started = s_client_link.started();
        st.desync_tick = s_desync_tick;
        st.ready = (st.client == 0) ? s_host_link.ReadyCount(s_host_now) : 0;
        return st;
    }
}
