#include "utils.h"
#include "memory.h"

#include <iostream>
#include <fstream>
#include <filesystem>
#include <streambuf>
#include <ctime>
#include <iomanip>
#include <array>
#include <algorithm>
#include <memory>
#include <string>
#include <cwchar>
#include <shlobj.h>

#pragma comment(lib, "Shell32.lib")
#pragma comment(lib, "Ole32.lib")

namespace {
constexpr wchar_t kStartupName[] = L"ShadowPlay_Patcher.autostart.exe";
const std::array<HookSpec, 2> kHooks = {{
    {L"USER32.dll", "GetWindowDisplayAffinity", 6},
    {L"KERNEL32.dll", "Module32FirstW", 7}
}};

using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;

std::wstring executablePath() {
    std::vector<wchar_t> buffer(32768);
    DWORD count = GetModuleFileNameW(nullptr, buffer.data(),
        static_cast<DWORD>(buffer.size()));
    return count && count < buffer.size()
        ? std::wstring(buffer.data(), count) : L"";
}


// Tee the application's diagnostic output to an append-only local log.
class TeeBuffer : public std::streambuf {
    std::streambuf* console_;
    std::streambuf* file_;
protected:
    int_type overflow(int_type ch) override {
        if (traits_type::eq_int_type(ch, traits_type::eof()))
            return traits_type::not_eof(ch);
        const char value = traits_type::to_char_type(ch);
        const auto result = console_->sputc(value);
        file_->sputc(value);
        return result;
    }
    std::streamsize xsputn(const char* data, std::streamsize size) override {
        const auto result = console_->sputn(data, size);
        file_->sputn(data, size);
        return result;
    }
    int sync() override {
        file_->pubsync();
        return console_->pubsync();
    }
public:
    TeeBuffer(std::streambuf* console, std::streambuf* file)
        : console_(console), file_(file) {}
};

class RunLog {
    std::ofstream file_;
    TeeBuffer out_;
    TeeBuffer err_;
    std::streambuf* originalOut_;
    std::streambuf* originalErr_;
    bool enabled_ = false;
public:
    explicit RunLog(const std::filesystem::path& path)
        : file_(path, std::ios::app),
          out_(std::cout.rdbuf(), file_.rdbuf()),
          err_(std::cerr.rdbuf(), file_.rdbuf()),
          originalOut_(std::cout.rdbuf()), originalErr_(std::cerr.rdbuf()) {
        if (!file_) {
            std::cerr << "Warning: Could not open diagnostic log.\n";
            return;
        }
        const auto now = std::time(nullptr);
        std::tm time{};
        if (localtime_s(&time, &now) == 0)
            file_ << "\n--- " << std::put_time(&time, "%Y-%m-%d %H:%M:%S") << " ---\n";
        std::cout.flush();
        std::cerr.flush();
        std::cout.rdbuf(&out_);
        std::cerr.rdbuf(&err_);
        enabled_ = true;
    }
    ~RunLog() {
        if (enabled_) {
            std::cout.flush();
            std::cerr.flush();
            std::cout.rdbuf(originalOut_);
            std::cerr.rdbuf(originalErr_);
        }
    }
    RunLog(const RunLog&) = delete;
    RunLog& operator=(const RunLog&) = delete;
};

std::wstring startupPath() {
    PWSTR folder = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(FOLDERID_Startup, 0, nullptr, &folder);
    if (FAILED(hr))
        return L"";
    std::wstring result = std::wstring(folder) + L"\\" + kStartupName;
    CoTaskMemFree(folder);
    return result;
}

bool isAutostart() {
    auto path = executablePath();
    const auto pos = path.find_last_of(L"\\/");
    const auto filename = path.substr(pos == std::wstring::npos ? 0 : pos + 1);
    return _wcsicmp(filename.c_str(), kStartupName) == 0;
}

int installStartup(bool remove) {
    const auto destination = startupPath();
    if (destination.empty()) {
        std::cerr << "Error: Could not locate the current user's Startup folder.\n";
        return 1;
    }
    if (remove) {
        if (!DeleteFileW(destination.c_str())) {
            const auto error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
                std::cerr << "Error: Could not remove startup executable: " << error << '\n';
                return 1;
            }
        }
        std::cout << "Startup entry removed. Running patches are unchanged.\n";
        return 0;
    }
    const auto source = executablePath();
    if (source.empty()) {
        std::cerr << "Error: Could not locate this executable.\n";
        return 1;
    }
    if (_wcsicmp(source.c_str(), destination.c_str()) != 0 &&
        !CopyFileW(source.c_str(), destination.c_str(), FALSE)) {
        std::cerr << "Error: Could not copy startup executable: " << GetLastError() << '\n';
        return 1;
    }
    std::wcout << L"Startup executable: " << destination << L'\n';
    return 0;
}

