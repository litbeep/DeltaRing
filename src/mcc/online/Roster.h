#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

// Pre-mission player count agreement for Halo 1 online coop with split-screen.
namespace MCC::Online::Roster {
    constexpr uint32_t kMagic = 0x52544944;
    constexpr uint8_t kVersion = 3;
    constexpr uint8_t kKindReport = 1;
    constexpr uint8_t kKindTable = 2;
    constexpr int kMaxMachines = 8;
    constexpr int kMaxPlayers = 16;
    constexpr int kMaxLocals = 4;
    constexpr uint64_t kReportMs = 200;
    constexpr int kMaxUnanswered = 40;

    enum class Stage : uint8_t { Pending = 0, Proposed = 1, Committed = 2 };

    // 28 bytes
    struct Packet {
        uint32_t magic;
        uint8_t version;
        uint8_t kind;
        uint8_t machine;
        uint8_t machines;
        uint8_t stage;
        uint8_t counts[kMaxMachines];
        uint8_t pad[3];
        uint32_t client_nonce;
        uint32_t host_nonce;
    };

    static_assert(sizeof(Packet) == 28, "Packet must be 28 bytes");

    class Agreement {
    public:
        void Clear() {
            for (int i = 0; i < kMaxMachines; ++i) {
                ids_[i] = 0;
                raw_counts_[i] = 0;
                counted_[i] = false;
                counted_nonce_[i] = 0;
                confirmed_[i] = false;
                table_[i] = 0;
            }
            machines_ = 0;
            self_ = -1;
            host_ = -1;
            locals_ = 1;
            nonce_ = 0;
            host_nonce_ = 0;
            stage_ = Stage::Pending;
            heard_ = false;
            guests_possible_ = false;
            unanswered_ = 0;
            sent_ = 0;
            has_sent_ = false;
            answer_now_ = false;
            declined_ = false;
            total_ = 0;
        }

        void Reset(const uint64_t* ids, int machines, int self, int host, int locals,
                   uint32_t nonce) {
            Clear();
            if (!ids || machines < 2 || machines > kMaxMachines || self < 0 || self >= machines ||
                host < 0 || host >= machines || nonce == 0) {
                return;
            }

            for (int i = 0; i < machines; ++i)
                ids_[i] = ids[i];
            machines_ = machines;
            self_ = self;
            host_ = host;
            locals_ = std::clamp(locals, 1, kMaxLocals);
            nonce_ = nonce;

            if (is_host()) {
                host_nonce_ = nonce;
                raw_counts_[self_] = locals_;
                counted_[self_] = true;
                counted_nonce_[self_] = nonce;
                guests_possible_ = (locals_ > 1);
            }
        }

        static bool IsPacket(const void* data, size_t size) {
            if (!data || size < sizeof(uint32_t))
                return false;
            uint32_t magic = 0;
            std::memcpy(&magic, data, sizeof(magic));
            return magic == kMagic;
        }

        template<class Send>
        bool OnPacket(uint64_t from, const void* data, size_t size, uint64_t now, Send&& send) {
            (void)now;
            if (machines_ == 0 || declined_ || !data || size != sizeof(Packet))
                return false;

            Packet p{};
            std::memcpy(&p, data, sizeof(p));
            if (p.magic != kMagic || p.version != kVersion || p.machines != machines_ ||
                p.stage > static_cast<uint8_t>(Stage::Committed)) {
                return false;
            }

            if (is_host())
                return OnReport(from, p, send);
            return OnTable(from, p);
        }

        template<class Send>
        void Service(uint64_t now, Send&& send) {
            if (machines_ == 0 || declined_ || is_host() || stage_ == Stage::Committed)
                return;
            if (!heard_ && unanswered_ >= kMaxUnanswered)
                return;
            bool timer_due = !has_sent_ || (now >= sent_ && now - sent_ >= kReportMs);
            if (!answer_now_ && !timer_due)
                return;

            Packet req{};
            req.magic = kMagic;
            req.version = kVersion;
            req.kind = kKindReport;
            req.machine = static_cast<uint8_t>(self_);
            req.machines = static_cast<uint8_t>(machines_);
            req.stage = static_cast<uint8_t>(stage_);
            if (stage_ == Stage::Pending) {
                req.counts[self_] = static_cast<uint8_t>(locals_);
            } else {
                for (int i = 0; i < machines_; ++i)
                    req.counts[i] = static_cast<uint8_t>(table_[i]);
            }
            req.client_nonce = nonce_;
            req.host_nonce = host_nonce_;
            send(ids_[host_], &req, static_cast<int>(sizeof(req)));

            if (!heard_)
                ++unanswered_;
            answer_now_ = false;
            sent_ = now;
            has_sent_ = true;
        }

