#define WIN32_LEAN_AND_MEAN

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <string>
#include <windows.h>

namespace logging
{
    std::string get_current_time_and_date()
    {
        auto const time = std::chrono::current_zone()->to_local(
            std::chrono::system_clock::now()
        );
        return std::format("{:%Y-%m-%d %X}", time);
    }

    std::string WideToUtf8(std::wstring_view wide) {
        if (wide.empty()) {
            return {};
        }

        int len = WideCharToMultiByte(
            CP_UTF8, 0,
            wide.data(), static_cast<int>(wide.size()),
            nullptr, 0, nullptr, nullptr);
        if (len <= 0) {
            return {};
        }

        std::string out(static_cast<size_t>(len), '\0');
        WideCharToMultiByte(
            CP_UTF8, 0,
            wide.data(), static_cast<int>(wide.size()),
            out.data(), len, nullptr, nullptr);
        return out;
    }

    void LogInfo(const std::string& msg)
    {
        std::filesystem::create_directory("Bloodmoon");
        std::ofstream log("Bloodmoon/bloodmoon.log", std::ios::app);
        if (log.is_open())
        {
            log << get_current_time_and_date() << " [INFO] " << msg << "\n";
        }
    }

    void LogInfo(const std::wstring& msg)
    {
        const auto& msg_str = WideToUtf8(msg);
        LogInfo(msg_str);
    }
} // namespace logging

namespace ini_reader
{
    std::wstring GetSiblingIniPath(HMODULE module)
    {
        wchar_t path[MAX_PATH]{};
        DWORD len = GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)));
        if (len == 0 || len == std::size(path))
        {
            return L"bloodmoon.ini";
        }

        std::wstring full(path, len);
        size_t slash = full.find_last_of(L"\\/");
        if (slash != std::wstring::npos)
        {
            full.resize(slash + 1);
        }
        full += L"mod\\Bloodmoon\\";
        full += L"bloodmoon.ini";
        return full;
    }
    
    bool IniExists(const std::wstring& path)
    {
        DWORD attrs = GetFileAttributesW(path.c_str());
        return attrs != INVALID_FILE_ATTRIBUTES &&
            (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
    }

    float ReadFloatIni(
        const std::wstring& ini_path, const wchar_t* section,
        const wchar_t* key, float default_value)
    {
        wchar_t buf[64]{};
        GetPrivateProfileStringW(section, key, L"", buf,
            static_cast<DWORD>(std::size(buf)), ini_path.c_str());
        if (buf[0] == L'\0')
        {
            logging::LogInfo(
                std::format("Failed to load key {}", logging::WideToUtf8(key))
            );
            return default_value;
        }

        wchar_t* end = nullptr;
        float value = std::wcstof(buf, &end);
        if (end == buf)
        {
            logging::LogInfo(
                std::format("Invalid value for key {}", logging::WideToUtf8(key))
            );
            return default_value;
        }
        return value;
    }
} // namespace ini_reader

namespace pointer_patch
{
    struct PointerChain
    {
        const wchar_t* module_name;
        uintptr_t base_offset;
        const uintptr_t* offsets;
        size_t offset_count;
    };

    static bool ResolvePointerUnsafe(const PointerChain& chain, uintptr_t& out_addr)
    {
        HMODULE mod = GetModuleHandleW(chain.module_name);
        if (!mod)
        {
            return false;
        }

        uintptr_t addr = reinterpret_cast<uintptr_t>(mod) + chain.base_offset;

        for (size_t i = 0; i < chain.offset_count; ++i)
        {
            auto* slot = reinterpret_cast<uintptr_t*>(addr);
            addr = *slot;
            if (addr == 0)
            {
                return false;
            }
            addr += chain.offsets[i];
        }

        out_addr = addr;
        return true;
    }

    bool ResolvePointer(const PointerChain& chain, uintptr_t& out_addr)
    {
        __try
        {
            return ResolvePointerUnsafe(chain, out_addr);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            out_addr = 0;
            return false;
        }
    }

