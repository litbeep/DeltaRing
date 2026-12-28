#include "halo1.h"
#include "world.h"

#include "global/Global.h"
#include "mcc/online/CoopSave.h"
#include "mcc/online/Online.h"
#include "mcc/online/Pack.h"
#include "mcc/online/Roster.h"
#include "mcc/online/WorldLink.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

namespace Halo1::Entry::Resume {
    EntryFeature("Halo CE online co-op resume",
                 OFFSET_HALO1_PF_ANY_PENDING,
                 OFFSET_HALO1_PF_STATE_VALID,
                 OFFSET_HALO1_PF_CONTROL_UNIT,
                 OFFSET_HALO1_PF_CONTROL_BODY,
                 OFFSET_HALO1_PV_PLAYER_CONTROL,
                 OFFSET_HALO1_PV_TAG_DATA,
                 OFFSET_HALO1_PV_TAG_DATA_ADDRESS,
                 OFFSET_HALO1_PV_TAGS,
                 OFFSET_HALO1_PV_SEARCH_COUNT,
                 OFFSET_HALO1_PV_REQUESTS,
                 OFFSET_HALO1_PV_SAVE_HOLDER,
                 OFFSET_HALO1_PV_SAVE_THERE,
                 OFFSET_HALO1_PV_SAVE_HEADER,
                 OFFSET_HALO1_PV_GAME_GLOBALS,
                 OFFSET_HALO1_PV_PLAYERS,
                 OFFSET_HALO1_PV_LOCAL_PLAYERS,
                 OFFSET_HALO1_PV_GAME_TIME,
                 OFFSET_HALO1_PV_RANDOM_SEED,
                 OFFSET_HALO1_PV_COOP_CLIENT_QUEUE,
                 OFFSET_HALO1_PV_COOP_STATE,
                 OFFSET_HALO1_PV_COOP_QUIT,
                 OFFSET_HALO1_PV_PLAYER_COUNT);

    namespace WorldLink = MCC::Online::WorldLink;
    namespace CoopSave = MCC::Online::CoopSave;
    namespace Pack = MCC::Online::Pack;

    namespace {
        constexpr uint64_t kArmTimeoutMs = 60000;
        constexpr uint64_t kClientNoAnswerMs = 20000;  // once the machines have agreed on the players
        constexpr uint64_t kClientNoRosterMs = 90000;
        constexpr uint64_t kClientTransferMs = 60000;
        constexpr uint64_t kClientReadyMs = 120000;     // longer than the host waits
        constexpr uint64_t kHostWaitMs = 45000;
        constexpr int kClientAskTicks = 600;
        constexpr int kMissionStartTick = 30;
        constexpr uint64_t kLoadTimeoutMs = 5000;
        constexpr int kHostMinTick = 15;
        constexpr uint32_t kMarkMagic = 0x5344u; // the engine's own messages (two machines) carry only 16 bits of a record's first field
        constexpr int kLoadingNoticeMs = 60000;
        constexpr int kLoadedNoticeMs = 3000;
        constexpr int kFailNoticeMs = 10000;
        constexpr size_t kRecordSize = 108;

        constexpr uint8_t kDefaultCampaign[16] = {
            0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x11, 0x11,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
        };

        using AnyPendingFn = bool (*)();

        // Guards the transfer objects and everything read from both the game thread and the packet pump.
        // Never held while packing, unpacking, reading files or calling the engine (but for its check of a state, which only reads).
        std::mutex s_mutex;
        WorldLink::Host s_host{WorldLink::kSaveMagic, false};
        WorldLink::Client s_client{WorldLink::kSaveMagic};

        std::shared_ptr<const CoopSave::Save> s_armed_save;
        uint64_t s_armed_at = 0;

        uint64_t s_start_gen = 0;
        bool s_attempt_active = false;
        bool s_host_ended = false;      // cancelled: the clients that ask are refused
        bool s_host_drop_slots = false; // also those that have the save already
        bool s_is_host = false;
        bool s_players_checked = false;
        bool s_host_provided = false;
        bool s_marked = false;
        uint32_t s_attempt = 0;
        int s_stage = 0; // 0 nothing, 1 waiting/asking, 2 save in place, 3 loading, 4 loaded, 5 given up
        std::shared_ptr<const CoopSave::Save> s_host_save;

        bool s_client_started = false;
        bool s_client_done = false;     // no more asking in this mission
        uint64_t s_client_since = 0;    // the step it is at now
        bool s_client_agreed = false;
        bool s_client_got_chunk = false;