        void Settle() {
            if (machines_ == 0 || !is_host() || stage_ == Stage::Committed)
                return;
            for (int i = 0; i < machines_; ++i)
                table_[i] = 1;
            total_ = machines_;
            stage_ = Stage::Committed;
        }

        // Client: it creates its players without a table, so nothing that arrives later may count any more. The host can't
        // commit guests then, unless this client had confirmed them, and a client that has heard the host leaves instead.
        void Decline() {
            if (machines_ != 0 && !is_host() && !Usable())
                declined_ = true;
        }

        int machines() const { return machines_; }
        bool declined() const { return declined_; }
        bool is_host() const { return machines_ > 0 && self_ == host_; }
        Stage stage() const { return stage_; }
        bool heard() const { return heard_; }
        bool guests_possible() const { return guests_possible_; }

        bool Usable() const {
            if (machines_ == 0)
                return false;
            if (stage_ == Stage::Committed)
                return true;
            return !is_host() && stage_ == Stage::Proposed && total_ == machines_;
        }

        int total() const { return Usable() ? total_ : 0; }

        int locals() const {
            if (!Usable() || self_ < 0 || self_ >= machines_)
                return 1;
            return table_[self_];
        }

        int Guest(int slot) const {
            if (!Usable() || slot < 1 || slot >= table_[self_])
                return -1;
            return FirstGuest(self_) + (slot - 1);
        }

        uint32_t GuestMask(uint64_t id) const {
            if (!Usable() || id == 0)
                return 0;
            for (int i = 0; i < machines_; ++i) {
                if (ids_[i] != id)
                    continue;
                int guests = table_[i] - 1;
                if (guests <= 0)
                    return 0;
                int first = FirstGuest(i);
                uint32_t mask = 0;
                for (int s = 0; s < guests; ++s)
                    mask |= (1u << (first + s));
                return mask;
            }
            return 0;
        }

        bool Knows(uint64_t id) const {
            if (machines_ == 0 || id == 0)
                return false;
            for (int i = 0; i < machines_; ++i) {
                if (i != self_ && ids_[i] == id)
                    return true;
            }
            return false;
        }

    private:
        int FirstGuest(int machine) const {
            int first = machines_;
            for (int i = 0; i < machine; ++i)
                first += table_[i] - 1;
            return first;
        }

        static int BuildTable(const int* raw, int machines, int* out) {
            int total = 0;
            for (int i = 0; i < machines; ++i) {
                out[i] = 1;
                ++total;
            }
            for (int i = 0; i < machines && total < kMaxPlayers; ++i) {
                int want = std::clamp(raw[i], 1, kMaxLocals) - 1;
                int give = (std::min)(want, kMaxPlayers - total);
                out[i] += give;
                total += give;
            }
            return total;
        }

        bool CountsValid(const uint8_t* counts) const {
            for (int i = 0; i < machines_; ++i) {
                if (counts[i] < 1 || counts[i] > kMaxLocals)
                    return false;
            }
            return true;
        }

        bool SameTable(const uint8_t* counts) const {
            for (int i = 0; i < machines_; ++i) {
                if (counts[i] != table_[i])
                    return false;
            }
            return true;
        }