std::vector<DWORD> findTargets() {
    auto ids = getProcessesByName(L"nvcontainer.exe");
    ids.erase(std::remove_if(ids.begin(), ids.end(), [](DWORD id) {
        return !isModuleLoaded(id, L"nvd3dumx.dll");
    }), ids.end());
    return ids;
}

void printHelp() {
    std::cout <<
        "ShadowPlay Patcher\n"
        "  --apply                  Apply missing patches (default)\n"
        "  --status                 Inspect patches without modifying memory\n"
        "  --undo                   Restore patches made by this version\n"
        "  --install-startup        Copy executable to current user's Startup folder\n"
        "  --remove-startup         Remove the Startup copy\n"
        "  --no-wait-for-keypress   Exit immediately\n"
        "  --help                   Show usage\n";
}

int runHooks(HookAction action, bool autostart) {
#if !defined(_WIN64)
    std::cerr << "Error: Build and run the x64 executable.\n";
    return 1;
#else
    // Serialize patch operations across simultaneous invocations in this session.
    Handle mutex(CreateMutexW(nullptr, FALSE, L"Local\\ShadowPlayPatcherLifecycle"), CloseHandle);
    if (!mutex) {
        std::cerr << "Error: Could not create operation mutex.\n";
        return 1;
    }
    const auto lock = WaitForSingleObject(mutex.get(), 0);
    if (lock != WAIT_OBJECT_0 && lock != WAIT_ABANDONED) {
        std::cerr << "Error: Another patcher instance is active.\n";
        return 1;
    }
    struct Unlock {
        HANDLE handle;
        ~Unlock() { ReleaseMutex(handle); }
    } unlock{mutex.get()};

    auto ids = findTargets();
    // Explorer may launch Startup entries before NVIDIA is ready.
    if (autostart && action == HookAction::Apply) {
        for (unsigned attempt = 0; ids.empty() && attempt < 30; ++attempt) {
            Sleep(2000);
            ids = findTargets();
        }
    }
    if (ids.size() != 1) {
        std::cerr << "Error: Expected one ShadowPlay process, found " << ids.size() << ".\n";
        return 1;
    }
    const DWORD access = PROCESS_QUERY_INFORMATION | PROCESS_VM_READ |
        (action == HookAction::Status ? 0 : PROCESS_VM_OPERATION | PROCESS_VM_WRITE);
    Handle process(OpenProcess(access, FALSE, ids.front()), CloseHandle);
    if (!process) {
        std::cerr << "Error: Could not open ShadowPlay: " << GetLastError() << '\n';
        return 1;
    }
    std::cout << "ShadowPlay PID: " << ids.front() << '\n';

    std::array<HookInfo, kHooks.size()> states;
    for (size_t i = 0; i < kHooks.size(); ++i) {
        states[i] = inspectHook(process.get(), kHooks[i]);
        std::cout << kHooks[i].function << ": " << hookStateName(states[i].state) << '\n';
    }
    if (action == HookAction::Status) {
        return std::any_of(states.begin(), states.end(), [](const HookInfo& state) {
            return state.state == HookState::Unknown;
        }) ? 1 : 0;
    }

    // Preflight all hooks before modifying anything.
    for (const auto& state : states) {
        if (state.state == HookState::Unknown ||
            (action == HookAction::Undo && state.state == HookState::Legacy)) {
            std::cerr << "Error: Refusing to overwrite an unknown or non-reversible hook. "
                         "Restart ShadowPlay before retrying.\n";
            return 1;
        }
    }

    std::vector<size_t> changed;
    for (size_t i = 0; i < kHooks.size(); ++i) {
        const auto& spec = kHooks[i];
        const auto& info = states[i];
        if (action == HookAction::Apply && info.state != HookState::Clean)
            continue;
        if (action == HookAction::Undo && info.state != HookState::Patched)
            continue;
        const bool ok = action == HookAction::Apply
            ? applyHook(process.get(), spec, info)
            : undoHook(process.get(), spec, info);
        if (!ok) {
            std::cerr << "Error: Operation failed for " << spec.function << ".\n";
            // Roll back only hooks newly installed by this invocation.
            if (action == HookAction::Apply) {
                const auto failed = inspectHook(process.get(), spec);
                if (failed.state == HookState::Patched &&
                    !undoHook(process.get(), spec, failed)) {
                    std::cerr << "Error: Could not roll back " << spec.function << '\n';
                }
                for (auto it = changed.rbegin(); it != changed.rend(); ++it) {
                    const auto& previous = kHooks[*it];
                    if (!undoHook(process.get(), previous, inspectHook(process.get(), previous)))
                        std::cerr << "Error: Could not roll back " << previous.function << '\n';
                }
            }
            std::cerr << "Run --status to inspect the result; restart ShadowPlay if needed.\n";
            return 1;
        }
        changed.push_back(i);
        std::cout << spec.function << (action == HookAction::Apply ? ": applied\n" : ": restored\n");
    }
    std::cout << "Done. " << changed.size() << " hook(s) changed.\n";
    return 0;
#endif
}
}

