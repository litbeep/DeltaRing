// MCC lists one player per PC. These hooks show each PC's splitscreen guests under their owner, in the roster and on the screen where
// members wait for the leader. MCC's own lists and the squad stay as they are, because the mod counts a squad member as one PC.
#include "GuestRows.h"

#include "common.h"
#include "global/Global.h"
#include "hook/Hook.h"
#include "mcc/CGameManager.h"
#include "mcc/mcc.h"
#include "mcc/online/GuestShare.h"
#include "mcc/online/Roster.h"
#include "mcc/splitscreen/Splitscreen.h"
#include "MinHook.h"
#include "offset_mcc.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace MCC::Online::GuestRows {
    namespace {
        constexpr int64_t kChannel = 1103;
        constexpr int kMaxRows = 64;
        constexpr int kMaxPlayerRows = 16;
        constexpr int kMaxGuests = 16;
        constexpr int kMaxRecvPerFrame = 8;
        constexpr size_t kEntrySize = 264;
        constexpr size_t kNameBufCap = 64;
        constexpr size_t kMaxOwnerName = 50;
        constexpr size_t kMemberSize = 80;
        constexpr size_t kLobbyCode = 0xC00; // LOBBY_FILL and the check after it
        constexpr int kGuestShift = 52;       // MCC's own guest ids have the player's slot here

        const AlphaRing::Feature s_offsets{"lobby roster guests", {
            OFFSET_MCC_PV_ROSTER, OFFSET_MCC_PV_ROSTER_SOURCE, OFFSET_MCC_PF_ROSTER_CHANGED,
            OFFSET_MCC_PF_PARTY_UPDATE, OFFSET_MCC_PV_SQUAD_IDS, OFFSET_MCC_PF_PARTY_NOTIFY,
            OFFSET_MCC_PF_LOBBY_MEMBERS, OFFSET_MCC_PF_LOBBY_ADD, OFFSET_MCC_PF_LOBBY_FILL,
            OFFSET_MCC_PF_LOBBY_ORDER, OFFSET_MCC_PF_MEMBER_INDEX, OFFSET_MCC_PF_LOBBY_PRESS,
            OFFSET_MCC_PF_LOBBY_ROW, OFFSET_MCC_PF_MESSAGE, OFFSET_MCC_PF_ROSTER_ICONS}};

        struct RowVector {
            uint8_t** first;
            uint8_t** last;
            uint8_t** end;
        };

        struct alignas(8) RawEntry {
            uint8_t bytes[kEntrySize];
        };

        struct OutPacket {
            uint64_t to = 0;
            int size = 0;
            uint8_t data[sizeof(GuestShare::Packet)]{};
        };

        using SquadIdsFn = bool(__fastcall*)(int*, int64_t, int64_t, int*, uint64_t*, uint64_t*, int64_t, int64_t);

        uint8_t** s_roster_ptr = nullptr;
        int64_t(__fastcall* s_roster_changed)(void*) = nullptr;
        SquadIdsFn* s_squad_ids = nullptr;
        void(__fastcall* s_party_notify)(void*) = nullptr;
        int64_t(__fastcall* s_lobby_add)(void*, const void*) = nullptr;
        uintptr_t s_lobby_fill = 0;
        char*(__fastcall* s_lobby_row)(void*) = nullptr;
        uint32_t(__fastcall* s_message)(int64_t, const char*, const char*, bool) = nullptr;

        std::mutex s_mutex;
        GuestShare::Share s_share;
        uint64_t s_own_xuid = 0;
        GuestShare::Guests s_notified_guests{};
        uint32_t s_notified_version = 0;

        // Rebuilt on demand and kept alive until the next RosterList call.
        std::array<RawEntry, kMaxGuests> s_entries;
        std::array<wchar_t[kNameBufCap], kMaxGuests> s_names;
        std::array<uint8_t*, kMaxRows + kMaxGuests> s_ptrs;
        RowVector s_out_vec{};
        bool s_listing_guests = false;

        template<class T>
        T Read(const void* at, size_t offset) {
            T value{};
            std::memcpy(&value, static_cast<const uint8_t*>(at) + offset, sizeof(value));
            return value;
        }

        template<class T>
        void Write(void* at, size_t offset, T value) {
            std::memcpy(static_cast<uint8_t*>(at) + offset, &value, sizeof(value));
        }

        bool IsPlayerRow(const uint8_t* row) {
            int type = Read<int>(row, 0);
            return type == 0 || type == 1 || type == 3 || type == 5 || type == 7;
        }

        bool ValidVector(const RowVector* vec) {
            if (!vec || reinterpret_cast<uintptr_t>(vec) <= 0x10000)
                return false;
            if (!vec->first || !vec->last || vec->last < vec->first)
                return false;
            return static_cast<size_t>(vec->last - vec->first) <= kMaxRows;
        }

        GuestShare::Guests LocalGuests() {
            auto* setting = AlphaRing::Global::MCC::Splitscreen();
            if (!setting || !setting->b_override)
                return {};
            int locals = std::clamp(MCC::Splitscreen::PlayerCount(), 1, Roster::kMaxLocals);
            GuestShare::Guests out{};
            out.count = static_cast<uint8_t>(locals - 1);
            for (int g = 0; g < out.count; ++g) {
                auto* profile = CGameManager::get_profile(g + 1);
                if (profile && profile->controller_index >= 0 && profile->controller_index <= 3)
                    out.pads |= static_cast<uint8_t>(1u << g);
            }
            return out;
        }

        int SquadPeers(uint64_t* out, int cap) {
            auto fn = s_squad_ids ? *s_squad_ids : nullptr;
            if (!fn)
                return 0;
            int self = -1;
            int unknown = 0;
            uint64_t mask = 0;
            uint64_t ids[17]{};
            if (!fn(&self, 0, 0, &unknown, &mask, ids, 0, 0))
                return 0;
            int count = 0;
            for (int i = 0; i < 17 && count < cap; ++i) {
                if (i != self && (mask & (1ull << i)) != 0 && ids[i] != 0)
                    out[count++] = ids[i];
            }
            return count;
        }

        uint64_t GuestId(uint64_t owner, int g) {
            return (static_cast<uint64_t>(g + 1) << kGuestShift) | (owner & ((1ull << kGuestShift) - 1));
        }

        int GuestSlot(uint64_t xuid) { // 0: not a guest
            uint64_t slot = xuid >> kGuestShift;
            return slot <= GuestShare::kMaxGuests ? static_cast<int>(slot) : 0;
        }

        uint64_t OwnerId(uint64_t xuid) {
            return GuestSlot(xuid) ? xuid & ((1ull << kGuestShift) - 1) : xuid;
        }

        // "Owner (2)" for the std::wstring at `text`. Returns the length.
        size_t GuestName(const uint8_t* text, int g, wchar_t (&out)[kNameBufCap]) {
            size_t size = Read<size_t>(text, 16);
            const wchar_t* owner = Read<size_t>(text, 24) >= 8 ? Read<const wchar_t*>(text, 0)
                                                                : reinterpret_cast<const wchar_t*>(text);
            size_t length = owner ? (std::min)(size, kMaxOwnerName) : 0;
            if (length > 0)
                std::memcpy(out, owner, length * sizeof(wchar_t));
            const wchar_t tail[] = {L' ', L'(', static_cast<wchar_t>(L'2' + g), L')', L'\0'};
            std::memcpy(out + length, tail, sizeof(tail));
            return length + 4;
        }

        // Makes the std::wstring at `text` point to our own characters. Only for copies that nobody destroys.
        void SetText(uint8_t* text, const wchar_t* value, size_t length) {
            Write<const wchar_t*>(text, 0, value);
            Write<uint64_t>(text, 8, 0);
            Write<size_t>(text, 16, length);
            Write<size_t>(text, 24, (std::max)(length, size_t{15}));
        }

        void WriteGuestRow(uint8_t* dst, const uint8_t* owner, int g, bool has_pad, wchar_t (&name)[kNameBufCap]) {
            std::memcpy(dst, owner, kEntrySize);

            Write<uint64_t>(dst, 8, GuestId(Read<uint64_t>(owner, 8), g));

            // A second type 0 row would be mistaken for this PC's own player.
            int owner_type = Read<int>(owner, 0);
            Write<int>(dst, 0, owner_type == 0 ? 3 : owner_type);

            size_t length = GuestName(owner + 16, g, name);
            SetText(dst + 16, name, length);

            // Empty inline clan tag.
            dst[80] = 0;
            std::memset(dst + 88, 0, 24);
            Write<size_t>(dst, 112, size_t{7});

            dst[120] = 0;
            dst[126] = 1;
            dst[128] = 0;
            dst[129] = 0;
            dst[130] = 0;
            dst[256] = has_pad ? 2 : 0;
        }

        DefDetourFunction(void*, __fastcall, RosterList, void* provider) {
            auto* list = static_cast<RowVector*>(ppOriginal_RosterList(provider));
            s_listing_guests = false;
            if (!ValidVector(list))
                return list;

            size_t orig_count = static_cast<size_t>(list->last - list->first);
            int player_rows = 0;
            for (size_t i = 0; i < orig_count; ++i) {
                if (list->first[i] && IsPlayerRow(list->first[i]))
                    ++player_rows;
            }

            GuestShare::Guests local = LocalGuests();
            int used_guests = 0;
            int used_players = player_rows;
            size_t out_count = 0;

            {
                std::lock_guard<std::mutex> lock(s_mutex);
                for (size_t i = 0; i < orig_count; ++i) {
                    uint8_t* row = list->first[i];
                    s_ptrs[out_count++] = row;
                    if (!row || !IsPlayerRow(row))
                        continue;

                    GuestShare::Guests guests =
                        Read<int>(row, 0) == 0 ? local : s_share.Of(Read<uint64_t>(row, 8));
                    int to_add = (std::min)({int(guests.count), kMaxPlayerRows - used_players, kMaxGuests - used_guests});
                    for (int g = 0; g < to_add; ++g) {
                        bool has_pad = (guests.pads & (1u << g)) != 0;
                        WriteGuestRow(s_entries[used_guests].bytes, row, g, has_pad, s_names[used_guests]);
                        s_ptrs[out_count++] = s_entries[used_guests].bytes;
                        ++used_guests;
                        ++used_players;
                    }
                }
            }

            s_listing_guests = used_guests > 0;
            if (!s_listing_guests)
                return list;

            s_out_vec = {s_ptrs.data(), s_ptrs.data() + out_count, s_ptrs.data() + out_count};
            return &s_out_vec;
        }

        // Most screens hide the keyboard and controller icons. With guests in the list they always show.
        DefDetourFunction(int64_t, __fastcall, RosterIcons, void* view, bool show) {
            return ppOriginal_RosterIcons(view, show || s_listing_guests);
        }

        // The members of the waiting lobby. MCC sorts the rows, so the guests can go at the end.
        DefDetourFunction(int64_t, __fastcall, LobbyMembers, void* party, uint8_t** members) {
            int64_t result = ppOriginal_LobbyMembers(party, members);
            auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
            if (caller - s_lobby_fill >= kLobbyCode || !members || !members[0])
                return result;

            size_t count = static_cast<size_t>(members[1] - members[0]) / kMemberSize;
            size_t total = count;
            GuestShare::Guests local = LocalGuests();
            for (size_t i = 0; i < count; ++i) {
                uint64_t xuid = Read<uint64_t>(members[0], i * kMemberSize);
                GuestShare::Guests guests;
                {
                    std::lock_guard<std::mutex> lock(s_mutex);
                    guests = xuid == s_own_xuid ? local : s_share.Of(xuid);
                }
                for (int g = 0; g < guests.count && total < kMaxPlayerRows; ++g, ++total) {
                    alignas(8) uint8_t guest[kMemberSize];
                    wchar_t name[kNameBufCap];
                    std::memcpy(guest, members[0] + i * kMemberSize, kMemberSize); // adding moves the list
                    size_t length = GuestName(guest + 8, g, name);
                    SetText(guest + 8, name, length);
                    Write<uint64_t>(guest, 0, GuestId(xuid, g));
                    s_lobby_add(members, guest);
                }
            }
            return result;
        }

        // A guest is on the owner's PC. The lobby sorts by this.
        DefDetourFunction(int64_t, __fastcall, MemberIndex, void* self, uint64_t xuid) {
            return ppOriginal_MemberIndex(self, OwnerId(xuid));
        }

        // MCC goes by the names next, backwards. That would put "(3)" above "(2)" and both above the owner.
        DefDetourFunction(uint32_t, __fastcall, LobbyOrder, uint8_t** a, uint8_t** b) {
            uint64_t first = Read<uint64_t>(*a, 720), second = Read<uint64_t>(*b, 720);
            if (first != second && first && OwnerId(first) == OwnerId(second))
                return GuestSlot(first) < GuestSlot(second) ? 1 : 0;
            return ppOriginal_LobbyOrder(a, b);
        }

        // The row under the cursor, in whichever of the two lists has it.
        uint64_t FocusedXuid(char* screen) {
            for (size_t at : {size_t{2288}, size_t{4032}}) {
                char* list = screen + at;
                auto** table = *reinterpret_cast<void***>(list);
                if (!reinterpret_cast<bool(__fastcall*)(void*)>(table[192 / 8])(list))
                    continue;
                void* item = reinterpret_cast<void*(__fastcall*)(void*, int64_t, int64_t)>(table[240 / 8])(list, 0, 0);
                const char* row = s_lobby_row(item);
                return row ? Read<uint64_t>(row, 720) : 0;
            }
            return 0;
        }

        // A guest has no account, so the player page with its friend request must not open.
        DefDetourFunction(bool, __fastcall, LobbyPress, char* screen, int action) {
            constexpr int kSelect = 0x25592A12;
            if (action == kSelect && GuestSlot(FocusedXuid(screen))) {
                s_message(0, "$ROSTER_NO_OPTIONS_TITLE", "$ROSTER_NO_OPTIONS_BODY", true);
                return false; // as MCC does after it opened the page
            }
            return ppOriginal_LobbyPress(screen, action);
        }

        DefDetourFunction(void, __fastcall, PartyUpdate, void* party) {
            ppOriginal_PartyUpdate(party);

            uint8_t* manager = s_roster_ptr ? *s_roster_ptr : nullptr;
            if (!manager)
                return;

            uint64_t own_xuid = 0;
            auto* vec = reinterpret_cast<const RowVector*>(manager + 8);
            if (ValidVector(vec)) {
                size_t count = static_cast<size_t>(vec->last - vec->first);
                for (size_t i = 0; i < count; ++i) {
                    const uint8_t* row = vec->first[i];
                    if (row && Read<int>(row, 0) == 0) {
                        own_xuid = Read<uint64_t>(row, 8);
                        break;
                    }
                }
            }

            GuestShare::Guests local = LocalGuests();
            uint64_t peer_ids[GuestShare::kMaxPeers]{};
            int peer_count = SquadPeers(peer_ids, GuestShare::kMaxPeers);
            uint64_t now = GetTickCount64();

            auto* gm = GameManager();
            bool has_net = gm && gm->table && gm->table->network_recv && gm->table->network_send;

            std::array<OutPacket, GuestShare::kMaxPeers> outgoing{};
            int out_count = 0;
            bool notify = false;
            int other_guests = 0;
            uint32_t share_version = 0;

            {
                std::lock_guard<std::mutex> lock(s_mutex);
                s_own_xuid = own_xuid;
                s_share.SetOwn(own_xuid, local, now);
                s_share.SetPeers(peer_ids, peer_count);

                if (has_net) {
                    for (int i = 0; i < kMaxRecvPerFrame; ++i) {
                        char buf[sizeof(GuestShare::Packet)]{};
                        __int64 from = 0;
                        __int64 len = gm->table->network_recv(
                            gm, buf, static_cast<int>(sizeof(buf)), &from, kChannel);
                        if (len <= 0)
                            break;
                        s_share.OnPacket(static_cast<uint64_t>(from), buf, static_cast<size_t>(len));
                    }

                    s_share.Service(now, [&](uint64_t to, const void* data, int size) {
                        if (out_count >= GuestShare::kMaxPeers || size <= 0 || size > int(sizeof(GuestShare::Packet)))
                            return;
                        OutPacket& out = outgoing[out_count++];
                        out.to = to;
                        out.size = size;
                        std::memcpy(out.data, data, static_cast<size_t>(size));
                    });
                }

                share_version = s_share.Version();
                if (local != s_notified_guests || share_version != s_notified_version) {
                    notify = true;
                    if (ValidVector(vec)) {
                        size_t count = static_cast<size_t>(vec->last - vec->first);
                        for (size_t i = 0; i < count; ++i) {
                            const uint8_t* row = vec->first[i];
                            if (row && IsPlayerRow(row) && Read<int>(row, 0) != 0)
                                other_guests += s_share.Of(Read<uint64_t>(row, 8)).count;
                        }
                    }
                }
            }

            if (has_net) {
                for (int i = 0; i < out_count; ++i) {
                    gm->table->network_send(
                        gm, static_cast<__int64>(outgoing[i].to),
                        reinterpret_cast<CGameManager::NetworkDataHeader*>(outgoing[i].data),
                        static_cast<unsigned int>(outgoing[i].size), static_cast<int>(kChannel));
                }
            }

            if (notify && !MCC::IsInGame()) {
                s_notified_guests = local;
                s_notified_version = share_version;
                LOG_INFO("[GR] guests: own {}, others {}", int(local.count), other_guests);
                s_party_notify(party);
                s_roster_changed(manager + 248);
            }
        }

        struct Target {
            const char* name;
            void* detour;
            void** original;
            void* address = nullptr;
        };

        void Disable(Target* targets, size_t count) {
            for (size_t i = 0; i < count; ++i) {
                MH_QueueDisableHook(targets[i].address);
                MH_DisableHook(targets[i].address);
            }
        }
    }

    void Initialize() {
        if (AlphaRing::Hook::IsWS())
            return;

        if (auto missing = s_offsets.Missing()) {
            LOG_WARNING("[Offsets] no {}: {} isn't in this build", s_offsets.Name(), missing->name);
            return;
        }

        auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        if (!base)
            return;

        auto* source_table = reinterpret_cast<void**>(base + OFFSET_MCC_PV_ROSTER_SOURCE);

        s_roster_ptr = reinterpret_cast<uint8_t**>(base + OFFSET_MCC_PV_ROSTER);
        s_roster_changed = reinterpret_cast<decltype(s_roster_changed)>(base + OFFSET_MCC_PF_ROSTER_CHANGED);
        s_squad_ids = reinterpret_cast<SquadIdsFn*>(base + OFFSET_MCC_PV_SQUAD_IDS);
        s_party_notify = reinterpret_cast<decltype(s_party_notify)>(base + OFFSET_MCC_PF_PARTY_NOTIFY);
        s_lobby_add = reinterpret_cast<decltype(s_lobby_add)>(base + OFFSET_MCC_PF_LOBBY_ADD);
        s_lobby_fill = base + OFFSET_MCC_PF_LOBBY_FILL;
        s_lobby_row = reinterpret_cast<decltype(s_lobby_row)>(base + OFFSET_MCC_PF_LOBBY_ROW);
        s_message = reinterpret_cast<decltype(s_message)>(base + OFFSET_MCC_PF_MESSAGE);

        Target targets[] = {
            {"RosterList", (void*)&RosterList, (void**)&ppOriginal_RosterList, source_table[1]},
            {OFFSET_MCC_PF_ROSTER_ICONS.name, (void*)&RosterIcons, (void**)&ppOriginal_RosterIcons,
             reinterpret_cast<void*>(base + OFFSET_MCC_PF_ROSTER_ICONS)},
            {OFFSET_MCC_PF_PARTY_UPDATE.name, (void*)&PartyUpdate, (void**)&ppOriginal_PartyUpdate,
             reinterpret_cast<void*>(base + OFFSET_MCC_PF_PARTY_UPDATE)},
            {OFFSET_MCC_PF_LOBBY_MEMBERS.name, (void*)&LobbyMembers, (void**)&ppOriginal_LobbyMembers,
             reinterpret_cast<void*>(base + OFFSET_MCC_PF_LOBBY_MEMBERS)},
            {OFFSET_MCC_PF_MEMBER_INDEX.name, (void*)&MemberIndex, (void**)&ppOriginal_MemberIndex,
             reinterpret_cast<void*>(base + OFFSET_MCC_PF_MEMBER_INDEX)},
            {OFFSET_MCC_PF_LOBBY_ORDER.name, (void*)&LobbyOrder, (void**)&ppOriginal_LobbyOrder,
             reinterpret_cast<void*>(base + OFFSET_MCC_PF_LOBBY_ORDER)},
            {OFFSET_MCC_PF_LOBBY_PRESS.name, (void*)&LobbyPress, (void**)&ppOriginal_LobbyPress,
             reinterpret_cast<void*>(base + OFFSET_MCC_PF_LOBBY_PRESS)},
        };

        size_t created = 0;
        for (auto& target : targets) {
            MH_STATUS status = MH_CreateHook(target.address, target.detour, target.original);
            if (status != MH_OK) {
                LOG_WARNING("MCC: lobby roster guests failed to create hook for {} ({})", target.name, int(status));
                Disable(targets, created);
                return;
            }
            ++created;
        }

        for (auto& target : targets) {
            MH_STATUS status = MH_QueueEnableHook(target.address);
            if (status != MH_OK) {
                LOG_WARNING("MCC: lobby roster guests failed to queue hook for {} ({})", target.name, int(status));
                Disable(targets, created);
                return;
            }
        }

        MH_STATUS status = MH_ApplyQueued();
        if (status != MH_OK) {
            LOG_WARNING("MCC: lobby roster guests failed to apply hooks ({})", int(status));
            Disable(targets, created);
            return;
        }

        LOG_INFO("MCC: lobby roster guests installed");
    }
}