    bool ReadValue(const PointerChain& chain, float& out_value)
    {
        uintptr_t addr = 0;
        if (!ResolvePointer(chain, addr))
        {
            return false;
        }

        __try
        {
            out_value = *reinterpret_cast<volatile float*>(addr);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    bool WriteValue(const PointerChain& chain, float new_value)
    {
        uintptr_t addr = 0;
        if (!ResolvePointer(chain, addr))
        {
            return false;
        }

        __try
        {
            auto* target = reinterpret_cast<volatile float*>(addr);
            DWORD old_protect = 0;
            bool changed_protect = false;

            if (!VirtualProtect(const_cast<float*>(target), sizeof(float), PAGE_READWRITE, &old_protect))
            {
                // If already writable, a direct write can still succeed; otherwise abandon
                changed_protect = false;
            }
            else
            {
                changed_protect = true;
            }

            *target = new_value;

            if (changed_protect)
            {
                DWORD dummy = 0;
                VirtualProtect(const_cast<float*>(target), sizeof(float), old_protect, &dummy);
            }
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }
} // namespace pointer_patch

namespace nrsc_patch
{
    constexpr int numAttempts = 10;
    constexpr int sleepTime_ms = 100;

    static float s_desiredHealthScaling = 1.0f;
    static float s_desiredDamageScaling = 1.0f;
    static float s_desiredPostureScaling = 0.5f;

    // Health scaling
    constexpr uintptr_t kOffsetsHealthScaling[] = {
        0x138 // Update these when Seamless updates
    };
    constexpr pointer_patch::PointerChain kHealthScalingChain{
        L"nrsc.dll",
        0x00182FF0, // Update this when Seamless updates
        kOffsetsHealthScaling,
        std::size(kOffsetsHealthScaling)
    };

    // Damage scaling
    constexpr uintptr_t kOffsetsDamageScaling[] = {
        0x13C // Update these when Seamless updates
    };
    constexpr pointer_patch::PointerChain kDamageScalingChain{
        L"nrsc.dll",
        0x00182FF0, // Update this when Seamless updates
        kOffsetsDamageScaling,
        std::size(kOffsetsDamageScaling)
    };

    // Posture scaling
    constexpr uintptr_t kOffsetsPostureScaling[] = {
        0x140 // Update these when Seamless updates
    };
    constexpr pointer_patch::PointerChain kPostureScalingChain{
        L"nrsc.dll",
        0x00182FF0, // Update this when Seamless updates
        kOffsetsPostureScaling,
        std::size(kOffsetsPostureScaling)
    };

    DWORD WINAPI PatchThread(LPVOID param)
    {
        logging::LogInfo("Attempting patch");

        auto module = static_cast<HMODULE>(param);
        const std::wstring ini_path = ini_reader::GetSiblingIniPath(module);
        logging::LogInfo(ini_path);

        if (ini_reader::IniExists(ini_path))
        {
            logging::LogInfo(
                std::format("Ini found at {}", logging::WideToUtf8(ini_path))
            );
        }
        else
        {
            // Ini not found, return early without patching
            logging::LogInfo(
                std::format("Ini missing, not found at {}", logging::WideToUtf8(ini_path))
            );
            return -1;
        }

        // Read the desired values from the Bloodmoon ini

        s_desiredHealthScaling = ini_reader::ReadFloatIni(
            ini_path, L"Scaling", L"health_scaling", s_desiredHealthScaling
        );
        s_desiredDamageScaling = ini_reader::ReadFloatIni(
            ini_path, L"Scaling", L"damage_scaling", s_desiredDamageScaling
        );
        s_desiredPostureScaling = ini_reader::ReadFloatIni(
            ini_path, L"Scaling", L"posture_scaling", s_desiredPostureScaling
        );

        // Patch the values

        for (int attempt = 0; attempt < numAttempts; attempt++)
        {
            // Health scaling
            float currentHealthScaling = 0.0f;
            if (pointer_patch::ReadValue(kHealthScalingChain, currentHealthScaling))
            {
                if (currentHealthScaling != s_desiredHealthScaling)
                {
                    pointer_patch::WriteValue(kHealthScalingChain, s_desiredHealthScaling);
                    logging::LogInfo(std::format(
                        "Overwrote health scaling: {} to {}",
                        currentHealthScaling, s_desiredHealthScaling
                    ));
                }
            }

            // Damage scaling
            float currentDamageScaling = 0.0f;
            if (pointer_patch::ReadValue(kDamageScalingChain, currentDamageScaling))
            {
                if (currentDamageScaling != s_desiredDamageScaling)
                {
                    pointer_patch::WriteValue(kDamageScalingChain, s_desiredDamageScaling);
                    logging::LogInfo(std::format(
                        "Overwrote damage scaling: {} to {}",
                        currentDamageScaling, s_desiredDamageScaling
                    ));
                }
            }

            // Posture scaling
            float currentPostureScaling = 0.0f;
            if (pointer_patch::ReadValue(kPostureScalingChain, currentPostureScaling))
            {
                if (currentPostureScaling != s_desiredPostureScaling)
                {
                    pointer_patch::WriteValue(kPostureScalingChain, s_desiredPostureScaling);
                    logging::LogInfo(std::format(
                        "Overwrote posture scaling: {} to {}",
                        currentPostureScaling, s_desiredPostureScaling
                    ));
                }
            }

            Sleep(sleepTime_ms);
        }

        return 0;
    }
} // namespace nrsc_patch

// Main entry point
BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID)
{
    // Once the dll is attached, spin up a thread to continue patching the values we need until
    // the loading process is complete and the values stick
    if (reason == DLL_PROCESS_ATTACH)
    {
        logging::LogInfo("Starting bloodmoon.dll");
        // Ignore thread attach and detach notifications
        DisableThreadLibraryCalls(hinst);
        // Spawn a thread to handle patching the values
        HANDLE thread = CreateThread(nullptr, 0, nrsc_patch::PatchThread, nullptr, 0, nullptr);
        if (thread)
        {
            // Release the handle and the kernel will free the kernel thread object when it completes
            CloseHandle(thread);
        }
    }
    return TRUE;
}
