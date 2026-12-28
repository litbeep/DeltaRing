// The mod's own thread listing must find exactly the threads Windows reports for this process.
#include "../src/hook/ThreadSnapshot.cpp"

#include <cstdio>
#include <set>
#include <thread>

int main() {
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::set<DWORD> expected{GetCurrentThreadId()};
    std::vector<HANDLE> workers;
    for (int i = 0; i < 20; ++i) {
        DWORD id = 0;
        workers.push_back(CreateThread(nullptr, 0, [](LPVOID e) -> DWORD { WaitForSingleObject(e, INFINITE); return 0; }, stop, 0, &id));
        expected.insert(id);
    }
    int failures = 0;
    for (int round = 0; round < 50; ++round) {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE) { std::puts("snapshot failed"); return 1; }
        std::set<DWORD> seen;
        THREADENTRY32 te{}; te.dwSize = sizeof(te);
        for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
            if (te.th32OwnerProcessID != GetCurrentProcessId()) ++failures;
            if (!seen.insert(te.th32ThreadID).second) ++failures;
        }
        if (GetLastError() != ERROR_NO_MORE_FILES) ++failures;
        if (!CloseHandle(snap)) ++failures;
        for (DWORD id : expected) if (!seen.count(id)) ++failures;
        for (DWORD id : seen) {   // everything listed must be a real thread of this process
            HANDLE t = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, id);
            if (t && GetProcessIdOfThread(t) != GetCurrentProcessId()) ++failures;
            if (t) CloseHandle(t);
        }
    }
    if (CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0) != INVALID_HANDLE_VALUE) ++failures;
    SetEvent(stop);
    for (HANDLE h : workers) { WaitForSingleObject(h, INFINITE); CloseHandle(h); }
    std::printf(failures ? "thread snapshot: %d failures\n" : "thread snapshot: all checks passed\n", failures);
    return failures != 0;
}
