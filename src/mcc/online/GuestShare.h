#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

// Lobby guest count and controller sharing between PCs in MCC's squad.
namespace MCC::Online::GuestShare {
    constexpr uint32_t kMagic = 0x53474944;
    constexpr uint8_t kVersion = 1;
    constexpr int kMaxGuests = 3;
    constexpr int kMaxPeers = 16;
    constexpr uint64_t kRetryFirstMs = 500;
    constexpr uint64_t kRetryMaxMs = 60000;
    constexpr uint64_t kRefreshMs = 10000;

    struct Guests {
        uint8_t count = 0;
        uint8_t pads = 0; // bit g set = guest g (0-based) has a controller

        bool operator==(const Guests& other) const {
            return count == other.count && pads == other.pads;
        }
        bool operator!=(const Guests& other) const {
            return !(*this == other);
        }
    };

    // 24 bytes
    struct Packet {
        uint32_t magic;
        uint8_t version;
        uint8_t count;
        uint8_t pads;
        uint8_t pad; // 1 = "please confirm"
        uint64_t xuid;
        uint32_t revision;
        uint32_t heard;
    };

    static_assert(sizeof(Packet) == 24, "Packet must be 24 bytes");

    class Share {
    public:
        void SetOwn(uint64_t xuid, Guests guests, uint64_t now) {
            guests = Sanitize(guests);
            if (xuid == 0) {
                own_xuid_ = 0;
                own_guests_ = guests;
                return;
            }
            if (!has_revision_) {
                own_xuid_ = xuid;
                own_guests_ = guests;
                revision_ = static_cast<uint32_t>(now);
                has_revision_ = true;
                MarkAllDue();
                return;
            }
            if (xuid != own_xuid_ || guests != own_guests_) {
                own_xuid_ = xuid;
                own_guests_ = guests;
                ++revision_;
                MarkAllDue();
            }
        }

        void SetPeers(const uint64_t* ids, int count) {
            Peer next[kMaxPeers]{};
            int next_count = 0;

            if (ids && count > 0) {
                for (int i = 0; i < count && next_count < kMaxPeers; ++i) {
                    if (ids[i] == 0)
                        continue;
                    bool dup = false;
                    for (int j = 0; j < next_count; ++j) {
                        if (next[j].id == ids[i]) {
                            dup = true;
                            break;
                        }
                    }
                    if (dup)
                        continue;

                    int existing = FindPeer(ids[i]);
                    if (existing >= 0) {
                        next[next_count] = peers_[existing];
                    } else {
                        next[next_count].active = true;
                        next[next_count].id = ids[i];
                        next[next_count].retry_ms = kRetryFirstMs;
                    }
                    ++next_count;
                }
            }

            for (int i = 0; i < peer_count_; ++i) {
                if (!peers_[i].active)
                    continue;
                bool kept = false;
                for (int j = 0; j < next_count; ++j) {
                    if (next[j].id == peers_[i].id) {
                        kept = true;
                        break;
                    }
                }
                if (!kept && peers_[i].guests.count > 0)
                    ++version_;
            }

            for (int i = 0; i < kMaxPeers; ++i)
                peers_[i] = next[i];
            peer_count_ = next_count;
        }

        void OnPacket(uint64_t from, const void* data, size_t size) {
            if (!data || size != sizeof(Packet))
                return;

            Packet p{};
            std::memcpy(&p, data, sizeof(p));
            if (p.magic != kMagic || p.version != kVersion || p.xuid == 0 ||
                p.xuid == own_xuid_ || p.count > kMaxGuests) {
                return;
            }

            int idx = FindPeer(from);
            if (idx < 0)
                return;

            Peer& peer = peers_[idx];
            Guests incoming = Sanitize({p.count, p.pads});
            if (!peer.has_state || static_cast<int32_t>(p.revision - peer.peer_revision) >= 0) {
                peer.has_state = true;
                peer.peer_revision = p.revision;
                if (peer.xuid != p.xuid || peer.guests != incoming) {
                    peer.xuid = p.xuid;
                    peer.guests = incoming;
                    ++version_;
                }
            }

            if (has_revision_ && p.heard == revision_)
                peer.confirmed = true;

            if (p.pad == 1)
                peer.answer_due = true;
        }