        template<class Send>
        bool OnReport(uint64_t from, const Packet& p, Send&& send) {
            if (p.kind != kKindReport || p.machine >= machines_ || p.machine == self_ ||
                ids_[p.machine] != from || p.client_nonce == 0) {
                return false;
            }
            if (p.counts[p.machine] < 1 || p.counts[p.machine] > kMaxLocals)
                return false;
            if (p.stage != static_cast<uint8_t>(Stage::Pending) && !CountsValid(p.counts))
                return false;

            // Ignore reports from an earlier client load unless they echo this load's host nonce.
            if (counted_[p.machine] && p.client_nonce != counted_nonce_[p.machine] &&
                p.host_nonce != host_nonce_) {
                return false;
            }

            heard_ = true;
            if (p.counts[p.machine] > 1)
                guests_possible_ = true;

            if (p.host_nonce == host_nonce_) {
                if (!counted_[p.machine]) {
                    counted_[p.machine] = true;
                    counted_nonce_[p.machine] = p.client_nonce;
                    raw_counts_[p.machine] = p.counts[p.machine];
                }

                if (stage_ == Stage::Pending) {
                    bool all_counted = true;
                    for (int i = 0; i < machines_; ++i) {
                        if (!counted_[i]) {
                            all_counted = false;
                            break;
                        }
                    }
                    if (all_counted) {
                        total_ = BuildTable(raw_counts_, machines_, table_);
                        stage_ = (total_ == machines_) ? Stage::Committed : Stage::Proposed;
                    }
                }

                if (stage_ == Stage::Proposed &&
                    p.stage == static_cast<uint8_t>(Stage::Proposed) &&
                    p.client_nonce == counted_nonce_[p.machine] && SameTable(p.counts)) {
                    confirmed_[p.machine] = true;
                    bool all_confirmed = true;
                    for (int i = 0; i < machines_; ++i) {
                        if (i != self_ && !confirmed_[i]) {
                            all_confirmed = false;
                            break;
                        }
                    }
                    if (all_confirmed)
                        stage_ = Stage::Committed;
                }
            }

            Packet reply{};
            reply.magic = kMagic;
            reply.version = kVersion;
            reply.kind = kKindTable;
            reply.machine = static_cast<uint8_t>(self_);
            reply.machines = static_cast<uint8_t>(machines_);
            reply.stage = static_cast<uint8_t>(stage_);
            if (stage_ != Stage::Pending) {
                for (int i = 0; i < machines_; ++i)
                    reply.counts[i] = static_cast<uint8_t>(table_[i]);
            }
            reply.client_nonce = p.client_nonce;
            reply.host_nonce = host_nonce_;
            send(from, &reply, static_cast<int>(sizeof(reply)));
            return true;
        }

        bool OnTable(uint64_t from, const Packet& p) {
            if (p.kind != kKindTable || p.machine != host_ || ids_[host_] != from ||
                p.client_nonce != nonce_ || p.host_nonce == 0) {
                return false;
            }
            if (host_nonce_ != 0 && p.host_nonce != host_nonce_)
                return false;

            const Stage incoming = static_cast<Stage>(p.stage);
            int sum = 0;
            if (incoming != Stage::Pending) {
                if (!CountsValid(p.counts))
                    return false;
                for (int i = 0; i < machines_; ++i)
                    sum += p.counts[i];
                if (sum < machines_ || sum > kMaxPlayers)
                    return false;
            }

            if (static_cast<uint8_t>(incoming) < static_cast<uint8_t>(stage_))
                return false;

            if (stage_ == Stage::Pending) {
                host_nonce_ = p.host_nonce;
                heard_ = true;
                if (incoming != Stage::Pending) {
                    for (int i = 0; i < machines_; ++i)
                        table_[i] = p.counts[i];
                    total_ = sum;
                    stage_ = incoming;
                    if (incoming == Stage::Proposed)
                        answer_now_ = true;
                }
                return true;
            }

            if (SameTable(p.counts)) {
                stage_ = incoming;
                return true;
            }
            // The host gave up on its proposal and committed one player each. It commits only once, so this is the table.
            if (stage_ != Stage::Proposed || incoming != Stage::Committed)
                return false;
            for (int i = 0; i < machines_; ++i)
                table_[i] = p.counts[i];
            total_ = sum;
            stage_ = incoming;
            return true;
        }

        uint64_t ids_[kMaxMachines]{};
        int raw_counts_[kMaxMachines]{};
        bool counted_[kMaxMachines]{};
        uint32_t counted_nonce_[kMaxMachines]{};
        bool confirmed_[kMaxMachines]{};
        int table_[kMaxMachines]{};
        int machines_ = 0;
        int self_ = -1;
        int host_ = -1;
        int locals_ = 1;
        uint32_t nonce_ = 0;
        uint32_t host_nonce_ = 0;
        Stage stage_ = Stage::Pending;
        bool heard_ = false;
        bool guests_possible_ = false;
        int unanswered_ = 0;
        uint64_t sent_ = 0;
        bool has_sent_ = false;
        bool answer_now_ = false;
        bool declined_ = false;
        int total_ = 0;
    };
}
