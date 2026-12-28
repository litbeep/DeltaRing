#include "CoopSave.h"

#include "Pack.h"
#include "common.h"
#include "filesystem/Filesystem.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace MCC::Online::CoopSave {
    namespace {
        struct PendingWrite {
            Head head{};
            std::vector<uint8_t> raw;
        };

        std::mutex s_write_mutex;
        std::condition_variable s_write_cv;
        PendingWrite s_pending;
        bool s_has_pending = false;
        bool s_worker_started = false;

        std::string SavePath(const uint8_t campaign[16], int players) {
            return AlphaRing::Filesystem::ModuleFile(FileName(campaign, players).c_str());
        }

        bool ReadAll(HANDLE file, void* buf, size_t size) {
            auto* p = static_cast<uint8_t*>(buf);
            size_t done = 0;
            while (done < size) {
                DWORD chunk = static_cast<DWORD>(size - done);
                DWORD read = 0;
                if (!ReadFile(file, p + done, chunk, &read, nullptr) || read == 0)
                    return false;
                done += read;
            }
            return true;
        }

        bool WriteAll(HANDLE file, const void* buf, size_t size) {
            const auto* p = static_cast<const uint8_t*>(buf);
            size_t done = 0;
            while (done < size) {
                DWORD chunk = static_cast<DWORD>(size - done);
                DWORD written = 0;
                if (!WriteFile(file, p + done, chunk, &written, nullptr) || written == 0)
                    return false;
                done += written;
            }
            return true;
        }

        bool ReadHeadFile(const uint8_t campaign[16], int players, Head& out) {
            std::string path = SavePath(campaign, players);
            if (path.empty())
                return false;

            HANDLE file = CreateFileA(path.c_str(), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
                return false;

            LARGE_INTEGER li{};
            bool ok = GetFileSizeEx(file, &li) != FALSE && li.QuadPart >= static_cast<LONGLONG>(sizeof(Head));
            if (ok)
                ok = ReadAll(file, &out, sizeof(Head));
            CloseHandle(file);

            if (!ok) {
                LOG_WARNING("[CS] damaged save header (short read): {}", path);
                return false;
            }
            const uint64_t file_size = static_cast<uint64_t>(li.QuadPart);
            if (!ValidHead(out, file_size) ||
                std::memcmp(out.campaign, campaign, sizeof(out.campaign)) != 0 ||
                out.players != static_cast<uint8_t>(players)) {
                LOG_WARNING("[CS] damaged save header: {}", path);
                return false;
            }
            return true;
        }

        void WriteOne(Head head, std::vector<uint8_t> raw) {
            if (raw.empty() || raw.size() > kMaxRaw ||
                head.state_size == 0 || head.state_size > raw.size() ||
                head.players < 2 || head.players > Roster::kMaxPlayers ||
                head.machines < 2 || head.machines > Roster::kMaxMachines ||
                head.players < head.machines) {
                LOG_WARNING("[CS] refusing to write invalid save (players {}, machines {}, state {}, raw {})",
                            head.players, head.machines, head.state_size, raw.size());
                return;
            }

            const uint64_t raw_hash = Pack::Hash(raw.data(), raw.size());
            std::vector<uint8_t> packed;
            if (!Pack::Pack(raw.data(), raw.size(), packed) || packed.empty()) {
                LOG_WARNING("[CS] failed to pack save (raw {} bytes)", raw.size());
                return;
            }
            if (packed.size() > kMaxPacked) {
                LOG_WARNING("[CS] packed save too large ({} > {} bytes), skipping", packed.size(), kMaxPacked);
                return;
            }

            std::memcpy(head.magic, kMagic, sizeof(kMagic));
            head.version = kVersion;
            head.head_size = sizeof(Head);
            head.pad = 0;
            head.raw_size = static_cast<uint32_t>(raw.size());
            head.packed_size = static_cast<uint32_t>(packed.size());
            head.pad2 = 0;
            FILETIME ft{};
            GetSystemTimeAsFileTime(&ft);
            head.saved_at = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) |
                            static_cast<uint64_t>(ft.dwLowDateTime);
            head.raw_hash = raw_hash;
            head.head_hash = HashHead(head);

            std::string path = SavePath(head.campaign, static_cast<int>(head.players));
            if (path.empty()) {
                LOG_WARNING("[CS] empty save path");
                return;
            }
            std::string tmp_path = path + ".tmp";

            HANDLE file = CreateFileA(tmp_path.c_str(), GENERIC_WRITE, 0, nullptr,
                                      CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) {
                LOG_WARNING("[CS] failed to create temp save {} (err {})", tmp_path, GetLastError());
                return;
            }

            bool ok = WriteAll(file, &head, sizeof(head)) &&
                      WriteAll(file, packed.data(), packed.size()) &&
                      FlushFileBuffers(file) != FALSE;
            DWORD err = ok ? 0 : GetLastError();
            CloseHandle(file);

            if (!ok) {
                DeleteFileA(tmp_path.c_str());
                LOG_WARNING("[CS] failed to write temp save {} (err {})", tmp_path, err);
                return;
            }

            if (!MoveFileExA(tmp_path.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                err = GetLastError();
                DeleteFileA(tmp_path.c_str());
                LOG_WARNING("[CS] failed to replace save {} (err {})", path, err);
                return;
            }

            LOG_INFO("[CS] saved {} players, tick {}, {} bytes",
                     head.players, head.tick, sizeof(Head) + packed.size());
        }

        void WorkerLoop() {
            for (;;) {
                PendingWrite job;
                {
                    std::unique_lock<std::mutex> lock(s_write_mutex);
                    s_write_cv.wait(lock, [] { return s_has_pending; });
                    job = std::move(s_pending);
                    s_has_pending = false;
                }
                WriteOne(job.head, std::move(job.raw));
            }
        }
    }

    bool Exists(const uint8_t campaign[16], int machines, int min_players) {
        (void)machines;
        if (!campaign)
            return false;
        for (int players = 2; players <= Roster::kMaxPlayers; ++players) {
            if (players < min_players)
                continue;
            Head h{};
            if (ReadHeadFile(campaign, players, h))
                return true;
        }
        return false;
    }

    std::shared_ptr<const Save> Load(const uint8_t campaign[16], int players) {
        if (!campaign || players < 2 || players > Roster::kMaxPlayers)
            return nullptr;

        std::string path = SavePath(campaign, players);
        if (path.empty())
            return nullptr;

        HANDLE file = CreateFileA(path.c_str(), GENERIC_READ,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return nullptr;

        LARGE_INTEGER li{};
        auto save = std::make_shared<Save>();
        bool ok = GetFileSizeEx(file, &li) != FALSE && li.QuadPart >= static_cast<LONGLONG>(sizeof(Head));
        if (ok)
            ok = ReadAll(file, &save->head, sizeof(Head));

        if (!ok) {
            CloseHandle(file);
            LOG_WARNING("[CS] damaged save (short read): {}", path);
            return nullptr;
        }

        const uint64_t file_size = static_cast<uint64_t>(li.QuadPart);
        if (!ValidHead(save->head, file_size) ||
            std::memcmp(save->head.campaign, campaign, sizeof(save->head.campaign)) != 0 ||
            save->head.players != static_cast<uint8_t>(players)) {
            CloseHandle(file);
            LOG_WARNING("[CS] damaged save header: {}", path);
            return nullptr;
        }

        save->packed.resize(save->head.packed_size);
        ok = ReadAll(file, save->packed.data(), save->packed.size());
        CloseHandle(file);

        if (!ok) {
            LOG_WARNING("[CS] damaged save (short payload read): {}", path);
            return nullptr;
        }

        std::vector<uint8_t> raw;
        if (!Unpack(*save, raw)) {
            LOG_WARNING("[CS] damaged save (unpack/hash failed): {}", path);
            return nullptr;
        }
        return save;
    }

    std::shared_ptr<const Save> Find(const uint8_t campaign[16], int machines, int min_players) {
        if (!campaign)
            return nullptr;

        std::vector<Head> heads;
        for (int players = 2; players <= Roster::kMaxPlayers; ++players) {
            if (players < min_players)
                continue;
            Head h{};
            if (ReadHeadFile(campaign, players, h))
                heads.push_back(h);
        }

        while (!heads.empty()) {
            int idx = Pick(heads.data(), static_cast<int>(heads.size()), machines, min_players);
            if (idx < 0)
                break;
            int players = static_cast<int>(heads[idx].players);
            heads.erase(heads.begin() + idx);
            if (auto save = Load(campaign, players))
                return save;
        }
        return nullptr;
    }

    bool Unpack(const Save& save, std::vector<uint8_t>& raw) {
        raw.clear();
        if (save.head.raw_size == 0 || save.head.raw_size > kMaxRaw ||
            save.head.packed_size == 0 || save.head.packed_size > kMaxPacked ||
            save.packed.size() != save.head.packed_size) {
            return false;
        }
        raw.resize(save.head.raw_size);
        if (!Pack::Unpack(save.packed.data(), save.packed.size(), raw.data(), raw.size())) {
            raw.clear();
            return false;
        }
        if (Pack::Hash(raw.data(), raw.size()) != save.head.raw_hash) {
            raw.clear();
            return false;
        }
        return true;
    }

    void Write(Head head, std::vector<uint8_t> raw) {
        {
            std::lock_guard<std::mutex> lock(s_write_mutex);
            s_pending.head = head;
            s_pending.raw = std::move(raw);
            s_has_pending = true;
            if (!s_worker_started) {
                s_worker_started = true;
                std::thread(WorkerLoop).detach();
            }
        }
        s_write_cv.notify_one();
    }
}