        // Launch values for captures, captured in Start and read on the game thread.
        bool s_launch_valid = false;
        uint8_t s_launch_campaign[16]{};
        uint8_t s_launch_difficulty = 0;
        uint8_t s_launch_machines = 0;
        uint32_t s_launch_opt56 = 0;
        uint32_t s_launch_opt64 = 0;
        uint64_t s_launch_skulls = 0;

        // Game-thread state.
        bool s_prepared = false;
        bool s_prepare_failed = false;
        uint32_t s_prepared_attempt = 0;
        std::vector<uint8_t> s_image;      // ready to be loaded
        std::vector<uint8_t> s_load_image; // being loaded, game thread only
        size_t s_image_state_size = 0;
        size_t s_image_sounds_size = 0;
        WorldLink::Info s_image_info{};
        int32_t s_load_units[4] = {-1, -1, -1, -1};
        uint64_t s_host_wait_since = 0;
        uint64_t s_loading_since = 0;
        uint32_t s_gone = 0; // machines that dropped out, a bit per place counted from the host
        bool s_client_warned_no_save = false;

        std::atomic<bool> s_capture_save_flag{false};
        bool s_mission_map_valid = false;
        uint8_t s_mission_map[16]{};
        bool s_mission_change_pending = false;

        uint32_t RandomNonZero() {
            static std::atomic<uint32_t> counter{1};
            uint64_t t = GetTickCount64();
            uint32_t n = static_cast<uint32_t>(t ^ (t >> 32))
                       ^ (GetCurrentProcessId() * 2654435761u)
                       ^ (GetCurrentThreadId() * 40503u)
                       ^ (counter.fetch_add(1, std::memory_order_relaxed) * 1664525u);
            return n ? n : 1u;
        }

        void NormalizeCampaign(const uint8_t in[16], uint8_t out[16]) {
            bool all_zero = true;
            for (int i = 0; i < 16; ++i) {
                if (in[i] != 0) {
                    all_zero = false;
                    break;
                }
            }
            std::memcpy(out, all_zero ? kDefaultCampaign : in, 16);
        }

        void ClearGameStateLocked() {
            s_prepared = false;
            s_prepare_failed = false;
            s_prepared_attempt = 0;
            s_image.clear();
            s_image.shrink_to_fit();
            s_image_state_size = 0;
            s_image_sounds_size = 0;
            s_image_info = {};
            for (int& u : s_load_units)
                u = -1;
            s_host_wait_since = 0;
            s_loading_since = 0;
            s_gone = 0;
            s_marked = false;
            s_client_warned_no_save = false;
            s_capture_save_flag.store(false, std::memory_order_release);
            s_mission_map_valid = false;
            std::memset(s_mission_map, 0, sizeof(s_mission_map));
            s_mission_change_pending = false;
        }

        void ForgetLocked() {
            ++s_start_gen;
            s_host.Reset();
            s_client.Reset();
            s_attempt_active = false;
            s_host_ended = false;
            s_host_drop_slots = false;
            s_is_host = false;
            s_players_checked = false;
            s_host_provided = false;
            s_attempt = 0;
            s_stage = 0;
            s_host_save.reset();
            s_client_started = false;
            s_client_done = false;
            s_client_since = 0;
            s_client_agreed = false;
            s_client_got_chunk = false;
            s_launch_valid = false;
            ClearGameStateLocked();
        }

        void CancelHostLocked(uint64_t now, const char* reason) {
            s_attempt_active = false;
            s_host_ended = true;
            s_host_drop_slots = true;
            s_stage = 5;
            s_host.Refuse(1, now);
            s_image.clear();
            s_image.shrink_to_fit();
            s_prepared = false;
            LOG_INFO("[RS] cancelled: {}", reason);
        }