        template<class Send>
        void Service(uint64_t now, Send&& send) {
            if (own_xuid_ == 0 || !has_revision_)
                return;

            for (int i = 0; i < peer_count_; ++i) {
                Peer& peer = peers_[i];
                if (!peer.active)
                    continue;

                bool has_to_tell = (own_guests_.count > 0 || peer.told_guest);
                bool should_send = false;
                bool is_retry = false;

                if (peer.answer_due) {
                    should_send = true;
                } else if (has_to_tell) {
                    if (!peer.confirmed) {
                        if (!peer.has_sent) {
                            should_send = true;
                        } else if (now >= peer.last_sent && now - peer.last_sent >= peer.retry_ms) {
                            should_send = true;
                            is_retry = true;
                        }
                    } else if (own_guests_.count > 0 && now >= peer.last_sent &&
                               now - peer.last_sent >= kRefreshMs) {
                        should_send = true;
                    }
                }

                if (!should_send)
                    continue;

                Packet out{};
                out.magic = kMagic;
                out.version = kVersion;
                out.count = own_guests_.count;
                out.pads = own_guests_.pads;
                out.pad = (!peer.confirmed && has_to_tell) ? 1 : 0;
                out.xuid = own_xuid_;
                out.revision = revision_;
                out.heard = peer.has_state ? peer.peer_revision : 0;
                send(peer.id, &out, static_cast<int>(sizeof(out)));

                if (own_guests_.count > 0)
                    peer.told_guest = true;
                peer.answer_due = false;
                peer.last_sent = now;
                peer.has_sent = true;
                if (is_retry)
                    peer.retry_ms = (std::min)(peer.retry_ms * 2, kRetryMaxMs);
            }
        }

        Guests Of(uint64_t xuid) const {
            if (xuid == 0)
                return {};
            for (int i = 0; i < peer_count_; ++i) {
                if (peers_[i].active && peers_[i].xuid == xuid)
                    return peers_[i].guests;
            }
            return {};
        }

        uint32_t Version() const { return version_; }

    private:
        struct Peer {
            uint64_t id = 0;
            bool active = false;
            uint64_t xuid = 0;
            Guests guests{};
            bool has_state = false;
            uint32_t peer_revision = 0;
            bool told_guest = false;
            bool confirmed = false;
            bool has_sent = false;
            bool answer_due = false;
            uint64_t last_sent = 0;
            uint64_t retry_ms = kRetryFirstMs;
        };

        static Guests Sanitize(Guests g) {
            if (g.count > kMaxGuests)
                g.count = kMaxGuests;
            uint8_t mask = static_cast<uint8_t>((1u << g.count) - 1u);
            g.pads &= mask;
            return g;
        }

        int FindPeer(uint64_t id) const {
            if (id == 0)
                return -1;
            for (int i = 0; i < peer_count_; ++i) {
                if (peers_[i].active && peers_[i].id == id)
                    return i;
            }
            return -1;
        }

        void MarkAllDue() {
            for (int i = 0; i < peer_count_; ++i) {
                if (!peers_[i].active)
                    continue;
                peers_[i].confirmed = false;
                peers_[i].has_sent = false;
                peers_[i].retry_ms = kRetryFirstMs;
            }
        }

        uint64_t own_xuid_ = 0;
        Guests own_guests_{};
        uint32_t revision_ = 0;
        bool has_revision_ = false;
        uint32_t version_ = 0;
        Peer peers_[kMaxPeers]{};
        int peer_count_ = 0;
    };
}
