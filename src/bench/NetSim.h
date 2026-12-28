#pragma once

#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

// Bench only: makes a copy's outgoing UDP traffic behave like an internet line. Off until Set is called.
namespace AlphaRing::Bench::NetSim {
    struct Settings {
        int delay = 0;    // ms, one way: with the same value on both ends the round trip is twice this
        int jitter = 0;   // ms, added at random, so packets can overtake each other
        double loss = 0;  // percent
        int up = 0;       // kbit/s, 0 = no limit
        int buffer = 200; // ms of traffic the router holds before it drops
    };

    struct Counters {
        std::atomic<uint64_t> sent{0}, dropped{0}, delayed{0}, untouched{0}, full{0}, bytes{0}; // untouched: overlapped sends, which it can't hold back
    };

    using SendFn = decltype(&sendto);

    class Line {
    public:
        Counters counters;

        void Set(const Settings& settings) {
            std::lock_guard<std::mutex> lock(mutex_);
            settings_ = settings;
            free_ = Clock::time_point{};
            on_.store(settings.delay > 0 || settings.jitter > 0 || settings.loss > 0 || settings.up > 0, std::memory_order_release);
        }

        Settings Get() {
            std::lock_guard<std::mutex> lock(mutex_);
            return settings_;
        }

        bool On() const { return on_.load(std::memory_order_acquire); }

        static bool IsDatagram(SOCKET s) {
            int type = 0, len = sizeof(type);
            return getsockopt(s, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&type), &len) == 0 && type == SOCK_DGRAM;
        }

        // Takes the packet: it is sent later with `send`, or lost.
        void Queue(SendFn send, SOCKET s, std::vector<char> data, int flags, const sockaddr* to, int to_len) {
            Packet packet;
            packet.send = send;
            packet.socket = s;
            packet.data = std::move(data);
            packet.flags = flags;
            packet.to_len = to_len;
            std::memcpy(&packet.to, to, static_cast<size_t>(to_len));
            {
                std::lock_guard<std::mutex> lock(mutex_);
                auto due = Clock::now();
                if (settings_.up > 0) {
                    const auto now = due;
                    const auto start = free_ > now ? free_ : now;
                    if (start - now > std::chrono::milliseconds(settings_.buffer)) {
                        ++counters.full;
                        return;
                    }
                    // 28 bytes = IP + UDP header.
                    const double ms = static_cast<double>(packet.data.size() + 28) * 8.0 / settings_.up;
                    free_ = start + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(ms));
                    due = free_;
                }
                if (std::uniform_real_distribution<double>(0, 100)(random_) < settings_.loss) {
                    ++counters.dropped;
                    return;
                }
                const int wait = settings_.delay +
                                 (settings_.jitter > 0 ? std::uniform_int_distribution<int>(0, settings_.jitter)(random_) : 0);
                queue_.emplace(due + std::chrono::milliseconds(wait), std::move(packet));
                ++counters.delayed;
                if (!running_) {
                    running_ = true;
                    std::thread([this] { Run(); }).detach(); // lives as long as the process, like the bench itself
                }
            }
            wake_.notify_one();
        }

    private:
        using Clock = std::chrono::steady_clock;

        struct Packet {
            SendFn send = nullptr;
            SOCKET socket = INVALID_SOCKET;
            std::vector<char> data;
            int flags = 0;
            sockaddr_storage to{};
            int to_len = 0;
        };

        void Run() {
            std::unique_lock<std::mutex> lock(mutex_);
            for (;;) {
                if (queue_.empty()) {
                    wake_.wait(lock);
                    continue;
                }
                const auto due = queue_.begin()->first;
                if (Clock::now() < due) {
                    wake_.wait_until(lock, due);
                    continue;
                }
                Packet packet = std::move(queue_.begin()->second);
                queue_.erase(queue_.begin());
                lock.unlock();
                packet.send(packet.socket, packet.data.data(), static_cast<int>(packet.data.size()), packet.flags,
                            reinterpret_cast<const sockaddr*>(&packet.to), packet.to_len);
                lock.lock();
            }
        }

        std::mutex mutex_;
        std::condition_variable wake_;
        std::multimap<Clock::time_point, Packet> queue_;
        std::minstd_rand random_{std::random_device{}()};
        Settings settings_;
        Clock::time_point free_{};
        std::atomic<bool> on_{false};
        bool running_ = false;
    };
}