        bool PrepareImage(uintptr_t base, const World::Holder& holder, const WorldLink::Info& info,
                          const std::vector<uint8_t>& packed, std::vector<uint8_t>& out_raw,
                          size_t& out_sounds_size, const char*& out_error) {
            if (info.raw_size < holder.size) {
                out_error = "raw_size smaller than state";
                return false;
            }
            const size_t sounds_size = info.raw_size - holder.size;
            if (sounds_size > World::kMaxTags * sizeof(World::SoundTimes)) {
                out_error = "sounds_size out of range";
                return false;
            }

            std::vector<uint8_t> raw(info.raw_size);
            if (!Pack::Unpack(packed.data(), packed.size(), raw.data(), raw.size())) {
                out_error = "unpack failed";
                return false;
            }
            if (Pack::Hash(raw.data(), raw.size()) != info.hash) {
                out_error = "hash mismatch";
                return false;
            }

            const auto sounds = World::FindSoundTimes(base);
            if (sounds.size() * sizeof(World::SoundTimes) != sounds_size) {
                out_error = "sound table size mismatch";
                return false;
            }
            if (!World::StateValid(base, raw.data())) {
                out_error = "state not valid for this map";
                return false;
            }
            World::OwnPart own;
            if (!World::FindOwnPart(base, holder.live, holder.size, own)) {
                out_error = "own-part layout out of bounds";
                return false;
            }

            int16_t saved_players = 0;
            std::memcpy(&saved_players, raw.data() + 292, sizeof(saved_players));
            uint16_t live_players = *reinterpret_cast<const uint16_t*>(base + OFFSET_HALO1_PV_PLAYER_COUNT);
            if (saved_players != static_cast<int16_t>(live_players)) {
                out_error = "player count mismatch";
                return false;
            }

            out_raw = std::move(raw);
            out_sounds_size = sounds_size;
            out_error = nullptr;
            return true;
        }

        // `saved`: a state of the tick that this machine has just played.
        void Capture(uintptr_t base, const World::Holder& holder, const uint8_t* saved) {
            int16_t players = 0;
            std::memcpy(&players, saved + 292, sizeof(players));
            if (players < 2 || players > MCC::Online::Roster::kMaxPlayers) {
                LOG_INFO("[RS] capture skipped: player count {}", players);
                return;
            }

            World::OwnPart own;
            if (!World::FindOwnPart(base, holder.live, holder.size, own)) {
                LOG_INFO("[RS] capture skipped: own-part layout out of bounds");
                return;
            }

            CoopSave::Head head{};
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                if (!s_launch_valid)
                    return;
                std::memcpy(head.campaign, s_launch_campaign, 16);
                head.skulls = s_launch_skulls;
                head.options56 = s_launch_opt56;
                head.options64 = s_launch_opt64;
                head.difficulty = s_launch_difficulty;
                head.machines = s_launch_machines;
            }
            std::memcpy(head.map, saved + 348, 16);
            head.players = static_cast<uint8_t>(players);
            std::memcpy(&head.tick, saved + own.clock, sizeof(head.tick));
            head.seed = *reinterpret_cast<const uint32_t*>(base + OFFSET_HALO1_PV_RANDOM_SEED);
            head.searches = *reinterpret_cast<const int32_t*>(base + OFFSET_HALO1_PV_SEARCH_COUNT);
            head.state_size = static_cast<uint32_t>(holder.size);

            const auto sounds = World::FindSoundTimes(base);
            std::vector<uint8_t> raw(holder.size + sounds.size() * sizeof(World::SoundTimes));
            std::memcpy(raw.data(), saved, holder.size);
            for (size_t i = 0; i < sounds.size(); ++i)
                std::memcpy(raw.data() + holder.size + i * sizeof(World::SoundTimes), sounds[i], sizeof(World::SoundTimes));

