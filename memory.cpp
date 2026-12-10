#include "memory.h"
#include "utils.h"      // For toLower

#include <iostream>     // For std::cout
#include <array>
#include <algorithm>
#include <cstring>
#include <limits>
#include <cstddef>
// TODO: Consider defining a Result struct instead to return error messages (E.g.: std::optional<Result> and return std::nullopt)
// instead of printing them to the console directly in the function.

#include <tlhelp32.h>   // CreateToolhelp32Snapshot

std::vector<DWORD> getProcessesByName(const std::wstring& processName) {
    std::vector<DWORD> processIDs;
    HANDLE hProcessSnap;
    PROCESSENTRY32 pe32;
    pe32.dwSize = sizeof(PROCESSENTRY32);

    hProcessSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hProcessSnap == INVALID_HANDLE_VALUE) {
        return processIDs;
    }

    if (!Process32First(hProcessSnap, &pe32)) {
        CloseHandle(hProcessSnap);
        return processIDs;
    }

    std::wstring targetName = toLower(processName);
    do {
        if (toLower(pe32.szExeFile) == targetName) {
            processIDs.push_back(pe32.th32ProcessID);
        }
    } while (Process32Next(hProcessSnap, &pe32));

    CloseHandle(hProcessSnap);
    return processIDs;
}

bool isModuleLoaded(DWORD processID, const std::wstring& moduleName) {
    HANDLE hModuleSnap = INVALID_HANDLE_VALUE;
    MODULEENTRY32 me32;
    me32.dwSize = sizeof(MODULEENTRY32);

    hModuleSnap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, processID);
    if (hModuleSnap == INVALID_HANDLE_VALUE) {
        return false;
    }

    if (!Module32First(hModuleSnap, &me32)) {
        CloseHandle(hModuleSnap);
        return false;
    }

    std::wstring targetModuleName = toLower(moduleName);

    do {
        if (toLower(me32.szModule) == targetModuleName || toLower(me32.szExePath) == targetModuleName) {
            CloseHandle(hModuleSnap);
            return true;
        }
    } while (Module32Next(hModuleSnap, &me32));

    CloseHandle(hModuleSnap);
    return false;
}

uintptr_t getRemoteModuleBaseAddress(HANDLE hProcess, const wchar_t* moduleName) {
    HANDLE hSnapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetProcessId(hProcess));
    if (hSnapshot == INVALID_HANDLE_VALUE) return 0;

    MODULEENTRY32 me;
    me.dwSize = sizeof(MODULEENTRY32);
    uintptr_t moduleBase = 0;
    if (Module32First(hSnapshot, &me)) {
        do {
            if (_wcsicmp(me.szModule, moduleName) == 0) {
                moduleBase = (uintptr_t)me.modBaseAddr;
                break;
            }
        } while (Module32Next(hSnapshot, &me));
    }
    CloseHandle(hSnapshot);
    return moduleBase;
}

uintptr_t getExportedFunctionAddress(HANDLE hProcess, uintptr_t moduleBase, const wchar_t* moduleName, const char* functionName) {
    // Load the specified module locally (will just increase reference count if already loaded) 
    // Only used to get a handle to the module
    HMODULE hLocalModule = LoadLibrary(moduleName);
    if (!hLocalModule) return 0;

    // Get the address of the function in the local module
    FARPROC localProcAddress = GetProcAddress(hLocalModule, functionName);
    if (!localProcAddress) {
        FreeLibrary(hLocalModule);
        return 0;
    }

    // Calculate the offset of the function within the local module
    uintptr_t offset = (uintptr_t)localProcAddress - (uintptr_t)hLocalModule;

    // Free the local module (decrease reference count)
    FreeLibrary(hLocalModule);

    // TODO: Maybe refactor to only return the offset
    // Address of the function in the remote module
    return moduleBase + offset;
}

uintptr_t allocateMemoryNearAddress(HANDLE process, uintptr_t desiredAddress, SIZE_T size, DWORD protection, SIZE_T range) {
    /* Default/optional args:
    // DWORD protection     = PAGE_EXECUTE_READWRITE
    // SIZE_T range         = 0x20000000 - 0x2000
    */

    const SIZE_T step = 0x1000; // One page (4KB)
    uintptr_t baseAddress = desiredAddress - range;
    uintptr_t endAddress = desiredAddress + range;

    for (uintptr_t address = baseAddress; address < endAddress; address += step) {
        void* allocatedMemory = VirtualAllocEx(
            process,
            reinterpret_cast<void*>(address),
            size,
            MEM_RESERVE | MEM_COMMIT,
            protection
        );

        if (allocatedMemory != NULL) {
            return reinterpret_cast<uintptr_t>(allocatedMemory);
        }
    }

    return NULL;
}

