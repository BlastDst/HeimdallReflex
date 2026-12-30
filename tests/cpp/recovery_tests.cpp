#include "../../src/core/recovery_journal.hpp"
#include "../../src/core/win32_error.hpp"
#include "../../src/core/process_freeze.hpp"
#include <array>
#include <cassert>
#include <iostream>
#include <memory>
#include <string>

using namespace heimdall;

namespace {
constexpr std::array<std::uint64_t, 2> original{0x1122334455667788, 0x8899aabbccddeeff};
constexpr std::array<std::uint64_t, 2> patched{0xfedcba9876543210, 0x0123456789abcdef};
std::array<std::uint64_t, 2> targetBytes = original;
volatile LONG heartbeat = 0;
bool hasStateObjects() {
    const auto ntdll = GetModuleHandleW(L"ntdll.dll");
    return GetProcAddress(ntdll, "NtCreateProcessStateChange") &&
           GetProcAddress(ntdll, "NtChangeProcessState");
}
void resumeSuspended(HANDLE process) {
    using Resume = LONG (NTAPI*)(HANDLE);
    const auto resume = reinterpret_cast<Resume>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtResumeProcess"));
    assert(resume != nullptr);
    assert(resume(process) >= 0);
}

struct Handle {
    HANDLE value;
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

struct Child {
    PROCESS_INFORMATION process{};
    explicit Child(const std::wstring& arguments) {
        std::array<wchar_t, 32768> executable{};
        if (!GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size())))
            throw win32Error("GetModuleFileNameW");
        auto command = L"\"" + std::wstring(executable.data()) + L"\" " + arguments;
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                            nullptr, nullptr, &startup, &process)) throw win32Error("Create test child");
    }
    ~Child() {
        if (WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT) {
            TerminateProcess(process.hProcess, 0xfeed);
            WaitForSingleObject(process.hProcess, 5000);
        }
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
    void kill() {
        if (!TerminateProcess(process.hProcess, 0xfeed)) throw win32Error("Kill test worker");
        assert(WaitForSingleObject(process.hProcess, 5000) == WAIT_OBJECT_0);
    }
    DWORD result() {
        assert(WaitForSingleObject(process.hProcess, 5000) == WAIT_OBJECT_0);
        DWORD code;
        if (!GetExitCodeProcess(process.hProcess, &code)) throw win32Error("Get test exit code");
        return code;
    }
};

void signal(const wchar_t* name) {
    Handle event{OpenEventW(EVENT_MODIFY_STATE, FALSE, name)};
    if (!event.value || !SetEvent(event.value)) throw win32Error("Signal test ready");
}