            CoopSave::Write(head, std::move(raw));
            LOG_INFO("[RS] captured: tick {} players {} machines {} seed {:#x}",
                     head.tick, players, head.machines, head.seed);
        }
    }

    bool Available() {
        (void)entry_feature;
        return entry_feature_offsets.Available() && Pack::Available() && MCC::Online::Halo1Override() == 0;
    }

    void Arm(std::shared_ptr<const CoopSave::Save> save) {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_armed_save = std::move(save);
        s_armed_at = GetTickCount64();
    }

    void Start(uintptr_t base, const uint8_t* options, bool online) {
        (void)base;
        uint64_t now = GetTickCount64();
        bool started = false;
        uint32_t attempt = 0;
        int32_t save_tick = 0;
        int save_players = 0;
        int save_machines = 0;
        const char* skip_reason = nullptr;

        {
            std::lock_guard<std::mutex> lock(s_mutex);
            std::shared_ptr<const CoopSave::Save> armed = std::move(s_armed_save);
            uint64_t armed_at = s_armed_at;
            s_armed_save.reset();
            s_armed_at = 0;

            ForgetLocked();

            bool is_host = false;
            if (options) {
                uint32_t mode = 0;
                uint32_t machines = 0;
                uint64_t host_id = 0;
                std::memcpy(&mode, options + 12, sizeof(mode));
                std::memcpy(s_launch_campaign, options + 36, 16);
                std::memcpy(&s_launch_difficulty, options + 52, sizeof(s_launch_difficulty));
                std::memcpy(&s_launch_opt56, options + 56, sizeof(s_launch_opt56));
                std::memcpy(&s_launch_opt64, options + 64, sizeof(s_launch_opt64));
                std::memcpy(&s_launch_skulls, options + 72, sizeof(s_launch_skulls));
                std::memcpy(&machines, options + 232, sizeof(machines));
                std::memcpy(&host_id, options + 760, sizeof(host_id));
                is_host = (host_id == 0);
                s_is_host = is_host;
                if (online && mode == 1 && machines >= 2 && machines <= MCC::Online::Roster::kMaxMachines) {
                    s_launch_machines = static_cast<uint8_t>(machines);
                    s_launch_valid = true;
                }
            }

            if (armed) {
                if (!online) {
                    skip_reason = "not online";
                } else if (!Available()) {
                    skip_reason = "not available";
                } else if (!options) {
                    skip_reason = "no launch options";
                } else if (now < armed_at || now - armed_at >= kArmTimeoutMs) {
                    skip_reason = "arm expired";
                } else if (!is_host) {
                    skip_reason = "not host";
                } else {
                    uint8_t opt_camp[16]{};
                    uint8_t save_camp[16]{};
                    NormalizeCampaign(options + 36, opt_camp);
                    NormalizeCampaign(armed->head.campaign, save_camp);
                    if (std::memcmp(options + 20, armed->head.map, 16) != 0) {
                        skip_reason = "different map";
                    } else if (std::memcmp(opt_camp, save_camp, 16) != 0) {
                        skip_reason = "different campaign";
                    } else {
                        attempt = RandomNonZero();
                        s_attempt = attempt;
                        s_attempt_active = true;
                        s_is_host = true;
                        s_host_save = armed;
                        s_stage = 1;
                        save_tick = armed->head.tick;
                        save_players = armed->head.players;
                        save_machines = armed->head.machines;
                        started = true;
                    }
                }
            }
        }

        if (started) {
            MCC::Online::Notice("Loading the last checkpoint...", kLoadingNoticeMs);
            LOG_INFO("[RS] attempt started: attempt={:#x} tick={} players={} machines={}",
                     attempt, save_tick, save_players, save_machines);
        } else if (skip_reason) {
            LOG_INFO("[RS] armed save not started: {}", skip_reason);
        }
    }

    void Reset() {
        std::lock_guard<std::mutex> lock(s_mutex);
        ForgetLocked();
    }

    bool IsPacket(const void* data, size_t size) {
        return WorldLink::IsPacket(data, size, WorldLink::kSaveMagic);
    }

    void Service(uint64_t now, const Machines& machines, const std::vector<Packet>& packets, const Repair::PushFn& push) {
        if (!Available() || !push || machines.count < 2 || machines.self < 0 || machines.host < 0)
            return;

        const bool is_host = (machines.self == machines.host);
        if (is_host) {
            bool need_load = false;
            uint64_t gen = 0;
            uint8_t campaign[16]{};
            CoopSave::Head expect{};
            int want_players = 0;
            int save_players = 0;
            bool log_provided = false;
            uint32_t provided_attempt = 0;
            int32_t provided_tick = 0;
            size_t provided_packed = 0;

            {
                std::lock_guard<std::mutex> lock(s_mutex);
                // The clients load at the same tick, but later: a refusal could overtake it.
                if (s_stage == 3 || s_stage == 4)
                    return;
                s_gone = 0;
                for (int i = 0; i < machines.count; ++i) {
                    if (machines.gone & (1u << i))
                        s_gone |= 1u << ((i - machines.host + machines.count) % machines.count);
                }
                if (s_host_drop_slots) {
                    s_host.Reset();
                    s_host_drop_slots = false;
                }
                for (const auto& pkt : packets) {
                    int idx = -1;
                    for (int i = 0; i < machines.count; ++i) {
                        if (machines.ids[i] == pkt.from) {
                            idx = i;
                            break;
                        }
                    }
                    if (idx < 0)
                        continue;
                    int place = (idx - machines.host + machines.count) % machines.count;
                    if (place >= 1 && place < WorldLink::kMaxClients)
                        s_host.OnPacket(pkt.from, place, 0, pkt.data, static_cast<size_t>(pkt.size), now);
                }

                if (!s_attempt_active || s_host_ended || !s_host_save) {
                    s_host.Refuse(1, now);
                    s_host.Service(now, push);
                    return;
                }

                if (machines.players == 0) {
                    s_host.Service(now, push);
                    return;
                }

                if (!s_players_checked) {
                    if (static_cast<int>(s_host_save->head.players) == machines.players) {
                        s_players_checked = true;
                    } else {
                        need_load = true;
                        gen = s_start_gen;
                        std::memcpy(campaign, s_host_save->head.campaign, 16);
                        expect = s_host_save->head;
                        want_players = machines.players;
                        save_players = s_host_save->head.players;
                    }
                }

                if (!need_load && s_host.Wanted(now)) {
                    auto snap = std::make_shared<WorldLink::Snapshot>();
                    snap->info.tick = s_host_save->head.tick;
                    snap->info.seed = s_host_save->head.seed;
                    snap->info.raw_size = s_host_save->head.raw_size;
                    snap->info.hash = s_host_save->head.raw_hash;
                    snap->info.searches = s_host_save->head.searches;
                    snap->info.attempt = s_attempt;
                    snap->data = s_host_save->packed;
                    snap->made = now;
                    provided_attempt = s_attempt;
                    provided_tick = snap->info.tick;
                    provided_packed = snap->data.size();
                    s_host.Provide(std::move(snap), now);
                    if (!s_host_provided) {
                        s_host_provided = true;
                        log_provided = true;
                    }
                }

                if (!need_load) {
                    s_host.Service(now, push);
                    if (log_provided) {
                        LOG_INFO("[RS] provided: attempt={:#x} tick={} packed={}",
                                 provided_attempt, provided_tick, provided_packed);
                    }
                    return;
                }
            }

            // Different player count: look up a save for the agreed count outside the lock.
            auto alt = CoopSave::Load(campaign, want_players);
            bool cancel_notice = false;
            bool used_alt = false;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                if (gen != s_start_gen || !s_attempt_active || s_host_ended)
                    return;
                // The mission runs already, with the first save's settings.
                if (alt && std::memcmp(alt->head.map, expect.map, 16) == 0 && alt->head.difficulty == expect.difficulty &&
                    alt->head.skulls == expect.skulls && alt->head.options56 == expect.options56 && alt->head.options64 == expect.options64) {
                    s_host_save = std::move(alt);
                    s_players_checked = true;
                    used_alt = true;
                } else {
                    CancelHostLocked(now, "different player count");
                    cancel_notice = true;
                }
                s_host.Service(now, push);
            }

            if (used_alt) {
                LOG_INFO("[RS] switched to save for {} players", want_players);
            } else if (cancel_notice) {
                char msg[128];
                std::snprintf(msg, sizeof(msg),
                              "This checkpoint was made with %d players. Starting the mission from the beginning.",
                              save_players);
                MCC::Online::Notice(msg, kFailNoticeMs);
            }
            return;
        }

        // Client path.
        const uint64_t host_id = machines.ids[machines.host];
        const int place = (machines.self - machines.host + machines.count) % machines.count;
        if (place < 1 || place >= WorldLink::kMaxClients)
            return;

        bool notice_loading = false;
        bool notice_fail = false;
        const char* stop_reason = nullptr; // set once
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            if (!s_client_started) {
                s_client_started = true;
                s_client_since = now;
                s_client.Start(static_cast<uint8_t>(place), RandomNonZero(), 1, 0, now);
                s_stage = 1;
            }
            if (!s_client_done && s_stage < 3) {
                for (const auto& pkt : packets) {
                    if (pkt.from == host_id)
                        s_client.OnPacket(pkt.data, static_cast<size_t>(pkt.size), now);
                }
                if (!s_client_agreed && machines.players != 0) {
                    s_client_agreed = true;
                    s_client_since = now;
                }
                if (!s_client_got_chunk && s_client.received() > 0) {
                    s_client_got_chunk = true;
                    s_client_since = now;
                    notice_loading = true;
                }

                uint64_t limit = kClientNoRosterMs;
                if (s_stage == 2)
                    limit = kClientReadyMs;
                else if (s_client_got_chunk)
                    limit = kClientTransferMs;
                else if (s_client_agreed)
                    limit = kClientNoAnswerMs;
                const bool late = now >= s_client_since && now - s_client_since >= limit;
                if (s_client.refused() || late) {
                    stop_reason = late ? "no answer" : "refused";
                    notice_fail = s_client_got_chunk;
                    s_client_done = true;
                    s_client.Stop(now);
                    s_image.clear();
                    s_image.shrink_to_fit();
                    s_prepared = false;
                    s_stage = notice_fail ? 5 : 0;
                }
            }

            s_client.Service(now, [&](const void* data, int size) {
                push(host_id, data, size);
            });
        }

        if (notice_loading)
            MCC::Online::Notice("Loading the last checkpoint...", kLoadingNoticeMs);
        if (stop_reason)
            LOG_INFO("[RS] client stopped: {}", stop_reason);
        if (notice_fail)
            MCC::Online::Notice("Couldn't get the checkpoint to every PC. Starting the mission from the beginning.", kFailNoticeMs);
    }

    void BeforePending(uintptr_t base, int client) {
        if (!Available() || !base)
            return;
        uintptr_t time_ptr = *reinterpret_cast<uintptr_t*>(base + OFFSET_HALO1_PV_GAME_TIME);
        int tick = time_ptr ? *reinterpret_cast<const int*>(time_ptr + 12) : 0;
        if (tick < 1)
            return;

        World::Holder holder;
        if (!World::FindHolder(base, holder))
            return;

        uint64_t now = GetTickCount64();

        if (client == 0) {
            bool active = false;
            bool need_prepare = false;
            std::shared_ptr<const CoopSave::Save> save;
            uint32_t attempt = 0;
            int stage = 0;
            uint64_t gen = 0;
            int machines_count = 0;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                active = s_attempt_active && !s_host_ended;
                stage = s_stage;
                attempt = s_attempt;
                gen = s_start_gen;
                machines_count = s_launch_machines;
                if (active && !s_prepared && !s_prepare_failed && s_players_checked && s_host_save) {
                    need_prepare = true;
                    save = s_host_save;
                }
            }
            if (!active)
                return;

            if (need_prepare && save) {
                WorldLink::Info info{};
                info.tick = save->head.tick;
                info.seed = save->head.seed;
                info.raw_size = save->head.raw_size;
                info.hash = save->head.raw_hash;
                info.searches = save->head.searches;
                info.attempt = attempt;
                std::vector<uint8_t> raw;
                size_t sounds_size = 0;
                const char* err = nullptr;
                bool ok = PrepareImage(base, holder, info, save->packed, raw, sounds_size, err);
                if (ok) {
                    std::lock_guard<std::mutex> lock(s_mutex);
                    if (gen != s_start_gen || !s_attempt_active || s_host_ended)
                        return;
                    s_image = std::move(raw);
                    s_image_state_size = holder.size;
                    s_image_sounds_size = sounds_size;
                    s_image_info = info;
                    s_prepared = true;
                    s_prepared_attempt = attempt;
                    s_stage = 2;
                    stage = 2;
                    LOG_INFO("[RS] prepared: attempt={:#x} tick={}", attempt, info.tick);
                } else {
                    {
                        std::lock_guard<std::mutex> lock(s_mutex);
                        if (gen != s_start_gen || !s_attempt_active || s_host_ended)
                            return;
                        s_prepare_failed = true;
                        CancelHostLocked(now, err ? err : "prepare failed");
                    }
                    MCC::Online::Notice("Couldn't get the checkpoint to every PC. Starting the mission from the beginning.", kFailNoticeMs);
                    return;
                }
            }

            if (stage == 3) {
                if (now >= s_loading_since && now - s_loading_since >= kLoadTimeoutMs) {
                    *reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_REQUESTS + 2) = 0;
                    {
                        std::lock_guard<std::mutex> lock(s_mutex);
                        CancelHostLocked(now, "load tick timeout");
                    }
                    MCC::Online::Notice("Couldn't get the checkpoint to every PC. Starting the mission from the beginning.", kFailNoticeMs);
                }
                return;
            }

            if (tick >= kHostMinTick) {
                if (s_host_wait_since == 0)
                    s_host_wait_since = now;
                auto any_pending = reinterpret_cast<AnyPendingFn>(base + OFFSET_HALO1_PF_ANY_PENDING);
                if (!any_pending() &&
                    *reinterpret_cast<const int32_t*>(base + OFFSET_HALO1_PV_COOP_STATE) == 0 &&
                    *reinterpret_cast<const uint8_t*>(base + OFFSET_HALO1_PV_COOP_QUIT) == 0) {
                    bool start_load = false;
                    {
                        std::lock_guard<std::mutex> lock(s_mutex);
                        bool all = s_prepared && gen == s_start_gen && s_attempt_active && !s_host_ended;
                        for (int place = 1; place < machines_count; ++place)
                            all = all && (s_host.Ready(place, s_attempt, now) || (s_gone & (1u << place)) != 0);
                        // All machines are at the same tick, so in the same mission: the save is either valid for all or for none.
                        if (all && !World::StateValid(base, s_image.data())) {
                            CancelHostLocked(now, "another mission");
                            return;
                        }
                        if (all) {
                            s_stage = 3;
                            s_marked = false;
                            start_load = true;
                        }
                    }
                    if (start_load) {
                        s_loading_since = now;
                        *reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_REQUESTS + 2) = 1;
                        LOG_INFO("[RS] all ready after {} ms (attempt={:#x})", now - s_host_wait_since, attempt);
                        return;
                    }
                }
                if (now >= s_host_wait_since && now - s_host_wait_since >= kHostWaitMs) {
                    {
                        std::lock_guard<std::mutex> lock(s_mutex);
                        CancelHostLocked(now, "clients not ready within 45 s");
                    }
                    MCC::Online::Notice("Couldn't get the checkpoint to every PC. Starting the mission from the beginning.", kFailNoticeMs);
                }
            }
            return;
        }

        // Client path.
        if (client >= 1) {
            bool need_prepare = false;
            WorldLink::Info info{};
            std::vector<uint8_t> packed;
            uint64_t gen = 0;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                gen = s_start_gen;
                if (!s_prepared && !s_prepare_failed && s_client.active() && s_client.complete() && !s_client.refused()) {
                    need_prepare = true;
                    info = s_client.info();
                    packed = s_client.data();
                }
            }
            if (need_prepare) {
                std::vector<uint8_t> raw;
                size_t sounds_size = 0;
                const char* err = nullptr;
                bool ok = PrepareImage(base, holder, info, packed, raw, sounds_size, err);
                std::lock_guard<std::mutex> lock(s_mutex);
                if (gen != s_start_gen || s_client_done)
                    return;
                if (ok) {
                    s_image = std::move(raw);
                    s_image_state_size = holder.size;
                    s_image_sounds_size = sounds_size;
                    s_image_info = info;
                    s_prepared = true;
                    s_prepared_attempt = info.attempt;
                    s_stage = 2;
                    s_client_since = now;
                    s_client.SetReady(info.attempt);
                    LOG_INFO("[RS] ready: attempt={:#x} tick={}", info.attempt, info.tick);
                } else {
                    s_prepare_failed = true;
                    LOG_INFO("[RS] client prepare failed: {}", err ? err : "unknown");
                }
            }

            // Look for a marked load tick 7 at the front of the client queue.
            auto* queue = reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_CLIENT_QUEUE);
            auto* data = *reinterpret_cast<const uint8_t**>(queue);
            int32_t count = *reinterpret_cast<const int32_t*>(queue + 8);
            if (data && count > 0) {
                int32_t state = 0;
                uint32_t magic = 0;
                uint32_t rec_attempt = 0;
                std::memcpy(&magic, data, sizeof(magic));
                std::memcpy(&rec_attempt, data + 4, sizeof(rec_attempt));
                std::memcpy(&state, data + 96, sizeof(state));
                if (state == 7 && magic == kMarkMagic) {
                    *reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_REQUESTS + 2) = 1;
                    std::lock_guard<std::mutex> lock(s_mutex);
                    if (s_prepared && s_prepared_attempt == rec_attempt) {
                        s_stage = 3;
                    } else if (!s_client_warned_no_save) {
                        s_client_warned_no_save = true;
                        LOG_INFO("[RS] got mark for attempt {:#x} without prepared save; loading holder", rec_attempt);
                    }
                }
            }
        }
    }

    void AfterPending(uintptr_t base, int client) {
        if (!Available() || !base || client < 0)
            return;

        const auto* time = *reinterpret_cast<const uint8_t* const*>(base + OFFSET_HALO1_PV_GAME_TIME);
        int32_t tick = 0;
        if (time)
            std::memcpy(&tick, time + 12, sizeof(tick));
        bool can_capture = false;
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            can_capture = s_launch_valid && (s_stage == 0 || s_stage == 4 || s_stage == 5);
            // The start of the mission must not take the place of the save while a client doesn't know yet if the host resumes.
            if (!s_is_host && !s_client_done && s_stage < 4)
                can_capture = s_launch_valid && !s_client_got_chunk && tick >= kClientAskTicks;
        }
        if (!can_capture) {
            s_capture_save_flag.store(false, std::memory_order_release);
            return;
        }

        World::Holder holder;
        if (!World::FindHolder(base, holder))
            return;

        const uint8_t* live_map = holder.live + 348;
        const bool in_map = tick >= 1 && holder.live[4] != 0;
        if (in_map && (!s_mission_map_valid || std::memcmp(s_mission_map, live_map, 16) != 0)) {
            s_mission_change_pending = s_mission_map_valid;
            std::memcpy(s_mission_map, live_map, 16);
            s_mission_map_valid = true;
        }

        if (s_capture_save_flag.exchange(false, std::memory_order_acq_rel) && World::HasSave(base, holder)) {
            Capture(base, holder, World::Saved(holder));
            s_mission_change_pending = false;
            return;
        }

        // Reached from the mission before: only some missions save at their start, so take the world itself.
        if (in_map && s_mission_change_pending && tick >= kMissionStartTick &&
            !reinterpret_cast<AnyPendingFn>(base + OFFSET_HALO1_PF_ANY_PENDING)()) {
            s_mission_change_pending = false;
            if (World::StateValid(base, holder.live))
                Capture(base, holder, holder.live);
        }
    }

    void StateTick(int kind, bool done) {
        if (kind == 5 && done)
            s_capture_save_flag.store(true, std::memory_order_release);
    }

    void Mark(uint8_t record[kRecordSize]) {
        if (!record)
            return;
        int32_t state = 0;
        std::memcpy(&state, record + 96, sizeof(state));
        if (state != 7)
            return;
        std::lock_guard<std::mutex> lock(s_mutex);
        if (s_is_host && s_stage == 3 && !s_marked) {
            std::memcpy(record, &kMarkMagic, sizeof(kMarkMagic));
            std::memcpy(record + 4, &s_attempt, sizeof(s_attempt));
            s_marked = true;
        }
    }

    bool BeforeLoad(uintptr_t base) {
        if (!Available() || !base)
            return false;
        World::Holder holder;
        World::OwnPart own;
        if (!World::FindHolder(base, holder) || !World::FindOwnPart(base, holder.live, holder.size, own))
            return false;
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            if (s_stage != 3 || (s_is_host && !s_marked) || !s_prepared || holder.size != s_image_state_size)
                return false;
            s_load_image = std::move(s_image);
            s_prepared = false;
        }

        World::PatchOwnPart(s_load_image.data(), holder.live, own);
        World::ReadUnits(s_load_image.data(), own, s_load_units);
        World::Install(base, holder, s_load_image.data());
        return true;
    }

    void AfterLoad(uintptr_t base) {
        World::ClearRequests(base);
        const int32_t none[4] = {-1, -1, -1, -1};
        World::Steer(base, none);
        World::Steer(base, s_load_units);

        *reinterpret_cast<uint32_t*>(base + OFFSET_HALO1_PV_RANDOM_SEED) = s_image_info.seed;
        auto* searches = reinterpret_cast<int32_t*>(base + OFFSET_HALO1_PV_SEARCH_COUNT);
        *searches = (std::max)(*searches, s_image_info.searches);

        const auto sounds = World::FindSoundTimes(base);
        if (sounds.size() * sizeof(World::SoundTimes) == s_image_sounds_size)
            World::SetSoundTimes(sounds, s_load_image.data() + s_image_state_size);

        World::SetBorrowed(true);

        const int32_t tick = s_image_info.tick;
        const uint32_t attempt = s_image_info.attempt;
        const uint32_t seed = s_image_info.seed;
        const int32_t sc = s_image_info.searches;
        const uint64_t now = GetTickCount64();

        {
            std::lock_guard<std::mutex> lock(s_mutex);
            s_stage = 4;
            s_attempt_active = false;
            s_host_save.reset();
            if (!s_is_host)
                s_client.Stop(now);
        }

        s_load_image = {};
        MCC::Online::Notice("Checkpoint loaded.", kLoadedNoticeMs);
        LOG_INFO("[RS] loaded: tick {} attempt {:#x} seed {:#x} searches {}", tick, attempt, seed, sc);
    }

    // The repair took the marked load tick away: without this the save would still be put in place at the next ordinary load.
    void Repaired() {
        std::lock_guard<std::mutex> lock(s_mutex);
        if (s_is_host || s_stage != 3)
            return;
        s_stage = 4;
        s_prepared = false;
        s_image = {};
        s_client_done = true;
        s_client.Stop(GetTickCount64());
        LOG_INFO("[RS] repaired instead of loaded");
    }

    int Stage() {
        std::lock_guard<std::mutex> lock(s_mutex);
        return s_stage;
    }
}