int main(int argc, char* argv[]) {
    const auto exe = executablePath();
    const auto logPath = exe.empty() ? std::filesystem::path(L"ShadowPlay_Patcher.log")
        : std::filesystem::path(exe).parent_path() / L"ShadowPlay_Patcher.log";
    RunLog runLog(logPath);
    const auto args = parseCommandLineArgs(argc, argv);
    auto has = [&](const char* flag) { return args.find(flag) != args.end(); };
    const bool autostart = isAutostart();
    const bool wait = !autostart && !has("--no-wait-for-keypress");
    const std::array<const char*, 7> known = {
        "--apply", "--status", "--undo", "--install-startup",
        "--remove-startup", "--no-wait-for-keypress", "--help"
    };
    for (const auto& arg : args) {
        if (std::none_of(known.begin(), known.end(), [&](const char* flag) {
            return arg.first == flag;
        })) {
            std::cerr << "Error: Unknown argument: " << arg.first << '\n';
            printHelp();
            return 2;
        }
    }
    if (has("--help")) {
        printHelp();
        return 0;
    }

    const int actions = int(has("--apply")) + int(has("--status")) +
        int(has("--undo")) + int(has("--install-startup")) + int(has("--remove-startup"));
    if (actions > 1) {
        std::cerr << "Error: Choose one action.\n";
        return 2;
    }

    int result = 0;
    if (has("--install-startup") || has("--remove-startup"))
        result = installStartup(has("--remove-startup"));
    else
        result = runHooks(has("--status") ? HookAction::Status :
            has("--undo") ? HookAction::Undo : HookAction::Apply, autostart);

    std::cout << "Exit code: " << result << std::endl;
    if (wait)
        pressAnyKeyToExit();
    return result;
}
