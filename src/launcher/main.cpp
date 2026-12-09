// Astro's DLSSforASE - https://github.com/astroval0/DLSSforASE
// Copyright (c) 2026 AstroVal0. Licensed under Apache-2.0, see LICENSE and NOTICE.

#include <format>
#include <future>

#include "ark.h"
#include "inject.h"
#include "version.h"
#include <windows.h>
#include <wil/resource.h>
#include <string>
#include <spdlog/spdlog.h>

#include "launcher_log.h"
#include "settings.h"

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {
    constexpr int IdLaunch = 101;
    constexpr int IdInject = 102;
    constexpr int IdMode = 103;
    constexpr int IdPreset = 104;
    constexpr int IdDebugLog = 105;

    constexpr UINT_PTR StatusTimer = 1;

    constexpr wchar_t ModDllName[] = L"dlss_for_ase.dll";

    HFONT GFont = nullptr;

    HWND GLogPane = nullptr;
    HWND GLaunchButton = nullptr;
    HWND GInjectButton = nullptr;
    HWND GModeBox = nullptr;
    HWND GPresetBox = nullptr;
    HWND GDebugBox = nullptr;

    // same order as DlssMode
    constexpr const wchar_t* ModeLabels[] = {L"Off", L"DLAA", L"Quality", L"Balanced", L"Performance", L"Ultra Performance"};

    struct PresetChoice {
        const wchar_t* Label;
        int32_t Value;
    };

    // the ngx render presets that still do something, the rest are deprecated or reserved
    constexpr PresetChoice Presets[] = {{L"Default", 0}, {L"J", 10}, {L"K", 11}, {L"L", 12}, {L"M", 13}};

    wil::unique_handle GSettingsMapping;
    wil::unique_mapview_ptr<DlssSettings> GSettings;

    std::wstring ExeDirectory() {
        wchar_t path[MAX_PATH];
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring dir = path;
        return dir.substr(0, dir.find_last_of(L'\\'));
    }

    std::wstring WhyNotInject(DWORD arkPid) {
        std::wstring battleye = FindBattleye(arkPid);
        if (!battleye.empty()) {
            return L"BattlEye is running (" + battleye + L"). Close ARK and use \"Launch ARK (no BattlEye)\".";
        }
        uint32_t build = ReadArkBuild(arkPid);

        if (build != DLSSFORASE_ARK_BUILD) {
            return std::format(
                L"this ARK build ({:08X}) isnt the one the mod was made for ({:08X}). ARK probably updated.", build,
                DLSSFORASE_ARK_BUILD);
        }

        return {};
    }

    void OpenSettings() {
        HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(DlssSettings), SettingsMappingName);
        bool existed = GetLastError() == ERROR_ALREADY_EXISTS;

        GSettingsMapping.reset(mapping);

        if (!GSettingsMapping) {
            spdlog::error("couldnt make the settings shared memory (error {})", GetLastError());
            return;
        }

        GSettings.reset(static_cast<DlssSettings*>(MapViewOfFile(GSettingsMapping.get(), FILE_MAP_WRITE, 0, 0, sizeof(DlssSettings))));

        // a mod thats still loaded in ARK keeps this alive between launchers, so keep what its using
        if (GSettings && !existed) {
            *GSettings = {};
        }
    }

    void AppendLogLine(const char* utf8, size_t bytes) {
        std::wstring text(bytes, L'\0');
        int length = MultiByteToWideChar(CP_UTF8, 0, utf8, static_cast<int>(bytes), text.data(), static_cast<int>(bytes));
        text.resize(length);

        int end = GetWindowTextLengthW(GLogPane);

        SendMessageW(GLogPane, EM_SETSEL, end, end);
        SendMessageW(GLogPane, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(text.c_str()));
        SendMessageW(GLogPane, EM_SCROLLCARET, 0, 0);
    }

    HWND AddControl(HWND parent, const wchar_t *type, const wchar_t *text, DWORD style, int x, int y, int width,
                    int height, int id) {
        HWND control = CreateWindowW(type, text, WS_CHILD | WS_VISIBLE | style, x, y, width, height, parent,
                                     reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);

        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(GFont), TRUE);
        return control;
    }

    void RefreshStatus() {
        DWORD pid = FindArkProcess();

        bool loaded = pid && IsModuleLoaded(pid, ModDllName);

        static DWORD knownPid = 0;
        static bool knownLoaded = false;

        if (pid != knownPid) {
            if (pid) {
                spdlog::info("ARK is running (pid {})", pid);
            }
            else {
                spdlog::info("ARK closed");
            }
        }

        if (loaded && !knownLoaded) {
            spdlog::info("mod is loaded");
        }

        knownPid = pid;
        knownLoaded = loaded;

        EnableWindow(GLaunchButton, !pid);
        EnableWindow(GInjectButton, pid && !loaded);
    }

    void OnInject(HWND window) {
        DWORD pid = FindArkProcess();

        if (!pid) {
            return;
        }

        std::wstring problem = WhyNotInject(pid);
        std::wstring error;

        if (problem.empty() && InjectDll(pid, ExeDirectory() + L"\\" + ModDllName, error)) {
            RefreshStatus();

            return;
        }

        MessageBoxW(window, (L"not injecting.\n\n" + (problem.empty() ? error : problem)).c_str(),
                    L"Astro's DLSSforASE", MB_ICONWARNING);
    }

    void OnLaunch(HWND window) {
        std::wstring error;

        if (!LaunchArkWithoutBattlEye(error)) {
            MessageBoxW(window, error.c_str(), L"Astro's DLSSforASE", MB_ICONERROR);
        }
    }

    LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
        switch (message) {
            case WM_CREATE: {
                NONCLIENTMETRICSW metrics = {
                    sizeof(metrics)
                };

                SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0);
                GFont = CreateFontIndirectW(&metrics.lfMessageFont);

                GLogPane = AddControl(window, L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, 16, 12, 420, 200, 0);

                GLaunchButton = AddControl(window, L"BUTTON", L"Launch ARK (no BattlEye)", BS_PUSHBUTTON, 16, 224, 200,32, IdLaunch);
                GInjectButton = AddControl(window, L"BUTTON", L"Inject", BS_PUSHBUTTON, 226, 224, 100, 32, IdInject);

                AddControl(window, L"STATIC", L"DLSS", SS_LEFT, 16, 272, 36, 20, 0);
                GModeBox = AddControl(window, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 56, 268, 140, 200, IdMode);

                for (const wchar_t* label : ModeLabels) {
                    SendMessageW(GModeBox, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
                }

                AddControl(window, L"STATIC", L"Preset", SS_LEFT, 206, 272, 44, 20, 0);
                GPresetBox = AddControl(window, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 252, 268, 80, 200, IdPreset);

                for (const PresetChoice& preset : Presets) {
                    SendMessageW(GPresetBox, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(preset.Label));
                }

                GDebugBox = AddControl(window, L"BUTTON", L"Debug log", BS_AUTOCHECKBOX, 346, 270, 90, 20, IdDebugLog);

                // the dlss sdk license wants the credit where people see it
                AddControl(window, L"STATIC", L"Uses NVIDIA DLSS. Not affiliated with or endorsed by NVIDIA.", SS_LEFT, 16, 304, 420, 18, 0);

                UseLauncherLog("launcher");
                spdlog::info("DLSSforASE {} by AstroVal0 :D", DLSSFORASE_VERSION);

                OpenSettings();

                if (GSettings) {
                    SendMessageW(GModeBox, CB_SETCURSEL, static_cast<WPARAM>(GSettings->Mode), 0);

                    for (size_t i = 0; i < std::size(Presets); ++i) {
                        if (Presets[i].Value == GSettings->Preset) {
                            SendMessageW(GPresetBox, CB_SETCURSEL, i, 0);
                        }
                    }

                    SendMessageW(GDebugBox, BM_SETCHECK, GSettings->DebugLog ? BST_CHECKED : BST_UNCHECKED, 0);
                } else {
                    EnableWindow(GModeBox, FALSE);
                    EnableWindow(GPresetBox, FALSE);
                    EnableWindow(GDebugBox, FALSE);
                }

                SetTimer(window, StatusTimer, 1000, nullptr);
                RefreshStatus();

                return 0;
            }
            case WM_TIMER: {
                RefreshStatus();
                return 0;
            }
            case WM_COPYDATA: {
                auto* data = reinterpret_cast<COPYDATASTRUCT*>(lParam);

                AppendLogLine(static_cast<const char*>(data->lpData), data->cbData);

                return TRUE;
            }
            case WM_COMMAND: {
                if (LOWORD(wParam) == IdLaunch) {
                    OnLaunch(window);
                } else if (LOWORD(wParam) == IdInject) {
                    OnInject(window);
                } else if (LOWORD(wParam) == IdMode && HIWORD(wParam) == CBN_SELCHANGE && GSettings) {
                    GSettings->Mode = static_cast<DlssMode>(SendMessageW(GModeBox, CB_GETCURSEL, 0, 0));
                } else if (LOWORD(wParam) == IdPreset && HIWORD(wParam) == CBN_SELCHANGE && GSettings) {
                    LRESULT index = SendMessageW(GPresetBox, CB_GETCURSEL, 0, 0);

                    if (index >= 0 && index < static_cast<LRESULT>(std::size(Presets))) {
                        GSettings->Preset = Presets[index].Value;
                    }
                } else if (LOWORD(wParam) == IdDebugLog && GSettings) {
                    GSettings->DebugLog = SendMessageW(GDebugBox, BM_GETCHECK, 0, 0) == BST_CHECKED;
                }

                return 0;
            }
            case WM_DESTROY: {
                PostQuitMessage(0);
                return 0;
            }
        }

        return DefWindowProcW(window, message, wParam, lParam);
    }
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCommand) {
    WNDCLASSW windowClass = {};

    windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hbrBackground = (HBRUSH) (COLOR_BTNFACE + 1);
    windowClass.lpszClassName = LauncherWindowClass;

    RegisterClassW(&windowClass);

    HWND window = CreateWindowW(windowClass.lpszClassName, L"Astro's DLSS for ASE v" DLSSFORASE_VERSION_W,
                                WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, CW_USEDEFAULT, CW_USEDEFAULT,
                                470, 380,
                                nullptr, nullptr, instance, nullptr);

    ShowWindow(window, showCommand);

    MSG message;

    while (GetMessageW(&message, nullptr, 0, 0)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    return 0;
}