bool assembleJumpNearInstruction(uint8_t* buffer, uintptr_t sourceAddress, uintptr_t targetAddress) {
    // TODO: Use dynamic byte array or force length of 5 bytes

    // Calculate the relative offset for the jump
    intptr_t jumpOffset = targetAddress - (sourceAddress + 5); // 5 is the size of the JMP instruction

    if (std::abs(jumpOffset) > 0x7FFFFFFF) { // Check if the offset is within 32-bit range
        return false;
    }

    // Assemble the JMP instruction (E9 offset)
    buffer[0] = 0xE9; // JMP opcode
    *reinterpret_cast<int32_t*>(buffer + 1) = static_cast<int32_t>(jumpOffset);

    return true;
}

bool writeMemory(HANDLE hProcess, uintptr_t address, const void* buffer, SIZE_T size) {
    SIZE_T written;
    return WriteProcessMemory(hProcess, reinterpret_cast<void*>(address), buffer, size, &written) && written == size;
}

bool writeMemoryWithProtection(HANDLE hProcess, uintptr_t address, const void* buffer, SIZE_T size) {
    DWORD oldProtect;

    // Change memory protection to allow writing
    if (!VirtualProtectEx(hProcess, reinterpret_cast<void*>(address), size, PAGE_EXECUTE_READWRITE, &oldProtect)) {
        std::cout << "Error: Could not change memory protection" << std::endl;
        return false;
    }

    bool success = writeMemory(hProcess, address, buffer, size);
    if (success)
        success = FlushInstructionCache(hProcess, reinterpret_cast<const void*>(address), size) != FALSE;

    // Restore the original memory protection
    if (!VirtualProtectEx(hProcess, reinterpret_cast<void*>(address), size, oldProtect, &oldProtect)) {
        std::cout << "Error: Could not restore memory protection" << std::endl;
        return false;
    }

    return success;
}

bool writeMemoryWithProtectionDynamic(HANDLE hProcess, uintptr_t address, const std::vector<uint8_t>& buffer) {
    // TODO: Make overload for writeMemoryWithProtection
    DWORD oldProtect;

    // Change memory protection to allow writing
    if (!VirtualProtectEx(hProcess, reinterpret_cast<void*>(address), buffer.size(), PAGE_EXECUTE_READWRITE, &oldProtect)) {
        std::wcout << L"Error: Could not change memory protection" << std::endl;
        return false;
    }

    // Write the memory
    bool success = writeMemory(hProcess, address, buffer.data(), buffer.size());

    // Restore the original memory protection
    if (!VirtualProtectEx(hProcess, reinterpret_cast<void*>(address), buffer.size(), oldProtect, &oldProtect)) {
        std::wcout << L"Error: Could not restore memory protection" << std::endl;
        return false;
    }

    return success;
}

namespace {
constexpr std::array<uint8_t, 4> kStub = {0x48, 0x31, 0xC0, 0xC3};
constexpr uint32_t kMagic = 0x53505031;
constexpr uint32_t kVersion = 1;
constexpr size_t kMaxLength = 7;

struct HookRecord {
    uint8_t stub[4];
    uint32_t magic;
    uint32_t version;
    uint32_t length;
    uint64_t target;
    uint8_t original[kMaxLength];
};
static_assert(offsetof(HookRecord, stub) == 0, "Stub must be first");

bool readExact(HANDLE process, uintptr_t address, void* data, SIZE_T size) {
    SIZE_T count = 0;
    return ReadProcessMemory(process, reinterpret_cast<const void*>(address),
        data, size, &count) && count == size;
}

// GetProcAddress can resolve a forwarded export in another DLL. Calculate
// the RVA from the module which actually contains the resolved address.
bool resolveHook(HANDLE process, const HookSpec& spec, HookInfo& info) {
    if (spec.length < 5 || spec.length > kMaxLength)
        return false;
    HMODULE requested = LoadLibraryW(spec.module);
    if (!requested)
        return false;

    FARPROC proc = GetProcAddress(requested, spec.function);
    HMODULE owner = nullptr;
    wchar_t path[MAX_PATH] = {};
    bool ok = proc && GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(proc), &owner);
    DWORD length = ok ? GetModuleFileNameW(owner, path, MAX_PATH) : 0;
    if (!length || length >= MAX_PATH) {
        FreeLibrary(requested);
        return false;
    }

    const wchar_t* name = wcsrchr(path, L'\\');
    name = name ? name + 1 : path;
    const uintptr_t base = getRemoteModuleBaseAddress(process, name);
    if (!base) {
        FreeLibrary(requested);
        return false;
    }

