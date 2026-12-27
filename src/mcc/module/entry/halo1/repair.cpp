#include "halo1.h"
#include "world.h"

#include "global/Global.h"
#include "mcc/online/Online.h"
#include "mcc/online/Pack.h"
#include "mcc/online/WorldLink.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace Halo1::Entry::Repair {
    EntryFeature("Halo CE online co-op world repair",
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
                 OFFSET_HALO1_PV_GAME_WON,
                 OFFSET_HALO1_PV_SAVE_HOLDER,
                 OFFSET_HALO1_PV_SAVE_THERE,
                 OFFSET_HALO1_PV_SAVE_HEADER,
                 OFFSET_HALO1_PV_GAME_GLOBALS,
                 OFFSET_HALO1_PV_PLAYERS,
                 OFFSET_HALO1_PV_LOCAL_PLAYERS,
                 OFFSET_HALO1_PV_GAME_TIME,
                 OFFSET_HALO1_PV_RANDOM_SEED,
                 OFFSET_HALO1_PV_COOP_CLIENT_QUEUE,
                 OFFSET_HALO1_PV_COOP_NEXT_TICK,
                 OFFSET_HALO1_PV_COOP_CONSUMED,
                 OFFSET_HALO1_PV_COOP_STATE,
                 OFFSET_HALO1_PV_COOP_QUIT);

    namespace WorldLink = MCC::Online::WorldLink;
    namespace Pack = MCC::Online::Pack;

    namespace {
        constexpr size_t kRecordSize = 108;
        constexpr int kMinGameTick = 30;
        constexpr uint64_t kWatchdogMs = 2000;
        constexpr int kWatchdogFrames = 60;
        constexpr uint64_t kHoldTimeoutMs = 8000;
        constexpr uint64_t kHoldMaxMs = 30000;
        constexpr uint64_t kMinWaitMs = 3000;       // between repairs
        constexpr int kQuickRepairs = 3;            // that many in a row; if the drift still comes back, the wait doubles each time
        constexpr uint64_t kFailedWaitMs = 10000;   // an attempt that fails costs a standstill of 8 s
        constexpr uint64_t kMaxWaitMs = 60000;
        constexpr uint64_t kRepeatWindowMs = 60000;
        constexpr int kNoticeMs = 10000;
        constexpr int kBackNoticeMs = 4000;
        constexpr int32_t kToMenuLevel = 10; // state tick: the campaign is over, or the next map is missing

        using Record = std::array<uint8_t, kRecordSize>;
        using AnyPendingFn = bool (*)();

        // Guards only the WorldLink objects and State; never held while copying, packing, unpacking or calling the engine.
        std::mutex s_mutex;
        WorldLink::Host s_host;
        WorldLink::Client s_client;
        State s_state{};

        // Game-thread state.
        bool s_want_hold = false;
        bool s_holding = false;
        bool s_gave_up = false;
        bool s_apply_refused = false;
        bool s_logged_state_mismatch = false;
        int s_skip = 0;
        int s_played = 0;
        uint32_t s_request = 0;
        uint32_t s_nonce = 0;
        uint64_t s_hold_since = 0;
        uint64_t s_next_try = 0;
        uint64_t s_wait_ms = kMinWaitMs;
        uint64_t s_last_success_ms = 0;
        int s_in_a_row = 0;
        std::vector<Record> s_held;

        // halo1.dll stays loaded from mission to mission, and nothing in the stream says that one ended.
        std::string s_map;
        std::vector<std::string> s_maps; // all since the DLL was loaded
        bool s_follow = false;
        bool s_can_repair = false; // as of this frame: in a running mission, not in its first second

        // Watchdog for a stuck state tick at the front of the client queue.
        bool s_watch_active = false;
        int s_watch_index = 0;
        uint64_t s_watch_since = 0;
        int s_watch_frames = 0;

        uintptr_t ModuleBase();

        bool Available() {
            return entry_feature_offsets.Available() && ModuleBase() != 0;
        }

        // Not with a player count set by hand: the mod's tick channel is off then.
        bool Enabled() {
            return Available() && MCC::Online::Halo1Override() == 0;
        }

        void ClearWatchdog() {
            s_watch_active = false;
            s_watch_index = 0;
            s_watch_since = 0;
            s_watch_frames = 0;
        }

        int32_t RecordState(const uint8_t* rec) {
            int32_t v = 0;
            std::memcpy(&v, rec + 96, sizeof(v));
            return v;
        }

        int32_t RecordIndex(const uint8_t* rec) {
            int32_t v = 0;
            std::memcpy(&v, rec + 100, sizeof(v));
            return v;
        }

        bool IsWatchedState(int32_t state) {
            return state == 1 || state == 5 || state == 7 || state == 9 || state == kToMenuLevel;
        }

        void CopySaveBytes(uintptr_t base, uint8_t out[23]) {
            std::memset(out, 0, 23);
            const auto* req = reinterpret_cast<const uint8_t*>(base + OFFSET_HALO1_PV_REQUESTS);
            std::memcpy(out + 0, req + 0x04, 2);
            out[2] = req[0x06];
            std::memcpy(out + 3, req + 0x08, 8);
            std::memcpy(out + 11, req + 0x14, 2);
            out[13] = req[0x17];
            out[14] = req[0x18];
            std::memcpy(out + 15, req + 0x3C, 2);
            std::memcpy(out + 17, req + 0x3E, 2);
        }

        void RestoreSaveBytes(uintptr_t base, const uint8_t in[23]) {
            auto* req = reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_REQUESTS);
            std::memcpy(req + 0x04, in + 0, 2);
            req[0x06] = in[2];
            std::memcpy(req + 0x08, in + 3, 8);
            std::memcpy(req + 0x14, in + 11, 2);
            req[0x17] = in[13];
            req[0x18] = in[14];
            std::memcpy(req + 0x3C, in + 15, 2);
            std::memcpy(req + 0x3E, in + 17, 2);
        }

        void DrainQueue(uintptr_t base) {
            auto* queue = reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_CLIENT_QUEUE);
            auto* data = *reinterpret_cast<const uint8_t**>(queue);
            auto* count = reinterpret_cast<int32_t*>(queue + 8);
            if (!data || *count <= 0) {
                *count = 0;
                return;
            }
            for (int32_t i = 0; i < *count; ++i) {
                Record r{};
                std::memcpy(r.data(), data + static_cast<size_t>(i) * kRecordSize, kRecordSize);
                s_held.push_back(r);
            }
            *count = 0;
        }

        void ClearRequestFlag(uintptr_t base, int kind) {
            auto* req = reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_REQUESTS);
            if (kind == 1) {
                int16_t none = -1;
                std::memcpy(req + 0x1E, &none, sizeof(none));
            } else if (kind == 5) {
                req[0x07] = 0;
            } else if (kind == 7) {
                req[0x02] = 0;
            } else if (kind == 9) {
                req[0x00] = 0;
            }
        }

        void ResolveStuckFront(uintptr_t base, int32_t state) {
            auto* queue = reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_CLIENT_QUEUE);
            auto* data = *reinterpret_cast<uint8_t**>(queue);
            auto* count = reinterpret_cast<int32_t*>(queue + 8);
            auto* req = reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_REQUESTS);
            if (state == 1 || state == 5) {
                if (data && *count > 0) {
                    if (*count > 1)
                        std::memmove(data, data + kRecordSize, static_cast<size_t>(*count - 1) * kRecordSize);
                    --(*count);
                    ++(*reinterpret_cast<int32_t*>(base + OFFSET_HALO1_PV_COOP_CONSUMED));
                    LOG_INFO("[DR] dropped stuck state tick {}", state);
                }
            } else if (state == 7) {
                req[0x02] = 1;
                LOG_INFO("[DR] followed stuck load tick 7");
            } else if (state == 9) {
                req[0x00] = 1;
                LOG_INFO("[DR] followed stuck restart tick 9");
            } else if (state == kToMenuLevel) {
                req[0x22] = 1;
                LOG_INFO("[DR] followed the host to the menu level");
            }
        }

        void ScheduleBackoff(uint64_t now) {
            s_wait_ms = (std::min)((std::max)(s_wait_ms * 2, kFailedWaitMs), kMaxWaitMs);
            s_next_try = now + s_wait_ms;
        }

        void GiveUp(uint64_t now, const char* reason) {
            for (const auto& rec : s_held)
                Online::Append(rec.data());
            size_t restored = s_held.size();
            s_held.clear();

            s_holding = false;
            s_want_hold = false;
            s_apply_refused = false;
            s_logged_state_mismatch = false;
            s_gave_up = true;
            ClearWatchdog();
            ScheduleBackoff(now);

            {
                std::lock_guard<std::mutex> lock(s_mutex);
                s_client.Stop(now);
                s_state.holding = false;
                ++s_state.failed;
            }

            MCC::Online::Notice("Out of sync with the host. Restart the mission to fix it.", kNoticeMs);
            LOG_INFO("[DR] gave up: {} (restored={} next_try_in={}ms)",
                     reason, restored, s_next_try - now);
        }

        void ClearMissionState(bool reset_counters) {
            s_want_hold = false;
            s_holding = false;
            s_gave_up = false;
            World::SetBorrowed(false);
            s_apply_refused = false;
            s_logged_state_mismatch = false;
            s_played = 0;
            s_hold_since = 0;
            s_next_try = 0;
            s_wait_ms = kMinWaitMs;
            s_last_success_ms = 0;
            s_in_a_row = 0;
            s_held.clear();
            s_follow = false;
            s_can_repair = false;
            ClearWatchdog();

            std::lock_guard<std::mutex> lock(s_mutex);
            s_client.Reset();
            s_state.holding = false;
            // The host keeps sending through a change of mission: its copy is of the world before some tick, and the
            // client gets every tick after that one.
            if (reset_counters) {
                s_skip = 0;
                s_host.Reset();
                s_state.repairs = 0;
                s_state.failed = 0;
            }
        }

        // Start of a frame, on every machine.
        void NoteMap(uintptr_t base) {
            const auto* header = *reinterpret_cast<const uint8_t* const*>(base + OFFSET_HALO1_PV_SAVE_HEADER);
            if (!header)
                return;
            const char* name = reinterpret_cast<const char*>(header) + 4;
            if (name[0] == 0 || strncmp(name, s_map.c_str(), 255) == 0)
                return;
            std::string map = World::MapName(header);
            LOG_INFO("[DR] mission {}", map);
            s_map = map;
            if (std::find(s_maps.begin(), s_maps.end(), map) == s_maps.end())
                s_maps.push_back(map);
            // The ticks go on through a change of mission, so nothing held back may get lost.
            for (const auto& rec : s_held)
                Online::Append(rec.data());
            ClearMissionState(false);
        }

        // The host has reached the next mission and this machine's own world never will: end this one here too. The next
        // one starts out of step and gets repaired.
        void Follow(uintptr_t base, uint64_t now) {
            for (const auto& rec : s_held)
                Online::Append(rec.data());
            s_held.clear();
            s_follow = false;
            s_holding = false;
            s_want_hold = false;
            s_apply_refused = false;
            s_next_try = now + kFailedWaitMs;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                s_client.Stop(now);
                s_state.holding = false;
            }
            *reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_GAME_WON) = 1;
            MCC::Online::Notice("The others are in the next mission. Following them...", kNoticeMs);
            LOG_INFO("[DR] following the host to the next mission");
        }

        bool Apply(uintptr_t base);
    }

    Halo1Entry(entry_pending, OFFSET_HALO1_PF_PENDING, int, pending) {
        uintptr_t base = ModuleBase();
        int client = Online::Client();
        Resume::BeforePending(base, client);
        if (Enabled() && s_holding && !s_apply_refused) {
            bool ready_to_apply = false;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                ready_to_apply = s_client.complete();
            }
            if (ready_to_apply && Apply(base))
                return 1;
        }
        int ret = ((pending_t)entry_pending.m_pOriginal)();
        Resume::AfterPending(base, client);
        return ret;
    }

    Halo1Entry(entry_state_tick, OFFSET_HALO1_PF_STATE_TICK, char, state_tick, int kind) {
        auto original = (state_tick_t)entry_state_tick.m_pOriginal;
        auto call_original = [&]() -> char {
            char ret = original(kind);
            if (ret == 1 && kind == 5)
                World::SetBorrowed(false);
            Resume::StateTick(kind, ret == 1);
            return ret;
        };
        if (!Enabled())
            return call_original();

        if (!Online::IsClient())
            return call_original();

        if (s_holding)
            return 0;

        uintptr_t base = ModuleBase();
        auto* queue = reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_CLIENT_QUEUE);
        auto* data = *reinterpret_cast<const uint8_t**>(queue);
        int32_t count = *reinterpret_cast<const int32_t*>(queue + 8);
        if (!data || count <= 0)
            return call_original();

        int32_t front_state = RecordState(data);
        if (front_state == kind)
            return call_original();
        if (kind == kToMenuLevel)
            return call_original();

        uint64_t now = GetTickCount64();
        if (s_can_repair && !s_gave_up && now >= s_next_try) {
            s_want_hold = true;
            if (!s_logged_state_mismatch) {
                s_logged_state_mismatch = true;
                LOG_INFO("[DR] state tick mismatch: asked={} front={}", kind, front_state);
            }
            return 0;
        }

        ClearRequestFlag(base, kind);
        return 0;
    }

    Halo1Entry(entry_load_state, OFFSET_HALO1_PF_LOAD_STATE, void, load_state) {
        uintptr_t base = ModuleBase();
        bool resumed = Resume::BeforeLoad(base);
        ((load_state_t)entry_load_state.m_pOriginal)();
        if (resumed) {
            Resume::AfterLoad(base);
            return;
        }
        if (!World::Borrowed())
            return;
        auto* local_globals = *reinterpret_cast<const uint8_t**>(base + OFFSET_HALO1_PV_LOCAL_PLAYERS);
        if (!local_globals)
            return;
        int32_t units[4] = {-1, -1, -1, -1};
        for (int slot = 0; slot < 4; ++slot)
            std::memcpy(&units[slot], local_globals + 200 + 4 * slot, sizeof(units[slot]));
        World::Steer(base, units);
    }

    namespace {
        uintptr_t ModuleBase() {
            return entry_pending.m_target
                ? static_cast<uintptr_t>(entry_pending.m_target - entry_pending.m_offset)
                : 0;
        }

        bool Apply(uintptr_t base) {
            uint64_t start_ms = GetTickCount64();
            WorldLink::Info info{};
            std::vector<uint8_t> packed;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                if (!s_client.complete())
                    return false;
                info = s_client.info();
                packed = s_client.data();
            }

            World::Holder holder;
            if (!World::FindHolder(base, holder)) {
                s_apply_refused = true;
                LOG_INFO("[DR] apply refused: no valid save holder");
                return false;
            }
            uint8_t* live = holder.live;
            size_t state_size = holder.size;

            if (info.tick < s_played) {
                s_apply_refused = true;
                LOG_INFO("[DR] apply refused: snapshot tick {} < played {}", info.tick, s_played);
                return false;
            }

            // World, sound times, checkpoint.
            bool has_cp = info.has_checkpoint != 0;
            const size_t states_size = has_cp ? state_size * 2 : state_size;
            const size_t sounds_size = info.raw_size - states_size;
            if (info.raw_size < states_size || sounds_size > World::kMaxTags * sizeof(World::SoundTimes)) {
                s_apply_refused = true;
                LOG_INFO("[DR] apply refused: raw_size={} state={} cp={}", info.raw_size, state_size, has_cp ? 1 : 0);
                return false;
            }

            std::vector<uint8_t> raw(info.raw_size);
            if (!Pack::Unpack(packed.data(), packed.size(), raw.data(), raw.size())) {
                s_apply_refused = true;
                LOG_INFO("[DR] apply refused: unpack failed");
                return false;
            }
            if (Pack::Hash(raw.data(), raw.size()) != info.hash) {
                s_apply_refused = true;
                LOG_INFO("[DR] apply refused: hash mismatch");
                return false;
            }

            uint8_t* world = raw.data();
            const uint8_t* host_sounds = world + state_size;
            uint8_t* checkpoint = has_cp ? (raw.data() + state_size + sounds_size) : nullptr;
            if (checkpoint) {
                for (size_t i = 0; i < state_size; ++i)
                    checkpoint[i] ^= world[i];
            }

            if (!World::StateValid(base, world)) {
                s_apply_refused = true;
                const auto* header = *reinterpret_cast<const uint8_t* const*>(base + OFFSET_HALO1_PV_SAVE_HEADER);
                size_t header_at = 0;
                std::string map;
                if (World::InState(live, state_size, header, 260, header_at))
                    map = World::MapName(world + header_at);
                // Not when the host is still in a mission this machine has left already.
                s_follow = !map.empty() && std::find(s_maps.begin(), s_maps.end(), map) == s_maps.end();
                LOG_INFO("[DR] apply refused: the host's world is {}, this one {}", map, s_map);
                return false;
            }
            const auto sounds = World::FindSoundTimes(base);
            if (sounds.size() * sizeof(World::SoundTimes) != sounds_size) {
                s_apply_refused = true;
                LOG_INFO("[DR] apply refused: {} sounds here, {} bytes from the host", sounds.size(), sounds_size);
                return false;
            }
            if (checkpoint && !World::StateValid(base, checkpoint)) {
                has_cp = false;
                checkpoint = nullptr;
            }

            World::OwnPart own;
            if (!World::FindOwnPart(base, live, state_size, own)) {
                s_apply_refused = true;
                LOG_INFO("[DR] apply refused: own-part layout out of bounds");
                return false;
            }

            World::PatchOwnPart(world, live, own);
            if (checkpoint) {
                // Its own save of the same moment knows where its players looked then.
                const uint8_t* saved = World::Saved(holder);
                bool same = World::HasSave(base, holder) &&
                            World::StateValid(base, saved) && std::memcmp(saved + own.clock, checkpoint + own.clock, 4) == 0;
                World::PatchOwnPart(checkpoint, same ? saved : live, own);
            }

            int32_t units[4] = {-1, -1, -1, -1};
            World::ReadUnits(world, own, units);

            World::ClearRequests(base);
            World::Install(base, holder, world);

            ((load_state_t)entry_load_state.m_pOriginal)();
            World::ClearRequests(base);

            World::Steer(base, units);

            *reinterpret_cast<uint32_t*>(base + OFFSET_HALO1_PV_RANDOM_SEED) = info.seed;
            // The objects carry the host's search numbers. While this machine's counter still had to pass them, a search could
            // take an object for one it has seen already (read in the code, never seen to happen).
            auto* searches = reinterpret_cast<int32_t*>(base + OFFSET_HALO1_PV_SEARCH_COUNT);
            *searches = (std::max)(*searches, info.searches);
            World::SetSoundTimes(sounds, host_sounds);
            RestoreSaveBytes(base, info.save);
            Online::Resume(info.tick, info.gone);
            Resume::Repaired();

            if (checkpoint) {
                World::Install(base, holder, checkpoint);
                World::SetBorrowed(true);
            } else {
                holder.object[32] = 0;
                *reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_SAVE_THERE) = 0;
                World::SetBorrowed(false);
            }

            s_skip = info.tick;
            int first_held_or_next = s_held.empty()
                ? *reinterpret_cast<int32_t*>(base + OFFSET_HALO1_PV_COOP_NEXT_TICK)
                : RecordIndex(s_held.front().data());
            int dropped = 0;
            auto* consumed = reinterpret_cast<int32_t*>(base + OFFSET_HALO1_PV_COOP_CONSUMED);
            for (const auto& rec : s_held) {
                if (RecordIndex(rec.data()) < info.tick) {
                    ++(*consumed);
                    ++dropped;
                } else {
                    Online::Append(rec.data());
                }
            }
            s_held.clear();

            uint64_t done_ms = GetTickCount64();
            s_holding = false;
            s_gave_up = false;
            s_want_hold = false;
            s_apply_refused = false;
            s_logged_state_mismatch = false;
            ClearWatchdog();

            s_in_a_row = (s_in_a_row > 0 && done_ms - s_last_success_ms < kRepeatWindowMs) ? s_in_a_row + 1 : 1;
            s_wait_ms = (s_in_a_row <= kQuickRepairs) ? kMinWaitMs : (std::min)(s_wait_ms * 2, kMaxWaitMs);
            s_last_success_ms = done_ms;
            s_next_try = done_ms + s_wait_ms;

            {
                std::lock_guard<std::mutex> lock(s_mutex);
                s_client.Stop(done_ms);
                s_state.holding = false;
                ++s_state.repairs;
            }

            MCC::Online::Notice("Back in sync.", kBackNoticeMs);
            LOG_INFO("[DR] applied T={} first={} dropped={} cp={} ms={}",
                     info.tick, first_held_or_next, dropped, has_cp ? 1 : 0, done_ms - start_ms);
            return true;
        }
    }

    void Reset() {
        ClearMissionState(true);
        s_map.clear();
        s_maps.clear();
    }

    namespace {
        // Also when halo1.dll was loaded again without a call to Reset.
        void NewStream(uint32_t nonce) {
            if (nonce == s_nonce)
                return;
            Reset();
            s_nonce = nonce;
        }
    }

    void Drifted() {
        if (Enabled() && s_can_repair && !s_holding && GetTickCount64() >= s_next_try)
            s_want_hold = true;
    }

    bool ClientFrame(uintptr_t base, int client, uint32_t nonce, bool ready) {
        if (!Enabled() || !base) {
            s_want_hold = false;
            return false;
        }
        NewStream(nonce);

        NoteMap(base);
        uint64_t now = GetTickCount64();
        if (s_holding) {
            DrainQueue(base);
            bool refused = s_apply_refused;
            uint64_t progress = 0;
            if (!refused) {
                std::lock_guard<std::mutex> lock(s_mutex);
                refused = s_client.refused();
                progress = s_client.progress();
            }
            if (s_follow) {
                Follow(base, now);
                return false;
            }
            if (refused) {
                GiveUp(now, "refused");
                return false;
            }
            uint64_t since = (std::max)(s_hold_since, progress);
            if (now >= since && now - since >= kHoldTimeoutMs) {
                GiveUp(now, "timeout");
                return false;
            }
            if (now >= s_hold_since && now - s_hold_since >= kHoldMaxMs) {
                GiveUp(now, "too slow");
                return false;
            }
            return true;
        }

        uintptr_t time_ptr = *reinterpret_cast<uintptr_t*>(base + OFFSET_HALO1_PV_GAME_TIME);
        int game_tick = time_ptr ? *reinterpret_cast<const int*>(time_ptr + 12) : 0;
        s_can_repair = ready && game_tick > kMinGameTick;
        if (!s_can_repair)
            s_want_hold = false;
        if (!ready) {
            ClearWatchdog();
            return false;
        }

        auto* queue = reinterpret_cast<uint8_t*>(base + OFFSET_HALO1_PV_COOP_CLIENT_QUEUE);
        auto* data = *reinterpret_cast<const uint8_t**>(queue);
        int32_t count = *reinterpret_cast<const int32_t*>(queue + 8);
        if (data && count > 0) {
            int32_t front_state = RecordState(data);
            int32_t front_index = RecordIndex(data);
            if (IsWatchedState(front_state)) {
                if (!s_watch_active || s_watch_index != front_index) {
                    s_watch_active = true;
                    s_watch_index = front_index;
                    s_watch_since = now;
                    s_watch_frames = 1;
                } else {
                    ++s_watch_frames;
                    if (now >= s_watch_since && now - s_watch_since >= kWatchdogMs &&
                        s_watch_frames >= kWatchdogFrames) {
                        if (!s_can_repair || s_gave_up || now < s_next_try || front_state == kToMenuLevel) {
                            ResolveStuckFront(base, front_state);
                            ClearWatchdog();
                        } else {
                            s_want_hold = true;
                            LOG_INFO("[DR] watchdog: stuck state={} index={} after {} ms ({} frames)",
                                     front_state, front_index, now - s_watch_since, s_watch_frames);
                            ClearWatchdog();
                        }
                    }
                }
            } else {
                ClearWatchdog();
            }
        } else {
            ClearWatchdog();
        }

        if (!s_want_hold || now < s_next_try)
            return false;

        s_want_hold = false;
        s_holding = true;
        s_apply_refused = false;
        s_logged_state_mismatch = false;
        s_hold_since = now;
        s_held.clear();
        DrainQueue(base);

        s_played = s_held.empty()
            ? *reinterpret_cast<int32_t*>(base + OFFSET_HALO1_PV_COOP_NEXT_TICK)
            : RecordIndex(s_held.front().data());
        ++s_request;
        if (s_request == 0)
            s_request = 1;

        {
            std::lock_guard<std::mutex> lock(s_mutex);
            s_client.Start(static_cast<uint8_t>(client), nonce, s_request, s_played, now);
            s_state.holding = true;
        }

        MCC::Online::Notice("Out of sync with the host. Repairing...", kNoticeMs);
        LOG_INFO("[DR] start holding request={} played={} held={} client={} nonce={:#x}",
                 s_request, s_played, s_held.size(), client, nonce);
        return true;
    }

    int SkipUntil() {
        return Available() ? s_skip : 0;
    }

    void HostFrame(uintptr_t base, uint32_t nonce, int end) {
        if (!Enabled() || !base)
            return;
        NewStream(nonce);

        NoteMap(base);
        uint64_t now = GetTickCount64();
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            if (!s_host.Wanted(now) || s_host.WantedTick(now) > end)
                return;
        }

        auto any_pending = reinterpret_cast<AnyPendingFn>(base + OFFSET_HALO1_PF_ANY_PENDING);
        if (any_pending())
            return;
        if (*reinterpret_cast<const int32_t*>(base + OFFSET_HALO1_PV_COOP_STATE) != 0)
            return;
        if (*reinterpret_cast<const uint8_t*>(base + OFFSET_HALO1_PV_COOP_QUIT) != 0)
            return;
        if (*reinterpret_cast<const int32_t*>(base + OFFSET_HALO1_PV_COOP_NEXT_TICK) != end)
            return;
        // Right after a restart nobody has a body yet: the client's camera would follow one that isn't there, and crash.
        uintptr_t time_ptr = *reinterpret_cast<uintptr_t*>(base + OFFSET_HALO1_PV_GAME_TIME);
        if (!time_ptr || *reinterpret_cast<const int*>(time_ptr + 12) <= kMinGameTick)
            return;

        World::Holder holder;
        if (!World::FindHolder(base, holder))
            return;
        const uint8_t* live = holder.live;
        size_t state_size = holder.size;

        uint64_t start_ms = GetTickCount64();
        bool has_cp = World::HasSave(base, holder);

        uint32_t seed = *reinterpret_cast<const uint32_t*>(base + OFFSET_HALO1_PV_RANDOM_SEED);
        uint32_t gone = Online::Gone();
        uint8_t save[23]{};
        CopySaveBytes(base, save);

        const auto sounds = World::FindSoundTimes(base);
        const size_t sounds_size = sounds.size() * sizeof(World::SoundTimes);
        std::vector<uint8_t> raw(state_size + sounds_size + (has_cp ? state_size : 0));
        std::memcpy(raw.data(), live, state_size);
        for (size_t i = 0; i < sounds.size(); ++i)
            std::memcpy(raw.data() + state_size + i * sizeof(World::SoundTimes), sounds[i], sizeof(World::SoundTimes));
        if (has_cp) {
            const uint8_t* cp = World::Saved(holder);
            uint8_t* dst = raw.data() + state_size + sounds_size;
            for (size_t i = 0; i < state_size; ++i)
                dst[i] = cp[i] ^ raw[i];
        }

        std::vector<uint8_t> packed;
        bool ok = Pack::Pack(raw.data(), raw.size(), packed);
        if (ok && has_cp && packed.size() > WorldLink::kMaxBytes) {
            has_cp = false;
            raw.resize(state_size + sounds_size);
            ok = Pack::Pack(raw.data(), raw.size(), packed);
        }
        if (!ok || packed.empty() || packed.size() > WorldLink::kMaxBytes) {
            std::lock_guard<std::mutex> lock(s_mutex);
            s_host.Refuse(1, now);
            LOG_INFO("[DR] host refused snapshot at T={} (packed={} max={} cp={})",
                     end, packed.size(), WorldLink::kMaxBytes, has_cp ? 1 : 0);
            return;
        }

        auto snap = std::make_shared<WorldLink::Snapshot>();
        snap->info.tick = end;
        snap->info.seed = seed;
        snap->info.raw_size = static_cast<uint32_t>(raw.size());
        snap->info.gone = gone;
        snap->info.searches = *reinterpret_cast<const int32_t*>(base + OFFSET_HALO1_PV_SEARCH_COUNT);
        snap->info.hash = Pack::Hash(raw.data(), raw.size());
        snap->info.has_checkpoint = has_cp ? 1 : 0;
        std::memcpy(snap->info.save, save, sizeof(save));
        snap->data = std::move(packed);
        snap->made = now;

        size_t packed_size = snap->data.size();
        size_t raw_size = raw.size();
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            s_host.Provide(std::move(snap), now);
        }
        LOG_INFO("[DR] host provided T={} raw={} packed={} cp={} ms={}",
                 end, raw_size, packed_size, has_cp ? 1 : 0, GetTickCount64() - start_ms);
    }

    bool IsPacket(const void* data, size_t size) {
        return Available() && WorldLink::IsPacket(data, size);
    }

    void HostPacket(uint64_t from, int client, uint32_t nonce, const void* data, size_t size, uint64_t now) {
        if (!Available())
            return;
        std::lock_guard<std::mutex> lock(s_mutex);
        s_host.OnPacket(from, client, nonce, data, size, now);
    }

    void ClientPacket(const void* data, size_t size, uint64_t now) {
        if (!Available())
            return;
        std::lock_guard<std::mutex> lock(s_mutex);
        s_client.OnPacket(data, size, now);
    }

    void ServiceHost(uint64_t now, const PushFn& push) {
        if (!Available() || !push)
            return;
        std::lock_guard<std::mutex> lock(s_mutex);
        s_host.Service(now, [&](uint64_t to, const void* data, int size) {
            push(to, data, size);
        });
    }

    void ServiceClient(uint64_t now, uint64_t host_id, const PushFn& push) {
        if (!Available() || !push || host_id == 0)
            return;
        std::lock_guard<std::mutex> lock(s_mutex);
        s_client.Service(now, [&](const void* data, int size) {
            push(host_id, data, size);
        });
    }

    uint32_t Clients(uint64_t now) {
        std::lock_guard<std::mutex> lock(s_mutex);
        return s_host.Clients(now);
    }

    State GetState() {
        std::lock_guard<std::mutex> lock(s_mutex);
        return s_state;
    }
}