int childMain(int argc, wchar_t** argv) {
    if (std::wstring_view(argv[1]) == L"--target") {
        assert(argc == 4);
        Handle mapping{OpenFileMappingW(FILE_MAP_WRITE, FALSE, argv[3])};
        if (!mapping.value) throw win32Error("Open test mapping");
        auto* data = static_cast<Address*>(MapViewOfFile(mapping.value, FILE_MAP_WRITE, 0, 0, 2 * sizeof(Address)));
        if (!data) throw win32Error("Map test target address");
        *data = reinterpret_cast<Address>(targetBytes.data());
        data[1] = reinterpret_cast<Address>(&heartbeat);
        UnmapViewOfFile(data);
        signal(argv[2]);
        for (;;) { InterlockedIncrement(&heartbeat); Sleep(10); }
        return 0;
    }
    assert(argc >= 5);
    const auto pid = static_cast<DWORD>(std::stoul(argv[2]));
    const auto address = static_cast<Address>(std::stoull(argv[3]));
    RecoveryJournal journal(argv[4]);
    ProcessMemory memory(pid);
    if (std::wstring_view(argv[1]) == L"--arm") {
        assert(argc == 7);
        PatchTransaction transaction(memory);
        transaction.stageValue(address, patched[0]);
        transaction.stageValue(address + 8, patched[1]);
        const auto edits = transaction.snapshot();
        journal.save({memory.identity(), 0, address, ParryMode::AlwaysPerfectOnBlock, false,
                      {edits.begin(), edits.end()}});
        memory.enableWriting();
        ProcessFreeze freeze(memory.handle());
        if (std::wstring_view(argv[5]) == L"partial" || std::wstring_view(argv[5]) == L"mixed") {
            // A forced stop between two writes, before commit can finish.
            const auto size = std::wstring_view(argv[5]) == L"mixed" ? 4 : sizeof(patched[0]);
            assert(memory.write(address, &patched[0], size));
        } else {
            transaction.commit();
        }
        signal(argv[6]);
        Sleep(INFINITE);
        return 0;
    }
    const auto record = journal.load();
    if (!record || record->process != memory.identity() || record->heroDcb != address) return 10;
    const auto state = PatchTransaction::inspect(memory, record->edits);
    if (std::wstring_view(argv[1]) == L"--check") {
        return state == PatchState::Applied && record->mode == ParryMode::AlwaysPerfectOnBlock &&
               !record->omniDirectional ? 0 : 11;
    }
    if (state == PatchState::Conflict) return 12;
    PatchTransaction recovered(memory, record->edits);
    memory.enableWriting();
    ProcessFreeze freeze(memory.handle());
    recovered.rollback();
    if (PatchTransaction::inspect(memory, record->edits) != PatchState::Original) return 13;
    freeze.release();
    journal.remove();
    return 0;
}
}

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc > 2) return childMain(argc, argv);
        assert(argc == 2);
        const std::filesystem::path journalPath(argv[1]);
        RecoveryJournal journal(journalPath);
        journal.remove();
        const auto suffix = std::to_wstring(GetCurrentProcessId());
        const auto eventName = L"Local\\HeimdallReflex_TestReady_" + suffix;
        const auto mappingName = L"Local\\HeimdallReflex_TestMapping_" + suffix;
        Handle ready{CreateEventW(nullptr, TRUE, FALSE, eventName.c_str())};
        Handle mapping{CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                         2 * sizeof(Address), mappingName.c_str())};
        if (!ready.value || !mapping.value) throw win32Error("Create test synchronization");
        Child target(L"--target " + eventName + L" " + mappingName);
        assert(WaitForSingleObject(ready.value, 5000) == WAIT_OBJECT_0);
        const auto* shared = static_cast<const Address*>(MapViewOfFile(mapping.value, FILE_MAP_READ, 0, 0, 2 * sizeof(Address)));
        if (!shared) throw win32Error("Read target test address");
        const auto address = *shared;
        const auto heartbeatAddress = shared[1];
        UnmapViewOfFile(shared);
        ProcessMemory memory(target.process.dwProcessId);
        memory.enableWriting();
        {
            ProcessFreeze freeze(memory.handle());
            assert(freeze.usesStateObject() == hasStateObjects());
            const auto stopped = load<LONG>(memory, heartbeatAddress);
            Sleep(60);
            assert(load<LONG>(memory, heartbeatAddress) == stopped);
        }
        {
            const auto resumed = load<LONG>(memory, heartbeatAddress);
            Sleep(60);
            assert(load<LONG>(memory, heartbeatAddress) > resumed);
        }
        {
            ProcessFreeze freeze(memory.handle());
            const auto stopped = load<LONG>(memory, heartbeatAddress);
            Sleep(60);
            assert(load<LONG>(memory, heartbeatAddress) == stopped);
            freeze.release();
            freeze.release();
            Sleep(60);
            assert(load<LONG>(memory, heartbeatAddress) > stopped);
        }
        struct UnwindMarker {};
        bool caughtMarker = false;
        try {
            ProcessFreeze freeze(memory.handle());
            const auto stopped = load<LONG>(memory, heartbeatAddress);
            Sleep(60);
            assert(load<LONG>(memory, heartbeatAddress) == stopped);
            throw UnwindMarker{};
        } catch (const UnwindMarker&) {
            caughtMarker = true;
        }
        assert(caughtMarker);
        {
            const auto afterUnwind = load<LONG>(memory, heartbeatAddress);
            Sleep(60);
            assert(load<LONG>(memory, heartbeatAddress) > afterUnwind);
        }
        const auto args = std::to_wstring(target.process.dwProcessId) + L" " + std::to_wstring(address) +
                          L" \"" + journalPath.wstring() + L"\"";
        {
            PatchTransaction planned(memory);
            planned.stageValue(address, patched[0]);
            planned.stageValue(address + 8, patched[1]);
            const auto edits = planned.snapshot();
            constexpr auto mixedFirst = (original[0] & 0xffffffff00000000ull) | (patched[0] & 0xffffffffull);
            constexpr auto mixedSecond = (original[1] & 0xffffffff00000000ull) | (patched[1] & 0xffffffffull);
            for (const auto state : {std::array{original[0], patched[1]}, std::array{mixedFirst, mixedSecond}}) {
                journal.save({memory.identity(), 0, address, ParryMode::AlwaysPerfectOnBlock, false,
                              {edits.begin(), edits.end()}});
                {
                    ProcessFreeze freeze(memory.handle());
                    assert(memory.write(address, state.data(), sizeof(state)));
                    freeze.release();
                }
                assert(PatchTransaction::inspect(memory, edits) == PatchState::Conflict);
                Child rejected(L"--disable " + args);
                assert(rejected.result() == 12);
                assert(journal.load() && (load<std::array<std::uint64_t, 2>>(memory, address) == state));
                {
                    ProcessFreeze freeze(memory.handle());
                    assert(memory.write(address, original.data(), sizeof(original)));
                    freeze.release();
                }
                journal.remove();
            }
        }
        std::cout << "PASS real-process recovery rejects last-only and two mixed fields; target and journal preserved\n";
        for (const auto mode : {L"complete", L"partial", L"mixed"}) {
            ResetEvent(ready.value);
            Child worker(L"--arm " + args + L" " + mode + L" " + eventName);
            assert(WaitForSingleObject(ready.value, 5000) == WAIT_OBJECT_0);
            const auto stopped = load<LONG>(memory, heartbeatAddress);
            Sleep(60);
            assert(load<LONG>(memory, heartbeatAddress) == stopped);
            worker.kill();
            Sleep(60);
            if (!hasStateObjects()) {
                assert(load<LONG>(memory, heartbeatAddress) == stopped);
                resumeSuspended(memory.handle());
            }
            Sleep(60);
            assert(load<LONG>(memory, heartbeatAddress) > stopped);
            assert(memory.alive());
            const auto expectedFirst = std::wstring_view(mode) == L"mixed"
                ? (original[0] & 0xffffffff00000000ull) | (patched[0] & 0xffffffffull) : patched[0];
            assert(load<std::uint64_t>(memory, address) == expectedFirst);
            assert(load<std::uint64_t>(memory, address + 8) ==
                (std::wstring_view(mode) == L"complete" ? patched[1] : original[1]));
            if (std::wstring_view(mode) == L"complete") {
                Child reopened(L"--check " + args);
                assert(reopened.result() == 0);
                assert(load<std::uint64_t>(memory, address + 8) == patched[1]);
                auto wrong = *journal.load();
                ++wrong.process.created;
                journal.save(wrong);
                Child wrongSession(L"--disable " + args);
                assert(wrongSession.result() == 10);
                assert(load<std::uint64_t>(memory, address) == patched[0]);
                wrong.process = memory.identity();
                journal.save(wrong);
            }
            Child disabled(L"--disable " + args);
            assert(disabled.result() == 0);
            assert((load<std::array<std::uint64_t, 2>>(memory, address) == original));
            assert(!journal.load());
        }
        std::cout << "PASS actual TerminateProcess: restart adopts enabled patch and saved mode,\n"
                     "     disable restores every original byte, partial commit recovers,\n"
                     "     wrong process creation time is rejected without modifying target\n";
        std::cout << "PASS ProcessFreeze heartbeat: destructor, explicit release and verified stack unwind\n";
        std::cout << (hasStateObjects()
            ? "PASS Win11 process-state branch: kernel auto-resumes target on owner kill\n"
            : "PASS Win10 NtSuspendProcess branch: target resumes after owner kill cleanup, rollback verified\n");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