    const uintptr_t rva = reinterpret_cast<uintptr_t>(proc) -
        reinterpret_cast<uintptr_t>(owner);
    info.address = base + rva;
    info.original.resize(spec.length);
    ok = readExact(GetCurrentProcess(), reinterpret_cast<uintptr_t>(proc),
        info.original.data(), spec.length);
    FreeLibrary(requested);
    return ok;
}

bool jumpDestination(const std::vector<uint8_t>& bytes, uintptr_t address,
                     uintptr_t& destination) {
    if (bytes.size() < 5 || bytes[0] != 0xE9)
        return false;
    if (!std::all_of(bytes.begin() + 5, bytes.end(),
                    [](uint8_t byte) { return byte == 0x90; }))
        return false;
    int32_t displacement = 0;
    std::memcpy(&displacement, bytes.data() + 1, sizeof(displacement));
    destination = static_cast<uintptr_t>(
        static_cast<int64_t>(address) + 5 + displacement);
    return true;
}

bool matchesCurrent(HANDLE process, const HookSpec& spec,
                    const HookInfo& expected) {
    const auto current = inspectHook(process, spec);
    return current.state == expected.state &&
        current.address == expected.address &&
        current.destination == expected.destination &&
        current.original == expected.original;
}
}

HookInfo inspectHook(HANDLE process, const HookSpec& spec) {
    HookInfo info;
    if (!resolveHook(process, spec, info))
        return info;

    std::vector<uint8_t> bytes(spec.length);
    if (!readExact(process, info.address, bytes.data(), bytes.size()))
        return info;

    if (bytes == info.original) {
        info.state = HookState::Clean;
        return info;
    }

    if (!jumpDestination(bytes, info.address, info.destination))
        return info;

    std::array<uint8_t, 4> stub{};
    if (!readExact(process, info.destination, stub.data(), stub.size()) ||
        stub != kStub)
        return info;

    HookRecord record{};
    if (readExact(process, info.destination, &record, sizeof(record)) &&
        record.magic == kMagic && record.version == kVersion &&
        record.target == info.address && record.length == spec.length &&
        std::equal(info.original.begin(), info.original.end(), record.original)) {
        info.state = HookState::Patched;
    } else {
        // Older versions wrote the same stub but did not retain original bytes.
        info.state = HookState::Legacy;
    }
    return info;
}

bool applyHook(HANDLE process, const HookSpec& spec, const HookInfo& info) {
    if (info.state != HookState::Clean || !matchesCurrent(process, spec, info))
        return false;

    const uintptr_t allocation = allocateMemoryNearAddress(
        process, info.address, 0x1000, PAGE_READWRITE);
    if (!allocation)
        return false;

    HookRecord record{};
    std::copy(kStub.begin(), kStub.end(), record.stub);
    record.magic = kMagic;
    record.version = kVersion;
    record.target = info.address;
    record.length = static_cast<uint32_t>(spec.length);
    std::copy(info.original.begin(), info.original.end(), record.original);

    std::vector<uint8_t> jump(spec.length, 0x90);
    DWORD previous = 0;
    if (!assembleJumpNearInstruction(jump.data(), info.address, allocation) ||
        !writeMemory(process, allocation, &record, sizeof(record)) ||
        !VirtualProtectEx(process, reinterpret_cast<void*>(allocation),
            0x1000, PAGE_EXECUTE_READ, &previous) ||
        !FlushInstructionCache(process, reinterpret_cast<void*>(allocation),
            sizeof(record)) ||
        !matchesCurrent(process, spec, info)) {
        VirtualFreeEx(process, reinterpret_cast<void*>(allocation), 0, MEM_RELEASE);
        return false;
    }

    // Do not free the allocation after an attempted entry-point write: the
    // jump may have become visible even if restoring page permissions failed.
    const bool written = writeMemoryWithProtection(process, info.address,
        jump.data(), jump.size());
    const auto result = inspectHook(process, spec);
    return written && result.state == HookState::Patched &&
        result.destination == allocation;
}

bool undoHook(HANDLE process, const HookSpec& spec, const HookInfo& info) {
    if (info.state != HookState::Patched || !matchesCurrent(process, spec, info))
        return false;

    // A running thread might already be executing the stub. Leave the small
    // allocation mapped until process exit instead of freeing live code.
    const bool written = writeMemoryWithProtection(process, info.address,
        info.original.data(), info.original.size());
    return written && inspectHook(process, spec).state == HookState::Clean;
}

const char* hookStateName(HookState state) {
    switch (state) {
    case HookState::Clean: return "not patched";
    case HookState::Patched: return "patched";
    case HookState::Legacy: return "legacy patch";
    default: return "unknown or incompatible";
    }
}
