// Taskbar Widgets Explorer hook. This DLL is injected only by TaskbarWidgets.exe.
// It uses private Windows 11 XAML surfaces and must always fail closed.

// Windows SDK declares these COM server exports as imported functions. Rename
// only those declarations while headers are parsed so this DLL can provide its
// own exported implementations below.
#define DllGetClassObject TaskbarWidgetsSdkDllGetClassObject
#define DllCanUnloadNow TaskbarWidgetsSdkDllCanUnloadNow
#include <windows.h>
#include <windowsx.h>
#include <gdiplus.h>
#include <ocidl.h>
#include <UIAutomation.h>
#include <xamlom.h>
#undef DllGetClassObject
#undef DllCanUnloadNow

#ifdef GetCurrentTime
#undef GetCurrentTime
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <winrt/base.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Input.h>
#include <winrt/Windows.UI.Text.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Automation.h>
#include <winrt/Windows.UI.Xaml.Automation.Peers.h>
#include <winrt/Windows.UI.Xaml.Automation.Provider.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Controls.Primitives.h>
#include <winrt/Windows.UI.Xaml.Input.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Media.Animation.h>
#include <winrt/Windows.UI.Xaml.Media.Imaging.h>
#include <winrt/Windows.UI.Xaml.Shapes.h>

#include "generated/widget_catalog.g.h"
#include "layout_math.h"
#include "weather_display.h"
#include "../common/json_string.h"
#include "../common/media_visualizer_shared.h"
#include "widget_renderer.h"

#include <cstdarg>
#include <cstdio>

namespace wf = winrt::Windows::Foundation;
namespace wadt = winrt::Windows::ApplicationModel::DataTransfer;
namespace wdj = winrt::Windows::Data::Json;
namespace wst = winrt::Windows::Storage;
namespace wuc = winrt::Windows::UI::Core;
namespace wux = winrt::Windows::UI::Xaml;
namespace wuxa = winrt::Windows::UI::Xaml::Automation;
namespace wuxap = winrt::Windows::UI::Xaml::Automation::Peers;
namespace wuxaprovider = winrt::Windows::UI::Xaml::Automation::Provider;
namespace wuxc = winrt::Windows::UI::Xaml::Controls;
namespace wuxcp = winrt::Windows::UI::Xaml::Controls::Primitives;
namespace wuxi = winrt::Windows::UI::Xaml::Input;
namespace wuxm = winrt::Windows::UI::Xaml::Media;
namespace wuxma = winrt::Windows::UI::Xaml::Media::Animation;
namespace wuxmi = winrt::Windows::UI::Xaml::Media::Imaging;
namespace wuxs = winrt::Windows::UI::Xaml::Shapes;
namespace gdi = Gdiplus;
namespace media_visualizer = taskbar_widgets::media_visualizer;

std::atomic_bool g_tapInitialized = false;
std::atomic_bool g_delayedInitializationScheduled = false;
std::atomic_bool g_uninitializing = false;
std::atomic_uint g_commandSequence = 0;
std::atomic<HANDLE> g_refreshRequestEvent = nullptr;
std::atomic_bool g_taskbarUiaRefreshRequested = true;
std::atomic_bool g_taskbarFoldersRuntimeEnabled = false;
thread_local bool g_initializedForThread = false;
bool g_inInjectTaskbarWidgetsTap = false;
constexpr PCWSTR kTaskbarWidgetsLayoutMarkerName =
    L"TaskbarWidgetsLayoutV20260809AppGroup";
constexpr double kTaskbarWidgetsExplicitColumnRightGap = 10.0;
constexpr double kTaskbarWidgetsOverlayTrayGap = 28.0;
constexpr double kTaskbarWidgetsOverlayMinRightReserve = 220.0;
constexpr double kTaskbarWidgetsMaxWidgetWidth = 480.0;
HWND g_win32ProofWindow = nullptr;
HWND g_win32ProofParent = nullptr;
HMODULE g_hookModule = nullptr;
ULONG_PTR g_gdiplusToken = 0;
thread_local bool g_mediaScrollingEnabled = true;
thread_local double g_mediaScrollingSpeed = 18.0;

HMODULE GetCurrentModuleHandle();
std::wstring GetTaskbarWidgetsRootPath();
wuxm::Brush MakeMediaGradientBrush(const winrt::Windows::UI::Color& left,
                                   const winrt::Windows::UI::Color& right);
wuxm::Brush MakeMediaControlsGradientBrush(
    const winrt::Windows::UI::Color& color,
    bool controlsOnLeft,
    BYTE maximumAlpha);

std::wstring ParentDirectory(const std::wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return {};
    }

    return path.substr(0, slash);
}

std::wstring FileNameFromPath(const std::wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

std::wstring GetFallbackTaskbarWidgetsRootPath() {
    WCHAR localAppData[MAX_PATH]{};
    DWORD length = GetEnvironmentVariable(L"LOCALAPPDATA", localAppData,
                                          ARRAYSIZE(localAppData));
    if (length == 0 || length >= ARRAYSIZE(localAppData)) {
        return {};
    }

    std::wstring path = localAppData;
    path += L"\\Programs\\TaskbarWidgets\\Data";
    return path;
}

std::wstring GetTaskbarWidgetsInstallPath() {
    std::wstring dataPath = GetTaskbarWidgetsRootPath();
    if (_wcsicmp(FileNameFromPath(dataPath).c_str(), L"Data") == 0) {
        return ParentDirectory(dataPath);
    }
    return dataPath;
}

std::wstring GetTaskbarWidgetsRootPath() {
    HMODULE module = g_hookModule ? g_hookModule : GetCurrentModuleHandle();
    if (module) {
        WCHAR modulePath[MAX_PATH]{};
        DWORD length = GetModuleFileName(module, modulePath, ARRAYSIZE(modulePath));
        if (length > 0 && length < ARRAYSIZE(modulePath)) {
            std::wstring hookDirectory = ParentDirectory(modulePath);
            std::wstring runtimeHashDirectory = ParentDirectory(hookDirectory);
            std::wstring runtimeDirectory = ParentDirectory(runtimeHashDirectory);
            if (!runtimeDirectory.empty() &&
                _wcsicmp(FileNameFromPath(runtimeHashDirectory).c_str(),
                         L"Runtime") == 0) {
                return runtimeDirectory;
            }

            if (!hookDirectory.empty()) {
                return hookDirectory;
            }
        }
    }

    return GetFallbackTaskbarWidgetsRootPath();
}

std::wstring GetTaskbarWidgetsLogPath(PCWSTR leaf) {
    std::wstring path = GetTaskbarWidgetsRootPath();
    if (path.empty()) {
        return {};
    }

    CreateDirectory(path.c_str(), nullptr);
    path += L"\\Logs";
    CreateDirectory(path.c_str(), nullptr);
    path += L"\\";
    path += leaf;
    return path;
}

void Wh_Log(PCWSTR format, ...) {
    std::wstring path = GetTaskbarWidgetsLogPath(L"hook.log");
    if (path.empty()) {
        return;
    }

    WCHAR message[1024]{};
    va_list args;
    va_start(args, format);
    _vsnwprintf_s(message, ARRAYSIZE(message), _TRUNCATE, format, args);
    va_end(args);

    SYSTEMTIME time{};
    GetLocalTime(&time);
    WCHAR line[1400]{};
    _snwprintf_s(line, ARRAYSIZE(line), _TRUNCATE,
                 L"%04u-%02u-%02uT%02u:%02u:%02u.%03u [hook] %s\r\n",
                 time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute,
                 time.wSecond, time.wMilliseconds, message);

    FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"a, ccs=UTF-8") == 0 && file) {
        fputws(line, file);
        fclose(file);
    }
}

std::wstring GetTaskbarWidgetsPath(PCWSTR leaf = nullptr) {
    std::wstring path = GetTaskbarWidgetsRootPath();
    if (path.empty()) {
        return {};
    }

    CreateDirectory(path.c_str(), nullptr);
    if (leaf && *leaf) {
        path += L"\\";
        path += leaf;
    }

    return path;
}

std::string WideToUtf8(const std::wstring& value) {
    if (value.empty()) {
        return {};
    }

    int length = WideCharToMultiByte(CP_UTF8, 0, value.c_str(),
                                     static_cast<int>(value.size()), nullptr, 0,
                                     nullptr, nullptr);
    if (length <= 0) {
        return {};
    }

    std::string result(static_cast<size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.c_str(),
                        static_cast<int>(value.size()), result.data(), length,
                        nullptr, nullptr);
    return result;
}

std::wstring Utf8ToWide(const std::string& value) {
    if (value.empty()) {
        return {};
    }
    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                     static_cast<int>(value.size()), nullptr, 0);
    if (length <= 0) {
        return {};
    }
    std::wstring result(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                        static_cast<int>(value.size()), result.data(), length);
    return result;
}

std::string JsonEscapeUtf8(const std::wstring& value) {
    std::string utf8 = WideToUtf8(value);
    std::string escaped;
    escaped.reserve(utf8.size());
    for (char ch : utf8) {
        switch (ch) {
            case '\\':
                escaped += "\\\\";
                break;
            case '"':
                escaped += "\\\"";
                break;
            case '\r':
                escaped += "\\r";
                break;
            case '\n':
                escaped += "\\n";
                break;
            case '\t':
                escaped += "\\t";
                break;
            default:
                escaped += ch;
                break;
        }
    }

    return escaped;
}

void WriteTaskbarWidgetsCommand(const std::wstring& command,
                               const std::wstring& accountId = L"",
                               const std::wstring& widgetId = L"",
                               std::optional<int> positionPct = std::nullopt,
                               std::optional<int> offsetPx = std::nullopt,
                               const std::wstring& itemId = L"") {
    std::wstring directory = GetTaskbarWidgetsPath(L"Commands");
    if (directory.empty()) {
        return;
    }

    CreateDirectory(directory.c_str(), nullptr);

    SYSTEMTIME time{};
    GetSystemTime(&time);
    WCHAR fileName[128]{};
    swprintf_s(fileName, L"\\%04u%02u%02u%02u%02u%02u%03u_%u_%u.json",
               time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute,
               time.wSecond, time.wMilliseconds, GetCurrentProcessId(),
               ++g_commandSequence);

    std::wstring path = directory + fileName;
    std::wstring temporaryPath = path + L".tmp";
    long long createdAt = static_cast<long long>(std::time(nullptr));
    std::string json = "{\"schemaVersion\":1,\"commandId\":\"" +
                       WideToUtf8(std::to_wstring(createdAt)) + "-" +
                       WideToUtf8(std::to_wstring(GetCurrentProcessId())) +
                       "\",\"action\":\"" + JsonEscapeUtf8(command) +
                       "\",\"createdAtUnix\":" + std::to_string(createdAt);
    if (!accountId.empty()) {
        json += ",\"accountId\":\"" + JsonEscapeUtf8(accountId) + "\"";
    }
    if (!widgetId.empty()) {
        json += ",\"widgetId\":\"" + JsonEscapeUtf8(widgetId) + "\"";
    }
    if (positionPct.has_value()) {
        json += ",\"positionPct\":" + std::to_string(*positionPct);
    }
    if (offsetPx.has_value()) {
        json += ",\"offsetPx\":" + std::to_string(*offsetPx);
    }
    if (!itemId.empty()) {
        json += ",\"arguments\":{\"itemId\":\"" +
                JsonEscapeUtf8(itemId) + "\"}";
    }
    json += "}\n";

    HANDLE file = CreateFile(temporaryPath.c_str(), GENERIC_WRITE, 0,
                             nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL,
                             nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        Wh_Log(L"Failed to create command file: %u", GetLastError());
        return;
    }

    DWORD written = 0;
    WriteFile(file, json.data(), static_cast<DWORD>(json.size()), &written,
              nullptr);
    FlushFileBuffers(file);
    CloseHandle(file);
    if (!MoveFileEx(temporaryPath.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH)) {
        Wh_Log(L"Failed to publish command file: %u", GetLastError());
        DeleteFile(temporaryPath.c_str());
    }
}

void WriteTaskbarAppGroupAddCommand(const std::wstring& instanceId,
                                    const std::wstring& appId,
                                    const std::wstring& label) {
    if (instanceId.empty() || appId.empty() || label.empty()) {
        return;
    }

    std::wstring directory = GetTaskbarWidgetsPath(L"Commands");
    if (directory.empty()) {
        return;
    }
    CreateDirectory(directory.c_str(), nullptr);

    SYSTEMTIME time{};
    GetSystemTime(&time);
    WCHAR fileName[128]{};
    swprintf_s(fileName, L"\\%04u%02u%02u%02u%02u%02u%03u_%u_%u.json",
               time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute,
               time.wSecond, time.wMilliseconds, GetCurrentProcessId(),
               ++g_commandSequence);

    const std::wstring path = directory + fileName;
    const std::wstring temporaryPath = path + L".tmp";
    const long long createdAt = static_cast<long long>(std::time(nullptr));
    const std::string json =
        "{\"schemaVersion\":1,\"commandId\":\"" +
        WideToUtf8(std::to_wstring(createdAt)) + "-" +
        WideToUtf8(std::to_wstring(GetCurrentProcessId())) +
        "\",\"action\":\"addTaskbarAppGroupItem\",\"createdAtUnix\":" +
        std::to_string(createdAt) +
        ",\"widgetId\":\"" + JsonEscapeUtf8(instanceId) +
        "\",\"arguments\":{\"appId\":\"" + JsonEscapeUtf8(appId) +
        "\",\"label\":\"" + JsonEscapeUtf8(label) + "\"}}\n";

    HANDLE file = CreateFile(temporaryPath.c_str(), GENERIC_WRITE, 0, nullptr,
                             CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        Wh_Log(L"Failed to create App Group command: %u", GetLastError());
        return;
    }

    DWORD written = 0;
    const bool complete =
        WriteFile(file, json.data(), static_cast<DWORD>(json.size()), &written,
                  nullptr) &&
        written == json.size();
    FlushFileBuffers(file);
    CloseHandle(file);
    if (!complete ||
        !MoveFileEx(temporaryPath.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH)) {
        DeleteFile(temporaryPath.c_str());
    }
}

void WriteTaskbarFolderGroupCommand(
    const std::wstring& sourceAppId,
    const std::wstring& sourceLabel,
    const std::wstring& destinationAppId,
    const std::wstring& destinationLabel) {
    if (sourceAppId.empty() || sourceLabel.empty() ||
        destinationAppId.empty() || destinationLabel.empty()) {
        return;
    }
    std::wstring directory = GetTaskbarWidgetsPath(L"Commands");
    if (directory.empty()) {
        return;
    }
    CreateDirectory(directory.c_str(), nullptr);
    SYSTEMTIME time{};
    GetSystemTime(&time);
    WCHAR fileName[128]{};
    swprintf_s(fileName, L"\\%04u%02u%02u%02u%02u%02u%03u_%u_%u.json",
               time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute,
               time.wSecond, time.wMilliseconds, GetCurrentProcessId(),
               ++g_commandSequence);
    const std::wstring path = directory + fileName;
    const std::wstring temporaryPath = path + L".tmp";
    const long long createdAt = static_cast<long long>(std::time(nullptr));
    const std::string json =
        "{\"schemaVersion\":1,\"commandId\":\"" +
        WideToUtf8(std::to_wstring(createdAt)) + "-" +
        WideToUtf8(std::to_wstring(GetCurrentProcessId())) +
        "\",\"action\":\"taskbarFolderGroup\",\"createdAtUnix\":" +
        std::to_string(createdAt) +
        ",\"arguments\":{\"source\":{\"appId\":\"" +
        JsonEscapeUtf8(sourceAppId) + "\",\"label\":\"" +
        JsonEscapeUtf8(sourceLabel) +
        "\"},\"destination\":{\"appId\":\"" +
        JsonEscapeUtf8(destinationAppId) + "\",\"label\":\"" +
        JsonEscapeUtf8(destinationLabel) + "\"}}}\n";
    HANDLE file = CreateFile(temporaryPath.c_str(), GENERIC_WRITE, 0, nullptr,
                             CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        Wh_Log(L"Failed to create Taskbar Folder command: %u", GetLastError());
        return;
    }
    DWORD written = 0;
    const bool complete =
        WriteFile(file, json.data(), static_cast<DWORD>(json.size()), &written,
                  nullptr) && written == json.size();
    FlushFileBuffers(file);
    CloseHandle(file);
    if (!complete ||
        !MoveFileEx(temporaryPath.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH)) {
        DeleteFile(temporaryPath.c_str());
    }
}

void WriteTaskbarFolderMemberCommand(
    const std::wstring& action,
    const std::wstring& folderId,
    const std::wstring& appKey) {
    if (folderId.empty() || appKey.empty() ||
        (action != L"taskbarFolderLaunch" &&
         action != L"taskbarFolderRemove")) {
        return;
    }
    std::wstring directory = GetTaskbarWidgetsPath(L"Commands");
    if (directory.empty()) {
        return;
    }
    CreateDirectory(directory.c_str(), nullptr);
    SYSTEMTIME time{};
    GetSystemTime(&time);
    WCHAR fileName[128]{};
    swprintf_s(fileName, L"\\%04u%02u%02u%02u%02u%02u%03u_%u_%u.json",
               time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute,
               time.wSecond, time.wMilliseconds, GetCurrentProcessId(),
               ++g_commandSequence);
    const std::wstring path = directory + fileName;
    const std::wstring temporaryPath = path + L".tmp";
    const long long createdAt = static_cast<long long>(std::time(nullptr));
    const std::string json =
        "{\"schemaVersion\":1,\"commandId\":\"" +
        WideToUtf8(std::to_wstring(createdAt)) + "-" +
        WideToUtf8(std::to_wstring(GetCurrentProcessId())) +
        "\",\"action\":\"" + JsonEscapeUtf8(action) +
        "\",\"createdAtUnix\":" + std::to_string(createdAt) +
        ",\"arguments\":{\"folderId\":\"" + JsonEscapeUtf8(folderId) +
        "\",\"appKey\":\"" + JsonEscapeUtf8(appKey) + "\"}}\n";
    HANDLE file = CreateFile(temporaryPath.c_str(), GENERIC_WRITE, 0, nullptr,
                             CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    const bool complete =
        WriteFile(file, json.data(), static_cast<DWORD>(json.size()), &written,
                  nullptr) && written == json.size();
    FlushFileBuffers(file);
    CloseHandle(file);
    if (!complete ||
        !MoveFileEx(temporaryPath.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH)) {
        DeleteFile(temporaryPath.c_str());
    }
}

void WriteCommunityWidgetCommand(const std::wstring& widgetId,
                                 const std::wstring& instanceId,
                                 const std::wstring& action) {
    if (widgetId.empty() || instanceId.empty() || action.empty()) return;
    std::wstring directory = GetTaskbarWidgetsPath(L"Commands");
    if (directory.empty()) return;
    CreateDirectory(directory.c_str(), nullptr);

    SYSTEMTIME time{};
    GetSystemTime(&time);
    WCHAR fileName[128]{};
    swprintf_s(fileName, L"\\%04u%02u%02u%02u%02u%02u%03u_%u_%u.json",
               time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute,
               time.wSecond, time.wMilliseconds, GetCurrentProcessId(),
               ++g_commandSequence);
    const std::wstring path = directory + fileName;
    const std::wstring temporaryPath = path + L".tmp";
    const long long createdAt = static_cast<long long>(std::time(nullptr));
    const std::string json =
        "{\"schemaVersion\":1,\"commandId\":\"" +
        WideToUtf8(std::to_wstring(createdAt)) + "-" +
        WideToUtf8(std::to_wstring(GetCurrentProcessId())) +
        "\",\"action\":\"communityInvoke\",\"createdAtUnix\":" +
        std::to_string(createdAt) +
        ",\"widgetId\":\"" + JsonEscapeUtf8(widgetId) +
        "\",\"arguments\":{\"instanceId\":\"" + JsonEscapeUtf8(instanceId) +
        "\",\"action\":\"" + JsonEscapeUtf8(action) +
        "\",\"value\":{}}}\n";

    HANDLE file = CreateFile(temporaryPath.c_str(), GENERIC_WRITE, 0, nullptr,
                             CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    const bool complete =
        WriteFile(file, json.data(), static_cast<DWORD>(json.size()), &written,
                  nullptr) &&
        written == json.size();
    FlushFileBuffers(file);
    CloseHandle(file);
    if (!complete ||
        !MoveFileEx(temporaryPath.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH)) {
        DeleteFile(temporaryPath.c_str());
    }
}

HMODULE GetCurrentModuleHandle() {
    HMODULE module = nullptr;
    GetModuleHandleEx(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                          GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                      reinterpret_cast<LPCWSTR>(&GetCurrentModuleHandle),
                      &module);
    return module;
}

struct InsertedModule {
    InstanceHandle anchorHandle{};
    wuxc::Grid parent{nullptr};
    wux::FrameworkElement trayElement{nullptr};
    wux::UIElement root{nullptr};
    wux::DispatcherTimer timer{nullptr};
    uint32_t insertedColumn{};
    bool insertedGridColumn{};
};

thread_local std::vector<InsertedModule> g_insertedModules;

std::wstring GetAssetsFolder() {
    std::wstring path = GetTaskbarWidgetsInstallPath();
    if (path.empty()) {
        return {};
    }

    path += L"\\Assets\\";
    return path;
}

std::wstring ToFileUri(std::wstring path) {
    std::replace(path.begin(), path.end(), L'\\', L'/');
    return L"file:///" + path;
}

bool FileExists(const std::wstring& path) {
    DWORD attributes = GetFileAttributes(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

unsigned long long GetFileWriteVersion(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesEx(path.c_str(), GetFileExInfoStandard, &data)) {
        return 0;
    }

    ULARGE_INTEGER value{};
    value.LowPart = data.ftLastWriteTime.dwLowDateTime;
    value.HighPart = data.ftLastWriteTime.dwHighDateTime;
    return value.QuadPart;
}

wux::UIElement MakeIcon(PCWSTR assetName, PCWSTR fallbackGlyph) {
    std::wstring assetPath = GetAssetsFolder();
    assetPath += assetName;

    if (FileExists(assetPath)) {
        wuxc::Image image;
        image.Width(16);
        image.Height(16);
        image.Stretch(wuxm::Stretch::Uniform);
        image.HorizontalAlignment(wux::HorizontalAlignment::Center);
        image.VerticalAlignment(wux::VerticalAlignment::Center);

        wuxmi::SvgImageSource source;
        source.UriSource(wf::Uri(ToFileUri(assetPath)));
        image.Source(source);
        return image;
    }

    wuxc::FontIcon icon;
    icon.Glyph(fallbackGlyph);
    icon.FontFamily(wuxm::FontFamily(L"Segoe MDL2 Assets"));
    icon.FontSize(14);
    icon.Width(16);
    icon.Height(16);
    icon.HorizontalAlignment(wux::HorizontalAlignment::Center);
    icon.VerticalAlignment(wux::VerticalAlignment::Center);
    icon.Foreground(wuxm::SolidColorBrush(winrt::Windows::UI::Color{
        0xFF, 0xF8, 0xFA, 0xFC}));
    return icon;
}

wuxc::TextBlock MakeText(PCWSTR text, double fontSize, BYTE alpha = 0xFF) {
    wuxc::TextBlock block;
    block.Text(text);
    block.FontSize(fontSize);
    block.HorizontalAlignment(wux::HorizontalAlignment::Center);
    block.TextAlignment(wux::TextAlignment::Center);
    block.LineHeight(fontSize + 1);
    block.Foreground(wuxm::SolidColorBrush(winrt::Windows::UI::Color{
        alpha, 0xF8, 0xFA, 0xFC}));
    return block;
}

void SetElementName(wux::FrameworkElement const& element, PCWSTR name) {
    element.Name(name);
}

wuxc::TextBlock MakeNamedText(PCWSTR name,
                              PCWSTR text,
                              double fontSize,
                              BYTE alpha = 0xFF) {
    auto block = MakeText(text, fontSize, alpha);
    SetElementName(block, name);
    return block;
}

wuxm::SolidColorBrush MakeBrush(BYTE a, BYTE r, BYTE g, BYTE b) {
    return wuxm::SolidColorBrush(winrt::Windows::UI::Color{a, r, g, b});
}

std::vector<std::wstring> GetCodexIdeProjectTitles();
struct WidgetInstanceRuntime;
struct DynamicWidgetDefinition;
const DynamicWidgetDefinition* FindDynamicWidget(const std::wstring& id);
bool HasNativeExpandedWidget(const std::wstring& id);
bool UsesManualNativeActivation(const std::wstring& id);
bool ShowDynamicWidgetContextMenu(const std::wstring& widgetId,
                                  const std::wstring& instanceId);
bool ShowDynamicWidgetPopup(const wux::UIElement& anchor,
                            const std::wstring& widgetId,
                            const std::wstring& instanceId);
void HideDynamicWidgetPopup();
std::wstring ReadActiveWidgetDesign();
wux::UIElement MakePngImage(PCWSTR assetName, double width, double height);
long long CurrentUnixTime();
long long CurrentUnixMillis();
bool ExtractJsonInt64(const std::string& json, const char* key, long long& value);
bool ExtractJsonBool(const std::string& json, const char* key, bool& value);
void SetExpandedMode(wux::UIElement const& root, bool expanded);
void ShowCodexHoverPopup();
void HideCodexHoverPopup();
double WidgetDesignWidth(const std::wstring& designId);
wux::UIElement MakeXMeterVerticalBar(
    double primaryPercent, double secondaryPercent, double width,
    const winrt::Windows::UI::Color& primary,
    const winrt::Windows::UI::Color& secondary,
    const winrt::Windows::UI::Color& outlineColor);
wux::UIElement MakeXMeterPie(
    double percent, double secondaryPercent, double diameter,
    const winrt::Windows::UI::Color& fillColor,
    const winrt::Windows::UI::Color& secondaryColor,
    const winrt::Windows::UI::Color& outlineColor);
bool ParseHexColor(const std::wstring& value, winrt::Windows::UI::Color& color);
void ShowAccountMenu(wux::FrameworkElement const& root);
void ShowWeatherMenu(wux::FrameworkElement const& root);
HWND FindCurrentProcessTaskbarWindow();
void UpdateTaskbarWidgetsRoot(wux::UIElement const& root);
void UpdateDynamicWidgetPanel(wux::UIElement const& root,
                              const WidgetInstanceRuntime& instance);
void ShowWidgetLibraryWindow();
void RefreshInsertedTaskbarWidgetsRoots();
void ApplyTaskbarWidgetsAnchorMargin(wux::FrameworkElement const& root,
                                   wuxc::Grid const& parent,
                                   wux::FrameworkElement const& trayElement);
void RefreshParkingLotPanel(wux::UIElement const& root);
void SetParkingLotDropHighlight(wux::UIElement const& root, bool highlighted);
void RefreshAppGroupPanel(wux::UIElement const& root);
bool ShowAppGroupFlyout(const wux::UIElement& anchor,
                        const std::wstring& instanceId);
void HideAppGroupFlyout();
bool ShowAppGroupHoverStrip(const wux::UIElement& anchor,
                            const std::wstring& instanceId);
void ScheduleShowAppGroupHoverStrip(const wux::UIElement& anchor,
                                    const std::wstring& instanceId);
void HideAppGroupHoverStrip();
void ScheduleHideAppGroupHoverStrip();
void ShiftNativeTaskbarButtonsForFolderExpansion(
    const wux::UIElement& anchor, double extraWidth, bool openLeft);
void RestoreShiftedNativeTaskbarButtons();
void EnsureTaskbarFolderAnchorPositionTimer();
void PollTaskbarAppGroupingGesture();
void ResetTaskbarFolderMouseGesture(bool restoreFolderAnchor = true);
void ResetTaskbarFolderRuntimeStateOnCurrentThread();
void DestroyTaskbarFolderDragPreview();
void ApplyGroupedTaskbarButtonVisibility(
    wux::UIElement const& root);
bool InvokeGroupedTaskbarApp(const std::wstring& appId);
wuxm::ImageSource FindGroupedTaskbarIconSource(const std::wstring& appId);
void SetNamedVisibility(wux::UIElement const& root, PCWSTR name,
                         wux::Visibility visibility);
void SetNamedIconGlyph(wux::UIElement const& root, PCWSTR name, PCWSTR glyph);
wux::FrameworkElement FindNamedFrameworkElement(
    wux::DependencyObject const& root, PCWSTR name);
winrt::fire_and_forget HandleParkingLotDrop(
    wux::UIElement root, wux::DragEventArgs args);
winrt::fire_and_forget HandleParkingLotDragStarting(
    wux::UIElement root, wux::DragStartingEventArgs args);
void CycleParkingLotSelection(wux::UIElement const& root);
void ShowParkingLotContextMenu(wux::UIElement const& root);

struct CodexAccountInfo {
    std::wstring id;
    std::wstring label;
    std::wstring email;
    std::wstring rateLimitText;
    bool autoStartRateLimitWindow{};
    bool active{};
};

struct AccountMenuHitItem {
    RECT rect{};
    std::wstring command;
    std::wstring accountId;
};

struct WidgetLibraryHitItem {
    RECT rect{};
    std::wstring command;
    std::wstring designId;
};

struct WidgetInstanceRuntime {
    std::wstring id;
    std::wstring instanceId;
    std::wstring designId;
    bool enabled = true;
    long long moveX = 0;
    long long positionPct = -1;
    long long order = 0;
    std::wstring weatherCity = L"Istanbul";
    bool weatherFahrenheit = false;
    std::wstring weatherClock = L"24h";
};

struct WidgetDragState {
    bool pressed{};
    bool dragging{};
    bool suppressTap{};
    double startPointerX{};
    double startLeft{};
    double grabOffsetX{};
    std::optional<taskbar_widgets::HorizontalSpan> activeGap;
};

struct WidgetDragOverride {
    double left{};
    int anchorPercent{};
    int offsetPx{};
    bool awaitingConfig{};
    std::chrono::steady_clock::time_point expiresAt{};
};

thread_local std::unordered_map<uintptr_t, WidgetDragOverride> g_widgetDragOverrides;

struct CachedTaskbarObstacles {
    std::vector<taskbar_widgets::HorizontalSpan> spans;
    std::chrono::steady_clock::time_point capturedAt{};
};

thread_local std::unordered_map<uintptr_t, CachedTaskbarObstacles>
    g_taskbarObstacleCache;

struct CachedTaskbarUiaButtons {
    std::vector<RECT> rectangles;
    struct AppButton {
        RECT rectangle{};
        std::wstring appId;
        std::wstring label;
    };
    std::vector<AppButton> appButtons;
    std::vector<RECT> appGroupRectangles;
    std::chrono::steady_clock::time_point capturedAt{};
};

std::mutex g_taskbarUiaCacheMutex;
std::unordered_map<HWND, CachedTaskbarUiaButtons> g_taskbarUiaButtonCache;

void RefreshTaskbarUiaButtonCache();
void CancelNativeTaskbarDrag(HWND taskbar, const POINT& point);

void RefreshTaskbarObstacleCacheForDrag(
    wux::UIElement const& draggedWidget,
    wuxc::Canvas const& host);
std::vector<taskbar_widgets::HorizontalSpan> BuildLiveDragObstacles(
    wux::UIElement const& draggedWidget,
    wuxc::Canvas const& host);

uintptr_t WidgetElementKey(wux::UIElement const& element) noexcept {
    return reinterpret_cast<uintptr_t>(winrt::get_abi(element));
}

HWND g_accountMenuWindow = nullptr;
HWND g_codexHoverWindow = nullptr;
std::vector<std::wstring> g_codexHoverTitles;
std::vector<CodexAccountInfo> g_accountMenuAccounts;
std::vector<AccountMenuHitItem> g_accountMenuHitItems;
int g_accountMenuHoveredIndex = -1;
HWND g_widgetLibraryWindow = nullptr;
std::vector<WidgetLibraryHitItem> g_widgetLibraryHitItems;
int g_widgetLibraryHoveredIndex = -1;
HWND g_weatherMenuWindow = nullptr;
int g_weatherMenuHoveredIndex = -1;
WidgetInstanceRuntime g_weatherMenuWidget;

wuxc::FontIcon MakeNamedStateIcon(PCWSTR name) {
    wuxc::FontIcon icon;
    icon.Name(name);
    icon.Glyph(L"\xE73E");
    icon.FontFamily(wuxm::FontFamily(L"Segoe MDL2 Assets"));
    icon.FontSize(8);
    icon.Width(8);
    icon.Height(10);
    icon.Margin(wux::ThicknessHelper::FromLengths(2, 0, 1, 0));
    icon.VerticalAlignment(wux::VerticalAlignment::Center);
    icon.Foreground(MakeBrush(0xCC, 0x94, 0xA3, 0xB8));
    return icon;
}

wux::UIElement MakeSmallMetric(PCWSTR glyph,
                               PCWSTR valueName,
                               PCWSTR valueText) {
    wuxc::StackPanel metric;
    metric.Orientation(wuxc::Orientation::Horizontal);
    metric.VerticalAlignment(wux::VerticalAlignment::Center);
    metric.Margin(wux::ThicknessHelper::FromLengths(0, 0, 5, 0));

    wuxc::FontIcon icon;
    icon.Glyph(glyph);
    icon.FontFamily(wuxm::FontFamily(L"Segoe MDL2 Assets"));
    icon.FontSize(9);
    icon.Width(9);
    icon.Height(10);
    icon.VerticalAlignment(wux::VerticalAlignment::Center);
    icon.Foreground(MakeBrush(0xAA, 0xF8, 0xFA, 0xFC));

    auto value = MakeNamedText(valueName, valueText, 9, 0xD8);
    value.Margin(wux::ThicknessHelper::FromLengths(2, 0, 0, 0));
    value.VerticalAlignment(wux::VerticalAlignment::Center);

    metric.Children().Append(icon.as<wux::UIElement>());
    metric.Children().Append(value.as<wux::UIElement>());
    return metric;
}

wux::FrameworkElement MakeExpandedProjectRow(PCWSTR rowName,
                                             PCWSTR titleName,
                                             PCWSTR iconName,
                                             PCWSTR stateName) {
    wuxc::StackPanel row;
    row.Name(rowName);
    row.Orientation(wuxc::Orientation::Horizontal);
    row.HorizontalAlignment(wux::HorizontalAlignment::Center);
    row.VerticalAlignment(wux::VerticalAlignment::Center);
    row.Height(14);

    auto title = MakeNamedText(titleName, L"", 9, 0xF0);
    title.Width(166);
    title.HorizontalAlignment(wux::HorizontalAlignment::Left);
    title.TextAlignment(wux::TextAlignment::Left);
    title.TextTrimming(wux::TextTrimming::CharacterEllipsis);
    title.VerticalAlignment(wux::VerticalAlignment::Center);

    auto icon = MakeNamedStateIcon(iconName);

    auto stateText = MakeNamedText(stateName, L"", 8, 0xCC);
    stateText.Width(32);
    stateText.HorizontalAlignment(wux::HorizontalAlignment::Left);
    stateText.TextAlignment(wux::TextAlignment::Left);
    stateText.VerticalAlignment(wux::VerticalAlignment::Center);
    stateText.Foreground(MakeBrush(0xCC, 0x94, 0xA3, 0xB8));

    row.Children().Append(title.as<wux::UIElement>());
    row.Children().Append(icon.as<wux::UIElement>());
    row.Children().Append(stateText.as<wux::UIElement>());
    return row;
}

wux::FrameworkElement MakeWeatherPanel() {
    wuxc::Border weather;
    weather.Name(L"TaskbarWidgetsWeatherPanel");
    weather.Height(36);
    weather.Width(228);
    weather.Visibility(wux::Visibility::Collapsed);
    weather.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(8));
    weather.BorderThickness(wux::ThicknessHelper::FromUniformLength(1));

    wuxc::Grid layout;
    layout.Width(210);
    layout.Height(32);
    layout.Margin(wux::ThicknessHelper::FromLengths(10, 1, 6, 1));

    wuxc::ColumnDefinition textColumn;
    textColumn.Width(wux::GridLengthHelper::FromPixels(106));
    wuxc::ColumnDefinition tempColumn;
    tempColumn.Width(wux::GridLengthHelper::FromPixels(58));
    wuxc::ColumnDefinition iconColumn;
    iconColumn.Width(wux::GridLengthHelper::FromPixels(46));
    layout.ColumnDefinitions().Append(textColumn);
    layout.ColumnDefinitions().Append(tempColumn);
    layout.ColumnDefinitions().Append(iconColumn);

    wuxc::Grid textBlock;
    textBlock.VerticalAlignment(wux::VerticalAlignment::Center);
    wuxc::RowDefinition cityRow;
    cityRow.Height(wux::GridLengthHelper::FromPixels(17));
    wuxc::RowDefinition timeRow;
    timeRow.Height(wux::GridLengthHelper::FromPixels(13));
    textBlock.RowDefinitions().Append(cityRow);
    textBlock.RowDefinitions().Append(timeRow);

    auto city = MakeNamedText(L"TaskbarWidgetsWeatherCity", L"", 11, 0xFF);
    city.MaxWidth(104);
    city.VerticalAlignment(wux::VerticalAlignment::Center);
    city.HorizontalAlignment(wux::HorizontalAlignment::Left);
    city.TextAlignment(wux::TextAlignment::Left);
    city.TextTrimming(wux::TextTrimming::CharacterEllipsis);
    city.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());

    auto condition =
        MakeNamedText(L"TaskbarWidgetsWeatherCondition", L"", 9, 0xB8);
    condition.MaxWidth(104);
    condition.HorizontalAlignment(wux::HorizontalAlignment::Left);
    condition.TextAlignment(wux::TextAlignment::Left);
    condition.TextTrimming(wux::TextTrimming::CharacterEllipsis);

    wuxc::Grid::SetRow(city, 0);
    wuxc::Grid::SetRow(condition, 1);
    textBlock.Children().Append(city.as<wux::UIElement>());
    textBlock.Children().Append(condition.as<wux::UIElement>());
    wuxc::Grid::SetColumn(textBlock, 0);

    auto temp = MakeNamedText(L"TaskbarWidgetsWeatherTemp", L"--\x00B0", 21, 0xFF);
    temp.VerticalAlignment(wux::VerticalAlignment::Center);
    wuxc::Viewbox fittedTemperature;
    fittedTemperature.MaxWidth(58);
    fittedTemperature.MaxHeight(32);
    fittedTemperature.StretchDirection(wuxc::StretchDirection::DownOnly);
    fittedTemperature.HorizontalAlignment(wux::HorizontalAlignment::Right);
    fittedTemperature.Child(temp);
    wuxc::Grid::SetColumn(fittedTemperature, 1);

    auto icon = MakePngImage(L"weather\\cloud.png", 46, 32);
    SetElementName(icon.as<wux::FrameworkElement>(), L"TaskbarWidgetsWeatherIcon");
    wuxc::Grid::SetColumn(icon.as<wux::FrameworkElement>(), 2);

    layout.Children().Append(textBlock.as<wux::UIElement>());
    layout.Children().Append(fittedTemperature);
    layout.Children().Append(icon);
    wuxc::Grid surface;
    wuxc::Border hover;
    hover.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(7));
    hover.IsHitTestVisible(false);
    hover.Opacity(0.0);
    surface.Children().Append(hover);
    surface.Children().Append(layout);
    weather.Child(surface);
    auto applyTheme = [city, temp, condition, hover](const wuxc::Border& panel) {
        const bool light = panel.ActualTheme() == wux::ElementTheme::Light;
        HIGHCONTRASTW contrast{sizeof(HIGHCONTRASTW)};
        const bool highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
                                  (contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
        const auto surfaceColor = GetSysColor(COLOR_WINDOW);
        const auto textColor = GetSysColor(COLOR_WINDOWTEXT);
        const BYTE base = light ? 0xF3 : 0x2B;
        const BYTE foreground = light ? 0x1A : 0xF7;
        const BYTE subdued = light ? 0x51 : 0xC9;
        const auto text = highContrast
            ? MakeBrush(0xFF, GetRValue(textColor), GetGValue(textColor), GetBValue(textColor))
            : MakeBrush(0xFF, foreground, foreground, foreground);
        city.Foreground(text);
        temp.Foreground(text);
        condition.Foreground(highContrast ? text : MakeBrush(0xFF, subdued, subdued, subdued));
        panel.BorderBrush(highContrast ? text : light ? MakeBrush(0x28, 0x00, 0x00, 0x00)
                                                        : MakeBrush(0x35, 0xFF, 0xFF, 0xFF));
        hover.Background(light ? MakeBrush(0x14, 0x00, 0x00, 0x00) : MakeBrush(0x1C, 0xFF, 0xFF, 0xFF));
        if (highContrast) {
            panel.Background(MakeBrush(0xFF, GetRValue(surfaceColor), GetGValue(surfaceColor), GetBValue(surfaceColor)));
            return;
        }
        panel.Background(MakeBrush(0xFF, base, base, base));
        try {
            const winrt::Windows::UI::ViewManagement::UISettings settings;
            if (settings.AdvancedEffectsEnabled()) {
                wuxm::AcrylicBrush acrylic;
                acrylic.BackgroundSource(wuxm::AcrylicBackgroundSource::Backdrop);
                acrylic.TintColor({0xFF, base, base, base});
                acrylic.FallbackColor({0xFF, base, base, base});
                acrylic.TintOpacity(light ? 0.78 : 0.73);
                panel.Background(acrylic);
            }
            if (settings.AnimationsEnabled()) {
                wux::ScalarTransition fade;
                fade.Duration(std::chrono::milliseconds(140));
                hover.OpacityTransition(fade);
            } else {
                hover.OpacityTransition(nullptr);
            }
        } catch (...) {
            // The solid theme color also works on surfaces that cannot render acrylic.
        }
    };
    applyTheme(weather);
    weather.ActualThemeChanged([applyTheme](auto const& sender, auto const&) {
        applyTheme(sender.template as<wuxc::Border>());
    });
    weather.PointerEntered([hover](auto const&, auto const&) { hover.Opacity(1.0); });
    weather.PointerExited([hover](auto const&, auto const&) { hover.Opacity(0.0); });
    weather.PointerCanceled([hover](auto const&, auto const&) { hover.Opacity(0.0); });
    return weather;
}

wux::FrameworkElement MakeDiscordMuteIcon(PCWSTR name, double size) {
    wuxc::Canvas icon;
    icon.Name(name);
    icon.Width(size);
    icon.Height(size);
    icon.HorizontalAlignment(wux::HorizontalAlignment::Right);
    icon.VerticalAlignment(wux::VerticalAlignment::Bottom);
    icon.Visibility(wux::Visibility::Collapsed);

    // Discord's mute mark is a microphone silhouette crossed by a diagonal
    // stroke. Keep the geometry, but use neutral tones and no badge/background.
    auto microphoneBrush = MakeBrush(0xFF, 0x94, 0x9B, 0xA4);
    auto slashBrush = MakeBrush(0xFF, 0xF2, 0xF3, 0xF5);
    const double bodyStroke = std::max(1.0, size * 0.12);
    const double slashStroke = std::max(1.2, size * 0.15);

    wuxs::Rectangle body;
    body.Width(size * 0.28);
    body.Height(size * 0.50);
    body.RadiusX(size * 0.14);
    body.RadiusY(size * 0.14);
    body.Fill(microphoneBrush);
    wuxc::Canvas::SetLeft(body, size * 0.36);
    wuxc::Canvas::SetTop(body, size * 0.06);

    wuxm::PathGeometry cradleGeometry;
    wuxm::PathFigure cradleFigure;
    cradleFigure.StartPoint(wf::Point{
        static_cast<float>(size * 0.18), static_cast<float>(size * 0.43)});

    wuxm::BezierSegment cradleLeft;
    cradleLeft.Point1(wf::Point{
        static_cast<float>(size * 0.18), static_cast<float>(size * 0.67)});
    cradleLeft.Point2(wf::Point{
        static_cast<float>(size * 0.31), static_cast<float>(size * 0.77)});
    cradleLeft.Point3(wf::Point{
        static_cast<float>(size * 0.50), static_cast<float>(size * 0.77)});
    cradleFigure.Segments().Append(cradleLeft);

    wuxm::BezierSegment cradleRight;
    cradleRight.Point1(wf::Point{
        static_cast<float>(size * 0.69), static_cast<float>(size * 0.77)});
    cradleRight.Point2(wf::Point{
        static_cast<float>(size * 0.82), static_cast<float>(size * 0.67)});
    cradleRight.Point3(wf::Point{
        static_cast<float>(size * 0.82), static_cast<float>(size * 0.43)});
    cradleFigure.Segments().Append(cradleRight);
    cradleGeometry.Figures().Append(cradleFigure);

    wuxs::Path cradle;
    cradle.Data(cradleGeometry);
    cradle.Stroke(microphoneBrush);
    cradle.StrokeThickness(bodyStroke);
    cradle.StrokeStartLineCap(wuxm::PenLineCap::Round);
    cradle.StrokeEndLineCap(wuxm::PenLineCap::Round);

    wuxs::Line stem;
    stem.X1(size * 0.50);
    stem.Y1(size * 0.75);
    stem.X2(size * 0.50);
    stem.Y2(size * 0.91);
    stem.Stroke(microphoneBrush);
    stem.StrokeThickness(bodyStroke);
    stem.StrokeStartLineCap(wuxm::PenLineCap::Round);
    stem.StrokeEndLineCap(wuxm::PenLineCap::Round);

    wuxs::Line base;
    base.X1(size * 0.31);
    base.Y1(size * 0.91);
    base.X2(size * 0.69);
    base.Y2(size * 0.91);
    base.Stroke(microphoneBrush);
    base.StrokeThickness(bodyStroke);
    base.StrokeStartLineCap(wuxm::PenLineCap::Round);
    base.StrokeEndLineCap(wuxm::PenLineCap::Round);

    wuxs::Line slash;
    slash.X1(size * 0.12);
    slash.Y1(size * 0.88);
    slash.X2(size * 0.88);
    slash.Y2(size * 0.12);
    slash.Stroke(slashBrush);
    slash.StrokeThickness(slashStroke);
    slash.StrokeStartLineCap(wuxm::PenLineCap::Round);
    slash.StrokeEndLineCap(wuxm::PenLineCap::Round);

    icon.Children().Append(body.as<wux::UIElement>());
    icon.Children().Append(cradle.as<wux::UIElement>());
    icon.Children().Append(stem.as<wux::UIElement>());
    icon.Children().Append(base.as<wux::UIElement>());
    icon.Children().Append(slash.as<wux::UIElement>());
    return icon;
}

wux::FrameworkElement MakeDiscordPanel() {
    wuxc::Border discord;
    discord.Name(L"TaskbarWidgetsDiscordPanel");
    discord.Height(40);
    discord.Width(184);
    discord.Visibility(wux::Visibility::Collapsed);
    discord.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(8));
    discord.Background(MakeBrush(0xF5, 0x11, 0x11, 0x11));
    discord.BorderBrush(MakeBrush(0xFF, 0x2D, 0x2D, 0x2D));
    discord.BorderThickness(wux::ThicknessHelper::FromUniformLength(1));
    discord.Padding(wux::ThicknessHelper::FromUniformLength(1));

    wuxc::Grid themes;
    themes.HorizontalAlignment(wux::HorizontalAlignment::Center);
    themes.VerticalAlignment(wux::VerticalAlignment::Center);

    wuxc::StackPanel row;
    row.Name(L"TaskbarWidgetsDiscordAvatarsTheme");
    row.Orientation(wuxc::Orientation::Horizontal);
    row.VerticalAlignment(wux::VerticalAlignment::Center);
    row.HorizontalAlignment(wux::HorizontalAlignment::Center);

    for (int i = 0; i < 5; ++i) {
        std::wstring frameName = L"TaskbarWidgetsDiscordAvatarFrame" + std::to_wstring(i);
        std::wstring avatarName = L"TaskbarWidgetsDiscordAvatarEllipse" + std::to_wstring(i);
        std::wstring mutedName = L"TaskbarWidgetsDiscordAvatarMuted" + std::to_wstring(i);

        wuxc::Grid slot;
        slot.Width(34);
        slot.Height(36);
        slot.Margin(wux::ThicknessHelper::FromLengths(1, 0, 1, 0));
        slot.Visibility(wux::Visibility::Collapsed);
        slot.Name(L"TaskbarWidgetsDiscordAvatarSlot" + std::to_wstring(i));

        wuxc::Border frame;
        frame.Name(frameName);
        frame.Width(32);
        frame.Height(32);
        frame.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(16));
        frame.BorderThickness(wux::ThicknessHelper::FromUniformLength(2));
        frame.BorderBrush(MakeBrush(0x00, 0x00, 0x00, 0x00));
        frame.Background(MakeBrush(0x00, 0x00, 0x00, 0x00));
        frame.Padding(wux::ThicknessHelper::FromUniformLength(1));
        frame.HorizontalAlignment(wux::HorizontalAlignment::Center);
        frame.VerticalAlignment(wux::VerticalAlignment::Center);

        wuxs::Ellipse avatar;
        avatar.Name(avatarName);
        avatar.Width(24);
        avatar.Height(24);
        avatar.HorizontalAlignment(wux::HorizontalAlignment::Center);
        avatar.VerticalAlignment(wux::VerticalAlignment::Center);
        avatar.Opacity(1.0);
        avatar.Fill(MakeBrush(0xFF, 0x1F, 0x24, 0x2D));
        frame.Child(avatar);

        auto muted = MakeDiscordMuteIcon(mutedName.c_str(), 12);
        // Centre the icon on the avatar's bottom-right edge: approximately
        // half of the mark remains over the avatar and half extends outside.
        muted.Margin(wux::ThicknessHelper::FromLengths(0, 0, -1, 0));
        wuxc::Canvas::SetZIndex(muted, 2);

        slot.Children().Append(frame.as<wux::UIElement>());
        slot.Children().Append(muted.as<wux::UIElement>());
        row.Children().Append(slot.as<wux::UIElement>());
    }

    wuxc::Grid channelTheme;
    channelTheme.Name(L"TaskbarWidgetsDiscordChannelTheme");
    channelTheme.Width(118);
    channelTheme.Height(38);
    channelTheme.Visibility(wux::Visibility::Collapsed);

    wuxc::ColumnDefinition iconColumn;
    iconColumn.Width(wux::GridLengthHelper::FromPixels(24));
    wuxc::ColumnDefinition contentColumn;
    contentColumn.Width(wux::GridLengthHelper::FromPixels(94));
    channelTheme.ColumnDefinitions().Append(iconColumn);
    channelTheme.ColumnDefinitions().Append(contentColumn);

    wuxc::FontIcon voiceIcon;
    voiceIcon.Name(L"TaskbarWidgetsDiscordVoiceIcon");
    voiceIcon.Glyph(L"\xE767");
    voiceIcon.FontFamily(wuxm::FontFamily(L"Segoe MDL2 Assets"));
    voiceIcon.FontSize(14);
    voiceIcon.Foreground(MakeBrush(0xFF, 0x57, 0xD1, 0x8C));
    voiceIcon.HorizontalAlignment(wux::HorizontalAlignment::Center);
    voiceIcon.VerticalAlignment(wux::VerticalAlignment::Center);
    wuxc::Grid::SetColumn(voiceIcon, 0);

    wuxc::Grid channelContent;
    channelContent.Width(94);
    channelContent.Height(38);
    channelContent.HorizontalAlignment(wux::HorizontalAlignment::Left);
    wuxc::RowDefinition channelTitleRow;
    channelTitleRow.Height(wux::GridLengthHelper::FromPixels(17));
    wuxc::RowDefinition channelUsersRow;
    channelUsersRow.Height(wux::GridLengthHelper::FromPixels(21));
    channelContent.RowDefinitions().Append(channelTitleRow);
    channelContent.RowDefinitions().Append(channelUsersRow);
    wuxc::Grid::SetColumn(channelContent, 1);

    wuxc::StackPanel channelTitleLine;
    channelTitleLine.Orientation(wuxc::Orientation::Horizontal);
    channelTitleLine.HorizontalAlignment(wux::HorizontalAlignment::Left);
    channelTitleLine.VerticalAlignment(wux::VerticalAlignment::Center);
    channelTitleLine.Spacing(3);
    wuxc::Grid::SetRow(channelTitleLine, 0);

    wuxc::FontIcon channelMark;
    channelMark.Name(L"TaskbarWidgetsDiscordChannelMark");
    channelMark.Glyph(L"\xE945");
    channelMark.FontFamily(wuxm::FontFamily(L"Segoe MDL2 Assets"));
    channelMark.FontSize(9);
    channelMark.Width(10);
    channelMark.Foreground(MakeBrush(0xFF, 0xFB, 0x92, 0x3C));
    channelMark.HorizontalAlignment(wux::HorizontalAlignment::Left);
    channelMark.VerticalAlignment(wux::VerticalAlignment::Center);

    auto channelTitle = MakeNamedText(
        L"TaskbarWidgetsDiscordChannelName", L"Voice", 10, 0xFF);
    channelTitle.Width(80);
    channelTitle.HorizontalAlignment(wux::HorizontalAlignment::Left);
    channelTitle.TextAlignment(wux::TextAlignment::Left);
    channelTitle.TextTrimming(wux::TextTrimming::CharacterEllipsis);
    channelTitle.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
    channelTitle.Foreground(MakeBrush(0xFF, 0xF1, 0xF5, 0xF9));
    channelTitleLine.Children().Append(channelMark.as<wux::UIElement>());
    channelTitleLine.Children().Append(channelTitle.as<wux::UIElement>());

    wuxc::StackPanel channelUsers;
    channelUsers.Orientation(wuxc::Orientation::Horizontal);
    channelUsers.HorizontalAlignment(wux::HorizontalAlignment::Left);
    channelUsers.VerticalAlignment(wux::VerticalAlignment::Center);
    wuxc::Grid::SetRow(channelUsers, 1);

    for (int i = 0; i < 5; ++i) {
        std::wstring frameName = L"TaskbarWidgetsDiscordChannelAvatarFrame" + std::to_wstring(i);
        std::wstring avatarName = L"TaskbarWidgetsDiscordChannelAvatarEllipse" + std::to_wstring(i);
        std::wstring mutedName = L"TaskbarWidgetsDiscordChannelAvatarMuted" + std::to_wstring(i);

        wuxc::Grid slot;
        slot.Name(L"TaskbarWidgetsDiscordChannelAvatarSlot" + std::to_wstring(i));
        slot.Width(22);
        slot.Height(21);
        slot.Margin(wux::ThicknessHelper::FromLengths(i == 0 ? 0 : -6, 0, 0, 0));
        slot.Visibility(wux::Visibility::Collapsed);
        wuxc::Canvas::SetZIndex(slot, i + 1);

        wuxc::Border frame;
        frame.Name(frameName);
        frame.Width(22);
        frame.Height(22);
        frame.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(11));
        frame.BorderThickness(wux::ThicknessHelper::FromUniformLength(1.5));
        frame.BorderBrush(MakeBrush(0x00, 0x00, 0x00, 0x00));
        frame.Background(MakeBrush(0x00, 0x00, 0x00, 0x00));
        frame.Padding(wux::ThicknessHelper::FromUniformLength(1));
        frame.HorizontalAlignment(wux::HorizontalAlignment::Center);
        frame.VerticalAlignment(wux::VerticalAlignment::Center);

        wuxs::Ellipse avatar;
        avatar.Name(avatarName);
        avatar.Width(16);
        avatar.Height(16);
        avatar.HorizontalAlignment(wux::HorizontalAlignment::Center);
        avatar.VerticalAlignment(wux::VerticalAlignment::Center);
        avatar.Fill(MakeBrush(0xFF, 0x1F, 0x24, 0x2D));
        frame.Child(avatar);

        auto muted = MakeDiscordMuteIcon(mutedName.c_str(), 9);
        muted.Margin(wux::ThicknessHelper::FromLengths(0, 0, -1, -2));
        wuxc::Canvas::SetZIndex(muted, 2);

        slot.Children().Append(frame.as<wux::UIElement>());
        slot.Children().Append(muted.as<wux::UIElement>());
        channelUsers.Children().Append(slot.as<wux::UIElement>());
    }

    channelContent.Children().Append(channelTitleLine.as<wux::UIElement>());
    channelContent.Children().Append(channelUsers.as<wux::UIElement>());
    channelTheme.Children().Append(voiceIcon.as<wux::UIElement>());
    channelTheme.Children().Append(channelContent.as<wux::UIElement>());

    themes.Children().Append(row.as<wux::UIElement>());
    themes.Children().Append(channelTheme.as<wux::UIElement>());
    discord.Child(themes);
    return discord;
}

wux::FrameworkElement MakeMediaPanel() {
    wuxc::Border panel;
    panel.Name(L"TaskbarWidgetsMediaPanel");
    panel.Width(282);
    panel.Height(44);
    panel.Visibility(wux::Visibility::Collapsed);
    panel.Background(MakeBrush(0x00, 0x00, 0x00, 0x00));
    panel.BorderThickness(wux::ThicknessHelper::FromUniformLength(0));
    panel.Padding(wux::ThicknessHelper::FromUniformLength(0));

    wuxc::Canvas layout;
    layout.Name(L"TaskbarWidgetsMediaLayout");
    layout.Width(282);
    layout.Height(44);

    wuxc::Border mediaCard;
    mediaCard.Name(L"TaskbarWidgetsMediaCard");
    mediaCard.Width(214);
    mediaCard.Height(40);
    mediaCard.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(6));
    mediaCard.Background(MakeBrush(0x00, 0x00, 0x00, 0x00));
    mediaCard.BorderBrush(MakeBrush(0x00, 0xFF, 0xFF, 0xFF));
    mediaCard.BorderThickness(wux::ThicknessHelper::FromLengths(0, 1, 0, 0));
    wuxc::Canvas::SetLeft(mediaCard, 0.0);
    wuxc::Canvas::SetTop(mediaCard, 2.0);

    wuxc::Border visualizerCard;
    visualizerCard.Name(L"TaskbarWidgetsMediaVisualizerCard");
    visualizerCard.Width(64);
    visualizerCard.Height(40);
    visualizerCard.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(6));
    visualizerCard.Background(MakeBrush(0x00, 0x00, 0x00, 0x00));
    visualizerCard.BorderBrush(MakeBrush(0x00, 0xFF, 0xFF, 0xFF));
    visualizerCard.BorderThickness(
        wux::ThicknessHelper::FromLengths(0, 1, 0, 0));
    wuxc::Canvas::SetLeft(visualizerCard, 218.0);
    wuxc::Canvas::SetTop(visualizerCard, 2.0);

    wuxc::Canvas content;
    content.Name(L"TaskbarWidgetsMediaContent");
    content.Width(206);
    content.Height(36);
    content.HorizontalAlignment(wux::HorizontalAlignment::Left);
    content.VerticalAlignment(wux::VerticalAlignment::Center);
    content.Margin(wux::ThicknessHelper::FromLengths(4, 2, 4, 2));

    wuxc::Border controlTint;
    controlTint.Name(L"TaskbarWidgetsMediaControlTint");
    controlTint.Width(166);
    controlTint.Height(36);
    controlTint.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(5));
    controlTint.Background(MakeBrush(0x00, 0x00, 0x00, 0x00));
    controlTint.IsHitTestVisible(false);

    wuxc::Border cover;
    cover.Name(L"TaskbarWidgetsMediaCover");
    cover.Width(32);
    cover.Height(32);
    cover.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(5));
    cover.HorizontalAlignment(wux::HorizontalAlignment::Left);
    cover.VerticalAlignment(wux::VerticalAlignment::Center);
    cover.Background(MakeBrush(0xFF, 0x17, 0x1B, 0x24));
    std::wstring coverPath = GetAssetsFolder() + L"widgets\\media_cover.png";
    if (FileExists(coverPath)) {
        wuxmi::BitmapImage source;
        source.UriSource(wf::Uri(ToFileUri(coverPath)));
        wuxm::ImageBrush brush;
        brush.ImageSource(source);
        brush.Stretch(wuxm::Stretch::UniformToFill);
        cover.Background(brush);
    }
    wuxc::Grid coverContent;
    wuxc::Border pauseVeil;
    pauseVeil.Name(L"TaskbarWidgetsMediaPauseOverlay");
    pauseVeil.Width(32);
    pauseVeil.Height(32);
    pauseVeil.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(5));
    pauseVeil.Background(MakeBrush(0x00, 0x00, 0x00, 0x00));
    pauseVeil.Visibility(wux::Visibility::Collapsed);
    wuxc::FontIcon pauseOverlayIcon;
    pauseOverlayIcon.Glyph(L"\xE769");
    pauseOverlayIcon.FontFamily(wuxm::FontFamily(L"Segoe Fluent Icons"));
    pauseOverlayIcon.FontSize(20);
    pauseOverlayIcon.Foreground(MakeBrush(0xFF, 0xFF, 0xFF, 0xFF));
    pauseVeil.Child(pauseOverlayIcon);
    coverContent.Children().Append(pauseVeil.as<wux::UIElement>());
    cover.Child(coverContent);

    wuxc::Grid textGrid;
    textGrid.Name(L"TaskbarWidgetsMediaText");
    textGrid.Width(78);
    textGrid.Height(32);
    textGrid.Margin(wux::ThicknessHelper::FromLengths(0, 1, 0, 0));
    textGrid.VerticalAlignment(wux::VerticalAlignment::Center);
    wuxc::RowDefinition titleRow;
    titleRow.Height(wux::GridLengthHelper::FromPixels(16));
    wuxc::RowDefinition artistRow;
    artistRow.Height(wux::GridLengthHelper::FromPixels(14));
    textGrid.RowDefinitions().Append(titleRow);
    textGrid.RowDefinitions().Append(artistRow);

    wuxc::Grid titleViewport;
    titleViewport.Width(78);
    titleViewport.Height(16);
    wuxm::RectangleGeometry titleClip;
    titleClip.Rect(wf::Rect{0, 0, 78, 16});
    titleViewport.Clip(titleClip);
    wuxc::Grid::SetRow(titleViewport, 0);

    wuxc::StackPanel titleMarquee;
    titleMarquee.Name(L"TaskbarWidgetsMediaTitleMarquee");
    titleMarquee.Orientation(wuxc::Orientation::Horizontal);
    titleMarquee.HorizontalAlignment(wux::HorizontalAlignment::Left);
    titleMarquee.VerticalAlignment(wux::VerticalAlignment::Center);
    wuxm::TranslateTransform titleTransform;
    titleMarquee.RenderTransform(titleTransform);

    auto title = MakeNamedText(L"TaskbarWidgetsMediaTitle", L"No media", 11, 0xFF);
    title.HorizontalAlignment(wux::HorizontalAlignment::Left);
    title.TextAlignment(wux::TextAlignment::Left);
    title.Foreground(MakeBrush(0xFF, 0x00, 0x00, 0x00));
    title.FontWeight(winrt::Windows::UI::Text::FontWeights::Normal());
    title.Width(78);

    auto titleClone = MakeNamedText(L"TaskbarWidgetsMediaTitleClone", L"", 11, 0xFF);
    titleClone.HorizontalAlignment(wux::HorizontalAlignment::Left);
    titleClone.TextAlignment(wux::TextAlignment::Left);
    titleClone.Foreground(MakeBrush(0xFF, 0x00, 0x00, 0x00));
    titleClone.FontWeight(winrt::Windows::UI::Text::FontWeights::Normal());
    titleClone.Width(0);

    titleMarquee.Children().Append(title.as<wux::UIElement>());
    titleMarquee.Children().Append(titleClone.as<wux::UIElement>());
    titleViewport.Children().Append(titleMarquee.as<wux::UIElement>());

    auto artist = MakeNamedText(L"TaskbarWidgetsMediaArtist", L"Open a player", 9, 0xF0);
    artist.HorizontalAlignment(wux::HorizontalAlignment::Left);
    artist.TextAlignment(wux::TextAlignment::Left);
    artist.TextTrimming(wux::TextTrimming::CharacterEllipsis);
    artist.Foreground(MakeBrush(0xF0, 0x00, 0x00, 0x00));
    artist.Width(78);
    wuxc::Grid::SetRow(artist, 1);

    textGrid.Children().Append(titleViewport.as<wux::UIElement>());
    textGrid.Children().Append(artist.as<wux::UIElement>());

    wuxc::Grid wave;
    wave.Name(L"TaskbarWidgetsMediaWave");
    wave.Width(56);
    wave.Height(32);
    wave.HorizontalAlignment(wux::HorizontalAlignment::Center);
    wave.VerticalAlignment(wux::VerticalAlignment::Center);

    wuxc::StackPanel waveBars;
    waveBars.Name(L"TaskbarWidgetsMediaWaveBars");
    waveBars.Width(56);
    waveBars.Height(32);
    waveBars.Orientation(wuxc::Orientation::Horizontal);
    waveBars.HorizontalAlignment(wux::HorizontalAlignment::Center);
    waveBars.VerticalAlignment(wux::VerticalAlignment::Bottom);
    for (int index = 0; index < 20; ++index) {
        wuxc::Border bar;
        bar.Name((L"TaskbarWidgetsMediaWaveBar" + std::to_wstring(index + 1)).c_str());
        bar.Width(5.4);
        bar.Height(0);
        bar.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(1));
        bar.Background(MakeBrush(0xFF, 0x00, 0x78, 0xD4));
        bar.Margin(wux::ThicknessHelper::FromLengths(index == 0 ? 0 : 2, 0, 0, 0));
        bar.VerticalAlignment(wux::VerticalAlignment::Bottom);
        waveBars.Children().Append(bar.as<wux::UIElement>());
    }

    wuxc::Border waveBaseline;
    waveBaseline.Name(L"TaskbarWidgetsMediaWaveBaseline");
    waveBaseline.Width(54);
    waveBaseline.Height(1);
    waveBaseline.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(0.5));
    waveBaseline.HorizontalAlignment(wux::HorizontalAlignment::Center);
    waveBaseline.VerticalAlignment(wux::VerticalAlignment::Bottom);
    waveBaseline.Background(MakeBrush(0xFF, 0x00, 0x78, 0xD4));
    waveBaseline.Visibility(wux::Visibility::Collapsed);
    wave.Children().Append(waveBars.as<wux::UIElement>());
    wave.Children().Append(waveBaseline.as<wux::UIElement>());

    auto makeTransportIcon = [](PCWSTR name, PCWSTR glyph, double size) {
        wuxc::FontIcon icon;
        icon.Name(name);
        icon.Glyph(glyph);
        icon.FontFamily(wuxm::FontFamily(L"Segoe UI Symbol"));
        icon.FontSize(size);
        icon.HorizontalAlignment(wux::HorizontalAlignment::Center);
        icon.VerticalAlignment(wux::VerticalAlignment::Center);
        icon.Foreground(MakeBrush(0xFF, 0x20, 0x20, 0x20));
        return icon;
    };

    wuxc::Border previousButton;
    previousButton.Name(L"TaskbarWidgetsMediaPreviousButton");
    previousButton.Width(28);
    previousButton.Height(32);
    previousButton.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(6));
    previousButton.Background(MakeBrush(0x01, 0x00, 0x00, 0x00));
    previousButton.HorizontalAlignment(wux::HorizontalAlignment::Center);
    previousButton.VerticalAlignment(wux::VerticalAlignment::Center);
    previousButton.Child(makeTransportIcon(
        L"TaskbarWidgetsMediaPreviousIcon", L"\x23EE", 16));
    previousButton.Tapped([](auto const&, wuxi::TappedRoutedEventArgs const& args) {
        WriteTaskbarWidgetsCommand(L"mediaPrevious");
        args.Handled(true);
    });

    wuxc::Border playButton;
    playButton.Name(L"TaskbarWidgetsMediaPlayButton");
    playButton.Width(28);
    playButton.Height(32);
    playButton.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(6));
    playButton.HorizontalAlignment(wux::HorizontalAlignment::Center);
    playButton.VerticalAlignment(wux::VerticalAlignment::Center);
    playButton.Background(MakeBrush(0x01, 0x00, 0x00, 0x00));
    playButton.Child(makeTransportIcon(
        L"TaskbarWidgetsMediaPlayIcon", L"\x25B6", 14));
    playButton.Tapped([](auto const&, wuxi::TappedRoutedEventArgs const& args) {
        WriteTaskbarWidgetsCommand(L"mediaToggle");
        args.Handled(true);
    });

    wuxc::Border nextButton;
    nextButton.Name(L"TaskbarWidgetsMediaNextButton");
    nextButton.Width(28);
    nextButton.Height(32);
    nextButton.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(6));
    nextButton.Background(MakeBrush(0x01, 0x00, 0x00, 0x00));
    nextButton.HorizontalAlignment(wux::HorizontalAlignment::Center);
    nextButton.VerticalAlignment(wux::VerticalAlignment::Center);
    nextButton.Child(makeTransportIcon(
        L"TaskbarWidgetsMediaNextIcon", L"\x23ED", 16));
    nextButton.Tapped([](auto const&, wuxi::TappedRoutedEventArgs const& args) {
        WriteTaskbarWidgetsCommand(L"mediaNext");
        args.Handled(true);
    });

    content.Children().Append(controlTint.as<wux::UIElement>());
    content.Children().Append(cover.as<wux::UIElement>());
    content.Children().Append(textGrid.as<wux::UIElement>());
    content.Children().Append(previousButton.as<wux::UIElement>());
    content.Children().Append(playButton.as<wux::UIElement>());
    content.Children().Append(nextButton.as<wux::UIElement>());
    mediaCard.Child(content);
    visualizerCard.Child(wave);

    auto installFluentHover = [](wuxc::Border const& card) {
        card.PointerEntered([](winrt::Windows::Foundation::IInspectable const& sender,
                               wuxi::PointerRoutedEventArgs const&) {
            if (auto border = sender.try_as<wuxc::Border>()) {
                // FluentFlyout dark-taskbar hover: roughly 7.5% of its
                // translucent white brush, with a faint top highlight.
                border.Background(MakeBrush(0x0F, 0xFF, 0xFF, 0xFF));
                border.BorderBrush(MakeBrush(0x17, 0xFF, 0xFF, 0xFF));
            }
        });
        card.PointerExited([](winrt::Windows::Foundation::IInspectable const& sender,
                              wuxi::PointerRoutedEventArgs const&) {
            if (auto border = sender.try_as<wuxc::Border>()) {
                border.Background(MakeBrush(0x00, 0x00, 0x00, 0x00));
                border.BorderBrush(MakeBrush(0x00, 0xFF, 0xFF, 0xFF));
            }
        });
    };
    installFluentHover(mediaCard);
    installFluentHover(visualizerCard);

    layout.Children().Append(mediaCard.as<wux::UIElement>());
    layout.Children().Append(visualizerCard.as<wux::UIElement>());

    panel.Child(layout);
    return panel;
}

wux::FrameworkElement MakeSteamDownloadPanel() {
    wuxc::Border panel;
    panel.Name(L"TaskbarWidgetsSteamPanel");
    panel.Width(220);
    panel.Height(44);
    panel.Visibility(wux::Visibility::Collapsed);
    panel.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(9));
    panel.Background(MakeBrush(0xFF, 0x0B, 0x12, 0x20));
    panel.Padding(wux::ThicknessHelper::FromUniformLength(0));

    wuxc::Grid layout;
    layout.Width(220);
    layout.Height(44);

    wuxc::Border backdrop;
    backdrop.Name(L"TaskbarWidgetsSteamBackdrop");
    backdrop.Width(220);
    backdrop.Height(44);
    backdrop.Opacity(0.42);
    backdrop.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(9));
    backdrop.Background(MakeBrush(0xFF, 0x0B, 0x12, 0x20));

    wuxc::Border shade;
    shade.Width(220);
    shade.Height(44);
    shade.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(9));
    shade.Background(MakeMediaGradientBrush(
        winrt::Windows::UI::Color{0xEC, 0x08, 0x13, 0x23},
        winrt::Windows::UI::Color{0xD8, 0x1B, 0x28, 0x38}));

    wuxc::Grid content;
    content.Width(197);
    content.Height(32);
    content.HorizontalAlignment(wux::HorizontalAlignment::Left);
    content.VerticalAlignment(wux::VerticalAlignment::Center);
    content.Margin(wux::ThicknessHelper::FromLengths(12, 0, 11, 0));

    wuxc::ColumnDefinition coverColumn;
    coverColumn.Width(wux::GridLengthHelper::FromPixels(49));
    wuxc::ColumnDefinition textColumn;
    textColumn.Width(wux::GridLengthHelper::FromPixels(104));
    wuxc::ColumnDefinition metricColumn;
    metricColumn.Width(wux::GridLengthHelper::FromPixels(44));
    content.ColumnDefinitions().Append(coverColumn);
    content.ColumnDefinitions().Append(textColumn);
    content.ColumnDefinitions().Append(metricColumn);

    wuxc::Border cover;
    cover.Name(L"TaskbarWidgetsSteamCover");
    cover.Width(49);
    cover.Height(30);
    cover.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(4));
    cover.HorizontalAlignment(wux::HorizontalAlignment::Left);
    cover.VerticalAlignment(wux::VerticalAlignment::Center);
    cover.Background(MakeMediaGradientBrush(
        winrt::Windows::UI::Color{0xFF, 0x1B, 0x28, 0x38},
        winrt::Windows::UI::Color{0xFF, 0x2A, 0x47, 0x5E}));
    wuxc::Grid::SetColumn(cover, 0);

    wuxc::Grid textGrid;
    textGrid.Width(93);
    textGrid.Height(30);
    textGrid.Margin(wux::ThicknessHelper::FromLengths(12, 0, 0, 0));
    textGrid.VerticalAlignment(wux::VerticalAlignment::Center);
    wuxc::RowDefinition titleRow;
    titleRow.Height(wux::GridLengthHelper::FromPixels(16));
    wuxc::RowDefinition detailRow;
    detailRow.Height(wux::GridLengthHelper::FromPixels(14));
    textGrid.RowDefinitions().Append(titleRow);
    textGrid.RowDefinitions().Append(detailRow);
    wuxc::Grid::SetColumn(textGrid, 1);

    wuxc::Grid titleViewport;
    titleViewport.Width(93);
    titleViewport.Height(16);
    wuxm::RectangleGeometry titleClip;
    titleClip.Rect(wf::Rect{0, 0, 93, 16});
    titleViewport.Clip(titleClip);
    wuxc::Grid::SetRow(titleViewport, 0);

    wuxc::StackPanel titleMarquee;
    titleMarquee.Name(L"TaskbarWidgetsSteamTitleMarquee");
    titleMarquee.Orientation(wuxc::Orientation::Horizontal);
    titleMarquee.HorizontalAlignment(wux::HorizontalAlignment::Left);
    titleMarquee.VerticalAlignment(wux::VerticalAlignment::Center);
    wuxm::TranslateTransform titleTransform;
    titleMarquee.RenderTransform(titleTransform);

    auto title = MakeNamedText(L"TaskbarWidgetsSteamTitle", L"Steam", 11, 0xFF);
    title.HorizontalAlignment(wux::HorizontalAlignment::Left);
    title.TextAlignment(wux::TextAlignment::Left);
    title.Foreground(MakeBrush(0xFF, 0xF8, 0xFA, 0xFC));
    title.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
    title.Width(93);

    auto titleClone = MakeNamedText(L"TaskbarWidgetsSteamTitleClone", L"", 11, 0xFF);
    titleClone.HorizontalAlignment(wux::HorizontalAlignment::Left);
    titleClone.TextAlignment(wux::TextAlignment::Left);
    titleClone.Foreground(MakeBrush(0xFF, 0xF8, 0xFA, 0xFC));
    titleClone.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
    titleClone.Width(0);

    titleMarquee.Children().Append(title.as<wux::UIElement>());
    titleMarquee.Children().Append(titleClone.as<wux::UIElement>());
    titleViewport.Children().Append(titleMarquee.as<wux::UIElement>());

    auto detail = MakeNamedText(L"TaskbarWidgetsSteamDetail", L"Indirme yok", 9, 0xF0);
    detail.HorizontalAlignment(wux::HorizontalAlignment::Left);
    detail.TextAlignment(wux::TextAlignment::Left);
    detail.TextTrimming(wux::TextTrimming::CharacterEllipsis);
    detail.Foreground(MakeBrush(0xF0, 0xCB, 0xD5, 0xE1));
    detail.Width(93);
    wuxc::Grid::SetRow(detail, 1);

    textGrid.Children().Append(titleViewport.as<wux::UIElement>());
    textGrid.Children().Append(detail.as<wux::UIElement>());

    wuxc::Grid metricGrid;
    metricGrid.Width(44);
    metricGrid.Height(30);
    metricGrid.VerticalAlignment(wux::VerticalAlignment::Center);
    metricGrid.HorizontalAlignment(wux::HorizontalAlignment::Right);
    wuxc::RowDefinition metricTextRow;
    metricTextRow.Height(wux::GridLengthHelper::FromPixels(17));
    wuxc::RowDefinition metricBarRow;
    metricBarRow.Height(wux::GridLengthHelper::FromPixels(13));
    metricGrid.RowDefinitions().Append(metricTextRow);
    metricGrid.RowDefinitions().Append(metricBarRow);
    wuxc::Grid::SetColumn(metricGrid, 2);

    auto metric = MakeNamedText(L"TaskbarWidgetsSteamMetric", L"--", 11, 0xFF);
    metric.HorizontalAlignment(wux::HorizontalAlignment::Right);
    metric.TextAlignment(wux::TextAlignment::Right);
    metric.Foreground(MakeBrush(0xFF, 0xF8, 0xFA, 0xFC));
    metric.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
    metric.Width(44);
    wuxc::Grid::SetRow(metric, 0);

    wuxc::Grid progressTrack;
    progressTrack.Name(L"TaskbarWidgetsSteamProgressTrack");
    progressTrack.Width(38);
    progressTrack.Height(3);
    progressTrack.Margin(wux::ThicknessHelper::FromLengths(0, 5, 0, 0));
    progressTrack.HorizontalAlignment(wux::HorizontalAlignment::Right);
    progressTrack.VerticalAlignment(wux::VerticalAlignment::Top);
    progressTrack.Background(MakeBrush(0x48, 0xCB, 0xD5, 0xE1));
    wuxc::Grid::SetRow(progressTrack, 1);

    wuxc::Border progressFill;
    progressFill.Name(L"TaskbarWidgetsSteamProgressFill");
    progressFill.Width(0);
    progressFill.Height(3);
    progressFill.HorizontalAlignment(wux::HorizontalAlignment::Left);
    progressFill.Background(MakeBrush(0xFF, 0x66, 0xC0, 0xF4));
    progressTrack.Children().Append(progressFill.as<wux::UIElement>());

    metricGrid.Children().Append(metric.as<wux::UIElement>());
    metricGrid.Children().Append(progressTrack.as<wux::UIElement>());

    content.Children().Append(cover.as<wux::UIElement>());
    content.Children().Append(textGrid.as<wux::UIElement>());
    content.Children().Append(metricGrid.as<wux::UIElement>());
    layout.Children().Append(backdrop.as<wux::UIElement>());
    layout.Children().Append(shade.as<wux::UIElement>());
    layout.Children().Append(content.as<wux::UIElement>());

    panel.Child(layout);
    return panel;
}

wux::FrameworkElement MakeSystemMetricPanel() {
    wuxc::Border panel;
    panel.Name(L"TaskbarWidgetsSystemPanel");
    panel.Width(32);
    panel.Height(24);
    panel.Visibility(wux::Visibility::Collapsed);
    panel.Background(MakeBrush(0x01, 0x00, 0x00, 0x00));

    // XMeters renders directly on the taskbar: no card, title, backdrop or
    // rounded container. The contents are rebuilt only when the sampled value
    // changes, keeping Explorer's 33 ms refresh path lightweight.
    wuxc::StackPanel meter;
    meter.Name(L"TaskbarWidgetsSystemMeter");
    meter.Width(32);
    meter.Height(24);
    meter.Orientation(wuxc::Orientation::Horizontal);
    meter.Spacing(3);
    meter.HorizontalAlignment(wux::HorizontalAlignment::Center);
    meter.VerticalAlignment(wux::VerticalAlignment::Center);
    panel.Child(meter);
    return panel;
}

wux::FrameworkElement MakeParkingLotPanel() {
    wuxc::Border panel;
    panel.Name(L"TaskbarWidgetsParkingLotPanel");
    panel.Width(56);
    panel.Height(32);
    panel.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(6));
    panel.Background(MakeBrush(0xE8, 0x17, 0x1A, 0x1F));
    panel.Visibility(wux::Visibility::Collapsed);
    panel.AllowDrop(true);

    wuxc::Grid content;
    content.Width(56);
    content.Height(32);

    wuxs::Rectangle outline;
    outline.Name(L"TaskbarWidgetsParkingLotOutline");
    outline.Width(52);
    outline.Height(28);
    outline.RadiusX(5);
    outline.RadiusY(5);
    outline.Stroke(MakeBrush(0xD8, 0x5F, 0x70, 0x82));
    outline.StrokeThickness(1);
    wuxm::DoubleCollection dashPattern;
    dashPattern.Append(3);
    dashPattern.Append(2);
    outline.StrokeDashArray(dashPattern);
    outline.HorizontalAlignment(wux::HorizontalAlignment::Center);
    outline.VerticalAlignment(wux::VerticalAlignment::Center);
    outline.IsHitTestVisible(false);

    auto emptyText = MakeNamedText(
        L"TaskbarWidgetsParkingLotEmptyText", L"DRAG\nHERE", 7.5, 0xDD);
    emptyText.LineHeight(8);
    emptyText.Foreground(MakeBrush(0xDD, 0xB7, 0xC0, 0xCA));
    emptyText.HorizontalAlignment(wux::HorizontalAlignment::Center);
    emptyText.VerticalAlignment(wux::VerticalAlignment::Center);
    emptyText.IsHitTestVisible(false);

    wuxc::StackPanel itemLine;
    itemLine.Name(L"TaskbarWidgetsParkingLotItemLine");
    itemLine.Orientation(wuxc::Orientation::Horizontal);
    itemLine.HorizontalAlignment(wux::HorizontalAlignment::Center);
    itemLine.VerticalAlignment(wux::VerticalAlignment::Center);
    itemLine.Spacing(2);
    itemLine.Visibility(wux::Visibility::Collapsed);
    itemLine.CanDrag(true);

    wuxc::FontIcon itemIcon;
    itemIcon.Name(L"TaskbarWidgetsParkingLotItemIcon");
    itemIcon.Glyph(L"\xE8A5");
    itemIcon.FontFamily(wuxm::FontFamily(L"Segoe Fluent Icons"));
    itemIcon.FontSize(9);
    itemIcon.Width(10);
    itemIcon.Foreground(MakeBrush(0xEE, 0xA9, 0xB5, 0xC2));

    auto itemText = MakeNamedText(
        L"TaskbarWidgetsParkingLotItemText", L"Item", 8, 0xF5);
    itemText.Width(26);
    itemText.TextAlignment(wux::TextAlignment::Left);
    itemText.HorizontalAlignment(wux::HorizontalAlignment::Left);
    itemText.TextTrimming(wux::TextTrimming::CharacterEllipsis);
    itemText.Foreground(MakeBrush(0xF5, 0xE2, 0xE8, 0xEF));

    wuxc::Border countBadge;
    countBadge.Name(L"TaskbarWidgetsParkingLotCountBadge");
    countBadge.MinWidth(12);
    countBadge.Height(12);
    countBadge.Padding(wux::ThicknessHelper::FromLengths(2, 0, 2, 0));
    countBadge.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(6));
    countBadge.Background(MakeBrush(0xFF, 0x32, 0x3B, 0x47));
    countBadge.VerticalAlignment(wux::VerticalAlignment::Center);
    countBadge.Visibility(wux::Visibility::Collapsed);
    auto countText = MakeNamedText(
        L"TaskbarWidgetsParkingLotCountText", L"1", 7, 0xF0);
    countText.Foreground(MakeBrush(0xF0, 0xD7, 0xDF, 0xE8));
    countText.VerticalAlignment(wux::VerticalAlignment::Center);
    countBadge.Child(countText);

    itemLine.Children().Append(itemIcon.as<wux::UIElement>());
    itemLine.Children().Append(itemText.as<wux::UIElement>());
    itemLine.Children().Append(countBadge.as<wux::UIElement>());
    content.Children().Append(outline.as<wux::UIElement>());
    content.Children().Append(emptyText.as<wux::UIElement>());
    content.Children().Append(itemLine.as<wux::UIElement>());
    panel.Child(content);

    panel.DragEnter([](auto const& sender, wux::DragEventArgs const&) {
        SetParkingLotDropHighlight(sender.template as<wux::UIElement>(), true);
    });
    panel.DragLeave([](auto const& sender, wux::DragEventArgs const&) {
        SetParkingLotDropHighlight(sender.template as<wux::UIElement>(), false);
    });
    panel.DragOver([](auto const&, wux::DragEventArgs const& args) {
        try {
            auto data = args.DataView();
            const bool supported =
                data.Contains(wadt::StandardDataFormats::StorageItems()) ||
                data.Contains(wadt::StandardDataFormats::WebLink()) ||
                data.Contains(wadt::StandardDataFormats::Text());
            args.AcceptedOperation(supported ? wadt::DataPackageOperation::Copy
                                             : wadt::DataPackageOperation::None);
            args.Handled(supported);
        } catch (...) {
            args.AcceptedOperation(wadt::DataPackageOperation::None);
        }
    });
    panel.Drop([](auto const& sender, wux::DragEventArgs const& args) {
        auto element = sender.template as<wux::UIElement>();
        SetParkingLotDropHighlight(element, false);
        HandleParkingLotDrop(element, args);
    });
    itemLine.DragStarting([](auto const& sender,
                             wux::DragStartingEventArgs const& args) {
        HandleParkingLotDragStarting(
            sender.template as<wux::UIElement>(), args);
    });
    return panel;
}

wux::FrameworkElement MakeAppGroupPanel() {
    wuxc::Button button;
    button.Name(L"TaskbarWidgetsAppGroupButton");
    button.Width(44);
    button.Height(40);
    button.MinWidth(0);
    button.MinHeight(0);
    button.Padding(wux::ThicknessHelper::FromUniformLength(0));
    button.BorderThickness(wux::ThicknessHelper::FromUniformLength(0));
    button.Background(MakeBrush(0x01, 0x00, 0x00, 0x00));
    button.HorizontalAlignment(wux::HorizontalAlignment::Center);
    button.VerticalAlignment(wux::VerticalAlignment::Center);
    button.HorizontalContentAlignment(wux::HorizontalAlignment::Center);
    button.VerticalContentAlignment(wux::VerticalAlignment::Center);
    button.Visibility(wux::Visibility::Collapsed);
    button.IsTabStop(true);
    wuxa::AutomationProperties::SetAutomationId(
        button, L"TaskbarWidgetsAppGroupButton");
    wuxa::AutomationProperties::SetName(button, L"Apps group");
    wuxa::AutomationProperties::SetHelpText(
        button, L"Opens the applications in this taskbar group");

    wuxc::Canvas stack;
    stack.Width(44);
    stack.Height(38);
    stack.IsHitTestVisible(false);

    constexpr double lefts[] = {1.0, 9.0, 17.0};
    constexpr double tops[] = {11.0, 6.0, 1.0};
    constexpr winrt::Windows::UI::Color fills[] = {
        {0xF8, 0x12, 0x1A, 0x2A},
        {0xF8, 0x16, 0x25, 0x35},
        {0xF8, 0x1E, 0x2F, 0x46}};
    for (int index = 2; index >= 0; --index) {
        const std::wstring suffix = std::to_wstring(index);
        wuxc::Border frame;
        frame.Name(winrt::hstring(
            L"TaskbarWidgetsAppGroupIconFrame" + suffix));
        frame.Width(26);
        frame.Height(26);
        frame.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(7));
        frame.Background(wuxm::SolidColorBrush(fills[index]));
        frame.BorderBrush(MakeBrush(0xD8, 0x8B, 0xA3, 0xBE));
        frame.BorderThickness(wux::ThicknessHelper::FromUniformLength(1));
        frame.Visibility(wux::Visibility::Collapsed);
        wuxc::Canvas::SetLeft(frame, lefts[index]);
        wuxc::Canvas::SetTop(frame, tops[index]);
        wuxc::Canvas::SetZIndex(frame, 3 - index);

        wuxc::Grid iconContent;
        iconContent.Width(24);
        iconContent.Height(24);

        auto fallback = MakeNamedText(
            (L"TaskbarWidgetsAppGroupFallback" + suffix).c_str(),
            L"A", 11, 0xF2);
        fallback.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
        fallback.HorizontalAlignment(wux::HorizontalAlignment::Center);
        fallback.VerticalAlignment(wux::VerticalAlignment::Center);

        wuxc::Image image;
        image.Name(winrt::hstring(
            L"TaskbarWidgetsAppGroupIcon" + suffix));
        image.Width(22);
        image.Height(22);
        image.Stretch(wuxm::Stretch::Uniform);
        image.HorizontalAlignment(wux::HorizontalAlignment::Center);
        image.VerticalAlignment(wux::VerticalAlignment::Center);
        image.Visibility(wux::Visibility::Collapsed);

        iconContent.Children().Append(fallback.as<wux::UIElement>());
        iconContent.Children().Append(image.as<wux::UIElement>());
        frame.Child(iconContent);
        stack.Children().Append(frame.as<wux::UIElement>());
    }

    wuxc::Border countBadge;
    countBadge.Name(L"TaskbarWidgetsAppGroupCountBadge");
    countBadge.MinWidth(16);
    countBadge.Height(16);
    countBadge.Padding(wux::ThicknessHelper::FromLengths(3, 0, 3, 0));
    countBadge.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(8));
    countBadge.Background(MakeBrush(0xFF, 0x25, 0x75, 0xB7));
    countBadge.BorderBrush(MakeBrush(0xF0, 0xD9, 0xEE, 0xFF));
    countBadge.BorderThickness(wux::ThicknessHelper::FromUniformLength(1));
    countBadge.Visibility(wux::Visibility::Collapsed);
    wuxc::Canvas::SetLeft(countBadge, 28);
    wuxc::Canvas::SetTop(countBadge, 0);
    wuxc::Canvas::SetZIndex(countBadge, 10);

    auto countText = MakeNamedText(
        L"TaskbarWidgetsAppGroupCountText", L"0", 8, 0xFF);
    countText.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
    countText.VerticalAlignment(wux::VerticalAlignment::Center);
    countBadge.Child(countText);
    stack.Children().Append(countBadge.as<wux::UIElement>());

    button.Content(stack);
    return button;
}

wux::FrameworkElement MakeDynamicWidgetPanel() {
    wuxc::Border panel;
    panel.Name(L"TaskbarWidgetsDynamicPanel");
    panel.Width(96);
    panel.Height(24);
    panel.Visibility(wux::Visibility::Collapsed);
    panel.Background(MakeBrush(0x01, 0x00, 0x00, 0x00));
    return panel;
}

void ShowWidgetContextMenu() {
    constexpr UINT_PTR kSettingsCommand = 1001;
    constexpr UINT_PTR kQuitCommand = 1002;

    HMENU menu = CreatePopupMenu();
    if (!menu) {
        return;
    }

    AppendMenuW(menu, MF_STRING, kSettingsCommand, L"Settings");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kQuitCommand, L"Quit TaskbarWidgets");

    POINT point{};
    GetCursorPos(&point);
    HWND owner = GetForegroundWindow();
    if (!owner) {
        owner = GetDesktopWindow();
    }

    SetForegroundWindow(owner);
    UINT command = TrackPopupMenu(
        menu,
        TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
        point.x,
        point.y,
        0,
        owner,
        nullptr);
    DestroyMenu(menu);

    if (command == kSettingsCommand) {
        WriteTaskbarWidgetsCommand(L"openSettings");
    } else if (command == kQuitCommand) {
        WriteTaskbarWidgetsCommand(L"quit");
    }
}

std::wstring GetWidgetDesignFromRoot(wux::UIElement const& root) {
    auto frameworkElement = root.try_as<wux::FrameworkElement>();
    if (!frameworkElement) {
        return ReadActiveWidgetDesign();
    }

    auto tag = frameworkElement.Tag();
    if (!tag) {
        return ReadActiveWidgetDesign();
    }

    auto designId = winrt::unbox_value_or<winrt::hstring>(tag, L"");
    if (designId.empty()) {
        return ReadActiveWidgetDesign();
    }

    return std::wstring(designId.c_str());
}

std::wstring GetWidgetInstanceFromRoot(wux::UIElement const& root) {
    auto frameworkElement = root.try_as<wux::FrameworkElement>();
    if (!frameworkElement || !frameworkElement.DataContext()) {
        return GetWidgetDesignFromRoot(root);
    }
    auto instanceId = winrt::unbox_value_or<winrt::hstring>(
        frameworkElement.DataContext(), L"");
    return instanceId.empty() ? GetWidgetDesignFromRoot(root)
                              : std::wstring(instanceId.c_str());
}

wux::FrameworkElement MakeTaskbarWidgetsWidgetRoot(const WidgetInstanceRuntime& instance) {
    wuxc::Grid root;
    root.Name(L"TaskbarWidgetsWidget");
    root.Tag(winrt::box_value(winrt::hstring(instance.designId)));
    root.DataContext(winrt::box_value(winrt::hstring(instance.instanceId)));
    root.VerticalAlignment(wux::VerticalAlignment::Center);
    root.HorizontalAlignment(wux::HorizontalAlignment::Right);
    root.Height(36);
    root.Width(184);
    root.Margin(wux::ThicknessHelper::FromLengths(6, 0, 6, 0));
    // WinUI can optimize a fully transparent brush out of hit testing. A
    // practically invisible alpha keeps the entire declared widget rectangle
    // interactive instead of limiting hover to painted text and progress bars.
    root.IsHitTestVisible(true);
    root.Background(MakeBrush(0x01, 0x00, 0x00, 0x00));

    wuxc::Grid compact;
    compact.Name(L"TaskbarWidgetsCompactPanel");
    compact.Height(36);
    compact.Width(184);

    wuxc::RowDefinition titleRow;
    titleRow.Height(wux::GridLengthHelper::FromPixels(14));
    wuxc::RowDefinition lineRow;
    lineRow.Height(wux::GridLengthHelper::FromPixels(2));
    wuxc::RowDefinition metricsRow;
    metricsRow.Height(wux::GridLengthHelper::FromPixels(17));
    compact.RowDefinitions().Append(titleRow);
    compact.RowDefinitions().Append(lineRow);
    compact.RowDefinitions().Append(metricsRow);

    wuxc::StackPanel titleLine;
    titleLine.Orientation(wuxc::Orientation::Horizontal);
    titleLine.HorizontalAlignment(wux::HorizontalAlignment::Center);
    titleLine.VerticalAlignment(wux::VerticalAlignment::Center);

    auto title = MakeNamedText(L"TaskbarWidgetsTitle", L"Codex", 10, 0xF0);
    title.HorizontalAlignment(wux::HorizontalAlignment::Left);
    title.TextAlignment(wux::TextAlignment::Left);
    title.TextTrimming(wux::TextTrimming::CharacterEllipsis);
    title.Width(104);

    auto stateIcon = MakeNamedStateIcon(L"TaskbarWidgetsStateIcon");

    auto stateText = MakeNamedText(L"TaskbarWidgetsStateText", L"IDLE", 8, 0xCC);
    stateText.Width(26);
    stateText.HorizontalAlignment(wux::HorizontalAlignment::Left);
    stateText.TextAlignment(wux::TextAlignment::Left);
    stateText.VerticalAlignment(wux::VerticalAlignment::Center);
    stateText.Foreground(MakeBrush(0xCC, 0x94, 0xA3, 0xB8));

    titleLine.Children().Append(title.as<wux::UIElement>());
    titleLine.Children().Append(stateIcon.as<wux::UIElement>());
    titleLine.Children().Append(stateText.as<wux::UIElement>());

    wuxc::Grid limitBar;
    limitBar.Name(L"TaskbarWidgetsLimitBarTrack");
    limitBar.Height(2);
    limitBar.Width(126);
    limitBar.HorizontalAlignment(wux::HorizontalAlignment::Center);
    limitBar.Background(MakeBrush(0x34, 0x94, 0xA3, 0xB8));

    wuxc::Border limitBarFill;
    limitBarFill.Name(L"TaskbarWidgetsLimitBarFill");
    limitBarFill.Height(2);
    limitBarFill.Width(0);
    limitBarFill.HorizontalAlignment(wux::HorizontalAlignment::Left);
    limitBarFill.Background(MakeBrush(0xFF, 0x94, 0xA3, 0xB8));
    limitBar.Children().Append(limitBarFill.as<wux::UIElement>());

    wuxc::StackPanel metrics;
    metrics.Orientation(wuxc::Orientation::Horizontal);
    metrics.HorizontalAlignment(wux::HorizontalAlignment::Center);
    metrics.VerticalAlignment(wux::VerticalAlignment::Center);
    metrics.Children().Append(MakeSmallMetric(L"\xE950", L"TaskbarWidgetsLimit", L"--"));
    metrics.Children().Append(MakeSmallMetric(L"\xE823", L"TaskbarWidgetsReset", L"--"));
    metrics.Children().Append(MakeSmallMetric(L"\xE9D2", L"TaskbarWidgetsWeek", L"--"));
    metrics.Children().Append(MakeSmallMetric(L"\xE8D4", L"TaskbarWidgetsTokens", L"--"));

    wuxc::Grid::SetRow(titleLine, 0);
    wuxc::Grid::SetRow(limitBar, 1);
    wuxc::Grid::SetRow(metrics, 2);
    compact.Children().Append(titleLine.as<wux::UIElement>());
    compact.Children().Append(limitBar.as<wux::UIElement>());
    compact.Children().Append(metrics.as<wux::UIElement>());

    wuxc::Grid expanded;
    expanded.Name(L"TaskbarWidgetsExpandedPanel");
    expanded.Height(72);
    expanded.Width(230);
    expanded.Visibility(wux::Visibility::Collapsed);

    for (int i = 0; i < 5; ++i) {
        wuxc::RowDefinition row;
        row.Height(wux::GridLengthHelper::FromPixels(14));
        expanded.RowDefinitions().Append(row);
    }

    auto expandedRow0 = MakeExpandedProjectRow(
        L"TaskbarWidgetsExpandedRow0",
        L"TaskbarWidgetsExpandedTitle0",
        L"TaskbarWidgetsExpandedIcon0",
        L"TaskbarWidgetsExpandedState0");
    auto expandedRow1 = MakeExpandedProjectRow(
        L"TaskbarWidgetsExpandedRow1",
        L"TaskbarWidgetsExpandedTitle1",
        L"TaskbarWidgetsExpandedIcon1",
        L"TaskbarWidgetsExpandedState1");
    auto expandedRow2 = MakeExpandedProjectRow(
        L"TaskbarWidgetsExpandedRow2",
        L"TaskbarWidgetsExpandedTitle2",
        L"TaskbarWidgetsExpandedIcon2",
        L"TaskbarWidgetsExpandedState2");
    auto expandedRow3 = MakeExpandedProjectRow(
        L"TaskbarWidgetsExpandedRow3",
        L"TaskbarWidgetsExpandedTitle3",
        L"TaskbarWidgetsExpandedIcon3",
        L"TaskbarWidgetsExpandedState3");
    auto expandedRow4 = MakeExpandedProjectRow(
        L"TaskbarWidgetsExpandedRow4",
        L"TaskbarWidgetsExpandedTitle4",
        L"TaskbarWidgetsExpandedIcon4",
        L"TaskbarWidgetsExpandedState4");
    wuxc::Grid::SetRow(expandedRow0, 0);
    wuxc::Grid::SetRow(expandedRow1, 1);
    wuxc::Grid::SetRow(expandedRow2, 2);
    wuxc::Grid::SetRow(expandedRow3, 3);
    wuxc::Grid::SetRow(expandedRow4, 4);
    expanded.Children().Append(expandedRow0.as<wux::UIElement>());
    expanded.Children().Append(expandedRow1.as<wux::UIElement>());
    expanded.Children().Append(expandedRow2.as<wux::UIElement>());
    expanded.Children().Append(expandedRow3.as<wux::UIElement>());
    expanded.Children().Append(expandedRow4.as<wux::UIElement>());

    root.Children().Append(compact.as<wux::UIElement>());
    root.Children().Append(expanded.as<wux::UIElement>());
    if (instance.designId == L"weather-static") {
        root.Children().Append(MakeWeatherPanel().as<wux::UIElement>());
    }
    root.Children().Append(MakeDiscordPanel().as<wux::UIElement>());
    root.Children().Append(MakeMediaPanel().as<wux::UIElement>());
    root.Children().Append(MakeSteamDownloadPanel().as<wux::UIElement>());
    root.Children().Append(MakeSystemMetricPanel().as<wux::UIElement>());
    root.Children().Append(MakeParkingLotPanel().as<wux::UIElement>());
    auto appGroupPanel = MakeAppGroupPanel();
    if (auto appGroupButton = appGroupPanel.try_as<wuxc::Button>()) {
        appGroupButton.Click(
            [root, appGroupButton](auto const&, wux::RoutedEventArgs const&) {
                ShowAppGroupHoverStrip(
                    appGroupButton.as<wux::UIElement>(),
                    GetWidgetInstanceFromRoot(root.as<wux::UIElement>()));
            });
        appGroupButton.RightTapped(
            [](auto const&, wuxi::RightTappedRoutedEventArgs const& args) {
                WriteTaskbarWidgetsCommand(
                    L"openSettings", L"", L"app-group");
                args.Handled(true);
            });
    }
    root.Children().Append(appGroupPanel.as<wux::UIElement>());
    root.Children().Append(MakeDynamicWidgetPanel().as<wux::UIElement>());

    wuxc::Border layoutMarker;
    layoutMarker.Name(kTaskbarWidgetsLayoutMarkerName);
    layoutMarker.Visibility(wux::Visibility::Collapsed);
    root.Children().Append(layoutMarker.as<wux::UIElement>());

    auto dragState = std::make_shared<WidgetDragState>();
    root.PointerEntered([root](auto const&, auto const&) {
        auto element = root.as<wux::UIElement>();
        const auto design = GetWidgetDesignFromRoot(element);
        if (design == L"codex-status") {
            SetExpandedMode(element, true);
        } else if (design == L"app-group") {
            auto anchor = FindNamedFrameworkElement(
                element, L"TaskbarWidgetsAppGroupButton");
            if (anchor) {
                ShowAppGroupHoverStrip(
                    anchor.as<wux::UIElement>(),
                    GetWidgetInstanceFromRoot(element));
            }
        }
    });
    root.PointerExited([root](auto const&, auto const&) {
        auto element = root.as<wux::UIElement>();
        const auto design = GetWidgetDesignFromRoot(element);
        if (design == L"codex-status") {
            SetExpandedMode(element, false);
            HideCodexHoverPopup();
        } else if (design == L"app-group") {
            ScheduleHideAppGroupHoverStrip();
        }
    });
    root.PointerPressed([root, dragState](auto const&, wuxi::PointerRoutedEventArgs const& args) {
        if (GetWidgetDesignFromRoot(root.as<wux::UIElement>()) == L"app-group") {
            HideAppGroupHoverStrip();
        }
        if (GetWidgetDesignFromRoot(root.as<wux::UIElement>()) == L"parking-lot") {
            // A drag that starts on the visible parked-item row exports the
            // item. Empty space, the dashed edge, and the empty prompt retain
            // the normal widget-position drag behavior.
            auto current = args.OriginalSource().try_as<wux::DependencyObject>();
            auto rootObject = root.as<wux::DependencyObject>();
            while (current) {
                auto element = current.try_as<wux::FrameworkElement>();
                if (element &&
                    element.Name() == L"TaskbarWidgetsParkingLotItemLine") {
                    return;
                }
                if (current == rootObject) {
                    break;
                }
                current = wuxm::VisualTreeHelper::GetParent(current);
            }
        }
        auto host = root.Parent().try_as<wuxc::Canvas>();
        if (!host) {
            return;
        }
        auto point = args.GetCurrentPoint(host.as<wux::UIElement>());
        if (!point.Properties().IsLeftButtonPressed()) {
            return;
        }

        dragState->pressed = true;
        dragState->dragging = false;
        dragState->suppressTap = false;
        dragState->startPointerX = point.Position().X;
        dragState->startLeft = wuxc::Canvas::GetLeft(root);
        if (!std::isfinite(dragState->startLeft)) {
            dragState->startLeft = 0.0;
        }
        dragState->grabOffsetX = std::clamp(
            point.Position().X - dragState->startLeft,
            0.0,
            std::max(0.0, root.ActualWidth()));
        dragState->activeGap.reset();
        RefreshTaskbarObstacleCacheForDrag(root.as<wux::UIElement>(), host);
        root.CapturePointer(args.Pointer());
    });
    root.PointerMoved([root, dragState](auto const&, wuxi::PointerRoutedEventArgs const& args) {
        if (!dragState->pressed) {
            return;
        }
        auto host = root.Parent().try_as<wuxc::Canvas>();
        if (!host) {
            return;
        }
        auto point = args.GetCurrentPoint(host.as<wux::UIElement>());
        if (!point.Properties().IsLeftButtonPressed()) {
            return;
        }

        double deltaX = point.Position().X - dragState->startPointerX;
        if (!dragState->dragging && std::abs(deltaX) < 4.0) {
            return;
        }
        dragState->dragging = true;
        double width = root.ActualWidth() > 0.0 ? root.ActualWidth() : root.Width();
        const double cursorX = point.Position().X;
        const double desiredLeft = cursorX - dragState->grabOffsetX;
        const auto obstacles = BuildLiveDragObstacles(
            root.as<wux::UIElement>(), host);
        const auto placement = taskbar_widgets::PlaceDuringDrag(
            cursorX, desiredLeft, 0.0, host.ActualWidth(), width,
            obstacles, dragState->activeGap);
        if (!placement) {
            args.Handled(true);
            return;
        }

        dragState->activeGap = placement->gap;
        const double left = placement->left;
        wuxc::Canvas::SetLeft(root, left);
        g_widgetDragOverrides[WidgetElementKey(root.as<wux::UIElement>())] = {
            left, 0, 0, false, std::chrono::steady_clock::time_point::max()};
        if (std::fabs(desiredLeft - left) > 0.5) {
            // Re-anchor the grab point while pinned at an obstacle edge. This
            // prevents hidden pointer debt and makes reversing direction react
            // immediately, without trapping the physical mouse cursor.
            dragState->grabOffsetX = std::clamp(cursorX - left, 0.0, width);
        }
        args.Handled(true);
    });
    root.PointerReleased([root, dragState](auto const&, wuxi::PointerRoutedEventArgs const& args) {
        if (!dragState->pressed) {
            return;
        }
        dragState->pressed = false;
        root.ReleasePointerCapture(args.Pointer());
        if (!dragState->dragging) {
            dragState->activeGap.reset();
            g_widgetDragOverrides.erase(WidgetElementKey(root.as<wux::UIElement>()));
            return;
        }

        dragState->dragging = false;
        dragState->suppressTap = true;
        dragState->activeGap.reset();
        auto host = root.Parent().try_as<wux::FrameworkElement>();
        if (!host) {
            return;
        }
        double left = wuxc::Canvas::GetLeft(root);
        auto design = GetWidgetDesignFromRoot(root.as<wux::UIElement>());
        double width = WidgetDesignWidth(design);
        auto position = taskbar_widgets::PositionForIndependentLeft(
            left, width, host.ActualWidth());
        g_widgetDragOverrides[WidgetElementKey(root.as<wux::UIElement>())] = {
            left, position.anchorPercent, position.offsetPx, true,
            std::chrono::steady_clock::now() + std::chrono::seconds(3)};
        WriteTaskbarWidgetsCommand(
            L"moveWidget", L"", GetWidgetInstanceFromRoot(root.as<wux::UIElement>()),
            position.anchorPercent, position.offsetPx);
        args.Handled(true);
    });
    root.PointerCaptureLost([root, dragState](auto const&, wuxi::PointerRoutedEventArgs const&) {
        if (dragState->pressed) {
            dragState->pressed = false;
            dragState->dragging = false;
            dragState->activeGap.reset();
            g_widgetDragOverrides.erase(WidgetElementKey(root.as<wux::UIElement>()));
        }
    });
    root.Tapped([root, dragState](auto const&, wuxi::TappedRoutedEventArgs const& args) {
        if (dragState->suppressTap) {
            dragState->suppressTap = false;
            args.Handled(true);
            return;
        }
        std::wstring activeDesign = GetWidgetDesignFromRoot(root.as<wux::UIElement>());
        if (FindDynamicWidget(activeDesign)) {
            if (!HasNativeExpandedWidget(activeDesign)) {
                WriteTaskbarWidgetsCommand(L"openSettings", L"", activeDesign);
            }
        } else if (activeDesign == L"weather-static") {
            ShowWeatherMenu(root);
        } else if (activeDesign == L"discord-voice") {
            ShowWidgetLibraryWindow();
        } else if (activeDesign == L"parking-lot") {
            CycleParkingLotSelection(root.as<wux::UIElement>());
        } else if (activeDesign == L"app-group") {
            // The real Button opens the flyout for mouse, touch, Enter and
            // Space. A tap routed from that button must not fall through to a
            // different widget's legacy action.
        } else if (activeDesign == L"media-player") {
            // Transport controls handle their own taps so custom left/right
            // ordering cannot turn visualizer clicks into media commands.
            ShowWidgetLibraryWindow();
        } else if (activeDesign == L"steam-download" ||
                   activeDesign.rfind(L"system-", 0) == 0) {
            if (activeDesign.rfind(L"system-", 0) == 0) {
                WriteTaskbarWidgetsCommand(L"openTaskManager");
            } else {
                ShowWidgetLibraryWindow();
            }
        } else {
            ShowAccountMenu(root);
        }
        args.Handled(true);
    });
    root.RightTapped([root](auto const&, wuxi::RightTappedRoutedEventArgs const& args) {
        auto design = GetWidgetDesignFromRoot(root.as<wux::UIElement>());
        if (design == L"parking-lot") {
            ShowParkingLotContextMenu(root.as<wux::UIElement>());
        } else if (design == L"app-group") {
            WriteTaskbarWidgetsCommand(L"openSettings", L"", L"app-group");
        } else if (UsesManualNativeActivation(design)) {
            ShowDynamicWidgetContextMenu(
                design, GetWidgetInstanceFromRoot(root.as<wux::UIElement>()));
        } else if (design.rfind(L"system-", 0) == 0 || FindDynamicWidget(design)) {
            WriteTaskbarWidgetsCommand(L"openSettings", L"", design);
        } else {
            ShowWidgetContextMenu();
        }
        args.Handled(true);
    });

    return root;
}

wux::FrameworkElement MakeTaskbarWidgetsRoot() {
    wuxc::Grid root;
    root.Name(L"TaskbarWidgetsRoot");
    root.VerticalAlignment(wux::VerticalAlignment::Center);
    root.HorizontalAlignment(wux::HorizontalAlignment::Right);
    root.Height(48);
    root.Width(1);
    root.Margin(wux::ThicknessHelper::FromLengths(6, 0, 6, 0));

    wuxc::Canvas host;
    host.Name(L"TaskbarWidgetsWidgetHost");
    host.HorizontalAlignment(wux::HorizontalAlignment::Right);
    host.VerticalAlignment(wux::VerticalAlignment::Center);
    host.Height(48);
    host.Width(1);
    root.Children().Append(host.as<wux::UIElement>());

    wuxc::Border layoutMarker;
    layoutMarker.Name(kTaskbarWidgetsLayoutMarkerName);
    layoutMarker.Visibility(wux::Visibility::Collapsed);
    root.Children().Append(layoutMarker.as<wux::UIElement>());

    return root;
}

std::wstring GetCodexStatusPath() {
    return GetTaskbarWidgetsPath(L"State\\codex-status.json");
}

std::wstring GetWeatherStatusPath(const std::wstring& instanceId) {
    if (instanceId.empty() || _wcsicmp(instanceId.c_str(), L"weather-static") == 0) {
        return GetTaskbarWidgetsPath(L"State\\weather-static.json");
    }
    return GetTaskbarWidgetsPath((L"State\\weather-static\\instance-" + instanceId + L".json").c_str());
}

std::wstring GetDiscordStatusPath() {
    return GetTaskbarWidgetsPath(L"State\\discord-voice.json");
}

std::wstring GetMediaStatusPath() {
    return GetTaskbarWidgetsPath(L"State\\media-player.json");
}

std::wstring GetSteamDownloadStatusPath() {
    return GetTaskbarWidgetsPath(L"State\\steam-download.json");
}

std::wstring GetSystemMetricStatusPath(const std::wstring& widgetId) {
    return GetTaskbarWidgetsPath((L"State\\" + widgetId + L".json").c_str());
}

std::wstring GetWidgetSettingsPath() {
    return GetTaskbarWidgetsPath(L"config.json");
}

std::string ReadUtf8File(const std::wstring& path) {
    struct CachedFile {
        unsigned long long version{};
        bool initialized{};
        std::string contents;
    };
    static thread_local std::unordered_map<std::wstring, CachedFile> cache;
    auto& cached = cache[path];
    const unsigned long long version = GetFileWriteVersion(path);
    if (cached.initialized && cached.version == version) {
        return cached.contents;
    }

    HANDLE file = CreateFile(path.c_str(), GENERIC_READ,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        cached = CachedFile{version, true, {}};
        return {};
    }

    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 ||
        size.QuadPart > 1024 * 1024) {
        CloseHandle(file);
        cached = CachedFile{version, true, {}};
        return {};
    }

    std::string data(static_cast<size_t>(size.QuadPart), '\0');
    DWORD read = 0;
    BOOL ok = ReadFile(file, data.data(), static_cast<DWORD>(data.size()), &read,
                       nullptr);
    CloseHandle(file);

    if (!ok) {
        return {};
    }

    data.resize(read);
    cached = CachedFile{version, true, data};
    return data;
}

bool WriteUtf8File(const std::wstring& path, const std::string& data) {
    HANDLE file = CreateFile(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                             nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                             nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }

    DWORD written = 0;
    BOOL ok = WriteFile(file, data.data(), static_cast<DWORD>(data.size()),
                        &written, nullptr);
    CloseHandle(file);
    return ok && static_cast<size_t>(written) == data.size();
}

bool ExtractJsonString(const std::string& json,
                       const char* key,
                       std::wstring& value) {
    std::string decoded;
    if (!taskbar_widgets::json::ExtractStringUtf8(json, key, decoded)) {
        return false;
    }

    int wideLength = MultiByteToWideChar(CP_UTF8, 0, decoded.c_str(),
                                         static_cast<int>(decoded.size()), nullptr, 0);
    if (wideLength <= 0) {
        value.assign(decoded.begin(), decoded.end());
        return true;
    }

    value.resize(wideLength);
    MultiByteToWideChar(CP_UTF8, 0, decoded.c_str(), static_cast<int>(decoded.size()),
                        value.data(), wideLength);
    return true;
}

bool ExtractJsonBool(const std::string& json, const char* key, bool& value) {
    std::string pattern = "\"";
    pattern += key;
    pattern += "\":";

    size_t keyPos = json.find(pattern);
    if (keyPos == std::string::npos) {
        return false;
    }

    size_t start = json.find_first_not_of(" \t\r\n", keyPos + pattern.size());
    if (start == std::string::npos) {
        return false;
    }

    if (json.compare(start, 4, "true") == 0) {
        value = true;
        return true;
    }

    if (json.compare(start, 5, "false") == 0) {
        value = false;
        return true;
    }

    return false;
}

struct DynamicWidgetDefinition {
    std::wstring id;
    std::wstring displayName;
    std::wstring renderer = L"declarative";
    std::wstring sourcePath;
    std::wstring webEntry;
    double width = 96.0;
    double height = 24.0;
    double expandedWidth = 96.0;
    double expandedHeight = 24.0;
    std::wstring expandDirection = L"auto";
    std::wstring activation = L"hover";
    int hoverDelayMs = 100;
    int collapseDelayMs = 180;
    int transitionMs = 280;
    bool storageAllowed = false;
    bool webglAllowed = false;
    bool continuousAnimationAllowed = false;
    wdj::JsonObject layout{nullptr};
    wdj::JsonObject expandedLayout{nullptr};
};

thread_local unsigned long long g_dynamicCatalogVersion = 0;
thread_local std::unordered_map<std::wstring, DynamicWidgetDefinition> g_dynamicWidgets;

double JsonNumber(const wdj::JsonObject& object, PCWSTR key, double fallback) {
    try {
        return object && object.HasKey(key) ? object.GetNamedNumber(key) : fallback;
    } catch (...) {
        return fallback;
    }
}

std::wstring JsonString(const wdj::JsonObject& object, PCWSTR key,
                        const std::wstring& fallback = L"") {
    try {
        if (!object || !object.HasKey(key)) {
            return fallback;
        }
        auto value = object.GetNamedString(key);
        return std::wstring(value.c_str());
    } catch (...) {
        return fallback;
    }
}

bool JsonBool(const wdj::JsonObject& object, PCWSTR key, bool fallback) {
    try {
        return object && object.HasKey(key) ? object.GetNamedBoolean(key) : fallback;
    } catch (...) {
        return fallback;
    }
}

void RefreshDynamicWidgetCatalog() {
    std::wstring path = GetTaskbarWidgetsPath(L"Runtime\\WidgetCatalog.json");
    unsigned long long version = GetFileWriteVersion(path);
    if (version == g_dynamicCatalogVersion) {
        return;
    }
    g_dynamicCatalogVersion = version;
    g_dynamicWidgets.clear();
    try {
        std::string json = ReadUtf8File(path);
        std::wstring wide = Utf8ToWide(json);
        if (wide.empty()) {
            return;
        }
        auto catalog = wdj::JsonObject::Parse(winrt::hstring(wide));
        if (!catalog.HasKey(L"widgets")) {
            return;
        }
        auto widgets = catalog.GetNamedArray(L"widgets");
        for (uint32_t index = 0; index < widgets.Size(); ++index) {
            auto item = widgets.GetObjectAt(index);
            if (!JsonBool(item, L"valid", false)) {
                continue;
            }
            DynamicWidgetDefinition definition;
            definition.id = JsonString(item, L"id");
            definition.displayName = JsonString(item, L"displayName", definition.id);
            definition.renderer = JsonString(item, L"renderer", L"declarative");
            definition.width = std::clamp(JsonNumber(item, L"width", 96.0), 32.0, 480.0);
            definition.height = std::clamp(JsonNumber(item, L"height", 24.0), 24.0, 48.0);
            if (item.HasKey(L"permissions")) {
                auto permissions = item.GetNamedObject(L"permissions");
                definition.storageAllowed = JsonBool(permissions, L"storage", false);
                if (permissions.HasKey(L"graphics")) {
                    try {
                        auto graphics = permissions.GetNamedArray(L"graphics");
                        for (uint32_t graphicsIndex = 0;
                             graphicsIndex < graphics.Size(); ++graphicsIndex) {
                            const std::wstring permission =
                                graphics.GetStringAt(graphicsIndex).c_str();
                            definition.webglAllowed |= permission == L"webgl";
                            definition.continuousAnimationAllowed |=
                                permission == L"continuousAnimation";
                        }
                    } catch (...) {
                    }
                }
            }
            if ((_wcsicmp(definition.renderer.c_str(), L"declarative") == 0 ||
                 _wcsicmp(definition.renderer.c_str(), L"native") == 0) &&
                item.HasKey(L"layout")) {
                definition.layout = item.GetNamedObject(L"layout");
                if (_wcsicmp(definition.renderer.c_str(), L"native") == 0 &&
                    item.HasKey(L"nativeRenderer")) {
                    auto renderer = item.GetNamedObject(L"nativeRenderer");
                    definition.expandedWidth = std::clamp(
                        JsonNumber(renderer, L"expandedWidth", definition.width),
                        32.0, 640.0);
                    definition.expandedHeight = std::clamp(
                        JsonNumber(renderer, L"expandedHeight", definition.height),
                        24.0, 480.0);
                    definition.expandDirection =
                        JsonString(renderer, L"expandDirection", L"auto");
                    definition.activation =
                        JsonString(renderer, L"activation", L"click");
                    if (item.HasKey(L"expandedLayout") &&
                        item.GetNamedValue(L"expandedLayout").ValueType() ==
                            wdj::JsonValueType::Object) {
                        definition.expandedLayout =
                            item.GetNamedObject(L"expandedLayout");
                    }
                }
            } else if (_wcsicmp(definition.renderer.c_str(), L"web") == 0 &&
                       item.HasKey(L"webRenderer")) {
                auto renderer = item.GetNamedObject(L"webRenderer");
                definition.sourcePath = JsonString(item, L"sourcePath");
                definition.webEntry = JsonString(renderer, L"entry");
                definition.expandedWidth = std::clamp(
                    JsonNumber(renderer, L"expandedWidth", definition.width), 32.0, 640.0);
                definition.expandedHeight = std::clamp(
                    JsonNumber(renderer, L"expandedHeight", definition.height), 24.0, 480.0);
                definition.expandDirection = JsonString(renderer, L"expandDirection", L"auto");
                definition.activation = JsonString(renderer, L"activation", L"hover");
                definition.hoverDelayMs = static_cast<int>(std::clamp(
                    JsonNumber(renderer, L"hoverDelayMs", 100), 0.0, 1000.0));
                definition.collapseDelayMs = static_cast<int>(std::clamp(
                    JsonNumber(renderer, L"collapseDelayMs", 180), 0.0, 2000.0));
                definition.transitionMs = static_cast<int>(std::clamp(
                    JsonNumber(renderer, L"transitionMs", 280), 0.0, 500.0));
            }
            const bool usableDeclarative = definition.layout != nullptr;
            const bool usableWeb = !definition.sourcePath.empty() && !definition.webEntry.empty();
            if (!definition.id.empty() && (usableDeclarative || usableWeb)) {
                g_dynamicWidgets[definition.id] = definition;
            }
        }
    } catch (...) {
        g_dynamicWidgets.clear();
    }
}

const DynamicWidgetDefinition* FindDynamicWidget(const std::wstring& id) {
    RefreshDynamicWidgetCatalog();
    auto found = g_dynamicWidgets.find(id);
    return found == g_dynamicWidgets.end() ? nullptr : &found->second;
}

bool HasNativeExpandedWidget(const std::wstring& id) {
    const auto* definition = FindDynamicWidget(id);
    return definition &&
           _wcsicmp(definition->renderer.c_str(), L"native") == 0 &&
           definition->expandedLayout;
}

bool UsesManualNativeActivation(const std::wstring& id) {
    const auto* definition = FindDynamicWidget(id);
    return definition &&
           _wcsicmp(definition->renderer.c_str(), L"native") == 0 &&
           _wcsicmp(definition->activation.c_str(), L"manual") == 0 &&
           definition->expandedLayout;
}

bool IsKnownWidgetDesign(const std::wstring& designId) {
    if (std::any_of(
        taskbar_widgets::generated::kWidgets.begin(),
        taskbar_widgets::generated::kWidgets.end(),
        [&designId](const auto& widget) {
            return _wcsicmp(designId.c_str(), std::wstring(widget.id).c_str()) == 0;
        })) {
        return true;
    }
    return FindDynamicWidget(designId) != nullptr;
}

bool IsSafeWidgetInstanceId(const std::wstring& id) {
    if (id.empty() || id.size() > 160) return false;
    return std::all_of(id.begin(), id.end(), [](wchar_t value) {
        return (value >= L'a' && value <= L'z') ||
               (value >= L'A' && value <= L'Z') ||
               (value >= L'0' && value <= L'9') ||
               value == L'.' || value == L'-' || value == L'_';
    });
}

std::vector<std::wstring> ExtractJsonStringArray(const std::string& json,
                                                 const char* key) {
    std::vector<std::wstring> values;
    std::string pattern = "\"";
    pattern += key;
    pattern += "\"";

    size_t keyPos = json.find(pattern);
    size_t arrayStart = keyPos == std::string::npos
                            ? std::string::npos
                            : json.find('[', keyPos + pattern.size());
    size_t arrayEnd = arrayStart == std::string::npos
                          ? std::string::npos
                          : json.find(']', arrayStart);
    if (arrayStart == std::string::npos || arrayEnd == std::string::npos) {
        return values;
    }

    size_t cursor = arrayStart + 1;
    while (cursor < arrayEnd) {
        size_t quote = json.find('"', cursor);
        if (quote == std::string::npos || quote >= arrayEnd) {
            break;
        }

        size_t end = quote + 1;
        bool escaped = false;
        while (end < arrayEnd) {
            char ch = json[end];
            if (!escaped && ch == '"') {
                break;
            }

            escaped = !escaped && ch == '\\';
            if (ch != '\\') {
                escaped = false;
            }
            ++end;
        }

        if (end >= arrayEnd) {
            break;
        }

        std::string itemJson = "{\"value\":\"" + json.substr(quote + 1, end - quote - 1) + "\"}";
        std::wstring item;
        if (ExtractJsonString(itemJson, "value", item) && IsKnownWidgetDesign(item)) {
            bool exists = std::find_if(values.begin(), values.end(),
                                       [&item](const std::wstring& value) {
                                           return _wcsicmp(value.c_str(), item.c_str()) == 0;
                                       }) != values.end();
            if (!exists) {
                values.push_back(item);
            }
        }

        cursor = end + 1;
    }

    return values;
}

struct WidgetRuntimeSettings {
    std::wstring activeDesign = L"codex-status";
    bool enabled = true;
    bool rotationEnabled{};
    long long rotationIntervalSecs = 30;
    std::vector<std::wstring> rotationDesigns;
    bool discordBackgroundEnabled = true;
    std::wstring discordDisplayMode = L"avatars";
    bool mediaDarkMode = true;
    bool mediaShowControls = true;
    bool mediaShowVisualizer = true;
    bool mediaShowPauseOverlay = true;
    bool mediaHideWhenInactive{};
    bool mediaAutoHidePaused{};
    bool mediaVisualizerCentered{};
    bool mediaVisualizerBaseline{};
    bool mediaVisualizerBaselineAutoHide{};
    bool mediaScrollingEnabled = true;
    std::wstring mediaControlsPosition = L"right";
    std::wstring mediaVisualizerPosition = L"right";
    long long mediaVisualizerBarCount = 10;
    long long mediaVisualizerSensitivity = 2;
    long long mediaVisualizerPeakLevel = 3;
    long long mediaScrollingSpeed = 18;
    long long widgetOffsetPx = 0;
    long long widgetMoveX = 0;
};

thread_local WidgetRuntimeSettings g_mediaRuntimeSettings;

std::vector<std::string> ExtractJsonObjectArray(const std::string& json,
                                                const char* key);

WidgetRuntimeSettings ReadWidgetRuntimeSettings() {
    WidgetRuntimeSettings settings;
    std::string json = ReadUtf8File(GetWidgetSettingsPath());
    for (const auto& object : ExtractJsonObjectArray(json, "widgets")) {
        std::wstring id;
        bool enabled = false;
        if (ExtractJsonString(object, "id", id) &&
            ExtractJsonBool(object, "enabled", enabled) && enabled &&
            IsKnownWidgetDesign(id)) {
            settings.activeDesign = id;
            settings.enabled = true;
            break;
        }
    }

    std::wstring layoutMode;
    if (ExtractJsonString(json, "mode", layoutMode)) {
        settings.rotationEnabled = _wcsicmp(layoutMode.c_str(), L"rotation") == 0;
    }

    for (const auto& object : ExtractJsonObjectArray(json, "widgets")) {
        std::wstring designId;
        if (!ExtractJsonString(object, "widgetId", designId)) {
            ExtractJsonString(object, "id", designId);
        }
        if (_wcsicmp(designId.c_str(), L"discord-voice") != 0) {
            continue;
        }
        ExtractJsonBool(object, "backgroundEnabled",
                        settings.discordBackgroundEnabled);
        ExtractJsonString(object, "displayMode", settings.discordDisplayMode);
        break;
    }
    if (settings.discordDisplayMode != L"channel") {
        settings.discordDisplayMode = L"avatars";
    }

    for (const auto& object : ExtractJsonObjectArray(json, "widgets")) {
        std::wstring designId;
        if (!ExtractJsonString(object, "widgetId", designId)) {
            ExtractJsonString(object, "id", designId);
        }
        if (_wcsicmp(designId.c_str(), L"media-player") != 0) {
            continue;
        }
        ExtractJsonBool(object, "darkMode", settings.mediaDarkMode);
        ExtractJsonBool(object, "showControls", settings.mediaShowControls);
        ExtractJsonBool(object, "showVisualizer", settings.mediaShowVisualizer);
        ExtractJsonBool(object, "showPauseOverlay",
                        settings.mediaShowPauseOverlay);
        ExtractJsonBool(object, "hideWhenInactive",
                        settings.mediaHideWhenInactive);
        ExtractJsonBool(object, "autoHidePaused",
                        settings.mediaAutoHidePaused);
        ExtractJsonBool(object, "visualizerCentered",
                        settings.mediaVisualizerCentered);
        ExtractJsonBool(object, "visualizerBaseline",
                        settings.mediaVisualizerBaseline);
        ExtractJsonBool(object, "visualizerBaselineAutoHide",
                        settings.mediaVisualizerBaselineAutoHide);
        ExtractJsonBool(object, "scrollingEnabled",
                        settings.mediaScrollingEnabled);
        ExtractJsonString(object, "controlsPosition",
                          settings.mediaControlsPosition);
        ExtractJsonString(object, "visualizerPosition",
                          settings.mediaVisualizerPosition);
        ExtractJsonInt64(object, "visualizerBarCount",
                         settings.mediaVisualizerBarCount);
        ExtractJsonInt64(object, "visualizerSensitivity",
                         settings.mediaVisualizerSensitivity);
        ExtractJsonInt64(object, "visualizerPeakLevel",
                         settings.mediaVisualizerPeakLevel);
        ExtractJsonInt64(object, "scrollingSpeed",
                         settings.mediaScrollingSpeed);
        break;
    }
    settings.mediaVisualizerBarCount =
        std::clamp(settings.mediaVisualizerBarCount, 1LL, 20LL);
    settings.mediaVisualizerSensitivity =
        std::clamp(settings.mediaVisualizerSensitivity, 1LL, 3LL);
    settings.mediaVisualizerPeakLevel =
        std::clamp(settings.mediaVisualizerPeakLevel, 1LL, 3LL);
    settings.mediaScrollingSpeed =
        std::clamp(settings.mediaScrollingSpeed, 1LL, 100LL);
    if (settings.mediaControlsPosition != L"left") {
        settings.mediaControlsPosition = L"right";
    }
    if (settings.mediaVisualizerPosition != L"left") {
        settings.mediaVisualizerPosition = L"right";
    }

    long long rotationInterval = 0;
    if (ExtractJsonInt64(json, "intervalSeconds", rotationInterval)) {
        settings.rotationIntervalSecs = std::clamp(rotationInterval, 5LL, 3600LL);
    }

    long long widgetOffset = 0;
    if (ExtractJsonInt64(json, "widgetOffsetPx", widgetOffset)) {
        settings.widgetOffsetPx = std::clamp(widgetOffset, 0LL, 480LL);
        settings.widgetMoveX = -settings.widgetOffsetPx;
    }

    long long widgetMove = 0;
    if (ExtractJsonInt64(json, "widgetMoveX", widgetMove)) {
        settings.widgetMoveX = std::clamp(widgetMove, -640LL, 640LL);
    }

    settings.rotationDesigns = ExtractJsonStringArray(json, "widgetIds");
    if (settings.rotationDesigns.empty()) {
        settings.rotationDesigns.push_back(settings.activeDesign);
    }

    return settings;
}

std::wstring ReadActiveWidgetDesign() {
    WidgetRuntimeSettings settings = ReadWidgetRuntimeSettings();
    if (settings.rotationEnabled && !settings.rotationDesigns.empty()) {
        long long interval = std::max(5LL, settings.rotationIntervalSecs);
        size_t index = static_cast<size_t>(
            (CurrentUnixTime() / interval) %
            static_cast<long long>(settings.rotationDesigns.size()));
        return settings.rotationDesigns[index];
    }

    return settings.activeDesign;
}

bool WriteActiveWidgetDesign(const std::wstring& designId) {
    if (!IsKnownWidgetDesign(designId)) {
        return false;
    }

    WriteTaskbarWidgetsCommand(L"openSettings", L"", designId);
    return true;
}

std::vector<std::string> ExtractJsonObjectArray(const std::string& json,
                                                 const char* key) {
    std::vector<std::string> objects;
    std::string pattern = "\"";
    pattern += key;
    pattern += "\"";

    size_t keyPos = json.find(pattern);
    size_t arrayStart = keyPos == std::string::npos
                            ? std::string::npos
                            : json.find('[', keyPos + pattern.size());
    if (arrayStart == std::string::npos) {
        return objects;
    }

    int depth = 0;
    bool inString = false;
    bool escaped = false;
    size_t objectStart = std::string::npos;
    for (size_t i = arrayStart + 1; i < json.size(); ++i) {
        char ch = json[i];
        if (inString) {
            if (!escaped && ch == '"') {
                inString = false;
            }
            escaped = !escaped && ch == '\\';
            if (ch != '\\') {
                escaped = false;
            }
            continue;
        }

        if (ch == '"') {
            inString = true;
            escaped = false;
        } else if (ch == '{') {
            if (depth == 0) {
                objectStart = i;
            }
            ++depth;
        } else if (ch == '}') {
            --depth;
            if (depth == 0 && objectStart != std::string::npos) {
                objects.push_back(json.substr(objectStart, i - objectStart + 1));
                objectStart = std::string::npos;
            }
        } else if (ch == ']' && depth == 0) {
            break;
        }
    }

    return objects;
}

bool ExtractJsonDouble(const std::string& json, const char* key, double& value);

struct SystemMetricWidgetSettings {
    std::wstring displayMode = L"bar";
    std::wstring outlineColor = L"#FFFFFFFF";
    std::wstring firstColor = L"systemAccent";
    std::wstring secondColor = L"#FFFFFFFF";
    bool showIndividualCores = true;
    bool combineLogicalCores = false;
    bool separateUtilization = true;
    bool autoBandwidth = true;
    bool boldText = false;
    double bandwidthKiloBytes = 125000.0;
};

double SystemMetricWidgetWidth(const std::wstring& widgetId);

SystemMetricWidgetSettings ReadSystemMetricWidgetSettings(
    const std::wstring& widgetId) {
    SystemMetricWidgetSettings settings;
    if (widgetId == L"system-disk-usage") {
        settings.displayMode = L"text";
    } else if (widgetId == L"system-storage") {
        settings.displayMode = L"text";
        settings.firstColor = L"#FFFFFFFF";
        settings.secondColor = L"#FFFFFFFF";
    } else if (widgetId == L"system-network") {
        settings.displayMode = L"text";
        settings.firstColor = L"systemAccent";  // send
        settings.secondColor = L"systemAccent"; // receive
    } else if (widgetId == L"system-memory") {
        settings.displayMode = L"pie";
        settings.firstColor = L"systemAccent";
        settings.secondColor = L"systemAccent";
        settings.outlineColor = L"systemAccent";
    }

    std::string json = ReadUtf8File(GetWidgetSettingsPath());
    for (const auto& object : ExtractJsonObjectArray(json, "widgets")) {
        std::wstring id;
        if (!ExtractJsonString(object, "id", id) ||
            _wcsicmp(id.c_str(), widgetId.c_str()) != 0) {
            continue;
        }

        ExtractJsonString(object, "displayMode", settings.displayMode);
        ExtractJsonString(object, "outlineColor", settings.outlineColor);
        ExtractJsonBool(object, "boldText", settings.boldText);
        if (widgetId == L"system-cpu") {
            ExtractJsonString(object, "userColor", settings.firstColor);
            ExtractJsonString(object, "systemColor", settings.secondColor);
            ExtractJsonBool(object, "showIndividualCores", settings.showIndividualCores);
            ExtractJsonBool(object, "combineLogicalCores", settings.combineLogicalCores);
            ExtractJsonBool(object, "separateUtilization", settings.separateUtilization);
            if (!settings.separateUtilization) {
                ExtractJsonString(object, "cpuColor", settings.firstColor);
            }
        } else if (widgetId == L"system-storage") {
            ExtractJsonString(object, "readColor", settings.firstColor);
            ExtractJsonString(object, "writeColor", settings.secondColor);
        } else if (widgetId == L"system-network") {
            ExtractJsonString(object, "sendColor", settings.firstColor);
            ExtractJsonString(object, "receiveColor", settings.secondColor);
            ExtractJsonBool(object, "autoBandwidth", settings.autoBandwidth);
            ExtractJsonDouble(object, "bandwidthKiloBytes", settings.bandwidthKiloBytes);
        } else if (widgetId == L"system-memory" || widgetId == L"system-disk-usage") {
            ExtractJsonString(object, "usedColor", settings.firstColor);
        }
        break;
    }

    if (settings.displayMode != L"text" && settings.displayMode != L"bar" &&
        settings.displayMode != L"pie") {
        settings.displayMode = L"text";
    }
    settings.bandwidthKiloBytes = std::clamp(settings.bandwidthKiloBytes, 1.0, 1000000000.0);
    return settings;
}

std::vector<WidgetInstanceRuntime> ReadWidgetInstances() {
    static thread_local bool cacheInitialized = false;
    static thread_local bool cachedRotationEnabled = false;
    static thread_local unsigned long long cachedConfigVersion = 0;
    static thread_local long long cachedRotationSecond = -1;
    static thread_local std::vector<WidgetInstanceRuntime> cachedWidgets;

    const std::wstring settingsPath = GetWidgetSettingsPath();
    const unsigned long long configVersion = GetFileWriteVersion(settingsPath);
    const long long currentSecond = CurrentUnixTime();
    if (cacheInitialized && configVersion == cachedConfigVersion &&
        (!cachedRotationEnabled || currentSecond == cachedRotationSecond)) {
        return cachedWidgets;
    }

    std::string json = ReadUtf8File(settingsPath);
    std::vector<WidgetInstanceRuntime> widgets;

    auto objects = ExtractJsonObjectArray(json, "widgets");
    long long order = 0;
    for (const auto& object : objects) {
        WidgetInstanceRuntime widget;
        widget.order = order++;
        ExtractJsonString(object, "id", widget.id);
        ExtractJsonString(object, "instanceId", widget.instanceId);
        ExtractJsonString(object, "widgetId", widget.designId);
        if (widget.designId.empty()) {
            ExtractJsonString(object, "design", widget.designId);
        }
        if (widget.designId.empty()) {
            ExtractJsonString(object, "designId", widget.designId);
        }
        if (widget.designId.empty()) {
            widget.designId = widget.id;
        }
        if (!IsKnownWidgetDesign(widget.designId)) {
            continue;
        }

        bool enabled = true;
        if (ExtractJsonBool(object, "enabled", enabled)) {
            widget.enabled = enabled;
        }

        long long moveX = 0;
        if (ExtractJsonInt64(object, "offsetPx", moveX) ||
            ExtractJsonInt64(object, "moveX", moveX) ||
            ExtractJsonInt64(object, "widgetMoveX", moveX)) {
            widget.moveX = std::clamp(moveX, -640LL, 640LL);
        }

        long long positionPct = -1;
        if (ExtractJsonInt64(object, "anchorPercent", positionPct) ||
            ExtractJsonInt64(object, "positionPct", positionPct)) {
            widget.positionPct = std::clamp(positionPct, 0LL, 100LL);
        }

        long long explicitOrder = widget.order;
        if (ExtractJsonInt64(object, "order", explicitOrder)) {
            widget.order = explicitOrder;
        }

        if (widget.id.empty()) {
            widget.id = widget.designId;
        }
        if (widget.instanceId.empty()) {
            widget.instanceId = widget.id;
        }
        if (!IsSafeWidgetInstanceId(widget.instanceId)) {
            continue;
        }
        if (widget.designId == L"weather-static") {
            std::wstring city;
            if (ExtractJsonString(object, "city", city)) {
                const auto first = city.find_first_not_of(L" \t\r\n");
                if (first != std::wstring::npos) {
                    widget.weatherCity = city.substr(first, city.find_last_not_of(L" \t\r\n") - first + 1);
                }
            }
            std::wstring unit;
            widget.weatherFahrenheit = ExtractJsonString(object, "temperatureUnit", unit) &&
                                       _wcsicmp(unit.c_str(), L"F") == 0;
            ExtractJsonString(object, "clockDisplay", widget.weatherClock);
        }
        widgets.push_back(widget);
    }

    if (objects.empty()) {
        WidgetRuntimeSettings legacy = ReadWidgetRuntimeSettings();
        if (legacy.enabled) {
            WidgetInstanceRuntime widget;
            widget.id = legacy.activeDesign;
            widget.instanceId = widget.id;
            widget.designId = ReadActiveWidgetDesign();
            widget.enabled = true;
            widget.moveX = legacy.widgetMoveX;
            widget.positionPct = -1;
            widget.order = 0;
            widgets.push_back(widget);
        }
    }

    WidgetRuntimeSettings runtimeSettings = ReadWidgetRuntimeSettings();
    if (runtimeSettings.rotationEnabled && !widgets.empty()) {
        std::wstring active = ReadActiveWidgetDesign();
        widgets.erase(
            std::remove_if(widgets.begin(), widgets.end(),
                           [&active](const WidgetInstanceRuntime& widget) {
                               return _wcsicmp(widget.designId.c_str(), active.c_str()) != 0;
                           }),
            widgets.end());
    }

    std::sort(widgets.begin(), widgets.end(),
              [](const WidgetInstanceRuntime& left,
                 const WidgetInstanceRuntime& right) {
                  if (left.order != right.order) {
                      return left.order < right.order;
                  }
                  return left.id < right.id;
              });
    cacheInitialized = true;
    cachedRotationEnabled = runtimeSettings.rotationEnabled;
    cachedConfigVersion = configVersion;
    cachedRotationSecond = currentSecond;
    cachedWidgets = widgets;
    return widgets;
}

std::vector<CodexAccountInfo> ReadCodexAccounts() {
    std::vector<CodexAccountInfo> accounts;
    std::wstring settingsPath = GetTaskbarWidgetsPath(L"settings.json");
    std::string json = ReadUtf8File(settingsPath);
    std::wstring activeAccountId;
    ExtractJsonString(json, "activeAccountId", activeAccountId);

    size_t accountsKey = json.find("\"accounts\"");
    size_t arrayStart = accountsKey == std::string::npos
                            ? std::string::npos
                            : json.find('[', accountsKey);
    size_t arrayEnd = arrayStart == std::string::npos
                          ? std::string::npos
                          : json.find(']', arrayStart);
    if (arrayStart != std::string::npos && arrayEnd != std::string::npos) {
        size_t cursor = arrayStart;
        while (cursor < arrayEnd && accounts.size() < 5) {
            size_t objectStart = json.find('{', cursor);
            if (objectStart == std::string::npos || objectStart >= arrayEnd) {
                break;
            }

            size_t objectEnd = json.find('}', objectStart);
            if (objectEnd == std::string::npos || objectEnd > arrayEnd) {
                break;
            }

            std::string object = json.substr(objectStart, objectEnd - objectStart + 1);
            CodexAccountInfo account;
            ExtractJsonString(object, "id", account.id);
            ExtractJsonString(object, "label", account.label);
            ExtractJsonString(object, "email", account.email);
            ExtractJsonString(object, "rateLimitText", account.rateLimitText);
            ExtractJsonBool(object, "autoStartRateLimitWindow",
                            account.autoStartRateLimitWindow);
            if (!account.id.empty()) {
                if (account.label.empty()) {
                    account.label = account.id;
                }
                account.active =
                    _wcsicmp(account.id.c_str(), activeAccountId.c_str()) == 0;
                accounts.push_back(account);
            }

            cursor = objectEnd + 1;
        }
    }

    if (accounts.empty()) {
        accounts.push_back({L"default", L"Default", L"", L"", false, true});
    } else if (std::none_of(accounts.begin(), accounts.end(),
                            [](const CodexAccountInfo& account) {
                                return account.active;
                            })) {
        accounts[0].active = true;
    }

    return accounts;
}

std::wstring MakeAccountDisplayName(const CodexAccountInfo& account) {
    std::wstring label = account.label;
    if (!account.email.empty()) {
        label += L" (";
        label += account.email;
        label += L")";
    }

    return label;
}

wuxc::TextBlock MakeMenuText(const std::wstring& value,
                             double fontSize,
                             winrt::Windows::UI::Color color) {
    wuxc::TextBlock text;
    text.Text(value);
    text.FontSize(fontSize);
    text.Foreground(wuxm::SolidColorBrush(color));
    text.TextTrimming(wux::TextTrimming::CharacterEllipsis);
    text.TextAlignment(wux::TextAlignment::Left);
    text.HorizontalAlignment(wux::HorizontalAlignment::Stretch);
    return text;
}

wuxc::FontIcon MakeMenuIcon(PCWSTR glyph,
                            winrt::Windows::UI::Color color,
                            double fontSize = 13) {
    wuxc::FontIcon icon;
    icon.Glyph(glyph);
    icon.FontFamily(wuxm::FontFamily(L"Segoe MDL2 Assets"));
    icon.FontSize(fontSize);
    icon.Width(18);
    icon.Height(18);
    icon.Foreground(wuxm::SolidColorBrush(color));
    icon.VerticalAlignment(wux::VerticalAlignment::Center);
    return icon;
}

wux::UIElement MakePngImage(PCWSTR assetName, double width, double height) {
    std::wstring assetPath = GetAssetsFolder();
    assetPath += assetName;

    if (FileExists(assetPath)) {
        wuxc::Image image;
        image.Width(width);
        image.Height(height);
        image.Stretch(wuxm::Stretch::Uniform);
        image.HorizontalAlignment(wux::HorizontalAlignment::Center);
        image.VerticalAlignment(wux::VerticalAlignment::Center);

        wuxmi::BitmapImage source;
        source.UriSource(wf::Uri(ToFileUri(assetPath)));
        image.Source(source);
        return image;
    }

    wuxc::FontIcon icon;
    icon.Glyph(L"\xE706");
    icon.FontFamily(wuxm::FontFamily(L"Segoe MDL2 Assets"));
    icon.FontSize(std::min(width, height) * 0.65);
    icon.Width(width);
    icon.Height(height);
    icon.HorizontalAlignment(wux::HorizontalAlignment::Center);
    icon.VerticalAlignment(wux::VerticalAlignment::Center);
    icon.Foreground(MakeBrush(0xFF, 0xBA, 0xE6, 0xFD));
    return icon;
}

wuxc::Button MakeMenuButton(wux::UIElement const& content, double minHeight) {
    wuxc::Button button;
    button.Content(content);
    button.MinHeight(minHeight);
    button.HorizontalAlignment(wux::HorizontalAlignment::Stretch);
    button.HorizontalContentAlignment(wux::HorizontalAlignment::Stretch);
    button.Padding(wux::ThicknessHelper::FromLengths(8, 5, 8, 5));
    button.Margin(wux::ThicknessHelper::FromLengths(0, 1, 0, 1));
    button.Background(MakeBrush(0x00, 0x00, 0x00, 0x00));
    button.BorderBrush(MakeBrush(0x00, 0x00, 0x00, 0x00));
    button.BorderThickness(wux::ThicknessHelper::FromUniformLength(0));
    return button;
}

wux::UIElement MakeAccountMenuContent(const CodexAccountInfo& account) {
    wuxc::Grid row;
    row.Width(292);
    row.MinHeight(48);

    wuxc::ColumnDefinition stripeColumn;
    stripeColumn.Width(wux::GridLengthHelper::FromPixels(4));
    wuxc::ColumnDefinition textColumn;
    textColumn.Width(wux::GridLengthHelper::FromPixels(246));
    wuxc::ColumnDefinition iconColumn;
    iconColumn.Width(wux::GridLengthHelper::Auto());
    row.ColumnDefinitions().Append(stripeColumn);
    row.ColumnDefinitions().Append(textColumn);
    row.ColumnDefinitions().Append(iconColumn);

    wuxc::Border stripe;
    stripe.Width(3);
    stripe.Margin(wux::ThicknessHelper::FromLengths(0, 4, 8, 4));
    stripe.Background(account.active ? MakeBrush(0xFF, 0x38, 0xBD, 0xF8)
                                     : MakeBrush(0x00, 0x00, 0x00, 0x00));
    wuxc::Grid::SetColumn(stripe, 0);

    wuxc::StackPanel textStack;
    textStack.Orientation(wuxc::Orientation::Vertical);
    textStack.VerticalAlignment(wux::VerticalAlignment::Center);
    textStack.Margin(wux::ThicknessHelper::FromLengths(8, 0, 6, 0));

    auto title = MakeMenuText(
        MakeAccountDisplayName(account),
        12,
        account.active ? winrt::Windows::UI::Color{0xFF, 0xF8, 0xFA, 0xFC}
                       : winrt::Windows::UI::Color{0xE8, 0xF8, 0xFA, 0xFC});

    auto metrics = MakeMenuText(
        account.rateLimitText.empty() ? L"-- -- -- --" : account.rateLimitText,
        11,
        account.active ? winrt::Windows::UI::Color{0xFF, 0x7D, 0xD3, 0xFC}
                       : winrt::Windows::UI::Color{0xB8, 0x94, 0xA3, 0xB8});
    metrics.Margin(wux::ThicknessHelper::FromLengths(0, 2, 0, 0));

    textStack.Children().Append(title.as<wux::UIElement>());
    textStack.Children().Append(metrics.as<wux::UIElement>());
    wuxc::Grid::SetColumn(textStack, 1);

    auto icon = MakeMenuIcon(account.active ? L"\xE73E" : L"\xE7C3",
                             account.active
                                 ? winrt::Windows::UI::Color{0xFF, 0x38, 0xBD, 0xF8}
                                 : winrt::Windows::UI::Color{0x80, 0x94, 0xA3, 0xB8},
                             12);
    icon.HorizontalAlignment(wux::HorizontalAlignment::Right);
    wuxc::Grid::SetColumn(icon, 2);

    row.Children().Append(stripe.as<wux::UIElement>());
    row.Children().Append(textStack.as<wux::UIElement>());
    row.Children().Append(icon.as<wux::UIElement>());
    return row;
}

wux::UIElement MakeActionMenuContent(PCWSTR glyph, PCWSTR label) {
    wuxc::StackPanel row;
    row.Orientation(wuxc::Orientation::Horizontal);
    row.Width(292);

    auto icon = MakeMenuIcon(glyph, winrt::Windows::UI::Color{0xCC, 0xF8, 0xFA, 0xFC}, 12);
    icon.Margin(wux::ThicknessHelper::FromLengths(1, 0, 8, 0));

    auto text = MakeMenuText(label, 12,
                             winrt::Windows::UI::Color{0xF0, 0xF8, 0xFA, 0xFC});
    text.VerticalAlignment(wux::VerticalAlignment::Center);

    row.Children().Append(icon.as<wux::UIElement>());
    row.Children().Append(text.as<wux::UIElement>());
    return row;
}

void AppendActionMenuButton(wuxc::StackPanel const& panel,
                            wuxc::Flyout const& flyout,
                            PCWSTR glyph,
                            PCWSTR label,
                            PCWSTR command) {
    auto button = MakeMenuButton(MakeActionMenuContent(glyph, label), 34);
    button.Click([flyout, command](auto const&, auto const&) {
        WriteTaskbarWidgetsCommand(command);
        flyout.Hide();
    });
    panel.Children().Append(button.as<wux::UIElement>());
}

void DrawPopupText(HDC dc,
                   const std::wstring& text,
                   RECT rect,
                   COLORREF color,
                   HFONT font,
                   UINT format = DT_LEFT | DT_VCENTER | DT_SINGLELINE |
                                 DT_END_ELLIPSIS) {
    SetTextColor(dc, color);
    HGDIOBJ oldFont = SelectObject(dc, font);
    DrawTextW(dc, text.c_str(), -1, &rect, format);
    SelectObject(dc, oldFont);
}

void DrawCodexHoverPopup(HDC dc, RECT clientRect) {
    HBRUSH background = CreateSolidBrush(RGB(24, 29, 38));
    FillRect(dc, &clientRect, background);
    DeleteObject(background);

    SetBkMode(dc, TRANSPARENT);

    HFONT titleFont = CreateFontW(
        -12, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT detailFont = CreateFontW(
        -11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT iconFont = CreateFontW(
        -13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe MDL2 Assets");

    RECT titleRect{14, 8, clientRect.right - 14, 28};
    DrawPopupText(dc, L"Active Codex IDE Windows", titleRect,
                  RGB(248, 250, 252), titleFont);

    int y = 34;
    for (size_t i = 0; i < g_codexHoverTitles.size() && i < 5; ++i) {
        RECT row{10, y, clientRect.right - 10, y + 34};
        HBRUSH rowBrush = CreateSolidBrush(i == 0 ? RGB(34, 42, 54)
                                                  : RGB(29, 35, 45));
        FillRect(dc, &row, rowBrush);
        DeleteObject(rowBrush);

        RECT iconRect{row.left + 8, row.top, row.left + 28, row.bottom};
        RECT nameRect{row.left + 34, row.top + 3, row.right - 10, row.top + 19};
        RECT detailRect{row.left + 34, row.top + 18, row.right - 10, row.bottom - 2};
        DrawPopupText(dc, L"\xE950", iconRect, RGB(95, 212, 255), iconFont,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        DrawPopupText(dc, g_codexHoverTitles[i], nameRect,
                      RGB(241, 245, 249), titleFont);
        DrawPopupText(dc, i == 0 ? L"Primary hover target" : L"Secondary window",
                      detailRect, RGB(148, 163, 184), detailFont);
        y += 38;
    }

    DeleteObject(titleFont);
    DeleteObject(detailFont);
    DeleteObject(iconFont);
}

LRESULT CALLBACK CodexHoverWindowProc(HWND window,
                                      UINT message,
                                      WPARAM wParam,
                                      LPARAM lParam) {
    switch (message) {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(window, &ps);
            RECT rect{};
            GetClientRect(window, &rect);
            DrawCodexHoverPopup(dc, rect);
            EndPaint(window, &ps);
            return 0;
        }

        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_DESTROY:
            if (g_codexHoverWindow == window) {
                g_codexHoverWindow = nullptr;
            }
            return 0;
    }

    return DefWindowProc(window, message, wParam, lParam);
}

RECT CalculateCodexHoverRect(int width, int height) {
    HWND taskbar = FindCurrentProcessTaskbarWindow();
    RECT taskbarRect{};
    if (!taskbar || !GetWindowRect(taskbar, &taskbarRect)) {
        SystemParametersInfo(SPI_GETWORKAREA, 0, &taskbarRect, 0);
        taskbarRect.top = taskbarRect.bottom - 48;
    }

    HMONITOR monitor = MonitorFromRect(&taskbarRect, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitorInfo{};
    monitorInfo.cbSize = sizeof(monitorInfo);
    GetMonitorInfo(monitor, &monitorInfo);

    int x = taskbarRect.right - 540;
    int y = taskbarRect.top - height - 10;
    if (taskbarRect.top <= monitorInfo.rcMonitor.top + 4) {
        y = taskbarRect.bottom + 10;
    }

    x = std::max<int>(monitorInfo.rcWork.left + 8,
                      std::min<int>(x, monitorInfo.rcWork.right - width - 8));
    y = std::max<int>(monitorInfo.rcWork.top + 8,
                      std::min<int>(y, monitorInfo.rcWork.bottom - height - 8));
    return RECT{x, y, x + width, y + height};
}

void HideCodexHoverPopup() {
    if (g_codexHoverWindow && IsWindow(g_codexHoverWindow)) {
        DestroyWindow(g_codexHoverWindow);
    }
    g_codexHoverWindow = nullptr;
}

void ShowCodexHoverPopup() {
    try {
        g_codexHoverTitles = GetCodexIdeProjectTitles();
        if (g_codexHoverTitles.size() <= 1) {
            HideCodexHoverPopup();
            return;
        }

        if (g_codexHoverWindow && IsWindow(g_codexHoverWindow)) {
            DestroyWindow(g_codexHoverWindow);
        }

        constexpr PCWSTR className = L"TaskbarWidgetsCodexHoverPopup";
        static bool classRegistered = false;
        if (!classRegistered) {
            WNDCLASS windowClass{};
            windowClass.lpfnWndProc = CodexHoverWindowProc;
            windowClass.hInstance = g_hookModule ? g_hookModule : GetModuleHandle(nullptr);
            windowClass.lpszClassName = className;
            windowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
            if (!RegisterClass(&windowClass) &&
                GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
                Wh_Log(L"RegisterClass failed for codex hover popup: %u",
                       GetLastError());
                return;
            }
            classRegistered = true;
        }

        int width = 292;
        int rows = static_cast<int>(std::min<size_t>(g_codexHoverTitles.size(), 5));
        int height = 42 + rows * 38 + 8;
        RECT popupRect = CalculateCodexHoverRect(width, height);
        g_codexHoverWindow = CreateWindowEx(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            className, L"TaskbarWidgets Codex Hover", WS_POPUP,
            popupRect.left, popupRect.top, width, height,
            FindCurrentProcessTaskbarWindow(), nullptr,
            g_hookModule ? g_hookModule : GetModuleHandle(nullptr), nullptr);
        if (!g_codexHoverWindow) {
            Wh_Log(L"CreateWindowEx failed for codex hover popup: %u",
                   GetLastError());
            return;
        }

        SetWindowPos(g_codexHoverWindow, HWND_TOPMOST, popupRect.left,
                     popupRect.top, width, height,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        InvalidateRect(g_codexHoverWindow, nullptr, TRUE);
    } catch (...) {
        Wh_Log(L"ShowCodexHoverPopup failed");
    }
}

void DrawAccountMenuPopup(HDC dc, RECT clientRect) {
    HBRUSH background = CreateSolidBrush(RGB(31, 35, 42));
    FillRect(dc, &clientRect, background);
    DeleteObject(background);

    SetBkMode(dc, TRANSPARENT);

    HFONT titleFont = CreateFontW(
        -13, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT detailFont = CreateFontW(
        -12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT iconFont = CreateFontW(
        -14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe MDL2 Assets");

    constexpr int width = 336;
    constexpr int padding = 10;
    constexpr int headerHeight = 46;
    constexpr int accountHeight = 56;
    constexpr int actionHeight = 36;

    RECT titleRect{padding + 4, 7, width - 54, 26};
    RECT subtitleRect{padding + 4, 25, width - 54, 42};
    RECT settingsRect{width - 44, 8, width - 10, 40};
    if (g_accountMenuHoveredIndex == 0) {
        HBRUSH hoverBrush = CreateSolidBrush(RGB(43, 50, 60));
        FillRect(dc, &settingsRect, hoverBrush);
        DeleteObject(hoverBrush);
    }

    DrawPopupText(dc, L"TaskbarWidgets", titleRect, RGB(248, 250, 252),
                  titleFont);
    DrawPopupText(dc, L"Widget library and Codex accounts", subtitleRect,
                  RGB(148, 163, 184), detailFont);
    DrawPopupText(dc, L"\xE713", settingsRect, RGB(203, 213, 225), iconFont,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    RECT headerSeparator{padding + 4, headerHeight - 1, width - padding - 4,
                         headerHeight};
    HBRUSH headerSeparatorBrush = CreateSolidBrush(RGB(62, 70, 82));
    FillRect(dc, &headerSeparator, headerSeparatorBrush);
    DeleteObject(headerSeparatorBrush);

    int y = headerHeight + 2;
    int hitIndex = 1;
    for (const auto& account : g_accountMenuAccounts) {
        RECT row{padding, y, width - padding, y + accountHeight};
        if (account.active || g_accountMenuHoveredIndex == hitIndex) {
            COLORREF rowColor = account.active ? RGB(39, 47, 58)
                                               : RGB(36, 41, 49);
            if (account.active && g_accountMenuHoveredIndex == hitIndex) {
                rowColor = RGB(45, 55, 68);
            }

            HBRUSH rowBrush = CreateSolidBrush(rowColor);
            FillRect(dc, &row, rowBrush);
            DeleteObject(rowBrush);
        }

        if (account.active) {

            RECT stripe{row.left, row.top + 6, row.left + 3, row.bottom - 6};
            HBRUSH stripeBrush = CreateSolidBrush(RGB(56, 189, 248));
            FillRect(dc, &stripe, stripeBrush);
            DeleteObject(stripeBrush);
        }

        RECT titleRect{row.left + 12, row.top + 6, row.right - 34,
                       row.top + 28};
        RECT detailRect{row.left + 12, row.top + 28, row.right - 34,
                        row.bottom - 5};
        RECT iconRect{row.right - 27, row.top, row.right - 6, row.bottom};

        DrawPopupText(dc, MakeAccountDisplayName(account), titleRect,
                      account.active ? RGB(248, 250, 252) : RGB(225, 231, 238),
                      titleFont);
        DrawPopupText(dc,
                      account.rateLimitText.empty() ? L"-- -- -- --"
                                                    : account.rateLimitText,
                      detailRect,
                      account.active ? RGB(125, 211, 252)
                                     : RGB(148, 163, 184),
                      detailFont);
        DrawPopupText(dc, account.active ? L"\xE73E" : L"\xE7C3", iconRect,
                      account.active ? RGB(56, 189, 248)
                                     : RGB(100, 116, 139),
                      iconFont, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        y += accountHeight;
        ++hitIndex;
    }

    RECT separator{padding + 4, y + 5, width - padding - 4, y + 6};
    HBRUSH separatorBrush = CreateSolidBrush(RGB(62, 70, 82));
    FillRect(dc, &separator, separatorBrush);
    DeleteObject(separatorBrush);
    y += 12;

    struct ActionRow {
        PCWSTR glyph;
        PCWSTR label;
    };
    bool autoStartEnabled = false;
    for (const auto& account : g_accountMenuAccounts) {
        if (account.active) {
            autoStartEnabled = account.autoStartRateLimitWindow;
            break;
        }
    }
    const ActionRow actions[] = {
        {autoStartEnabled ? L"\xE73E" : L"\xE711",
         autoStartEnabled ? L"Auto-start quota window: On"
                          : L"Auto-start quota window: Off"},
        {L"\xE710", L"Add Codex account"},
        {L"\xE77B", L"Login active Codex account"},
        {L"\xE74D", L"Delete active Codex account"},
        {L"\xE72C", L"Restart IDE with active account"}};

    for (const auto& action : actions) {
        RECT row{padding, y, width - padding, y + actionHeight};
        if (g_accountMenuHoveredIndex == hitIndex) {
            HBRUSH hoverBrush = CreateSolidBrush(RGB(36, 41, 49));
            FillRect(dc, &row, hoverBrush);
            DeleteObject(hoverBrush);
        }

        RECT iconRect{row.left + 8, row.top, row.left + 28, row.bottom};
        RECT textRect{row.left + 36, row.top, row.right - 8, row.bottom};
        DrawPopupText(dc, action.glyph, iconRect, RGB(203, 213, 225), iconFont,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        DrawPopupText(dc, action.label, textRect, RGB(241, 245, 249), detailFont);
        y += actionHeight;
        ++hitIndex;
    }

    DeleteObject(titleFont);
    DeleteObject(detailFont);
    DeleteObject(iconFont);
}

void RebuildAccountMenuHitItems(int width) {
    g_accountMenuHitItems.clear();
    constexpr int padding = 10;
    constexpr int headerHeight = 46;
    constexpr int accountHeight = 56;
    constexpr int actionHeight = 36;

    g_accountMenuHitItems.push_back(AccountMenuHitItem{
        .rect = RECT{width - 44, 8, width - 10, 40},
        .command = L"__openWidgetLibrary",
    });

    int y = headerHeight + 2;
    for (const auto& account : g_accountMenuAccounts) {
        g_accountMenuHitItems.push_back(AccountMenuHitItem{
            .rect = RECT{padding, y, width - padding, y + accountHeight},
            .command = L"switchAccount",
            .accountId = account.id,
        });
        y += accountHeight;
    }

    y += 12;
    std::wstring activeAccountId;
    for (const auto& account : g_accountMenuAccounts) {
        if (account.active) {
            activeAccountId = account.id;
            break;
        }
    }

    constexpr PCWSTR commands[] = {
        L"toggleAutoStartRateLimitWindow",
        L"addAccount",
        L"loginActiveAccount",
        L"deleteAccount",
        L"restartIde"};
    for (PCWSTR command : commands) {
        std::wstring accountId;
        if (_wcsicmp(command, L"deleteAccount") == 0 ||
            _wcsicmp(command, L"toggleAutoStartRateLimitWindow") == 0) {
            accountId = activeAccountId;
        }
        g_accountMenuHitItems.push_back(AccountMenuHitItem{
            .rect = RECT{padding, y, width - padding, y + actionHeight},
            .command = command,
            .accountId = accountId,
        });
        y += actionHeight;
    }
}

int HitTestAccountMenuItem(POINT point) {
    for (size_t i = 0; i < g_accountMenuHitItems.size(); ++i) {
        if (PtInRect(&g_accountMenuHitItems[i].rect, point)) {
            return static_cast<int>(i);
        }
    }

    return -1;
}

LRESULT CALLBACK AccountMenuWindowProc(HWND window,
                                       UINT message,
                                       WPARAM wParam,
                                       LPARAM lParam) {
    switch (message) {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(window, &ps);
            RECT rect{};
            GetClientRect(window, &rect);
            DrawAccountMenuPopup(dc, rect);
            EndPaint(window, &ps);
            return 0;
        }

        case WM_MOUSEMOVE: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            int hoveredIndex = HitTestAccountMenuItem(point);
            if (hoveredIndex != g_accountMenuHoveredIndex) {
                g_accountMenuHoveredIndex = hoveredIndex;
                InvalidateRect(window, nullptr, FALSE);

                TRACKMOUSEEVENT track{};
                track.cbSize = sizeof(track);
                track.dwFlags = TME_LEAVE;
                track.hwndTrack = window;
                TrackMouseEvent(&track);
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            if (g_accountMenuHoveredIndex != -1) {
                g_accountMenuHoveredIndex = -1;
                InvalidateRect(window, nullptr, FALSE);
            }
            return 0;

        case WM_LBUTTONUP: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            int hitIndex = HitTestAccountMenuItem(point);
            if (hitIndex >= 0 &&
                hitIndex < static_cast<int>(g_accountMenuHitItems.size())) {
                const auto& item = g_accountMenuHitItems[hitIndex];
                if (item.command == L"__openWidgetLibrary") {
                    DestroyWindow(window);
                    ShowWidgetLibraryWindow();
                    return 0;
                }

                WriteTaskbarWidgetsCommand(item.command, item.accountId);
                DestroyWindow(window);
                return 0;
            }
            return 0;
        }

        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            RECT client{};
            GetClientRect(window, &client);
            if (!PtInRect(&client, point)) {
                DestroyWindow(window);
            }
            return 0;
        }

        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE) {
                DestroyWindow(window);
            }
            return 0;

        case WM_KILLFOCUS:
            DestroyWindow(window);
            return 0;

        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_CANCELMODE:
            DestroyWindow(window);
            return 0;

        case WM_CAPTURECHANGED:
            if (g_accountMenuWindow == window &&
                reinterpret_cast<HWND>(lParam) != window) {
                DestroyWindow(window);
            }
            return 0;

        case WM_DESTROY:
            if (g_accountMenuWindow == window) {
                g_accountMenuWindow = nullptr;
            }
            if (GetCapture() == window) {
                ReleaseCapture();
            }
            g_accountMenuHoveredIndex = -1;
            return 0;
    }

    return DefWindowProc(window, message, wParam, lParam);
}

RECT CalculateAccountMenuRect(int width, int height) {
    HWND taskbar = FindCurrentProcessTaskbarWindow();
    RECT taskbarRect{};
    if (!taskbar || !GetWindowRect(taskbar, &taskbarRect)) {
        SystemParametersInfo(SPI_GETWORKAREA, 0, &taskbarRect, 0);
        taskbarRect.top = taskbarRect.bottom - 48;
    }

    HMONITOR monitor = MonitorFromRect(&taskbarRect, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitorInfo{};
    monitorInfo.cbSize = sizeof(monitorInfo);
    GetMonitorInfo(monitor, &monitorInfo);

    POINT anchor{};
    if (!GetCursorPos(&anchor)) {
        anchor.x = taskbarRect.right - 220;
        anchor.y = taskbarRect.top + ((taskbarRect.bottom - taskbarRect.top) / 2);
    }

    int x = anchor.x - (width / 2);
    int y = taskbarRect.top - height - 8;
    bool horizontalTaskbar =
        (taskbarRect.right - taskbarRect.left) >=
        (taskbarRect.bottom - taskbarRect.top);
    if (horizontalTaskbar) {
        if (taskbarRect.top <= monitorInfo.rcMonitor.top + 4) {
            y = taskbarRect.bottom + 8;
        }
    } else {
        y = anchor.y - (height / 2);
        if (taskbarRect.left <= monitorInfo.rcMonitor.left + 4) {
            x = taskbarRect.right + 8;
        } else {
            x = taskbarRect.left - width - 8;
        }
    }

    x = std::max<int>(monitorInfo.rcWork.left + 8,
                      std::min<int>(x, monitorInfo.rcWork.right - width - 8));
    y = std::max<int>(monitorInfo.rcWork.top + 8,
                      std::min<int>(y, monitorInfo.rcWork.bottom - height - 8));

    return RECT{x, y, x + width, y + height};
}

void ShowAccountMenu(wux::FrameworkElement const& root) {
    try {
        (void)root;

        if (g_accountMenuWindow && IsWindow(g_accountMenuWindow)) {
            DestroyWindow(g_accountMenuWindow);
            return;
        }

        g_accountMenuAccounts = ReadCodexAccounts();
        if (g_accountMenuAccounts.empty()) {
            g_accountMenuAccounts.push_back(
                {L"default", L"Default", L"", L"", false, true});
        }
        constexpr int width = 336;
        int height = 58 + static_cast<int>(g_accountMenuAccounts.size()) * 56 +
                     12 + 5 * 36 + 10;
        RebuildAccountMenuHitItems(width);

        constexpr PCWSTR className = L"TaskbarWidgetsAccountMenuPopup";
        static bool classRegistered = false;
        if (!classRegistered) {
            WNDCLASS windowClass{};
            windowClass.lpfnWndProc = AccountMenuWindowProc;
            windowClass.hInstance = g_hookModule ? g_hookModule : GetModuleHandle(nullptr);
            windowClass.lpszClassName = className;
            windowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
            if (!RegisterClass(&windowClass) &&
                GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
                Wh_Log(L"RegisterClass failed for account menu popup: %u",
                       GetLastError());
                return;
            }
            classRegistered = true;
        }

        RECT popupRect = CalculateAccountMenuRect(width, height);
        g_accountMenuWindow = CreateWindowEx(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            className, L"TaskbarWidgets Accounts", WS_POPUP,
            popupRect.left, popupRect.top, width, height,
            FindCurrentProcessTaskbarWindow(), nullptr,
            g_hookModule ? g_hookModule : GetModuleHandle(nullptr), nullptr);
        if (!g_accountMenuWindow) {
            Wh_Log(L"CreateWindowEx failed for account menu popup: %u",
                   GetLastError());
            return;
        }

        SetWindowPos(g_accountMenuWindow, HWND_TOPMOST, popupRect.left,
                     popupRect.top, width, height,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        SetCapture(g_accountMenuWindow);
        InvalidateRect(g_accountMenuWindow, nullptr, TRUE);
        Wh_Log(L"Account menu popup shown at %d,%d %dx%d",
               popupRect.left, popupRect.top, width, height);
    } catch (winrt::hresult_error const& ex) {
        Wh_Log(L"ShowAccountMenu failed: 0x%08X %s", ex.code(),
               ex.message().c_str());
    } catch (...) {
        Wh_Log(L"ShowAccountMenu failed with unknown exception");
    }
}

void DrawFilledRoundRect(HDC dc,
                         RECT rect,
                         int radius,
                         COLORREF fill,
                         COLORREF border) {
    HBRUSH brush = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius, radius);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(pen);
    DeleteObject(brush);
}

RECT GetWidgetLibraryCardRect(int index, int width) {
    int contentLeft = width >= 820 ? 284 : 24;
    int contentRight = width - 28;
    int gap = 22;
    int cardWidth = width >= 1080 ? 360 : contentRight - contentLeft;
    int cardHeight = 150;
    int columns = width >= 1080 ? 2 : 1;
    int x = contentLeft + (index % columns) * (cardWidth + gap);
    int y = 150 + (index / columns) * (cardHeight + gap);

    return RECT{x, y, x + cardWidth, y + cardHeight};
}

void RebuildWidgetLibraryHitItems(int width, int height) {
    g_widgetLibraryHitItems.clear();
    g_widgetLibraryHitItems.push_back(WidgetLibraryHitItem{
        .rect = RECT{width - 62, 24, width - 24, 62},
        .command = L"__close",
    });
    g_widgetLibraryHitItems.push_back(WidgetLibraryHitItem{
        .rect = GetWidgetLibraryCardRect(0, width),
        .command = L"selectWidgetDesign",
        .designId = L"codex-status",
    });
    g_widgetLibraryHitItems.push_back(WidgetLibraryHitItem{
        .rect = GetWidgetLibraryCardRect(1, width),
        .command = L"selectWidgetDesign",
        .designId = L"weather-static",
    });
    g_widgetLibraryHitItems.push_back(WidgetLibraryHitItem{
        .rect = GetWidgetLibraryCardRect(2, width),
        .command = L"selectWidgetDesign",
        .designId = L"steam-download",
    });
    g_widgetLibraryHitItems.push_back(WidgetLibraryHitItem{
        .rect = GetWidgetLibraryCardRect(3, width),
        .command = L"addWidgetLibrary",
    });
}

int HitTestWidgetLibraryItem(POINT point) {
    for (size_t i = 0; i < g_widgetLibraryHitItems.size(); ++i) {
        if (PtInRect(&g_widgetLibraryHitItems[i].rect, point)) {
            return static_cast<int>(i);
        }
    }

    return -1;
}

void DrawWidgetLibraryCard(HDC dc,
                           RECT card,
                           PCWSTR glyph,
                           PCWSTR title,
                           PCWSTR subtitle,
                           PCWSTR detail,
                           bool selected,
                           bool hovered,
                           HFONT titleFont,
                           HFONT detailFont,
                           HFONT smallFont,
                           HFONT iconFont,
                           COLORREF accent) {
    COLORREF fill = selected ? RGB(31, 43, 56)
                             : hovered ? RGB(29, 35, 45) : RGB(24, 29, 38);
    COLORREF border = selected ? accent : RGB(48, 57, 72);
    DrawFilledRoundRect(dc, card, 18, fill, border);

    RECT stripe{card.left + 18, card.top + 18, card.left + 22, card.bottom - 18};
    HBRUSH stripeBrush = CreateSolidBrush(accent);
    FillRect(dc, &stripe, stripeBrush);
    DeleteObject(stripeBrush);

    RECT iconRect{card.left + 38, card.top + 28, card.left + 76, card.top + 68};
    DrawPopupText(dc, glyph, iconRect, accent, iconFont,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    RECT titleRect{card.left + 88, card.top + 24, card.right - 24, card.top + 52};
    RECT subtitleRect{card.left + 88, card.top + 53, card.right - 24,
                      card.top + 78};
    RECT detailRect{card.left + 28, card.bottom - 46, card.right - 28,
                    card.bottom - 18};
    DrawPopupText(dc, title, titleRect, RGB(248, 250, 252), titleFont);
    DrawPopupText(dc, subtitle, subtitleRect, RGB(148, 163, 184), detailFont);
    DrawPopupText(dc, detail, detailRect, RGB(203, 213, 225), smallFont);

    if (selected) {
        RECT badge{card.right - 92, card.top + 18, card.right - 20, card.top + 42};
        DrawFilledRoundRect(dc, badge, 12, RGB(15, 118, 110), RGB(20, 184, 166));
        DrawPopupText(dc, L"ACTIVE", badge, RGB(236, 253, 245), smallFont,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
}

void DrawWidgetLibraryWindow(HDC dc, RECT clientRect) {
    HBRUSH background = CreateSolidBrush(RGB(13, 17, 23));
    FillRect(dc, &clientRect, background);
    DeleteObject(background);
    SetBkMode(dc, TRANSPARENT);

    HFONT heroFont = CreateFontW(
        -30, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT titleFont = CreateFontW(
        -18, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT detailFont = CreateFontW(
        -13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT smallFont = CreateFontW(
        -11, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT iconFont = CreateFontW(
        -24, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe MDL2 Assets");
    HFONT navIconFont = CreateFontW(
        -18, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe MDL2 Assets");

    int width = clientRect.right - clientRect.left;
    int height = clientRect.bottom - clientRect.top;
    bool wide = width >= 820;
    std::wstring activeDesign = ReadActiveWidgetDesign();

    if (wide) {
        RECT sidebar{0, 0, 248, height};
        HBRUSH sidebarBrush = CreateSolidBrush(RGB(18, 23, 31));
        FillRect(dc, &sidebar, sidebarBrush);
        DeleteObject(sidebarBrush);

        RECT brand{28, 30, 220, 60};
        RECT nav1{28, 104, 220, 138};
        RECT nav2{28, 146, 220, 180};
        DrawPopupText(dc, L"TaskbarWidgets", brand, RGB(248, 250, 252), titleFont);
        DrawFilledRoundRect(dc, nav1, 12, RGB(30, 41, 59), RGB(51, 65, 85));
        DrawPopupText(dc, L"\xE8A5", RECT{nav1.left + 12, nav1.top, nav1.left + 38, nav1.bottom},
                      RGB(56, 189, 248), navIconFont,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        DrawPopupText(dc, L"Widget library",
                      RECT{nav1.left + 46, nav1.top, nav1.right - 10, nav1.bottom},
                      RGB(248, 250, 252), detailFont);
        DrawPopupText(dc, L"\xE713", RECT{nav2.left + 12, nav2.top, nav2.left + 38, nav2.bottom},
                      RGB(148, 163, 184), navIconFont,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        DrawPopupText(dc, L"Design settings",
                      RECT{nav2.left + 46, nav2.top, nav2.right - 10, nav2.bottom},
                      RGB(148, 163, 184), detailFont);
    }

    RECT closeRect{width - 62, 24, width - 24, 62};
    if (g_widgetLibraryHoveredIndex == 0) {
        DrawFilledRoundRect(dc, closeRect, 12, RGB(35, 42, 52), RGB(58, 68, 82));
    }
    DrawPopupText(dc, L"\xE711", closeRect, RGB(203, 213, 225), navIconFont,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    int contentLeft = wide ? 284 : 24;
    RECT hero{contentLeft, 30, width - 90, 72};
    RECT sub{contentLeft, 76, width - 90, 104};
    DrawPopupText(dc, L"Widget Library", hero, RGB(248, 250, 252), heroFont);
    DrawPopupText(dc,
                  L"Pick one taskbar design. New design packs will live here.",
                  sub, RGB(148, 163, 184), detailFont);

    DrawWidgetLibraryCard(
        dc, GetWidgetLibraryCardRect(0, width), L"\xE950", L"Codex Status",
        L"Codex CLI / VS Code / Antigravity status",
        L"Rate limit, reset, weekly quota, 30-day token metrics",
        activeDesign == L"codex-status", g_widgetLibraryHoveredIndex == 1,
        titleFont, detailFont, smallFont, iconFont, RGB(56, 189, 248));
    DrawWidgetLibraryCard(
        dc, GetWidgetLibraryCardRect(1, width), L"\xE706", L"Static Weather",
        L"Simple test design with fixed weather values",
        L"Istanbul 24 C, static condition, humidity placeholder",
        activeDesign == L"weather-static", g_widgetLibraryHoveredIndex == 2,
        titleFont, detailFont, smallFont, iconFont, RGB(248, 197, 85));
    DrawWidgetLibraryCard(
        dc, GetWidgetLibraryCardRect(2, width), L"\xE896", L"Steam Downloads",
        L"Active Steam download with capsule art and ETA",
        L"Game title, progress, speed, and remaining time",
        activeDesign == L"steam-download", g_widgetLibraryHoveredIndex == 3,
        titleFont, detailFont, smallFont, iconFont, RGB(102, 192, 244));
    DrawWidgetLibraryCard(
        dc, GetWidgetLibraryCardRect(3, width), L"\xE710", L"Add Library",
        L"Reserved for importing your future native design packs",
        L"Design pack loading is the next layer; this action is queued.",
        false, g_widgetLibraryHoveredIndex == 4, titleFont, detailFont,
        smallFont, iconFont, RGB(94, 234, 212));

    DeleteObject(heroFont);
    DeleteObject(titleFont);
    DeleteObject(detailFont);
    DeleteObject(smallFont);
    DeleteObject(iconFont);
    DeleteObject(navIconFont);
}

LRESULT CALLBACK WidgetLibraryWindowProc(HWND window,
                                         UINT message,
                                         WPARAM wParam,
                                         LPARAM lParam) {
    switch (message) {
        case WM_ERASEBKGND:
            return 1;

        case WM_SIZE: {
            RECT rect{};
            GetClientRect(window, &rect);
            RebuildWidgetLibraryHitItems(rect.right - rect.left,
                                         rect.bottom - rect.top);
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(window, &ps);
            RECT rect{};
            GetClientRect(window, &rect);
            DrawWidgetLibraryWindow(dc, rect);
            EndPaint(window, &ps);
            return 0;
        }

        case WM_MOUSEMOVE: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            int hoveredIndex = HitTestWidgetLibraryItem(point);
            if (hoveredIndex != g_widgetLibraryHoveredIndex) {
                g_widgetLibraryHoveredIndex = hoveredIndex;
                InvalidateRect(window, nullptr, FALSE);

                TRACKMOUSEEVENT track{};
                track.cbSize = sizeof(track);
                track.dwFlags = TME_LEAVE;
                track.hwndTrack = window;
                TrackMouseEvent(&track);
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            if (g_widgetLibraryHoveredIndex != -1) {
                g_widgetLibraryHoveredIndex = -1;
                InvalidateRect(window, nullptr, FALSE);
            }
            return 0;

        case WM_LBUTTONUP: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            int hitIndex = HitTestWidgetLibraryItem(point);
            if (hitIndex >= 0 &&
                hitIndex < static_cast<int>(g_widgetLibraryHitItems.size())) {
                const auto& item = g_widgetLibraryHitItems[hitIndex];
                if (item.command == L"__close") {
                    DestroyWindow(window);
                    return 0;
                }

                if (item.command == L"selectWidgetDesign") {
                    if (WriteActiveWidgetDesign(item.designId)) {
                        RefreshInsertedTaskbarWidgetsRoots();
                        InvalidateRect(window, nullptr, FALSE);
                    }
                    return 0;
                }

                if (item.command == L"addWidgetLibrary") {
                    WriteTaskbarWidgetsCommand(item.command);
                    InvalidateRect(window, nullptr, FALSE);
                    return 0;
                }
            }
            return 0;
        }

        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                DestroyWindow(window);
                return 0;
            }
            break;

        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_CANCELMODE:
            DestroyWindow(window);
            return 0;

        case WM_CAPTURECHANGED:
            if (g_widgetLibraryWindow == window &&
                reinterpret_cast<HWND>(lParam) != window) {
                DestroyWindow(window);
            }
            return 0;

        case WM_DESTROY:
            if (g_widgetLibraryWindow == window) {
                g_widgetLibraryWindow = nullptr;
            }
            if (GetCapture() == window) {
                ReleaseCapture();
            }
            g_widgetLibraryHoveredIndex = -1;
            g_widgetLibraryHitItems.clear();
            return 0;
    }

    return DefWindowProc(window, message, wParam, lParam);
}

RECT CalculateWidgetLibraryRect() {
    HWND taskbar = FindCurrentProcessTaskbarWindow();
    RECT anchor{};
    if (!taskbar || !GetWindowRect(taskbar, &anchor)) {
        SystemParametersInfo(SPI_GETWORKAREA, 0, &anchor, 0);
    }

    HMONITOR monitor = MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitorInfo{};
    monitorInfo.cbSize = sizeof(monitorInfo);
    GetMonitorInfo(monitor, &monitorInfo);
    return monitorInfo.rcWork;
}

void ShowWidgetLibraryWindow() {
    WriteTaskbarWidgetsCommand(L"openSettings");
    Wh_Log(L"Settings app open command queued");
}

bool ExtractJsonDouble(const std::string& json, const char* key, double& value) {
    std::string pattern = "\"";
    pattern += key;
    pattern += "\":";

    size_t keyPos = json.find(pattern);
    if (keyPos == std::string::npos) {
        return false;
    }

    size_t start = json.find_first_not_of(" \t\r\n", keyPos + pattern.size());
    if (start == std::string::npos || json.compare(start, 4, "null") == 0) {
        return false;
    }

    char* end = nullptr;
    value = strtod(json.c_str() + start, &end);
    return end && end != json.c_str() + start;
}

bool ExtractJsonInt64(const std::string& json, const char* key, long long& value) {
    double number = 0;
    if (!ExtractJsonDouble(json, key, number)) {
        return false;
    }

    value = static_cast<long long>(number);
    return true;
}

struct CodexStatusSnapshot {
    bool loaded{};
    std::wstring status = L"WAIT";
    std::wstring planType = L"--";
    long long updatedAtUnix = 0;
    double primaryUsedPercent = -1;
    double secondaryUsedPercent = -1;
    long long primaryWindowMins = 0;
    long long primaryResetsAtUnix = 0;
    long long secondaryResetsAtUnix = 0;
    long long tokens30d = 0;
    long long threadCount30d = 0;
    std::wstring taskState = L"IDLE";
    std::wstring taskLabel = L"IDLE";
    std::wstring taskTitle;
    std::wstring taskSource = L"Codex";
    std::wstring taskProject;
    long long taskUpdatedAtUnix = 0;
};

CodexStatusSnapshot ReadCodexStatusSnapshot() {
    CodexStatusSnapshot snapshot;
    std::string json = ReadUtf8File(GetCodexStatusPath());
    if (json.empty()) {
        return snapshot;
    }

    snapshot.loaded = true;
    ExtractJsonInt64(json, "updatedAtUnix", snapshot.updatedAtUnix);
    ExtractJsonString(json, "status", snapshot.status);
    ExtractJsonString(json, "planType", snapshot.planType);
    ExtractJsonDouble(json, "primaryUsedPercent", snapshot.primaryUsedPercent);
    ExtractJsonDouble(json, "secondaryUsedPercent",
                      snapshot.secondaryUsedPercent);
    ExtractJsonInt64(json, "primaryWindowMins",
                     snapshot.primaryWindowMins);
    ExtractJsonInt64(json, "primaryResetsAtUnix",
                     snapshot.primaryResetsAtUnix);
    ExtractJsonInt64(json, "secondaryResetsAtUnix",
                     snapshot.secondaryResetsAtUnix);
    ExtractJsonInt64(json, "tokens30d", snapshot.tokens30d);
    ExtractJsonInt64(json, "threadCount30d", snapshot.threadCount30d);
    ExtractJsonString(json, "taskState", snapshot.taskState);
    ExtractJsonString(json, "taskLabel", snapshot.taskLabel);
    ExtractJsonString(json, "taskTitle", snapshot.taskTitle);
    ExtractJsonString(json, "taskSource", snapshot.taskSource);
    ExtractJsonString(json, "taskProject", snapshot.taskProject);
    ExtractJsonInt64(json, "taskUpdatedAtUnix", snapshot.taskUpdatedAtUnix);
    return snapshot;
}

struct WeatherDaySnapshot {
    std::wstring label = L"--";
    int weatherCode = 3;
    double max = 0;
    double min = 0;
};

struct WeatherSnapshot {
    bool loaded{};
    long long updatedAtUnix = 0;
    std::wstring location;
    double temperature = 0;
    double apparentTemperature = 0;
    double humidity = 0;
    int weatherCode = 3;
    double windSpeed = 0;
    std::vector<WeatherDaySnapshot> days;
};

std::wstring WeatherIconAsset(int code) {
    if (code == 0) {
        return L"weather\\sun.png";
    }
    if (code == 1 || code == 2) {
        return L"weather\\partly.png";
    }
    if (code == 3) {
        return L"weather\\cloud.png";
    }
    if (code == 45 || code == 48) {
        return L"weather\\fog.png";
    }
    if (code >= 51 && code <= 57) {
        return L"weather\\drizzle.png";
    }
    if ((code >= 61 && code <= 65) || (code >= 80 && code <= 82)) {
        return L"weather\\rain.png";
    }
    if (code >= 71 && code <= 77) {
        return L"weather\\snow.png";
    }
    if (code >= 95) {
        return L"weather\\thunder.png";
    }

    return L"weather\\cloud.png";
}

std::wstring WeatherDescription(int code) {
    if (code == 0) {
        return L"Sunny";
    }
    if (code == 1 || code == 2) {
        return L"Partly cloudy";
    }
    if (code == 3) {
        return L"Cloudy";
    }
    if (code == 45 || code == 48) {
        return L"Fog";
    }
    if ((code >= 51 && code <= 57) || (code >= 61 && code <= 65) ||
        (code >= 80 && code <= 82)) {
        return L"Rain";
    }
    if (code >= 71 && code <= 77) {
        return L"Snow";
    }
    if (code >= 95) {
        return L"Thunderstorm";
    }

    return L"Weather";
}

std::wstring FormatWeatherDate(long long unixTime, const std::wstring& clock) {
    if (clock == L"hidden" || unixTime <= 0) {
        return {};
    }
    FILETIME fileTime{};
    ULONGLONG value =
        (static_cast<ULONGLONG>(unixTime) * 10000000ULL) + 116444736000000000ULL;
    fileTime.dwLowDateTime = static_cast<DWORD>(value);
    fileTime.dwHighDateTime = static_cast<DWORD>(value >> 32);

    SYSTEMTIME utc{};
    SYSTEMTIME local{};
    FileTimeToSystemTime(&fileTime, &utc);
    SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local);

    WCHAR buffer[32]{};
    if (clock == L"12h") {
        const auto hour = local.wHour % 12 == 0 ? 12 : local.wHour % 12;
        swprintf_s(buffer, L"%u:%02u %ls • %02u/%02u", hour, local.wMinute,
                   local.wHour < 12 ? L"AM" : L"PM", local.wDay, local.wMonth);
    } else {
        swprintf_s(buffer, L"%02u:%02u • %02u/%02u", local.wHour, local.wMinute,
                   local.wDay, local.wMonth);
    }
    return buffer;
}

std::wstring FormatMediaPosition(long long seconds) {
    long long clamped = std::clamp(seconds, 0LL, 99LL * 60LL + 59LL);
    WCHAR buffer[16]{};
    swprintf_s(buffer, L"%02lld.%02lld", clamped / 60, clamped % 60);
    return buffer;
}

WeatherSnapshot ReadWeatherSnapshot(const WidgetInstanceRuntime& widget) {
    WeatherSnapshot snapshot;
    std::string json = ReadUtf8File(GetWeatherStatusPath(widget.instanceId));
    std::wstring requestedCity;
    if (!ExtractJsonBool(json, "loaded", snapshot.loaded) || !snapshot.loaded ||
        (ExtractJsonString(json, "requestedCity", requestedCity) &&
         _wcsicmp(requestedCity.c_str(), widget.weatherCity.c_str()) != 0)) {
        snapshot.loaded = false;
        return snapshot;
    }

    ExtractJsonInt64(json, "updatedAtUnix", snapshot.updatedAtUnix);
    ExtractJsonString(json, "location", snapshot.location);
    ExtractJsonDouble(json, "temperature", snapshot.temperature);
    ExtractJsonDouble(json, "apparentTemperature",
                      snapshot.apparentTemperature);
    ExtractJsonDouble(json, "humidity", snapshot.humidity);
    ExtractJsonDouble(json, "windSpeed", snapshot.windSpeed);

    long long weatherCode = 0;
    if (ExtractJsonInt64(json, "weatherCode", weatherCode)) {
        snapshot.weatherCode = static_cast<int>(weatherCode);
    }

    size_t daysKey = json.find("\"days\"");
    size_t arrayStart = daysKey == std::string::npos
                            ? std::string::npos
                            : json.find('[', daysKey);
    size_t arrayEnd = arrayStart == std::string::npos
                          ? std::string::npos
                          : json.find(']', arrayStart);
    if (arrayStart != std::string::npos && arrayEnd != std::string::npos) {
        size_t cursor = arrayStart;
        while (cursor < arrayEnd && snapshot.days.size() < 7) {
            size_t objectStart = json.find('{', cursor);
            if (objectStart == std::string::npos || objectStart >= arrayEnd) {
                break;
            }

            size_t objectEnd = json.find('}', objectStart);
            if (objectEnd == std::string::npos || objectEnd > arrayEnd) {
                break;
            }

            std::string object = json.substr(objectStart, objectEnd - objectStart + 1);
            WeatherDaySnapshot day;
            ExtractJsonString(object, "label", day.label);
            ExtractJsonDouble(object, "max", day.max);
            ExtractJsonDouble(object, "min", day.min);
            long long dayCode = 0;
            if (ExtractJsonInt64(object, "weatherCode", dayCode)) {
                day.weatherCode = static_cast<int>(dayCode);
            }
            snapshot.days.push_back(day);
            cursor = objectEnd + 1;
        }
    }

    return snapshot;
}

struct DiscordVoiceUserSnapshot {
    std::wstring id;
    std::wstring displayName;
    std::wstring avatarPath;
    std::wstring animatedAvatarPath;
    bool speaking{};
    bool muted{};
    bool deafened{};
};

struct DiscordVoiceSnapshot {
    bool loaded{};
    bool connected{};
    std::wstring status = L"Discord";
    std::wstring channelName;
    std::vector<DiscordVoiceUserSnapshot> users;
};

DiscordVoiceSnapshot ReadDiscordVoiceSnapshot() {
    DiscordVoiceSnapshot snapshot;
    std::string json = ReadUtf8File(GetDiscordStatusPath());
    if (json.empty()) {
        return snapshot;
    }

    snapshot.loaded = true;
    ExtractJsonBool(json, "connected", snapshot.connected);
    ExtractJsonString(json, "status", snapshot.status);
    ExtractJsonString(json, "channelName", snapshot.channelName);

    size_t usersKey = json.find("\"users\"");
    size_t arrayStart = usersKey == std::string::npos
                            ? std::string::npos
                            : json.find('[', usersKey);
    size_t arrayEnd = arrayStart == std::string::npos
                          ? std::string::npos
                          : json.find(']', arrayStart);
    if (arrayStart != std::string::npos && arrayEnd != std::string::npos) {
        size_t cursor = arrayStart;
        while (cursor < arrayEnd && snapshot.users.size() < 5) {
            size_t objectStart = json.find('{', cursor);
            if (objectStart == std::string::npos || objectStart >= arrayEnd) {
                break;
            }

            size_t objectEnd = json.find('}', objectStart);
            if (objectEnd == std::string::npos || objectEnd > arrayEnd) {
                break;
            }

            std::string object = json.substr(objectStart, objectEnd - objectStart + 1);
            DiscordVoiceUserSnapshot user;
            ExtractJsonString(object, "id", user.id);
            ExtractJsonString(object, "displayName", user.displayName);
            ExtractJsonString(object, "avatarPath", user.avatarPath);
            ExtractJsonString(object, "animatedAvatarPath", user.animatedAvatarPath);
            ExtractJsonBool(object, "speaking", user.speaking);
            ExtractJsonBool(object, "muted", user.muted);
            ExtractJsonBool(object, "deafened", user.deafened);
            if (!user.id.empty() || !user.avatarPath.empty()) {
                snapshot.users.push_back(user);
            }
            cursor = objectEnd + 1;
        }
    }

    return snapshot;
}

struct MediaSnapshot {
    bool loaded{};
    bool active{};
    bool playing{};
    bool canToggle{};
    bool canPrevious{};
    bool canNext{};
    long long positionSeconds = 34;
    std::wstring title;
    std::wstring artist;
    std::wstring coverPath;
    std::wstring backgroundLeftColor;
    std::wstring backgroundRightColor;
    std::wstring accentColor;
    std::wstring textColor;
};

MediaSnapshot ReadMediaSnapshot() {
    MediaSnapshot snapshot;
    snapshot.coverPath = GetAssetsFolder() + L"widgets\\media_cover.png";
    std::string json = ReadUtf8File(GetMediaStatusPath());
    if (json.empty()) {
        return snapshot;
    }

    snapshot.loaded = true;
    ExtractJsonBool(json, "active", snapshot.active);
    ExtractJsonBool(json, "playing", snapshot.playing);
    ExtractJsonBool(json, "canToggle", snapshot.canToggle);
    ExtractJsonBool(json, "canPrevious", snapshot.canPrevious);
    ExtractJsonBool(json, "canNext", snapshot.canNext);
    ExtractJsonString(json, "title", snapshot.title);
    ExtractJsonString(json, "artist", snapshot.artist);
    ExtractJsonString(json, "coverPath", snapshot.coverPath);
    ExtractJsonString(json, "backgroundLeftColor", snapshot.backgroundLeftColor);
    ExtractJsonString(json, "backgroundRightColor", snapshot.backgroundRightColor);
    ExtractJsonString(json, "accentColor", snapshot.accentColor);
    ExtractJsonString(json, "textColor", snapshot.textColor);
    long long position = 0;
    if (ExtractJsonInt64(json, "positionSeconds", position)) {
        snapshot.positionSeconds = std::clamp(position, 0LL, 24LL * 60LL * 60LL);
    }

    return snapshot;
}

struct SteamDownloadSnapshot {
    bool loaded{};
    bool steamRunning{};
    bool active{};
    std::wstring title;
    std::wstring subtitle;
    std::wstring detail;
    std::wstring status;
    std::wstring coverPath;
    double progressPercent{};
    double speedMbS{};
    long long remainingSeconds{};
};

SteamDownloadSnapshot ReadSteamDownloadSnapshot() {
    SteamDownloadSnapshot snapshot;
    std::string json = ReadUtf8File(GetSteamDownloadStatusPath());
    if (json.empty()) {
        return snapshot;
    }

    snapshot.loaded = true;
    ExtractJsonBool(json, "steamRunning", snapshot.steamRunning);
    ExtractJsonBool(json, "active", snapshot.active);
    ExtractJsonString(json, "title", snapshot.title);
    ExtractJsonString(json, "subtitle", snapshot.subtitle);
    ExtractJsonString(json, "detail", snapshot.detail);
    ExtractJsonString(json, "status", snapshot.status);
    ExtractJsonString(json, "coverPath", snapshot.coverPath);
    ExtractJsonDouble(json, "progressPercent", snapshot.progressPercent);
    ExtractJsonDouble(json, "speedMbS", snapshot.speedMbS);
    ExtractJsonInt64(json, "remainingSeconds", snapshot.remainingSeconds);
    snapshot.progressPercent = std::clamp(snapshot.progressPercent, 0.0, 100.0);
    return snapshot;
}

struct CpuCoreMetricSnapshot {
    std::wstring id;
    double percent{};
    double userPercent{};
    double kernelPercent{};
};

struct SystemMetricSnapshot {
    bool loaded{};
    double totalPercent{};
    double userPercent{};
    double kernelPercent{};
    std::vector<CpuCoreMetricSnapshot> cores;
    double primaryRate{};
    double secondaryRate{};
    double primaryPercent{};
    double secondaryPercent{};
    long long receiveLinkSpeedBitsPerSecond{};
    long long sendLinkSpeedBitsPerSecond{};
    long long usedBytes{};
    long long freeBytes{};
    long long totalBytes{};
    double usedPercent{};
    std::wstring drive;
};

struct AppGroupItemSnapshot {
    std::wstring itemId;
    std::wstring label;
    std::wstring iconPath;
    std::wstring appId;
};

struct AppGroupSnapshot {
    bool loaded{};
    std::wstring instanceId = L"app-group";
    std::wstring groupName = L"Apps";
    std::wstring anchorAppKey;
    std::vector<AppGroupItemSnapshot> items;
};

struct TaskbarFoldersNativeSnapshot {
    bool loaded{};
    bool enabled{};
    long long revision{};
    std::vector<AppGroupSnapshot> folders;
};

struct TaskbarFolderDropPreviewRequest {
    bool show{};
    std::wstring sourceAppId;
    std::wstring sourceLabel;
    std::wstring targetAppId;
    std::wstring targetLabel;
    HWND targetTaskbar{};
    RECT targetRectangle{};
    POINT cursor{};
    bool ready{};
};

TaskbarFoldersNativeSnapshot ReadTaskbarFoldersSnapshot() {
    TaskbarFoldersNativeSnapshot result;
    const std::wstring path =
        GetTaskbarWidgetsPath(L"State\\taskbar-folders.json");
    std::string json = ReadUtf8File(path);
    if (json.empty() || json.size() > 256 * 1024) {
        return result;
    }

    long long schemaVersion = 0;
    std::wstring widgetId;
    std::wstring status;
    if (!ExtractJsonInt64(json, "schemaVersion", schemaVersion) ||
        schemaVersion != 1 ||
        !ExtractJsonString(json, "widgetId", widgetId) ||
        _wcsicmp(widgetId.c_str(), L"taskbar-folders") != 0 ||
        !ExtractJsonString(json, "status", status) ||
        _wcsicmp(status.c_str(), L"ok") != 0) {
        return result;
    }

    bool enabled = false;
    if (!ExtractJsonBool(json, "enabled", enabled) || !enabled) {
        result.loaded = true;
        return result;
    }
    result.enabled = true;
    ExtractJsonInt64(json, "revision", result.revision);
    for (const auto& folder : ExtractJsonObjectArray(json, "folders")) {
        if (result.folders.size() >= 24) {
            break;
        }
        AppGroupSnapshot snapshot;
        ExtractJsonString(folder, "id", snapshot.instanceId);
        if (snapshot.instanceId.empty() || snapshot.instanceId.size() > 80) {
            continue;
        }
        ExtractJsonString(folder, "name", snapshot.groupName);
        if (snapshot.groupName.empty()) {
            snapshot.groupName = L"Apps";
        } else if (snapshot.groupName.size() > 64) {
            snapshot.groupName.resize(64);
        }
        ExtractJsonString(folder, "anchorAppKey", snapshot.anchorAppKey);
        for (const auto& object : ExtractJsonObjectArray(folder, "members")) {
            if (snapshot.items.size() >= 8) {
                break;
            }
            AppGroupItemSnapshot item;
            ExtractJsonString(object, "appKey", item.itemId);
            ExtractJsonString(object, "label", item.label);
            ExtractJsonString(object, "iconPath", item.iconPath);
            ExtractJsonString(object, "appId", item.appId);
            if (item.itemId.empty() || item.itemId.size() > 80 ||
                item.label.empty() || item.label.size() > 96 ||
                item.iconPath.size() > 2048 || item.appId.empty() ||
                item.appId.size() > 512 ||
                !std::all_of(item.itemId.begin(), item.itemId.end(), [](wchar_t value) {
                    return (value >= L'a' && value <= L'z') ||
                           (value >= L'A' && value <= L'Z') ||
                           (value >= L'0' && value <= L'9') ||
                           value == L'-' || value == L'_';
                })) {
                continue;
            }
            snapshot.items.push_back(std::move(item));
        }
        const auto anchor = std::find_if(
            snapshot.items.begin(), snapshot.items.end(),
            [&snapshot](const auto& item) {
                return item.itemId == snapshot.anchorAppKey;
            });
        if (anchor != snapshot.items.end() && anchor != snapshot.items.begin()) {
            std::rotate(snapshot.items.begin(), anchor, anchor + 1);
        }
        if (snapshot.items.size() >= 2) {
            snapshot.loaded = true;
            result.folders.push_back(std::move(snapshot));
        }
    }
    result.loaded = true;
    return result;
}

AppGroupSnapshot ReadAppGroupSnapshot(
    const std::wstring& folderId = L"") {
    const auto folders = ReadTaskbarFoldersSnapshot();
    if (!folders.loaded || !folders.enabled) {
        return {};
    }
    if (folderId.empty()) {
        if (!folders.folders.empty()) {
            return folders.folders.front();
        }
        AppGroupSnapshot empty;
        empty.loaded = true;
        return empty;
    }
    const auto found = std::find_if(
        folders.folders.begin(), folders.folders.end(),
        [&folderId](const auto& folder) {
            return _wcsicmp(folder.instanceId.c_str(), folderId.c_str()) == 0;
        });
    return found != folders.folders.end() ? *found : AppGroupSnapshot{};
}

SystemMetricSnapshot ReadSystemMetricSnapshot(const std::wstring& widgetId) {
    SystemMetricSnapshot snapshot;
    std::string json = ReadUtf8File(GetSystemMetricStatusPath(widgetId));
    if (json.empty()) return snapshot;

    long long schemaVersion = 0;
    long long updatedAtUnix = 0;
    std::wstring snapshotWidgetId;
    std::wstring status;
    if (!ExtractJsonInt64(json, "schemaVersion", schemaVersion) ||
        schemaVersion != 1 ||
        !ExtractJsonInt64(json, "updatedAtUnix", updatedAtUnix) ||
        updatedAtUnix < CurrentUnixTime() - 60 ||
        updatedAtUnix > CurrentUnixTime() + 300 ||
        !ExtractJsonString(json, "widgetId", snapshotWidgetId) ||
        _wcsicmp(snapshotWidgetId.c_str(), widgetId.c_str()) != 0 ||
        !ExtractJsonString(json, "status", status) ||
        _wcsicmp(status.c_str(), L"ok") != 0) {
        return snapshot;
    }

    snapshot.loaded = true;
    if (widgetId == L"system-cpu") {
        ExtractJsonDouble(json, "totalPercent", snapshot.totalPercent);
        ExtractJsonDouble(json, "userPercent", snapshot.userPercent);
        ExtractJsonDouble(json, "kernelPercent", snapshot.kernelPercent);
        for (const auto& object : ExtractJsonObjectArray(json, "cores")) {
            CpuCoreMetricSnapshot core;
            ExtractJsonString(object, "id", core.id);
            ExtractJsonDouble(object, "percent", core.percent);
            ExtractJsonDouble(object, "userPercent", core.userPercent);
            ExtractJsonDouble(object, "kernelPercent", core.kernelPercent);
            core.percent = std::clamp(core.percent, 0.0, 100.0);
            core.userPercent = std::clamp(core.userPercent, 0.0, 100.0);
            core.kernelPercent = std::clamp(core.kernelPercent, 0.0, 100.0);
            if (!std::isfinite(core.percent)) core.percent = 0;
            if (!std::isfinite(core.userPercent)) core.userPercent = 0;
            if (!std::isfinite(core.kernelPercent)) core.kernelPercent = 0;
            if (!core.id.empty()) snapshot.cores.push_back(core);
        }
        snapshot.totalPercent = std::clamp(snapshot.totalPercent, 0.0, 100.0);
        snapshot.userPercent = std::clamp(snapshot.userPercent, 0.0, 100.0);
        snapshot.kernelPercent = std::clamp(snapshot.kernelPercent, 0.0, 100.0);
        if (!std::isfinite(snapshot.totalPercent)) snapshot.totalPercent = 0;
        if (!std::isfinite(snapshot.userPercent)) snapshot.userPercent = 0;
        if (!std::isfinite(snapshot.kernelPercent)) snapshot.kernelPercent = 0;
    } else if (widgetId == L"system-storage") {
        ExtractJsonDouble(json, "readBytesPerSecond", snapshot.primaryRate);
        ExtractJsonDouble(json, "writeBytesPerSecond", snapshot.secondaryRate);
        ExtractJsonDouble(json, "readPercent", snapshot.primaryPercent);
        ExtractJsonDouble(json, "writePercent", snapshot.secondaryPercent);
    } else if (widgetId == L"system-network") {
        ExtractJsonDouble(json, "receiveBytesPerSecond", snapshot.primaryRate);
        ExtractJsonDouble(json, "sendBytesPerSecond", snapshot.secondaryRate);
        ExtractJsonInt64(json, "receiveLinkSpeedBitsPerSecond", snapshot.receiveLinkSpeedBitsPerSecond);
        ExtractJsonInt64(json, "sendLinkSpeedBitsPerSecond", snapshot.sendLinkSpeedBitsPerSecond);
    } else if (widgetId == L"system-disk-usage") {
        ExtractJsonString(json, "drive", snapshot.drive);
        ExtractJsonInt64(json, "usedBytes", snapshot.usedBytes);
        ExtractJsonInt64(json, "freeBytes", snapshot.freeBytes);
        ExtractJsonDouble(json, "usedPercent", snapshot.usedPercent);
    } else if (widgetId == L"system-memory") {
        ExtractJsonInt64(json, "usedBytes", snapshot.usedBytes);
        ExtractJsonInt64(json, "totalBytes", snapshot.totalBytes);
        ExtractJsonDouble(json, "usedPercent", snapshot.usedPercent);
        snapshot.usedBytes = std::max(0LL, snapshot.usedBytes);
        snapshot.totalBytes = std::max(0LL, snapshot.totalBytes);
        snapshot.usedPercent = std::clamp(snapshot.usedPercent, 0.0, 100.0);
    }
    snapshot.primaryRate = std::max(0.0, snapshot.primaryRate);
    snapshot.secondaryRate = std::max(0.0, snapshot.secondaryRate);
    if (!std::isfinite(snapshot.primaryRate)) snapshot.primaryRate = 0;
    if (!std::isfinite(snapshot.secondaryRate)) snapshot.secondaryRate = 0;
    snapshot.primaryPercent = std::isfinite(snapshot.primaryPercent)
                                  ? std::clamp(snapshot.primaryPercent, 0.0, 100.0)
                                  : 0;
    snapshot.secondaryPercent = std::isfinite(snapshot.secondaryPercent)
                                    ? std::clamp(snapshot.secondaryPercent, 0.0, 100.0)
                                    : 0;
    snapshot.receiveLinkSpeedBitsPerSecond = std::max(0LL, snapshot.receiveLinkSpeedBitsPerSecond);
    snapshot.sendLinkSpeedBitsPerSecond = std::max(0LL, snapshot.sendLinkSpeedBitsPerSecond);
    return snapshot;
}

double SystemMetricWidgetWidth(const std::wstring& widgetId) {
    auto settings = ReadSystemMetricWidgetSettings(widgetId);
    if (widgetId == L"system-disk-usage") {
        return settings.displayMode == L"text" ? 112.0
             : settings.displayMode == L"bar" ? 8.0 : 24.0;
    }
    if (widgetId == L"system-storage" || widgetId == L"system-network") {
        return settings.displayMode == L"text" ? 93.0
             : settings.displayMode == L"bar" ? 8.0 : 24.0;
    }
    if (widgetId == L"system-memory") {
        return settings.displayMode == L"bar" ? 8.0
             : settings.displayMode == L"pie" ? 24.0 : 44.0;
    }

    size_t count = 1;
    if (settings.showIndividualCores) {
        auto snapshot = ReadSystemMetricSnapshot(widgetId);
        count = std::max<size_t>(1, snapshot.cores.size());
        if (settings.combineLogicalCores) count = (count + 1) / 2;
    }
    double unit = settings.displayMode == L"bar" ? 8.0
                : settings.displayMode == L"pie" ? 24.0 : 44.0;
    return unit * static_cast<double>(count) + 3.0 * static_cast<double>(count - 1);
}

std::wstring FormatMetricRate(double bytesPerSecond) {
    const wchar_t* unit = L"B/s";
    double value = std::max(0.0, bytesPerSecond);
    if (value >= 1024.0 * 1024.0 * 1024.0) {
        value /= 1024.0 * 1024.0 * 1024.0;
        unit = L"GB/s";
    } else if (value >= 1024.0 * 1024.0) {
        value /= 1024.0 * 1024.0;
        unit = L"MB/s";
    } else if (value >= 1024.0) {
        value /= 1024.0;
        unit = L"KB/s";
    }
    WCHAR buffer[32]{};
    swprintf_s(buffer, L"%.0f %s", value, unit);
    return buffer;
}

std::wstring FormatMetricBytes(long long bytes) {
    double value = static_cast<double>(std::max(0LL, bytes));
    const wchar_t* unit = L"B";
    if (value >= 1024.0 * 1024.0 * 1024.0 * 1024.0) {
        value /= 1024.0 * 1024.0 * 1024.0 * 1024.0;
        unit = L"TB";
    } else if (value >= 1024.0 * 1024.0 * 1024.0) {
        value /= 1024.0 * 1024.0 * 1024.0;
        unit = L"GB";
    } else if (value >= 1024.0 * 1024.0) {
        value /= 1024.0 * 1024.0;
        unit = L"MB";
    }
    WCHAR buffer[24]{};
    swprintf_s(buffer, value >= 100 ? L"%.0f %s" : L"%.1f %s", value, unit);
    return buffer;
}

void DrawWeatherIcon(HDC dc,
                     const std::wstring& assetName,
                     int x,
                     int y,
                     int width,
                     int height) {
    if (!g_gdiplusToken) {
        return;
    }

    std::wstring path = GetAssetsFolder() + assetName;
    if (!FileExists(path)) {
        return;
    }

    gdi::Graphics graphics(dc);
    graphics.SetInterpolationMode(gdi::InterpolationModeHighQualityBicubic);
    gdi::Image image(path.c_str());
    if (image.GetLastStatus() == gdi::Ok) {
        graphics.DrawImage(&image, x, y, width, height);
    }
}

RECT GetWeatherSettingsButtonRect(RECT clientRect) {
    return RECT{clientRect.right - 46, 10, clientRect.right - 14, 42};
}

int HitTestWeatherMenuItem(POINT point, RECT clientRect) {
    RECT settingsRect = GetWeatherSettingsButtonRect(clientRect);
    if (PtInRect(&settingsRect, point)) {
        return 0;
    }

    return -1;
}

void DrawWeatherMenuPopup(HDC dc, RECT clientRect) {
    bool light = false;
    try {
        const auto backgroundColor = winrt::Windows::UI::ViewManagement::UISettings().GetColorValue(
            winrt::Windows::UI::ViewManagement::UIColorType::Background);
        light = backgroundColor.R + backgroundColor.G + backgroundColor.B > 380;
    } catch (...) {}
    HIGHCONTRASTW contrast{sizeof(HIGHCONTRASTW)};
    const bool highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
                              (contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
    const auto foreground = highContrast ? GetSysColor(COLOR_WINDOWTEXT) : light ? RGB(26, 26, 26) : RGB(247, 247, 247);
    const auto subdued = highContrast ? foreground : light ? RGB(88, 88, 88) : RGB(185, 185, 195);
    HBRUSH background = CreateSolidBrush(highContrast ? GetSysColor(COLOR_WINDOW)
                                                      : light ? RGB(249, 249, 249) : RGB(43, 43, 43));
    FillRect(dc, &clientRect, background);
    DeleteObject(background);

    SetBkMode(dc, TRANSPARENT);

    HFONT dayFont = CreateFontW(
        -18, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT tempFont = CreateFontW(
        -18, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT detailFont = CreateFontW(
        -13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT iconFont = CreateFontW(
        -15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe MDL2 Assets");

    RECT settingsRect = GetWeatherSettingsButtonRect(clientRect);
    if (g_weatherMenuHoveredIndex == 0) {
        HBRUSH hoverBrush = CreateSolidBrush(highContrast ? GetSysColor(COLOR_WINDOW)
                                                         : light ? RGB(229, 229, 229) : RGB(63, 63, 63));
        FillRect(dc, &settingsRect, hoverBrush);
        DeleteObject(hoverBrush);
    }
    DrawPopupText(dc, L"\xE713", settingsRect, foreground, iconFont,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    WeatherSnapshot weather = ReadWeatherSnapshot(g_weatherMenuWidget);
    RECT titleRect{24, 10, settingsRect.left - 8, 48};
    DrawPopupText(dc, weather.loaded ? weather.location : g_weatherMenuWidget.weatherCity, titleRect,
                  foreground, dayFont, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    auto& days = weather.days;
    if (weather.loaded && days.empty()) {
        days.push_back(WeatherDaySnapshot{
            .label = L"Today",
            .weatherCode = weather.weatherCode,
            .max = weather.temperature,
            .min = weather.apparentTemperature,
        });
    }

    constexpr int paddingX = 30;
    constexpr int rowHeight = 51;
    int y = 50;
    for (size_t i = 0; i < days.size() && i < 7; ++i) {
        const auto& day = days[i];
        RECT dayRect{paddingX, y, paddingX + 90, y + rowHeight};
        RECT maxRect{clientRect.right - 146, y, clientRect.right - 83,
                     y + rowHeight};
        RECT minRect{clientRect.right - 78, y, clientRect.right - 18,
                     y + rowHeight};

        DrawPopupText(dc, day.label, dayRect, foreground, dayFont);
        DrawWeatherIcon(dc, WeatherIconAsset(day.weatherCode), paddingX + 108,
                        y + 3, 44, 44);
        DrawPopupText(dc, taskbar_widgets::FormatWeatherTemperature(day.max, g_weatherMenuWidget.weatherFahrenheit), maxRect,
                      foreground, tempFont,
                      DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        DrawPopupText(dc, taskbar_widgets::FormatWeatherTemperature(day.min, g_weatherMenuWidget.weatherFahrenheit), minRect,
                      subdued, tempFont,
                      DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        y += rowHeight;
    }

    if (!weather.loaded) {
        RECT statusRect{paddingX, clientRect.bottom - 34, clientRect.right - paddingX,
                        clientRect.bottom - 12};
        DrawPopupText(dc, L"Weather data is loading...", statusRect,
                      subdued, detailFont);
    }

    DeleteObject(dayFont);
    DeleteObject(tempFont);
    DeleteObject(detailFont);
    DeleteObject(iconFont);
}

LRESULT CALLBACK WeatherMenuWindowProc(HWND window,
                                       UINT message,
                                       WPARAM wParam,
                                       LPARAM lParam) {
    switch (message) {
        case WM_TIMER:
            InvalidateRect(window, nullptr, FALSE);
            return 0;

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(window, &ps);
            RECT rect{};
            GetClientRect(window, &rect);
            DrawWeatherMenuPopup(dc, rect);
            EndPaint(window, &ps);
            return 0;
        }

        case WM_MOUSEMOVE: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            RECT client{};
            GetClientRect(window, &client);
            int hoveredIndex = HitTestWeatherMenuItem(point, client);
            if (hoveredIndex != g_weatherMenuHoveredIndex) {
                g_weatherMenuHoveredIndex = hoveredIndex;
                InvalidateRect(window, nullptr, FALSE);

                TRACKMOUSEEVENT track{};
                track.cbSize = sizeof(track);
                track.dwFlags = TME_LEAVE;
                track.hwndTrack = window;
                TrackMouseEvent(&track);
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            if (g_weatherMenuHoveredIndex != -1) {
                g_weatherMenuHoveredIndex = -1;
                InvalidateRect(window, nullptr, FALSE);
            }
            return 0;

        case WM_LBUTTONUP: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            RECT client{};
            GetClientRect(window, &client);
            if (HitTestWeatherMenuItem(point, client) == 0) {
                DestroyWindow(window);
                ShowWidgetLibraryWindow();
                return 0;
            }
            return 0;
        }

        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN: {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            RECT client{};
            GetClientRect(window, &client);
            if (!PtInRect(&client, point)) {
                DestroyWindow(window);
            }
            return 0;
        }

        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE) {
                DestroyWindow(window);
            }
            return 0;

        case WM_KILLFOCUS:
        case WM_CANCELMODE:
            DestroyWindow(window);
            return 0;

        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_CAPTURECHANGED:
            if (g_weatherMenuWindow == window &&
                reinterpret_cast<HWND>(lParam) != window) {
                DestroyWindow(window);
            }
            return 0;

        case WM_DESTROY:
            if (g_weatherMenuWindow == window) {
                g_weatherMenuWindow = nullptr;
            }
            if (GetCapture() == window) {
                ReleaseCapture();
            }
            g_weatherMenuHoveredIndex = -1;
            return 0;
    }

    return DefWindowProc(window, message, wParam, lParam);
}

void ShowWeatherMenu(wux::FrameworkElement const& root) {
    try {
        const auto instanceId = GetWidgetInstanceFromRoot(root.as<wux::UIElement>());
        if (g_weatherMenuWindow && IsWindow(g_weatherMenuWindow)) {
            DestroyWindow(g_weatherMenuWindow);
            if (instanceId == g_weatherMenuWidget.instanceId) return;
        }
        const auto widgets = ReadWidgetInstances();
        const auto instance = std::find_if(widgets.begin(), widgets.end(), [&instanceId](const auto& widget) {
            return widget.instanceId == instanceId;
        });
        if (instance == widgets.end()) return;
        g_weatherMenuWidget = *instance;

        constexpr PCWSTR className = L"TaskbarWidgetsWeatherPopup";
        static bool classRegistered = false;
        if (!classRegistered) {
            WNDCLASS windowClass{};
            windowClass.lpfnWndProc = WeatherMenuWindowProc;
            windowClass.hInstance = g_hookModule ? g_hookModule : GetModuleHandle(nullptr);
            windowClass.lpszClassName = className;
            windowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
            if (!RegisterClass(&windowClass) &&
                GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
                Wh_Log(L"RegisterClass failed for weather popup: %u",
                       GetLastError());
                return;
            }
            classRegistered = true;
        }

        constexpr int width = 336;
        constexpr int height = 440;
        RECT popupRect = CalculateAccountMenuRect(width, height);

        g_weatherMenuWindow = CreateWindowEx(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            className, L"TaskbarWidgets Weather", WS_POPUP,
            popupRect.left, popupRect.top, width, height,
            FindCurrentProcessTaskbarWindow(), nullptr,
            g_hookModule ? g_hookModule : GetModuleHandle(nullptr), nullptr);
        if (!g_weatherMenuWindow) {
            Wh_Log(L"CreateWindowEx failed for weather popup: %u",
                   GetLastError());
            return;
        }

        HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1, 28, 28);
        SetWindowRgn(g_weatherMenuWindow, region, TRUE);
        SetWindowPos(g_weatherMenuWindow, HWND_TOPMOST, popupRect.left,
                     popupRect.top, width, height,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        SetCapture(g_weatherMenuWindow);
        SetTimer(g_weatherMenuWindow, 1, 1000, nullptr);
        InvalidateRect(g_weatherMenuWindow, nullptr, TRUE);
        Wh_Log(L"Weather popup shown at %d,%d %dx%d",
               popupRect.left, popupRect.top, width, height);
    } catch (...) {
        Wh_Log(L"ShowWeatherMenu failed with unknown exception");
    }
}

long long CurrentUnixTime() {
    FILETIME fileTime{};
    GetSystemTimeAsFileTime(&fileTime);

    ULARGE_INTEGER value{};
    value.LowPart = fileTime.dwLowDateTime;
    value.HighPart = fileTime.dwHighDateTime;

    constexpr unsigned long long windowsToUnix100ns = 116444736000000000ULL;
    return static_cast<long long>((value.QuadPart - windowsToUnix100ns) /
                                  10000000ULL);
}

long long CurrentUnixMillis() {
    FILETIME fileTime{};
    GetSystemTimeAsFileTime(&fileTime);

    ULARGE_INTEGER value{};
    value.LowPart = fileTime.dwLowDateTime;
    value.HighPart = fileTime.dwHighDateTime;

    constexpr unsigned long long windowsToUnix100ns = 116444736000000000ULL;
    return static_cast<long long>((value.QuadPart - windowsToUnix100ns) /
                                  10000ULL);
}

std::wstring FormatPercent(double value) {
    if (value < 0) {
        return L"--";
    }

    WCHAR buffer[16]{};
    swprintf_s(buffer, L"%.0f%%", value);
    return buffer;
}

std::wstring FormatRemainingPercent(double usedPercent) {
    if (usedPercent < 0) {
        return L"--";
    }

    double remaining = 100.0 - usedPercent;
    if (remaining < 0) {
        remaining = 0;
    } else if (remaining > 100) {
        remaining = 100;
    }

    return FormatPercent(remaining);
}

std::wstring FormatTokenCount(long long value) {
    WCHAR buffer[32]{};
    if (value >= 1000000000LL) {
        swprintf_s(buffer, L"%.1fB", value / 1000000000.0);
    } else if (value >= 1000000LL) {
        swprintf_s(buffer, L"%.0fM", value / 1000000.0);
    } else if (value >= 1000LL) {
        swprintf_s(buffer, L"%.0fK", value / 1000.0);
    } else {
        swprintf_s(buffer, L"%lld", value);
    }

    return buffer;
}

std::wstring FormatReset(long long unixTime) {
    if (unixTime <= 0) {
        return L"--";
    }

    long long seconds = unixTime - CurrentUnixTime();
    if (seconds <= 0) {
        return L"NOW";
    }

    long long minutes = (seconds + 59) / 60;
    WCHAR buffer[32]{};
    if (minutes < 60) {
        swprintf_s(buffer, L"%lldM", minutes);
    } else if (minutes < 60 * 24) {
        swprintf_s(buffer, L"%lldH", (minutes + 59) / 60);
    } else {
        swprintf_s(buffer, L"%lldD", (minutes + 60 * 24 - 1) / (60 * 24));
    }

    return buffer;
}

std::wstring FormatDurationFromMinutes(long long minutes) {
    if (minutes <= 0) {
        return L"--";
    }

    WCHAR buffer[32]{};
    if (minutes < 60) {
        swprintf_s(buffer, L"%lldM", minutes);
    } else if (minutes < 60 * 24) {
        swprintf_s(buffer, L"%lldH", minutes / 60);
    } else {
        swprintf_s(buffer, L"%lldD", minutes / (60 * 24));
    }

    return buffer;
}

std::wstring FormatAge(long long updatedAtUnix) {
    if (updatedAtUnix <= 0) {
        return L"--";
    }

    long long seconds = CurrentUnixTime() - updatedAtUnix;
    if (seconds < 0) {
        seconds = 0;
    }

    if (seconds < 60) {
        return L"0M";
    }

    return FormatDurationFromMinutes((seconds + 59) / 60);
}

std::wstring Trim(const std::wstring& value) {
    size_t start = 0;
    while (start < value.size() && iswspace(value[start])) {
        ++start;
    }

    size_t end = value.size();
    while (end > start && iswspace(value[end - 1])) {
        --end;
    }

    return value.substr(start, end - start);
}

std::wstring ExtractCodexIdeProjectTitle(const std::wstring& title) {
    constexpr std::wstring_view markers[] = {
        L" - Antigravity", L" - Visual Studio Code", L" - Code - Insiders"};
    size_t marker = std::wstring::npos;
    for (const auto candidate : markers) {
        marker = title.rfind(candidate);
        if (marker != std::wstring::npos) {
            break;
        }
    }
    if (marker == std::wstring::npos) {
        return {};
    }

    std::wstring prefix = Trim(title.substr(0, marker));
    size_t separator = prefix.rfind(L" - ");
    if (separator != std::wstring::npos && separator + 3 < prefix.size()) {
        prefix = Trim(prefix.substr(separator + 3));
    }
    return prefix;
}

std::vector<std::wstring> GetCodexIdeProjectTitles() {
    std::vector<std::wstring> titles;
    EnumWindows(
        [](HWND window, LPARAM parameter) -> BOOL {
            if (!IsWindowVisible(window)) {
                return TRUE;
            }

            WCHAR title[512]{};
            int length = GetWindowText(window, title, ARRAYSIZE(title));
            if (length <= 0) {
                return TRUE;
            }

            std::wstring project = ExtractCodexIdeProjectTitle(title);
            if (!project.empty() &&
                std::find(reinterpret_cast<std::vector<std::wstring>*>(parameter)->begin(),
                          reinterpret_cast<std::vector<std::wstring>*>(parameter)->end(),
                          project) ==
                    reinterpret_cast<std::vector<std::wstring>*>(parameter)->end()) {
                reinterpret_cast<std::vector<std::wstring>*>(parameter)
                    ->push_back(project);
            }

            return TRUE;
        },
        reinterpret_cast<LPARAM>(&titles));

    std::sort(titles.begin(), titles.end());
    return titles;
}

wuxc::TextBlock FindNamedTextBlock(wux::DependencyObject const& root,
                                   PCWSTR name) {
    auto element = root.try_as<wux::FrameworkElement>();
    if (element && element.Name() == name) {
        return element.try_as<wuxc::TextBlock>();
    }

    auto panel = root.try_as<wuxc::Panel>();
    if (panel) {
        for (auto const& child : panel.Children()) {
            auto found = FindNamedTextBlock(child, name);
            if (found) {
                return found;
            }
        }
    }

    auto border = root.try_as<wuxc::Border>();
    if (border && border.Child()) {
        return FindNamedTextBlock(border.Child(), name);
    }

    auto viewbox = root.try_as<wuxc::Viewbox>();
    if (viewbox && viewbox.Child()) {
        return FindNamedTextBlock(viewbox.Child(), name);
    }

    auto contentControl = root.try_as<wuxc::ContentControl>();
    if (contentControl) {
        auto content = contentControl.Content().try_as<wux::DependencyObject>();
        if (content) {
            return FindNamedTextBlock(content, name);
        }
    }

    return nullptr;
}

wuxc::FontIcon FindNamedFontIcon(wux::DependencyObject const& root,
                                 PCWSTR name) {
    auto element = root.try_as<wux::FrameworkElement>();
    if (element && element.Name() == name) {
        return element.try_as<wuxc::FontIcon>();
    }

    auto panel = root.try_as<wuxc::Panel>();
    if (panel) {
        for (auto const& child : panel.Children()) {
            auto found = FindNamedFontIcon(child, name);
            if (found) {
                return found;
            }
        }
    }

    auto border = root.try_as<wuxc::Border>();
    if (border && border.Child()) {
        return FindNamedFontIcon(border.Child(), name);
    }

    return nullptr;
}

wux::FrameworkElement FindNamedFrameworkElement(
    wux::DependencyObject const& root,
    PCWSTR name) {
    auto element = root.try_as<wux::FrameworkElement>();
    if (element && element.Name() == name) {
        return element;
    }

    auto panel = root.try_as<wuxc::Panel>();
    if (panel) {
        for (auto const& child : panel.Children()) {
            auto found = FindNamedFrameworkElement(child, name);
            if (found) {
                return found;
            }
        }
    }

    auto border = root.try_as<wuxc::Border>();
    if (border && border.Child()) {
        return FindNamedFrameworkElement(border.Child(), name);
    }

    auto contentControl = root.try_as<wuxc::ContentControl>();
    if (contentControl) {
        auto content = contentControl.Content().try_as<wux::DependencyObject>();
        if (content) {
            return FindNamedFrameworkElement(content, name);
        }
    }

    return nullptr;
}

winrt::Windows::UI::Color GetRateLimitColor(double remainingPercent) {
    if (remainingPercent < 0) {
        return {0xF0, 0xF8, 0xFA, 0xFC};
    }

    if (remainingPercent >= 60) {
        return {0xFF, 0x22, 0xC5, 0x5E};
    }

    if (remainingPercent >= 25) {
        return {0xFF, 0xF5, 0x9E, 0x0B};
    }

    return {0xFF, 0xEF, 0x44, 0x44};
}

double GetRemainingPercent(double usedPercent) {
    if (usedPercent < 0) {
        return -1;
    }

    double remaining = 100.0 - usedPercent;
    if (remaining < 0) {
        return 0;
    }

    if (remaining > 100) {
        return 100;
    }

    return remaining;
}

void SetNamedText(wux::UIElement const& root,
                  PCWSTR name,
                  const std::wstring& text) {
    auto block = FindNamedTextBlock(root, name);
    if (block && block.Text() != text) {
        block.Text(text);
    }
}

enum class ParkingLotItemKind {
    File,
    Folder,
    Text,
    Link,
};

struct ParkingLotItem {
    ParkingLotItemKind kind = ParkingLotItemKind::File;
    std::wstring value;
    std::wstring displayName;
};

std::mutex g_parkingLotMutex;
thread_local size_t g_parkingLotSelectedIndex = 0;

std::wstring ParkingLotKindName(ParkingLotItemKind kind) {
    switch (kind) {
    case ParkingLotItemKind::Folder:
        return L"folder";
    case ParkingLotItemKind::Text:
        return L"text";
    case ParkingLotItemKind::Link:
        return L"link";
    default:
        return L"file";
    }
}

ParkingLotItemKind ParseParkingLotKind(const std::wstring& value) {
    if (_wcsicmp(value.c_str(), L"folder") == 0) {
        return ParkingLotItemKind::Folder;
    }
    if (_wcsicmp(value.c_str(), L"text") == 0) {
        return ParkingLotItemKind::Text;
    }
    if (_wcsicmp(value.c_str(), L"link") == 0) {
        return ParkingLotItemKind::Link;
    }
    return ParkingLotItemKind::File;
}

std::wstring GetParkingLotStatePath() {
    return GetTaskbarWidgetsPath(L"State\\parking-lot.json");
}

std::vector<ParkingLotItem> ReadParkingLotItemsUnlocked() {
    std::vector<ParkingLotItem> result;
    try {
        auto json = Utf8ToWide(ReadUtf8File(GetParkingLotStatePath()));
        if (json.empty()) {
            return result;
        }
        auto root = wdj::JsonObject::Parse(winrt::hstring(json));
        if (!root.HasKey(L"items")) {
            return result;
        }
        auto items = root.GetNamedArray(L"items");
        for (uint32_t index = 0; index < items.Size() && result.size() < 8;
             ++index) {
            auto item = items.GetObjectAt(index);
            std::wstring value = JsonString(item, L"value");
            if (value.empty() || value.size() > 65536) {
                continue;
            }
            ParkingLotItem parsed;
            parsed.kind = ParseParkingLotKind(JsonString(item, L"kind"));
            parsed.value = std::move(value);
            parsed.displayName = JsonString(item, L"displayName");
            if (parsed.displayName.empty()) {
                parsed.displayName =
                    parsed.kind == ParkingLotItemKind::File ||
                            parsed.kind == ParkingLotItemKind::Folder
                        ? FileNameFromPath(parsed.value)
                        : (parsed.kind == ParkingLotItemKind::Link ? L"Link"
                                                                   : L"Text note");
            }
            result.push_back(std::move(parsed));
        }
    } catch (...) {
        Wh_Log(L"Parking Lot state could not be parsed");
    }
    return result;
}

bool WriteParkingLotItemsUnlocked(const std::vector<ParkingLotItem>& items) {
    try {
        wdj::JsonObject root;
        root.Insert(L"schemaVersion", wdj::JsonValue::CreateNumberValue(1));
        wdj::JsonArray array;
        for (const auto& item : items) {
            wdj::JsonObject object;
            object.Insert(L"kind", wdj::JsonValue::CreateStringValue(
                                        ParkingLotKindName(item.kind)));
            object.Insert(L"value",
                          wdj::JsonValue::CreateStringValue(item.value));
            object.Insert(L"displayName",
                          wdj::JsonValue::CreateStringValue(item.displayName));
            array.Append(object);
        }
        root.Insert(L"items", array);

        CreateDirectory(GetTaskbarWidgetsPath(L"State").c_str(), nullptr);
        const std::wstring path = GetParkingLotStatePath();
        const std::wstring temporaryPath = path + L".tmp";
        DeleteFile(temporaryPath.c_str());
        if (!WriteUtf8File(temporaryPath,
                           WideToUtf8(std::wstring(root.Stringify().c_str())))) {
            return false;
        }
        if (!MoveFileEx(temporaryPath.c_str(), path.c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFile(temporaryPath.c_str());
            return false;
        }
        return true;
    } catch (...) {
        return false;
    }
}

std::vector<ParkingLotItem> ReadParkingLotItems() {
    std::scoped_lock lock(g_parkingLotMutex);
    return ReadParkingLotItemsUnlocked();
}

bool ParkingLotItemsMatch(const ParkingLotItem& left,
                          const ParkingLotItem& right) {
    if (left.kind != right.kind) {
        return false;
    }
    if (left.kind == ParkingLotItemKind::File ||
        left.kind == ParkingLotItemKind::Folder) {
        return _wcsicmp(left.value.c_str(), right.value.c_str()) == 0;
    }
    return left.value == right.value;
}

void AddParkingLotItems(const std::vector<ParkingLotItem>& additions) {
    if (additions.empty()) {
        return;
    }
    std::scoped_lock lock(g_parkingLotMutex);
    auto items = ReadParkingLotItemsUnlocked();
    for (auto addition = additions.rbegin(); addition != additions.rend();
         ++addition) {
        items.erase(std::remove_if(items.begin(), items.end(),
                                   [&](const ParkingLotItem& existing) {
                                       return ParkingLotItemsMatch(
                                           existing, *addition);
                                   }),
                    items.end());
        items.insert(items.begin(), *addition);
    }
    if (items.size() > 8) {
        items.resize(8);
    }
    WriteParkingLotItemsUnlocked(items);
    g_parkingLotSelectedIndex = 0;
}

std::wstring ParkingLotLinkLabel(const std::wstring& value) {
    std::wstring label = value;
    size_t scheme = label.find(L"://");
    if (scheme != std::wstring::npos) {
        label = label.substr(scheme + 3);
    }
    size_t slash = label.find(L'/');
    if (slash != std::wstring::npos) {
        label.resize(slash);
    }
    return label.empty() ? L"Link" : label;
}

std::wstring ParkingLotTextLabel(const std::wstring& value) {
    std::wstring label;
    label.reserve(std::min<size_t>(value.size(), 48));
    for (wchar_t character : value) {
        if (character == L'\r' || character == L'\n' || character == L'\t') {
            character = L' ';
        }
        if (!label.empty() && label.back() == L' ' && character == L' ') {
            continue;
        }
        label.push_back(character);
        if (label.size() >= 48) {
            break;
        }
    }
    label = Trim(label);
    return label.empty() ? L"Text note" : label;
}

void SetParkingLotDropHighlight(wux::UIElement const& root, bool highlighted) {
    auto outline = FindNamedFrameworkElement(
                       root, L"TaskbarWidgetsParkingLotOutline")
                       .try_as<wuxs::Rectangle>();
    if (outline) {
        outline.Stroke(highlighted
                           ? MakeBrush(0xFF, 0x93, 0xC5, 0xFD)
                           : MakeBrush(0xD8, 0x5F, 0x70, 0x82));
        outline.StrokeThickness(highlighted ? 1.5 : 1.0);
    }
    auto items = ReadParkingLotItems();
    if (items.empty()) {
        SetNamedText(root, L"TaskbarWidgetsParkingLotEmptyText",
                     highlighted ? L"DROP\nHERE" : L"DRAG\nHERE");
    }
}

void SetParkingLotItemDragEnabled(wux::UIElement const& root,
                                  bool enabled) {
    auto itemLine = FindNamedFrameworkElement(
                        root, L"TaskbarWidgetsParkingLotItemLine")
                        .try_as<wuxc::StackPanel>();
    if (itemLine) {
        itemLine.CanDrag(enabled);
    }
}

void ReArmParkingLotDropTarget(wux::UIElement const& root) {
    // Re-register the XAML drop target after a Clear transition. Explorer can
    // otherwise retain the former drag-source state of the item row and stop
    // routing subsequent DragEnter/Drop events to this injected surface.
    auto panel = FindNamedFrameworkElement(
                     root, L"TaskbarWidgetsParkingLotPanel")
                     .try_as<wuxc::Border>();
    if (panel) {
        panel.AllowDrop(false);
        panel.AllowDrop(true);
    }
    SetParkingLotItemDragEnabled(root, false);
}

void RefreshParkingLotPanel(wux::UIElement const& root) {
    auto items = ReadParkingLotItems();
    if (items.empty()) {
        g_parkingLotSelectedIndex = 0;
        SetParkingLotItemDragEnabled(root, false);
        SetNamedVisibility(root, L"TaskbarWidgetsParkingLotEmptyText",
                           wux::Visibility::Visible);
        SetNamedVisibility(root, L"TaskbarWidgetsParkingLotItemLine",
                           wux::Visibility::Collapsed);
        SetNamedText(root, L"TaskbarWidgetsParkingLotEmptyText",
                     L"DRAG\nHERE");
        return;
    }

    SetParkingLotItemDragEnabled(root, true);
    g_parkingLotSelectedIndex =
        std::min(g_parkingLotSelectedIndex, items.size() - 1);
    const auto& item = items[g_parkingLotSelectedIndex];
    std::wstring displayName = item.displayName;
    bool missing = false;
    if (item.kind == ParkingLotItemKind::File ||
        item.kind == ParkingLotItemKind::Folder) {
        missing = GetFileAttributes(item.value.c_str()) == INVALID_FILE_ATTRIBUTES;
    }
    if (missing) {
        displayName = L"Missing: " + displayName;
    }

    SetNamedVisibility(root, L"TaskbarWidgetsParkingLotEmptyText",
                       wux::Visibility::Collapsed);
    SetNamedVisibility(root, L"TaskbarWidgetsParkingLotItemLine",
                       wux::Visibility::Visible);
    SetNamedText(root, L"TaskbarWidgetsParkingLotItemText", displayName);
    SetNamedText(root, L"TaskbarWidgetsParkingLotCountText",
                 std::to_wstring(items.size()));
    SetNamedVisibility(root, L"TaskbarWidgetsParkingLotCountBadge",
                       items.size() > 1 ? wux::Visibility::Visible
                                        : wux::Visibility::Collapsed);
    SetNamedIconGlyph(root, L"TaskbarWidgetsParkingLotItemIcon",
                      item.kind == ParkingLotItemKind::Folder
                          ? L"\xE8B7"
                          : item.kind == ParkingLotItemKind::Link
                                ? L"\xE71B"
                                : item.kind == ParkingLotItemKind::Text
                                      ? L"\xE8A5"
                                      : L"\xE7C3");
}

winrt::fire_and_forget HandleParkingLotDrop(
    wux::UIElement root, wux::DragEventArgs args) {
    auto deferral = args.GetDeferral();
    try {
        std::vector<ParkingLotItem> additions;
        auto data = args.DataView();
        if (data.Contains(wadt::StandardDataFormats::StorageItems())) {
            try {
                auto storageItems = co_await data.GetStorageItemsAsync();
                for (auto const& storageItem : storageItems) {
                    std::wstring path = storageItem.Path().c_str();
                    if (path.empty()) {
                        continue;
                    }
                    ParkingLotItem item;
                    item.kind = storageItem.IsOfType(wst::StorageItemTypes::Folder)
                                    ? ParkingLotItemKind::Folder
                                    : ParkingLotItemKind::File;
                    item.value = std::move(path);
                    item.displayName = storageItem.Name().c_str();
                    additions.push_back(std::move(item));
                }
            } catch (...) {
                // Some browsers advertise a virtual StorageItem for links.
                // Fall through to WebLink/Text when it has no filesystem path.
            }
        }
        if (additions.empty() &&
            data.Contains(wadt::StandardDataFormats::WebLink())) {
            auto uri = co_await data.GetWebLinkAsync();
            std::wstring value = uri.AbsoluteUri().c_str();
            additions.push_back(ParkingLotItem{
                ParkingLotItemKind::Link, value, ParkingLotLinkLabel(value)});
        }
        if (additions.empty() &&
            data.Contains(wadt::StandardDataFormats::Text())) {
            std::wstring value = (co_await data.GetTextAsync()).c_str();
            if (value.size() > 65536) {
                value.resize(65536);
            }
            if (!Trim(value).empty()) {
                additions.push_back(ParkingLotItem{
                    ParkingLotItemKind::Text, value, ParkingLotTextLabel(value)});
            }
        }

        AddParkingLotItems(additions);
        RefreshParkingLotPanel(root);
        args.AcceptedOperation(additions.empty()
                                   ? wadt::DataPackageOperation::None
                                   : wadt::DataPackageOperation::Copy);
        args.Handled(!additions.empty());
    } catch (...) {
        args.AcceptedOperation(wadt::DataPackageOperation::None);
        Wh_Log(L"Parking Lot drop failed");
    }
    deferral.Complete();
}

uint64_t ParkingLotStableHash(const std::wstring& value) {
    uint64_t hash = 1469598103934665603ULL;
    for (wchar_t character : value) {
        hash ^= static_cast<uint16_t>(character);
        hash *= 1099511628211ULL;
    }
    return hash;
}

std::wstring PrepareParkingLotTextExport(const ParkingLotItem& item) {
    const std::wstring parkingDirectory = GetTaskbarWidgetsPath(L"ParkingLot");
    const std::wstring cacheDirectory = parkingDirectory + L"\\DragCache";
    CreateDirectory(parkingDirectory.c_str(), nullptr);
    CreateDirectory(cacheDirectory.c_str(), nullptr);

    WCHAR hashText[24]{};
    swprintf_s(hashText, L"%08llX",
               static_cast<unsigned long long>(
                   ParkingLotStableHash(item.value) & 0xFFFFFFFFULL));
    const bool isLink = item.kind == ParkingLotItemKind::Link;
    const std::wstring path = cacheDirectory +
        (isLink ? L"\\Parking Link " : L"\\Parking Note ") + hashText +
        (isLink ? L".url" : L".txt");
    const std::wstring contents =
        isLink ? L"[InternetShortcut]\r\nURL=" + item.value + L"\r\n"
               : item.value;
    return WriteUtf8File(path, WideToUtf8(contents)) ? path : L"";
}

winrt::fire_and_forget HandleParkingLotDragStarting(
    wux::UIElement root, wux::DragStartingEventArgs args) {
    auto deferral = args.GetDeferral();
    try {
        auto items = ReadParkingLotItems();
        if (items.empty()) {
            args.Cancel(true);
            deferral.Complete();
            co_return;
        }
        g_parkingLotSelectedIndex =
            std::min(g_parkingLotSelectedIndex, items.size() - 1);
        const auto item = items[g_parkingLotSelectedIndex];
        auto package = args.Data();
        package.RequestedOperation(wadt::DataPackageOperation::Copy);
        args.AllowedOperations(wadt::DataPackageOperation::Copy);

        winrt::Windows::Foundation::Collections::IVector<wst::IStorageItem>
            storageItems = winrt::single_threaded_vector<wst::IStorageItem>();
        if (item.kind == ParkingLotItemKind::File) {
            auto file = co_await wst::StorageFile::GetFileFromPathAsync(item.value);
            storageItems.Append(file.as<wst::IStorageItem>());
        } else if (item.kind == ParkingLotItemKind::Folder) {
            auto folder =
                co_await wst::StorageFolder::GetFolderFromPathAsync(item.value);
            storageItems.Append(folder.as<wst::IStorageItem>());
        } else {
            if (item.kind == ParkingLotItemKind::Link) {
                package.SetWebLink(wf::Uri(item.value));
                package.SetText(item.value);
            } else {
                package.SetText(item.value);
            }
            const std::wstring exportPath = PrepareParkingLotTextExport(item);
            if (!exportPath.empty()) {
                auto exportFile =
                    co_await wst::StorageFile::GetFileFromPathAsync(exportPath);
                storageItems.Append(exportFile.as<wst::IStorageItem>());
            }
        }
        if (storageItems.Size() > 0) {
            package.SetStorageItems(storageItems, true);
        }
        args.DragUI().SetContentFromDataPackage();
    } catch (...) {
        args.Cancel(true);
        Wh_Log(L"Parking Lot drag export failed");
    }
    deferral.Complete();
}

void CycleParkingLotSelection(wux::UIElement const& root) {
    auto items = ReadParkingLotItems();
    if (items.size() <= 1) {
        return;
    }
    g_parkingLotSelectedIndex =
        (g_parkingLotSelectedIndex + 1) % items.size();
    RefreshParkingLotPanel(root);
}

void ShowParkingLotContextMenu(wux::UIElement const& root) {
    constexpr UINT_PTR kRemoveCommand = 1201;
    constexpr UINT_PTR kClearCommand = 1202;
    constexpr UINT_PTR kSettingsCommand = 1203;

    auto items = ReadParkingLotItems();
    HMENU menu = CreatePopupMenu();
    if (!menu) {
        return;
    }
    if (!items.empty()) {
        AppendMenuW(menu, MF_STRING, kRemoveCommand, L"Remove current item");
        AppendMenuW(menu, MF_STRING, kClearCommand, L"Clear Parking Lot");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    AppendMenuW(menu, MF_STRING, kSettingsCommand, L"Open Settings");

    POINT point{};
    GetCursorPos(&point);
    HWND owner = GetForegroundWindow();
    if (!owner) {
        owner = GetDesktopWindow();
    }
    SetForegroundWindow(owner);
    UINT command = TrackPopupMenu(menu,
                                  TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                                  point.x, point.y, 0, owner, nullptr);
    DestroyMenu(menu);

    if (command == kSettingsCommand) {
        WriteTaskbarWidgetsCommand(L"openSettings", L"", L"parking-lot");
        return;
    }
    if (command != kRemoveCommand && command != kClearCommand) {
        return;
    }

    bool becameEmpty = false;
    {
        std::scoped_lock lock(g_parkingLotMutex);
        items = ReadParkingLotItemsUnlocked();
        if (command == kClearCommand) {
            items.clear();
            g_parkingLotSelectedIndex = 0;
        } else if (!items.empty()) {
            g_parkingLotSelectedIndex =
                std::min(g_parkingLotSelectedIndex, items.size() - 1);
            items.erase(items.begin() +
                        static_cast<ptrdiff_t>(g_parkingLotSelectedIndex));
            if (items.empty()) {
                g_parkingLotSelectedIndex = 0;
            } else {
                g_parkingLotSelectedIndex =
                    std::min(g_parkingLotSelectedIndex, items.size() - 1);
            }
        }
        becameEmpty = items.empty();
        WriteParkingLotItemsUnlocked(items);
    }
    if (becameEmpty) {
        ReArmParkingLotDropTarget(root);
        SetParkingLotDropHighlight(root, false);
    }
    RefreshParkingLotPanel(root);
}

struct MarqueeAnimationState {
    winrt::weak_ref<wux::FrameworkElement> element;
    double itemWidth{};
    double pixelsPerSecond{};
};

thread_local std::unordered_map<uintptr_t, MarqueeAnimationState>
    g_marqueeAnimations;

void ConfigureMarqueeAnimation(const wux::FrameworkElement& element,
                               double itemWidth,
                               double pixelsPerSecond) {
    const auto key = reinterpret_cast<uintptr_t>(winrt::get_abi(element));
    if (itemWidth <= 0 || pixelsPerSecond <= 0) {
        g_marqueeAnimations.erase(key);
        return;
    }
    g_marqueeAnimations[key] = MarqueeAnimationState{
        winrt::make_weak(element), itemWidth, pixelsPerSecond};
}

void AnimateTaskbarWidgetMarquees() {
    const double elapsed =
        static_cast<double>(CurrentUnixMillis() % 600000LL) / 1000.0;
    for (auto iterator = g_marqueeAnimations.begin();
         iterator != g_marqueeAnimations.end();) {
        auto element = iterator->second.element.get();
        if (!element) {
            iterator = g_marqueeAnimations.erase(iterator);
            continue;
        }
        auto transform =
            element.RenderTransform().try_as<wuxm::TranslateTransform>();
        if (transform) {
            const double offset = std::fmod(
                elapsed * iterator->second.pixelsPerSecond,
                iterator->second.itemWidth);
            transform.X(-offset);
        }
        ++iterator;
    }
}

void SetMediaTitleText(wux::UIElement const& root, const std::wstring& text) {
    auto first = FindNamedTextBlock(root, L"TaskbarWidgetsMediaTitle");
    auto second = FindNamedTextBlock(root, L"TaskbarWidgetsMediaTitleClone");
    auto marqueeElement =
        FindNamedFrameworkElement(root, L"TaskbarWidgetsMediaTitleMarquee");
    if (!first || !second || !marqueeElement) {
        return;
    }

    std::wstring value = Trim(text);
    if (value.empty()) {
        value = L"Media";
    }

    // FluentFlyout reserves the native Widgets-button width (216 px at the
    // internal 0.9 scale), leaving about 185 px for media text.
    constexpr double viewportWidth = 78.0;
    constexpr double averageCharWidth = 6.2;
    constexpr double separatorWidth = 18.0;
    const std::wstring separator = L"  •";

    double textWidth = static_cast<double>(value.size()) * averageCharWidth;
    if (!g_mediaScrollingEnabled || textWidth <= viewportWidth) {
        if (first.Text() != value) {
            first.Text(value);
        }
        if (second.Text() != L"") {
            second.Text(L"");
        }
        first.Width(viewportWidth);
        second.Width(0);
        auto transform =
            marqueeElement.RenderTransform().try_as<wuxm::TranslateTransform>();
        if (!transform) {
            transform = wuxm::TranslateTransform();
            marqueeElement.RenderTransform(transform);
        }
        transform.X(0);
        ConfigureMarqueeAnimation(marqueeElement, 0, 0);
        return;
    }

    std::wstring item = value + separator;
    double itemWidth = textWidth + separatorWidth;
    if (first.Text() != item) {
        first.Text(item);
    }
    if (second.Text() != item) {
        second.Text(item);
    }
    first.Width(itemWidth);
    second.Width(itemWidth);

    auto transform =
        marqueeElement.RenderTransform().try_as<wuxm::TranslateTransform>();
    if (!transform) {
        transform = wuxm::TranslateTransform();
        marqueeElement.RenderTransform(transform);
    }

    ConfigureMarqueeAnimation(marqueeElement, itemWidth,
                              std::clamp(g_mediaScrollingSpeed, 1.0, 100.0));
}

void SetSteamTitleText(wux::UIElement const& root, const std::wstring& text) {
    auto first = FindNamedTextBlock(root, L"TaskbarWidgetsSteamTitle");
    auto second = FindNamedTextBlock(root, L"TaskbarWidgetsSteamTitleClone");
    auto marqueeElement =
        FindNamedFrameworkElement(root, L"TaskbarWidgetsSteamTitleMarquee");
    if (!first || !second || !marqueeElement) {
        return;
    }

    std::wstring value = Trim(text);
    if (value.empty()) {
        value = L"Steam";
    }

    constexpr double viewportWidth = 93.0;
    constexpr double averageCharWidth = 6.2;
    constexpr double separatorWidth = 18.0;
    constexpr double pixelsPerSecond = 18.0;
    const std::wstring separator = L"  •";

    double textWidth = static_cast<double>(value.size()) * averageCharWidth;
    if (textWidth <= viewportWidth) {
        if (first.Text() != value) {
            first.Text(value);
        }
        if (second.Text() != L"") {
            second.Text(L"");
        }
        first.Width(viewportWidth);
        second.Width(0);
        auto transform =
            marqueeElement.RenderTransform().try_as<wuxm::TranslateTransform>();
        if (!transform) {
            transform = wuxm::TranslateTransform();
            marqueeElement.RenderTransform(transform);
        }
        transform.X(0);
        ConfigureMarqueeAnimation(marqueeElement, 0, 0);
        return;
    }

    std::wstring item = value + separator;
    double itemWidth = textWidth + separatorWidth;
    if (first.Text() != item) {
        first.Text(item);
    }
    if (second.Text() != item) {
        second.Text(item);
    }
    first.Width(itemWidth);
    second.Width(itemWidth);

    auto transform =
        marqueeElement.RenderTransform().try_as<wuxm::TranslateTransform>();
    if (!transform) {
        transform = wuxm::TranslateTransform();
        marqueeElement.RenderTransform(transform);
    }

    ConfigureMarqueeAnimation(marqueeElement, itemWidth, pixelsPerSecond);
}

void SetNamedTextColor(wux::UIElement const& root,
                       PCWSTR name,
                       winrt::Windows::UI::Color color) {
    auto block = FindNamedTextBlock(root, name);
    if (block) {
        block.Foreground(wuxm::SolidColorBrush(color));
    }
}

void SetNamedImageSource(wux::UIElement const& root,
                         PCWSTR name,
                         const std::wstring& assetName) {
    auto element = FindNamedFrameworkElement(root, name);
    auto image = element ? element.try_as<wuxc::Image>() : nullptr;
    if (!image) {
        return;
    }

    std::wstring assetPath = GetAssetsFolder() + assetName;
    if (!FileExists(assetPath)) {
        return;
    }

    winrt::hstring pathTag(assetPath);
    winrt::hstring currentTag =
        winrt::unbox_value_or<winrt::hstring>(element.Tag(), winrt::hstring{});
    if (currentTag == pathTag) {
        return;
    }

    wuxmi::BitmapImage source;
    source.UriSource(wf::Uri(ToFileUri(assetPath)));
    image.Source(source);
    element.Tag(winrt::box_value(pathTag));
}

void SetNamedImageFileSource(wux::UIElement const& root,
                             PCWSTR name,
                             const std::wstring& path) {
    auto element = FindNamedFrameworkElement(root, name);
    auto image = element ? element.try_as<wuxc::Image>() : nullptr;
    if (!image || path.empty() || !FileExists(path)) {
        return;
    }

    unsigned long long version = GetFileWriteVersion(path);
    std::wstring taggedPath =
        path + L"#" + std::to_wstring(static_cast<unsigned long long>(version));
    winrt::hstring pathTag(taggedPath);
    winrt::hstring currentTag =
        winrt::unbox_value_or<winrt::hstring>(element.Tag(), winrt::hstring{});
    if (currentTag == pathTag) {
        return;
    }

    wuxmi::BitmapImage source;
    std::wstring uri = ToFileUri(path);
    if (version != 0) {
        uri += L"?v=" + std::to_wstring(version);
    }
    source.UriSource(wf::Uri(uri));
    image.Source(source);
    element.Tag(winrt::box_value(pathTag));
}

void SetNamedEllipseImageFill(wux::UIElement const& root,
                              PCWSTR name,
                              const std::wstring& path) {
    auto element = FindNamedFrameworkElement(root, name);
    auto ellipse = element ? element.try_as<wuxs::Ellipse>() : nullptr;
    if (!ellipse || path.empty() || !FileExists(path)) {
        return;
    }

    winrt::hstring pathTag(path);
    winrt::hstring currentTag =
        winrt::unbox_value_or<winrt::hstring>(element.Tag(), winrt::hstring{});
    if (currentTag == pathTag) {
        return;
    }

    wuxmi::BitmapImage source;
    source.UriSource(wf::Uri(ToFileUri(path)));
    wuxm::ImageBrush brush;
    brush.ImageSource(source);
    brush.Stretch(wuxm::Stretch::UniformToFill);
    ellipse.Fill(brush);
    element.Tag(winrt::box_value(pathTag));
}

void SetNamedOpacity(wux::UIElement const& root, PCWSTR name, double opacity) {
    auto element = FindNamedFrameworkElement(root, name);
    if (element) {
        element.Opacity(opacity);
    }
}

void SetNamedBorderVisual(wux::UIElement const& root,
                          PCWSTR name,
                          bool active) {
    auto element = FindNamedFrameworkElement(root, name);
    auto border = element ? element.try_as<wuxc::Border>() : nullptr;
    if (!border) {
        return;
    }

    border.BorderThickness(wux::ThicknessHelper::FromUniformLength(2));
    border.BorderBrush(active ? MakeBrush(0xFF, 0x22, 0xC5, 0x5E)
                              : MakeBrush(0x00, 0x00, 0x00, 0x00));
}

void SetNamedBorderImageBackground(wux::UIElement const& root,
                                   PCWSTR name,
                                   const std::wstring& path) {
    auto element = FindNamedFrameworkElement(root, name);
    auto border = element ? element.try_as<wuxc::Border>() : nullptr;
    if (!border || path.empty() || !FileExists(path)) {
        return;
    }

    unsigned long long version = GetFileWriteVersion(path);
    std::wstring taggedPath =
        path + L"#" + std::to_wstring(static_cast<unsigned long long>(version));
    winrt::hstring pathTag(taggedPath);
    winrt::hstring currentTag =
        winrt::unbox_value_or<winrt::hstring>(element.Tag(), winrt::hstring{});
    if (currentTag == pathTag) {
        return;
    }

    wuxmi::BitmapImage source;
    std::wstring uri = ToFileUri(path);
    if (version != 0) {
        uri += L"?v=" + std::to_wstring(version);
    }
    source.UriSource(wf::Uri(uri));
    wuxm::ImageBrush brush;
    brush.ImageSource(source);
    brush.Stretch(wuxm::Stretch::UniformToFill);
    border.Background(brush);
    element.Tag(winrt::box_value(pathTag));
}

void SetNamedBorderFill(wux::UIElement const& root,
                        PCWSTR name,
                        wuxm::Brush const& brush) {
    auto element = FindNamedFrameworkElement(root, name);
    auto border = element ? element.try_as<wuxc::Border>() : nullptr;
    if (border) {
        border.Background(brush);
        element.Tag(nullptr);
    }
}

void SetNamedIconGlyph(wux::UIElement const& root, PCWSTR name, PCWSTR glyph) {
    auto element = FindNamedFrameworkElement(root, name);
    auto icon = element ? element.try_as<wuxc::FontIcon>() : nullptr;
    if (icon) {
        icon.Glyph(glyph);
    }
}

void SetNamedIconColor(wux::UIElement const& root,
                       PCWSTR name,
                       winrt::Windows::UI::Color color) {
    auto element = FindNamedFrameworkElement(root, name);
    auto icon = element ? element.try_as<wuxc::FontIcon>() : nullptr;
    if (icon) {
        icon.Foreground(wuxm::SolidColorBrush(color));
    }
}

int HexDigit(wchar_t value) {
    if (value >= L'0' && value <= L'9') {
        return value - L'0';
    }
    if (value >= L'a' && value <= L'f') {
        return 10 + value - L'a';
    }
    if (value >= L'A' && value <= L'F') {
        return 10 + value - L'A';
    }
    return -1;
}

bool ParseHexColor(const std::wstring& value,
                   winrt::Windows::UI::Color& color) {
    if ((value.size() != 7 && value.size() != 9) || value[0] != L'#') {
        return false;
    }

    BYTE channels[4]{0xFF, 0, 0, 0};
    int channelCount = value.size() == 9 ? 4 : 3;
    int destinationOffset = value.size() == 9 ? 0 : 1;
    for (int i = 0; i < channelCount; ++i) {
        int high = HexDigit(value[1 + i * 2]);
        int low = HexDigit(value[2 + i * 2]);
        if (high < 0 || low < 0) {
            return false;
        }
        channels[destinationOffset + i] = static_cast<BYTE>((high << 4) | low);
    }

    color = winrt::Windows::UI::Color{
        channels[0], channels[1], channels[2], channels[3]};
    return true;
}

wuxm::Brush MakeMediaGradientBrush(const winrt::Windows::UI::Color& left,
                                   const winrt::Windows::UI::Color& right) {
    wuxm::LinearGradientBrush brush;
    brush.StartPoint(wf::Point{0.0f, 0.5f});
    brush.EndPoint(wf::Point{1.0f, 0.5f});

    wuxm::GradientStop leftStop;
    leftStop.Color(left);
    leftStop.Offset(0.0);
    brush.GradientStops().Append(leftStop);

    wuxm::GradientStop rightStop;
    rightStop.Color(right);
    rightStop.Offset(1.0);
    brush.GradientStops().Append(rightStop);
    return brush;
}

wuxm::Brush MakeMediaControlsGradientBrush(
    const winrt::Windows::UI::Color& color,
    bool controlsOnLeft,
    BYTE maximumAlpha) {
    wuxm::LinearGradientBrush brush;
    // The transparent edge faces the media text; the colored edge remains
    // underneath the transport buttons. Mirror it when controls are on the
    // left so custom layouts retain the same visual hierarchy.
    brush.StartPoint(controlsOnLeft ? wf::Point{1.0f, 0.5f}
                                    : wf::Point{0.0f, 0.5f});
    brush.EndPoint(controlsOnLeft ? wf::Point{0.0f, 0.5f}
                                  : wf::Point{1.0f, 0.5f});

    auto appendStop = [&brush, &color](double offset, BYTE alpha) {
        auto stopColor = color;
        stopColor.A = alpha;
        wuxm::GradientStop stop;
        stop.Color(stopColor);
        stop.Offset(offset);
        brush.GradientStops().Append(stop);
    };
    appendStop(0.0, 0x00);
    appendStop(0.18, 0x00);
    appendStop(0.42, static_cast<BYTE>(maximumAlpha / 4));
    appendStop(0.70, static_cast<BYTE>((maximumAlpha * 2) / 3));
    appendStop(1.0, maximumAlpha);
    return brush;
}

wuxc::Viewbox MakeXMeterTextLine(const std::wstring& text,
                                   double width,
                                   double height,
                                   double fontSize,
                                   const winrt::Windows::UI::Color& color,
                                   wux::TextAlignment alignment,
                                   bool bold) {
    auto block = MakeText(text.c_str(), fontSize, 0xFF);
    block.FontFamily(wuxm::FontFamily(L"Segoe UI"));
    block.FontWeight(bold ? winrt::Windows::UI::Text::FontWeights::Bold()
                          : winrt::Windows::UI::Text::FontWeights::Normal());
    block.Foreground(wuxm::SolidColorBrush(color));
    block.HorizontalAlignment(wux::HorizontalAlignment::Center);
    block.VerticalAlignment(wux::VerticalAlignment::Center);
    block.TextAlignment(alignment);
    block.TextTrimming(wux::TextTrimming::None);
    wuxc::Viewbox fit;
    fit.MaxWidth(width);
    fit.MaxHeight(height);
    fit.Stretch(wuxm::Stretch::Uniform);
    fit.StretchDirection(wuxc::StretchDirection::DownOnly);
    fit.HorizontalAlignment(alignment == wux::TextAlignment::Right ? wux::HorizontalAlignment::Right
                            : alignment == wux::TextAlignment::Left ? wux::HorizontalAlignment::Left
                            : wux::HorizontalAlignment::Center);
    fit.VerticalAlignment(wux::VerticalAlignment::Center);
    fit.Child(block);
    return fit;
}

double SystemMetricTextRowHeight() {
    try {
        const winrt::Windows::UI::ViewManagement::UISettings settings;
        return taskbar_widgets::SystemMeterTextRowHeight(settings.TextScaleFactor());
    } catch (...) {
        return 12.0;
    }
}

wux::UIElement MakeXMeterTextPair(const std::wstring& top,
                                  const std::wstring& bottom,
                                  double width,
                                  double fontSize,
                                  const winrt::Windows::UI::Color& primary,
                                  const winrt::Windows::UI::Color& secondary,
                                  double rowHeight,
                                  bool bold,
                                  wux::TextAlignment alignment = wux::TextAlignment::Center) {
    wuxc::Grid grid;
    grid.Width(width);
    grid.Height(rowHeight * 2.0);
    grid.VerticalAlignment(wux::VerticalAlignment::Center);
    wuxc::RowDefinition firstRow;
    firstRow.Height(wux::GridLengthHelper::FromPixels(rowHeight));
    wuxc::RowDefinition secondRow;
    secondRow.Height(wux::GridLengthHelper::FromPixels(rowHeight));
    grid.RowDefinitions().Append(firstRow);
    grid.RowDefinitions().Append(secondRow);

    auto first = MakeXMeterTextLine(top, width, rowHeight, fontSize, primary, alignment, bold);
    auto second = MakeXMeterTextLine(bottom, width, rowHeight, fontSize, secondary, alignment, bold);
    wuxc::Grid::SetRow(second, 1);
    grid.Children().Append(first.as<wux::UIElement>());
    grid.Children().Append(second.as<wux::UIElement>());
    return grid;
}

wux::UIElement MakeXMeterRatePair(const std::wstring& top,
                                  const std::wstring& bottom,
                                  bool showTopArrow,
                                  bool showBottomArrow,
                                  const winrt::Windows::UI::Color& topColor,
                                  const winrt::Windows::UI::Color& bottomColor,
                                  double rowHeight,
                                  bool bold) {
    wuxc::Grid grid;
    grid.Width(93);
    grid.Height(rowHeight * 2.0);
    wuxc::ColumnDefinition valueColumn;
    valueColumn.Width(wux::GridLengthHelper::FromPixels(69));
    wuxc::ColumnDefinition gapColumn;
    gapColumn.Width(wux::GridLengthHelper::FromPixels(3));
    wuxc::ColumnDefinition arrowColumn;
    arrowColumn.Width(wux::GridLengthHelper::FromPixels(21));
    grid.ColumnDefinitions().Append(valueColumn);
    grid.ColumnDefinitions().Append(gapColumn);
    grid.ColumnDefinitions().Append(arrowColumn);
    wuxc::RowDefinition topRow;
    topRow.Height(wux::GridLengthHelper::FromPixels(rowHeight));
    wuxc::RowDefinition bottomRow;
    bottomRow.Height(wux::GridLengthHelper::FromPixels(rowHeight));
    grid.RowDefinitions().Append(topRow);
    grid.RowDefinitions().Append(bottomRow);

    auto topValue = MakeXMeterTextLine(top, 69, rowHeight, 10, topColor, wux::TextAlignment::Right, bold);
    auto bottomValue = MakeXMeterTextLine(bottom, 69, rowHeight, 10, bottomColor, wux::TextAlignment::Right, bold);
    auto topArrow = MakeXMeterTextLine(showTopArrow ? L"\x25B2" : L"", 21, rowHeight, 10, topColor, wux::TextAlignment::Center, bold);
    auto bottomArrow = MakeXMeterTextLine(showBottomArrow ? L"\x25BC" : L"", 21, rowHeight, 10, bottomColor, wux::TextAlignment::Center, bold);
    topArrow.Child().as<wuxc::TextBlock>().FontFamily(wuxm::FontFamily(L"Arial"));
    bottomArrow.Child().as<wuxc::TextBlock>().FontFamily(wuxm::FontFamily(L"Arial"));
    wuxc::Grid::SetRow(bottomValue, 1);
    wuxc::Grid::SetRow(bottomArrow, 1);
    wuxc::Grid::SetColumn(topArrow, 2);
    wuxc::Grid::SetColumn(bottomArrow, 2);
    grid.Children().Append(topValue.as<wux::UIElement>());
    grid.Children().Append(bottomValue.as<wux::UIElement>());
    grid.Children().Append(topArrow.as<wux::UIElement>());
    grid.Children().Append(bottomArrow.as<wux::UIElement>());
    return grid;
}

wux::UIElement MakeXMeterVerticalBar(double primaryPercent,
                                     double secondaryPercent,
                                     double width,
                                     const winrt::Windows::UI::Color& primary,
                                     const winrt::Windows::UI::Color& secondary,
                                     const winrt::Windows::UI::Color& outlineColor) {
    constexpr double kBarHeight = 24.0;
    constexpr double kInnerHeight = 20.0;
    wuxc::Border outline;
    outline.Width(width);
    outline.Height(kBarHeight);
    outline.BorderThickness(wux::ThicknessHelper::FromUniformLength(1));
    outline.BorderBrush(wuxm::SolidColorBrush(outlineColor));
    outline.Background(MakeBrush(0x01, 0x00, 0x00, 0x00));
    outline.Padding(wux::ThicknessHelper::FromUniformLength(1));
    outline.VerticalAlignment(wux::VerticalAlignment::Center);

    wuxc::StackPanel fills;
    fills.Width(std::max(1.0, width - 4.0));
    fills.Height(kInnerHeight);
    fills.VerticalAlignment(wux::VerticalAlignment::Bottom);

    double first = std::clamp(primaryPercent, 0.0, 100.0);
    double second = std::clamp(secondaryPercent, 0.0, 100.0 - first);
    double emptyHeight = kInnerHeight * (100.0 - first - second) / 100.0;
    wuxc::Border empty;
    empty.Height(emptyHeight);
    empty.Background(MakeBrush(0x01, 0x00, 0x00, 0x00));
    fills.Children().Append(empty.as<wux::UIElement>());

    if (second > 0.0) {
        wuxc::Border secondaryFill;
        secondaryFill.Height(kInnerHeight * second / 100.0);
        secondaryFill.Background(wuxm::SolidColorBrush(secondary));
        fills.Children().Append(secondaryFill.as<wux::UIElement>());
    }
    if (first > 0.0) {
        wuxc::Border primaryFill;
        primaryFill.Height(kInnerHeight * first / 100.0);
        primaryFill.Background(wuxm::SolidColorBrush(primary));
        fills.Children().Append(primaryFill.as<wux::UIElement>());
    }
    outline.Child(fills);
    return outline;
}

wux::UIElement MakeXMeterPie(double percent,
                             double secondaryPercent,
                             double diameter,
                             const winrt::Windows::UI::Color& fillColor,
                             const winrt::Windows::UI::Color& secondaryColor,
                             const winrt::Windows::UI::Color& outlineColor) {
    double value = std::clamp(percent, 0.0, 100.0);
    double secondValue = std::clamp(secondaryPercent, 0.0, 100.0 - value);
    double radius = std::max(1.0, diameter / 2.0 - 1.0);
    float center = static_cast<float>(diameter / 2.0);

    wuxc::Grid pie;
    pie.Width(diameter);
    pie.Height(diameter);
    pie.VerticalAlignment(wux::VerticalAlignment::Center);

    if (value >= 99.999) {
        wuxs::Ellipse full;
        full.Width(diameter - 2.0);
        full.Height(diameter - 2.0);
        full.Fill(wuxm::SolidColorBrush(fillColor));
        full.HorizontalAlignment(wux::HorizontalAlignment::Center);
        full.VerticalAlignment(wux::VerticalAlignment::Center);
        pie.Children().Append(full.as<wux::UIElement>());
    } else if (value > 0.001) {
        constexpr double kPi = 3.14159265358979323846;
        double endAngle = (-90.0 + value * 3.6) * kPi / 180.0;
        wf::Point start{center, static_cast<float>(center - radius)};
        wf::Point end{
            static_cast<float>(center + radius * std::cos(endAngle)),
            static_cast<float>(center + radius * std::sin(endAngle))};

        wuxm::PathFigure figure;
        figure.StartPoint(wf::Point{center, center});
        figure.IsClosed(true);
        wuxm::LineSegment startLine;
        startLine.Point(start);
        figure.Segments().Append(startLine);
        wuxm::ArcSegment arc;
        arc.Point(end);
        arc.Size(wf::Size{static_cast<float>(radius), static_cast<float>(radius)});
        arc.IsLargeArc(value > 50.0);
        arc.SweepDirection(wuxm::SweepDirection::Clockwise);
        figure.Segments().Append(arc);

        wuxm::PathGeometry geometry;
        geometry.Figures().Append(figure);
        wuxs::Path wedge;
        wedge.Width(diameter);
        wedge.Height(diameter);
        wedge.Data(geometry);
        wedge.Fill(wuxm::SolidColorBrush(fillColor));
        pie.Children().Append(wedge.as<wux::UIElement>());
    }

    if (secondValue > 0.001) {
        constexpr double kPi = 3.14159265358979323846;
        double startAngle = (-90.0 + value * 3.6) * kPi / 180.0;
        double endAngle = (-90.0 + (value + secondValue) * 3.6) * kPi / 180.0;
        wf::Point start{static_cast<float>(center + radius * std::cos(startAngle)),
                        static_cast<float>(center + radius * std::sin(startAngle))};
        wf::Point end{static_cast<float>(center + radius * std::cos(endAngle)),
                      static_cast<float>(center + radius * std::sin(endAngle))};
        wuxm::PathFigure figure;
        figure.StartPoint(wf::Point{center, center});
        figure.IsClosed(true);
        wuxm::LineSegment startLine;
        startLine.Point(start);
        figure.Segments().Append(startLine);
        wuxm::ArcSegment arc;
        arc.Point(end);
        arc.Size(wf::Size{static_cast<float>(radius), static_cast<float>(radius)});
        arc.IsLargeArc(secondValue > 50.0);
        arc.SweepDirection(wuxm::SweepDirection::Clockwise);
        figure.Segments().Append(arc);
        wuxm::PathGeometry geometry;
        geometry.Figures().Append(figure);
        wuxs::Path wedge;
        wedge.Width(diameter);
        wedge.Height(diameter);
        wedge.Data(geometry);
        wedge.Fill(wuxm::SolidColorBrush(secondaryColor));
        pie.Children().Append(wedge.as<wux::UIElement>());
    }

    wuxs::Ellipse outline;
    outline.Width(diameter - 1.0);
    outline.Height(diameter - 1.0);
    outline.Fill(MakeBrush(0x01, 0x00, 0x00, 0x00));
    outline.Stroke(wuxm::SolidColorBrush(outlineColor));
    outline.StrokeThickness(1);
    outline.HorizontalAlignment(wux::HorizontalAlignment::Center);
    outline.VerticalAlignment(wux::VerticalAlignment::Center);
    pie.Children().Append(outline.as<wux::UIElement>());
    return pie;
}

void ClearXMeterChildren(const wuxc::StackPanel& meter) {
    auto children = meter.Children();
    while (children.Size() > 0) {
        children.RemoveAt(children.Size() - 1);
    }
}

void UpdateSystemMetricPanel(wux::UIElement const& root,
                             const std::wstring& widgetId) {
    SystemMetricSnapshot snapshot = ReadSystemMetricSnapshot(widgetId);
    SystemMetricWidgetSettings settings = ReadSystemMetricWidgetSettings(widgetId);
    COLORREF systemHighlight = GetSysColor(COLOR_HIGHLIGHT);
    winrt::Windows::UI::Color accent{
        0xFF, GetRValue(systemHighlight), GetGValue(systemHighlight), GetBValue(systemHighlight)};
    auto resolveColor = [&accent](const std::wstring& value,
                                  const winrt::Windows::UI::Color& fallback) {
        if (_wcsicmp(value.c_str(), L"systemAccent") == 0) return accent;
        auto result = fallback;
        ParseHexColor(value, result);
        return result;
    };
    auto primary = resolveColor(settings.firstColor, accent);
    auto secondary = resolveColor(settings.secondColor,
        winrt::Windows::UI::Color{0xFF, 0xFF, 0xFF, 0xFF});
    auto outline = resolveColor(settings.outlineColor,
        winrt::Windows::UI::Color{0xFF, 0xFF, 0xFF, 0xFF});

    std::wstring primaryText = L"--";
    std::wstring secondaryText;
    double primaryRatio = 0;
    double secondaryRatio = 0;

    if (snapshot.loaded && widgetId == L"system-cpu") {
        primaryRatio = snapshot.totalPercent;
        if (settings.separateUtilization) {
            primaryRatio = snapshot.userPercent;
            secondaryRatio = snapshot.kernelPercent;
            primaryText = std::to_wstring(static_cast<int>(std::round(snapshot.userPercent))) + L"%";
            secondaryText = std::to_wstring(static_cast<int>(std::round(snapshot.kernelPercent))) + L"%";
        } else {
            primaryText = std::to_wstring(static_cast<int>(std::round(snapshot.totalPercent))) + L"%";
        }
    } else if (snapshot.loaded && widgetId == L"system-storage") {
        primaryText = FormatMetricRate(snapshot.primaryRate);
        secondaryText = FormatMetricRate(snapshot.secondaryRate);
        primaryRatio = snapshot.primaryPercent;
        secondaryRatio = snapshot.secondaryPercent;
    } else if (snapshot.loaded && widgetId == L"system-disk-usage") {
        primaryText = snapshot.drive + L"  " + FormatMetricBytes(snapshot.usedBytes) + L" used";
        secondaryText = FormatMetricBytes(snapshot.freeBytes) + L" free";
        primaryRatio = snapshot.usedPercent;
    } else if (snapshot.loaded && widgetId == L"system-network") {
        primaryText = FormatMetricRate(snapshot.secondaryRate); // Send, top.
        secondaryText = FormatMetricRate(snapshot.primaryRate); // Receive, bottom.
        double manualCapacity = settings.bandwidthKiloBytes * 1000.0;
        double sendCapacity = settings.autoBandwidth
            ? static_cast<double>(snapshot.sendLinkSpeedBitsPerSecond) / 8.0
            : manualCapacity;
        double receiveCapacity = settings.autoBandwidth
            ? static_cast<double>(snapshot.receiveLinkSpeedBitsPerSecond) / 8.0
            : manualCapacity;
        primaryRatio = sendCapacity > 0 ? snapshot.secondaryRate * 100.0 / sendCapacity : 0;
        secondaryRatio = receiveCapacity > 0 ? snapshot.primaryRate * 100.0 / receiveCapacity : 0;
    } else if (snapshot.loaded && widgetId == L"system-memory") {
        primaryText = std::to_wstring(static_cast<int>(std::round(snapshot.usedPercent))) + L"%";
        primaryRatio = snapshot.usedPercent;
    }
    primaryRatio = std::isfinite(primaryRatio) ? std::clamp(primaryRatio, 0.0, 100.0) : 0;
    secondaryRatio = std::isfinite(secondaryRatio) ? std::clamp(secondaryRatio, 0.0, 100.0) : 0;

    auto meterElement = FindNamedFrameworkElement(root, L"TaskbarWidgetsSystemMeter");
    auto meter = meterElement ? meterElement.try_as<wuxc::StackPanel>() : nullptr;
    if (!meter) return;
    double widgetWidth = SystemMetricWidgetWidth(widgetId);
    const double rowHeight = settings.displayMode == L"text" ? SystemMetricTextRowHeight() : 12.0;
    const double widgetHeight = rowHeight * 2.0;
    if (auto rootElement = root.try_as<wux::FrameworkElement>()) {
        rootElement.Width(widgetWidth);
        rootElement.Height(widgetHeight);
        rootElement.Margin(wux::ThicknessHelper::FromLengths(0, 0, 0, 0));
    }
    if (auto panel = FindNamedFrameworkElement(root, L"TaskbarWidgetsSystemPanel")) {
        panel.Width(widgetWidth);
        panel.Height(widgetHeight);
    }
    meter.Width(widgetWidth);
    meter.Height(widgetHeight);

    std::wstring signature = widgetId + L"|" + settings.displayMode + L"|" +
                             settings.firstColor + L"|" + settings.secondColor + L"|" + settings.outlineColor + L"|" +
                             primaryText + L"|" + secondaryText + L"|" +
                             std::to_wstring(rowHeight) + L"|" +
                             (settings.boldText ? L"bold" : L"regular");
    if (widgetId == L"system-cpu" && settings.showIndividualCores) {
        for (const auto& core : snapshot.cores) {
            signature += L"|" + core.id + L":" +
                         std::to_wstring(static_cast<int>(std::round(core.percent))) + L":" +
                         std::to_wstring(static_cast<int>(std::round(core.userPercent))) + L":" +
                         std::to_wstring(static_cast<int>(std::round(core.kernelPercent)));
        }
    }
    auto tag = meter.Tag();
    if (tag && std::wstring(winrt::unbox_value_or<winrt::hstring>(tag, L"").c_str()) == signature) {
        return;
    }
    meter.Tag(winrt::box_value(winrt::hstring(signature)));
    ClearXMeterChildren(meter);
    if (widgetId == L"system-disk-usage") {
        const auto details = snapshot.loaded ? primaryText + L"\n" + secondaryText : L"Drive unavailable";
        wuxc::ToolTipService::SetToolTip(meter, winrt::box_value(winrt::hstring(details)));
    }

    if (!snapshot.loaded) {
        meter.Children().Append(MakeXMeterTextPair(L"--", L"", std::max(8.0, widgetWidth), 10,
            primary, secondary, rowHeight, settings.boldText));
        return;
    }

    bool perCore = widgetId == L"system-cpu" && settings.showIndividualCores &&
                   !snapshot.cores.empty();
    std::vector<CpuCoreMetricSnapshot> cores = snapshot.cores;
    if (perCore && settings.combineLogicalCores) {
        std::vector<CpuCoreMetricSnapshot> combined;
        for (size_t i = 0; i < cores.size(); i += 2) {
            auto merged = cores[i];
            if (i + 1 < cores.size()) {
                merged.id += L"+" + cores[i + 1].id;
                merged.percent = (merged.percent + cores[i + 1].percent) / 2.0;
                merged.userPercent = (merged.userPercent + cores[i + 1].userPercent) / 2.0;
                merged.kernelPercent = (merged.kernelPercent + cores[i + 1].kernelPercent) / 2.0;
            }
            combined.push_back(merged);
        }
        cores = std::move(combined);
    }

    if (settings.displayMode == L"text") {
        if (perCore) {
            for (size_t index = 0; index < cores.size(); ++index) {
                const auto& core = cores[index];
                double user = core.userPercent;
                double kernel = core.kernelPercent;
                if (user <= 0.0 && kernel <= 0.0) user = core.percent;
                std::wstring top = std::to_wstring(static_cast<int>(std::round(
                    settings.separateUtilization ? kernel : core.percent))) + L"%";
                std::wstring bottom = settings.separateUtilization
                    ? std::to_wstring(static_cast<int>(std::round(user))) + L"%"
                    : L"";
                meter.Children().Append(MakeXMeterTextPair(
                    top, bottom, 44, 10, secondary, primary, rowHeight, settings.boldText));
            }
        } else if (widgetId == L"system-storage") {
            meter.Children().Append(MakeXMeterRatePair(
                primaryText, secondaryText, snapshot.primaryRate >= 1000.0,
                snapshot.secondaryRate >= 1000.0, primary, secondary, rowHeight, settings.boldText));
        } else if (widgetId == L"system-network") {
            meter.Children().Append(MakeXMeterRatePair(
                primaryText, secondaryText, snapshot.secondaryRate >= 1000.0,
                snapshot.primaryRate >= 1000.0, primary, secondary, rowHeight, settings.boldText));
        } else if (widgetId == L"system-disk-usage") {
            meter.Children().Append(MakeXMeterTextPair(
                primaryText, secondaryText, widgetWidth, 10, primary, secondary, rowHeight, settings.boldText));
        } else {
            meter.Children().Append(MakeXMeterTextPair(
                primaryText, secondaryText, 44, 10.0,
                widgetId == L"system-cpu" && settings.separateUtilization ? secondary : primary,
                primary, rowHeight, settings.boldText));
        }
    } else if (settings.displayMode == L"bar") {
        if (perCore) {
            for (size_t index = 0; index < cores.size(); ++index) {
                const auto& core = cores[index];
                double user = core.userPercent;
                double kernel = core.kernelPercent;
                if (user <= 0.0 && kernel <= 0.0) user = core.percent;
                meter.Children().Append(MakeXMeterVerticalBar(
                    settings.separateUtilization ? user : core.percent,
                    settings.separateUtilization ? kernel : 0.0,
                    8, primary, secondary, outline));
            }
        } else {
            meter.Children().Append(MakeXMeterVerticalBar(
                primaryRatio, widgetId == L"system-memory" ? 0.0 : secondaryRatio,
                8, primary, secondary, outline));
        }
    } else {
        if (perCore) {
            for (size_t index = 0; index < cores.size(); ++index) {
                double user = cores[index].userPercent;
                double kernel = cores[index].kernelPercent;
                if (user <= 0.0 && kernel <= 0.0) user = cores[index].percent;
                meter.Children().Append(MakeXMeterPie(
                    settings.separateUtilization ? user : cores[index].percent,
                    settings.separateUtilization ? kernel : 0.0,
                    24, primary, secondary, outline));
            }
        } else {
            meter.Children().Append(MakeXMeterPie(
                primaryRatio, widgetId == L"system-memory" ? 0.0 : secondaryRatio,
                24, primary, secondary, outline));
        }
    }
}

winrt::Windows::UI::Color ResolveDynamicColor(
    const std::wstring& value,
    const winrt::Windows::UI::Color& fallback =
        winrt::Windows::UI::Color{0xFF, 0xF8, 0xFA, 0xFC}) {
    if (_wcsicmp(value.c_str(), L"systemAccent") == 0) {
        COLORREF accent = GetSysColor(COLOR_HIGHLIGHT);
        return winrt::Windows::UI::Color{
            0xFF, GetRValue(accent), GetGValue(accent), GetBValue(accent)};
    }
    auto result = fallback;
    ParseHexColor(value, result);
    return result;
}

wdj::IJsonValue ResolveDynamicBinding(const wdj::JsonObject& context,
                                      const std::wstring& path) {
    if (!context || path.empty()) return nullptr;
    try {
        wdj::IJsonValue current = context;
        size_t start = 0;
        while (start < path.size()) {
            size_t dot = path.find(L'.', start);
            std::wstring key = path.substr(
                start, dot == std::wstring::npos ? std::wstring::npos : dot - start);
            if (key.empty() || current.ValueType() != wdj::JsonValueType::Object) {
                return nullptr;
            }
            auto object = current.GetObject();
            if (!object.HasKey(winrt::hstring(key))) return nullptr;
            current = object.GetNamedValue(winrt::hstring(key));
            if (dot == std::wstring::npos) return current;
            start = dot + 1;
        }
    } catch (...) {
    }
    return nullptr;
}

double DynamicNumber(const wdj::JsonObject& node,
                     const wdj::JsonObject& context,
                     PCWSTR key,
                     double fallback = 0.0) {
    try {
        if (!node || !node.HasKey(key)) return fallback;
        auto value = node.GetNamedValue(key);
        if (value.ValueType() == wdj::JsonValueType::Number) return value.GetNumber();
        if (value.ValueType() == wdj::JsonValueType::Object) {
            auto binding = value.GetObject();
            auto resolved = ResolveDynamicBinding(context, JsonString(binding, L"bind"));
            if (resolved && resolved.ValueType() == wdj::JsonValueType::Number) {
                return resolved.GetNumber();
            }
        }
    } catch (...) {
    }
    return fallback;
}

std::wstring FormatDynamicValue(const wdj::IJsonValue& value,
                                const std::wstring& format) {
    if (!value) return L"--";
    try {
        if (value.ValueType() == wdj::JsonValueType::String) {
            return std::wstring(value.GetString().c_str());
        }
        if (value.ValueType() == wdj::JsonValueType::Boolean) {
            return value.GetBoolean() ? L"true" : L"false";
        }
        if (value.ValueType() != wdj::JsonValueType::Number) return L"--";
        double number = value.GetNumber();
        if (!std::isfinite(number)) return L"--";
        if (_wcsicmp(format.c_str(), L"bytesPerSecond") == 0) {
            return FormatMetricRate(std::max(0.0, number));
        }
        if (_wcsicmp(format.c_str(), L"percent") == 0) {
            return std::to_wstring(static_cast<int>(std::round(number))) + L"%";
        }
        if (_wcsicmp(format.c_str(), L"duration") == 0) {
            long long seconds = static_cast<long long>(std::max(0.0, number));
            return std::to_wstring(seconds / 60) + L":" +
                   (seconds % 60 < 10 ? L"0" : L"") + std::to_wstring(seconds % 60);
        }
        double rounded = std::round(number);
        if (std::abs(number - rounded) < 0.001) {
            return std::to_wstring(static_cast<long long>(rounded));
        }
        wchar_t buffer[48]{};
        swprintf_s(buffer, L"%.2f", number);
        return buffer;
    } catch (...) {
        return L"--";
    }
}

std::wstring DynamicText(const wdj::JsonObject& node,
                         const wdj::JsonObject& context) {
    std::wstring text = JsonString(node, L"text");
    try {
        if (node.HasKey(L"bind")) {
            text += FormatDynamicValue(
                ResolveDynamicBinding(context, JsonString(node, L"bind")),
                JsonString(node, L"format"));
        }
        if (node.HasKey(L"segments")) {
            text.clear();
            auto segments = node.GetNamedArray(L"segments");
            for (uint32_t i = 0; i < segments.Size(); ++i) {
                auto segment = segments.GetObjectAt(i);
                text += JsonString(segment, L"text");
                auto bind = JsonString(segment, L"bind");
                if (!bind.empty()) {
                    text += FormatDynamicValue(
                        ResolveDynamicBinding(context, bind),
                        JsonString(segment, L"format"));
                }
            }
        }
    } catch (...) {
        return L"--";
    }
    return text.empty() ? L"--" : text;
}

std::wstring DynamicStringProperty(const wdj::JsonObject& node,
                                   const wdj::JsonObject& context,
                                   PCWSTR key,
                                   const std::wstring& fallback = L"") {
    try {
        if (!node || !node.HasKey(key)) return fallback;
        auto value = node.GetNamedValue(key);
        if (value.ValueType() == wdj::JsonValueType::String) {
            return std::wstring(value.GetString().c_str());
        }
        if (value.ValueType() == wdj::JsonValueType::Object) {
            auto binding = value.GetObject();
            auto resolved = ResolveDynamicBinding(
                context, JsonString(binding, L"bind"));
            if (resolved) {
                auto formatted = FormatDynamicValue(
                    resolved, JsonString(binding, L"format"));
                if (formatted != L"--") return formatted;
            }
            return JsonString(binding, L"fallback", fallback);
        }
    } catch (...) {
    }
    return fallback;
}

winrt::Windows::UI::Color DynamicColorProperty(
    const wdj::JsonObject& node,
    const wdj::JsonObject& context,
    PCWSTR key,
    const std::wstring& fallback) {
    return ResolveDynamicColor(
        DynamicStringProperty(node, context, key, fallback),
        ResolveDynamicColor(fallback));
}

wux::Thickness DynamicThickness(const wdj::JsonObject& node,
                                PCWSTR key,
                                double fallback = 0.0) {
    try {
        if (!node || !node.HasKey(key)) {
            return wux::ThicknessHelper::FromUniformLength(fallback);
        }
        auto value = node.GetNamedValue(key);
        if (value.ValueType() == wdj::JsonValueType::Number) {
            return wux::ThicknessHelper::FromUniformLength(
                std::clamp(value.GetNumber(), 0.0, 32.0));
        }
        if (value.ValueType() == wdj::JsonValueType::Object) {
            auto object = value.GetObject();
            return wux::ThicknessHelper::FromLengths(
                std::clamp(JsonNumber(object, L"left", fallback), 0.0, 32.0),
                std::clamp(JsonNumber(object, L"top", fallback), 0.0, 32.0),
                std::clamp(JsonNumber(object, L"right", fallback), 0.0, 32.0),
                std::clamp(JsonNumber(object, L"bottom", fallback), 0.0, 32.0));
        }
    } catch (...) {
    }
    return wux::ThicknessHelper::FromUniformLength(fallback);
}

void ApplyDynamicElementLayout(const wux::FrameworkElement& element,
                               const wdj::JsonObject& node) {
    const double width = JsonNumber(node, L"width", 0.0);
    const double height = JsonNumber(node, L"height", 0.0);
    if (width > 0.0) element.Width(std::clamp(width, 1.0, 640.0));
    if (height > 0.0) element.Height(std::clamp(height, 1.0, 480.0));
    const auto horizontal = JsonString(node, L"horizontalAlignment");
    if (horizontal == L"left") element.HorizontalAlignment(wux::HorizontalAlignment::Left);
    else if (horizontal == L"right") element.HorizontalAlignment(wux::HorizontalAlignment::Right);
    else if (horizontal == L"center") element.HorizontalAlignment(wux::HorizontalAlignment::Center);
    else if (horizontal == L"stretch") element.HorizontalAlignment(wux::HorizontalAlignment::Stretch);
    const auto vertical = JsonString(node, L"verticalAlignment");
    if (vertical == L"top") element.VerticalAlignment(wux::VerticalAlignment::Top);
    else if (vertical == L"bottom") element.VerticalAlignment(wux::VerticalAlignment::Bottom);
    else if (vertical == L"center") element.VerticalAlignment(wux::VerticalAlignment::Center);
    else if (vertical == L"stretch") element.VerticalAlignment(wux::VerticalAlignment::Stretch);
}

wux::UIElement MakeDynamicMarqueeText(const std::wstring& text,
                                      double fontSize,
                                      double viewportWidth,
                                      double viewportHeight,
                                      const winrt::Windows::UI::Color& color,
                                      const std::wstring& weight) {
    auto makeBlock = [&]() {
        auto block = MakeText(text.c_str(), fontSize);
        block.Foreground(wuxm::SolidColorBrush(color));
        block.TextWrapping(wux::TextWrapping::NoWrap);
        if (weight == L"semibold") {
            block.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
        } else if (weight == L"bold") {
            block.FontWeight(winrt::Windows::UI::Text::FontWeights::Bold());
        }
        block.Measure(wf::Size{10000.0f, static_cast<float>(viewportHeight)});
        return block;
    };

    auto first = makeBlock();
    const double textWidth =
        std::max(1.0, static_cast<double>(first.DesiredSize().Width));
    if (textWidth <= viewportWidth) {
        first.Width(viewportWidth);
        first.TextTrimming(wux::TextTrimming::CharacterEllipsis);
        return first;
    }

    wuxc::Grid viewport;
    viewport.Width(viewportWidth);
    viewport.Height(viewportHeight);
    wuxm::RectangleGeometry clip;
    clip.Rect(wf::Rect{0, 0, static_cast<float>(viewportWidth),
                      static_cast<float>(viewportHeight)});
    viewport.Clip(clip);

    wuxc::StackPanel strip;
    strip.Orientation(wuxc::Orientation::Horizontal);
    strip.Spacing(24);
    strip.Children().Append(first);
    strip.Children().Append(makeBlock());
    wuxm::TranslateTransform transform;
    strip.RenderTransform(transform);
    viewport.Children().Append(strip);
    const double resetAt = textWidth + 24.0;
    ConfigureMarqueeAnimation(strip, resetAt, 14.0);
    return viewport;
}

thread_local wuxc::Flyout g_dynamicWidgetPopup{nullptr};
thread_local wuxc::Border g_dynamicWidgetPopupShell{nullptr};
thread_local std::wstring g_dynamicWidgetPopupInstance;
thread_local std::wstring g_dynamicWidgetPopupSignature;
thread_local wuxc::Flyout g_appGroupFlyout{nullptr};
thread_local wuxcp::Popup g_appGroupHoverPopup{nullptr};
thread_local wux::DispatcherTimer g_appGroupHoverOpenTimer{nullptr};
thread_local wux::DispatcherTimer g_appGroupHoverCloseTimer{nullptr};
thread_local winrt::weak_ref<wux::UIElement> g_appGroupHoverPendingAnchor;
thread_local std::wstring g_appGroupHoverPendingFolder;
thread_local bool g_pointerInsideAppGroupHoverPopup = false;
thread_local RECT g_appGroupHoverScreenRectangle{};
thread_local bool g_appGroupHoverScreenRectangleValid = false;

void HideDynamicWidgetPopup() {
    if (g_dynamicWidgetPopup) {
        g_dynamicWidgetPopup.Hide();
        g_dynamicWidgetPopup.Content(nullptr);
    }
    g_dynamicWidgetPopup = nullptr;
    g_dynamicWidgetPopupShell = nullptr;
    g_dynamicWidgetPopupInstance.clear();
    g_dynamicWidgetPopupSignature.clear();
}

void HideAppGroupFlyout() {
    if (g_appGroupFlyout) {
        g_appGroupFlyout.Hide();
        g_appGroupFlyout.Content(nullptr);
    }
    g_appGroupFlyout = nullptr;
}

void HideAppGroupHoverStrip() {
    if (g_appGroupHoverOpenTimer) {
        g_appGroupHoverOpenTimer.Stop();
    }
    g_appGroupHoverPendingAnchor = {};
    g_appGroupHoverPendingFolder.clear();
    if (g_appGroupHoverCloseTimer) {
        g_appGroupHoverCloseTimer.Stop();
    }
    RestoreShiftedNativeTaskbarButtons();
    if (g_appGroupHoverPopup) {
        g_appGroupHoverPopup.IsOpen(false);
        g_appGroupHoverPopup.Child(nullptr);
    }
    g_appGroupHoverPopup = nullptr;
    g_pointerInsideAppGroupHoverPopup = false;
    g_appGroupHoverScreenRectangle = {};
    g_appGroupHoverScreenRectangleValid = false;
}

void ScheduleShowAppGroupHoverStrip(
    const wux::UIElement& anchor,
    const std::wstring& instanceId) {
    if (!anchor || instanceId.empty()) {
        return;
    }
    if (g_appGroupHoverCloseTimer) {
        g_appGroupHoverCloseTimer.Stop();
    }
    g_appGroupHoverPendingAnchor = winrt::make_weak(anchor);
    g_appGroupHoverPendingFolder = instanceId;
    if (!g_appGroupHoverOpenTimer) {
        wux::DispatcherTimer timer;
        timer.Interval(std::chrono::milliseconds(240));
        timer.Tick([](auto const& sender, auto const&) {
            sender.template as<wux::DispatcherTimer>().Stop();
            auto pendingAnchor = g_appGroupHoverPendingAnchor.get();
            const auto pendingFolder = g_appGroupHoverPendingFolder;
            g_appGroupHoverPendingAnchor = {};
            g_appGroupHoverPendingFolder.clear();
            if (pendingAnchor && !pendingFolder.empty()) {
                ShowAppGroupHoverStrip(pendingAnchor, pendingFolder);
            }
        });
        g_appGroupHoverOpenTimer = timer;
    }
    g_appGroupHoverOpenTimer.Stop();
    g_appGroupHoverOpenTimer.Start();
}

void ScheduleHideAppGroupHoverStrip() {
    if (g_appGroupHoverOpenTimer) {
        g_appGroupHoverOpenTimer.Stop();
    }
    g_appGroupHoverPendingAnchor = {};
    g_appGroupHoverPendingFolder.clear();
    if (!g_appGroupHoverCloseTimer) {
        wux::DispatcherTimer timer;
        timer.Interval(std::chrono::milliseconds(220));
        timer.Tick([](auto const& sender, auto const&) {
            auto timer = sender.template as<wux::DispatcherTimer>();
            timer.Stop();
            POINT cursor{};
            const bool pointerInsideScreenRectangle =
                g_appGroupHoverScreenRectangleValid &&
                GetCursorPos(&cursor) &&
                PtInRect(&g_appGroupHoverScreenRectangle, cursor);
            if (pointerInsideScreenRectangle ||
                (!g_appGroupHoverScreenRectangleValid &&
                 g_pointerInsideAppGroupHoverPopup)) {
                // Popup/anchor PointerExited ordering varies between Windows
                // 11 taskbar builds. Keep checking the physical hover region
                // until the cursor actually leaves it.
                timer.Start();
            } else {
                HideAppGroupHoverStrip();
            }
        });
        g_appGroupHoverCloseTimer = timer;
    }
    g_appGroupHoverCloseTimer.Stop();
    g_appGroupHoverCloseTimer.Start();
}

wux::UIElement BuildDynamicElement(
    const wdj::JsonObject& node,
    const wdj::JsonObject& context,
    const WidgetInstanceRuntime* instance = nullptr) {
    std::wstring type = JsonString(node, L"type");
    if (type == L"row" || type == L"column") {
        wuxc::StackPanel panel;
        panel.Orientation(type == L"row" ? wuxc::Orientation::Horizontal
                                          : wuxc::Orientation::Vertical);
        panel.Spacing(std::clamp(JsonNumber(node, L"gap", 0.0), 0.0, 24.0));
        panel.VerticalAlignment(wux::VerticalAlignment::Center);
        panel.Padding(DynamicThickness(node, L"padding"));
        ApplyDynamicElementLayout(panel, node);
        try {
            auto children = node.GetNamedArray(L"children");
            for (uint32_t i = 0; i < children.Size(); ++i) {
                panel.Children().Append(
                    BuildDynamicElement(children.GetObjectAt(i), context, instance));
            }
        } catch (...) {
            panel.Children().Append(MakeText(L"--", 10));
        }
        return panel;
    }
    if (type == L"card") {
        wuxc::Border card;
        try {
            if (node.HasKey(L"backgroundGradient")) {
                auto gradient = node.GetNamedObject(L"backgroundGradient");
                const auto start = DynamicColorProperty(
                    gradient, context, L"startColor", L"#FF0F172A");
                const auto end = DynamicColorProperty(
                    gradient, context, L"endColor", L"#FF111827");
                card.Background(MakeMediaGradientBrush(start, end));
            } else {
                card.Background(wuxm::SolidColorBrush(DynamicColorProperty(
                    node, context, L"backgroundColor", L"#CC111827")));
            }
        } catch (...) {
            card.Background(MakeBrush(0xCC, 0x11, 0x18, 0x27));
        }
        card.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(
            std::clamp(JsonNumber(node, L"radius", 10.0), 0.0, 24.0)));
        card.Padding(DynamicThickness(node, L"padding", 10.0));
        ApplyDynamicElementLayout(card, node);
        wuxc::StackPanel content;
        content.Orientation(wuxc::Orientation::Vertical);
        content.Spacing(std::clamp(JsonNumber(node, L"gap", 6.0), 0.0, 24.0));
        try {
            auto children = node.GetNamedArray(L"children");
            for (uint32_t i = 0; i < children.Size(); ++i) {
                content.Children().Append(
                    BuildDynamicElement(children.GetObjectAt(i), context, instance));
            }
        } catch (...) {
            content.Children().Append(MakeText(L"--", 10));
        }
        card.Child(content);
        return card;
    }
    if (type == L"button") {
        wuxc::Button button;
        button.Name(L"TaskbarWidgetsDynamicActionButton");
        const std::wstring glyph =
            DynamicStringProperty(node, context, L"glyph");
        const std::wstring label = DynamicStringProperty(
            node, context, L"label",
            DynamicStringProperty(node, context, L"text", L"Action"));
        if (!glyph.empty()) {
            wuxc::FontIcon icon;
            icon.Glyph(winrt::hstring(glyph));
            icon.FontFamily(wuxm::FontFamily(L"Segoe MDL2 Assets"));
            icon.FontSize(std::clamp(JsonNumber(node, L"fontSize", 10.0), 8.0, 32.0));
            icon.Foreground(wuxm::SolidColorBrush(DynamicColorProperty(
                node, context, L"color", L"#FFFFFFFF")));
            button.Content(icon);
        } else {
            button.Content(winrt::box_value(winrt::hstring(label)));
            button.Foreground(wuxm::SolidColorBrush(DynamicColorProperty(
                node, context, L"color", L"#FFF8FAFC")));
        }
        const double height = JsonNumber(node, L"height", 30.0);
        button.MinHeight(0);
        button.Height(std::clamp(height, 12.0, 480.0));
        ApplyDynamicElementLayout(button, node);
        button.Padding(DynamicThickness(node, L"padding", 0.0));
        button.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(
            std::clamp(JsonNumber(node, L"radius", height / 2.0), 0.0, 24.0)));
        button.BorderThickness(wux::ThicknessHelper::FromUniformLength(0));
        button.Background(wuxm::SolidColorBrush(DynamicColorProperty(
            node, context, L"backgroundColor", L"#00000000")));
        const std::wstring action = JsonString(node, L"action");
        if (instance && !action.empty()) {
            const auto widgetId = instance->designId;
            const auto instanceId = instance->instanceId;
            button.Click([widgetId, instanceId, action](
                auto const&, wux::RoutedEventArgs const&) {
                if (action == L"$close") {
                    HideDynamicWidgetPopup();
                } else if (action == L"$settings") {
                    WriteTaskbarWidgetsCommand(L"openSettings", L"", widgetId);
                    HideDynamicWidgetPopup();
                } else {
                    WriteCommunityWidgetCommand(widgetId, instanceId, action);
                }
            });
        }
        return button;
    }
    if (type == L"text" || type == L"icon") {
        const std::wstring text = type == L"icon"
            ? DynamicStringProperty(node, context, L"glyph", L"\xE7C3")
            : DynamicText(node, context);
        const double fontSize =
            std::clamp(JsonNumber(node, L"fontSize", 10.0), 8.0, 32.0);
        const auto color = DynamicColorProperty(
            node, context, L"color", L"#FFF8FAFC");
        const auto weight = JsonString(node, L"fontWeight");
        const double width = JsonNumber(node, L"width", 0.0);
        const double height = JsonNumber(node, L"height", fontSize + 5.0);
        if (type == L"text" && JsonBool(node, L"marquee", false) && width > 0.0) {
            auto marquee = MakeDynamicMarqueeText(
                text, fontSize, width, height, color, weight);
            if (auto framework = marquee.try_as<wux::FrameworkElement>()) {
                ApplyDynamicElementLayout(framework, node);
            }
            return marquee;
        }
        auto block = MakeText(text.c_str(), fontSize);
        block.Foreground(wuxm::SolidColorBrush(color));
        if (type == L"icon") {
            block.FontFamily(wuxm::FontFamily(L"Segoe MDL2 Assets"));
        }
        if (weight == L"semibold") {
            block.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
        } else if (weight == L"bold") {
            block.FontWeight(winrt::Windows::UI::Text::FontWeights::Bold());
        }
        if (JsonString(node, L"trimming") == L"characterEllipsis") {
            block.TextTrimming(wux::TextTrimming::CharacterEllipsis);
            block.TextWrapping(wux::TextWrapping::NoWrap);
        }
        block.VerticalAlignment(wux::VerticalAlignment::Center);
        ApplyDynamicElementLayout(block, node);
        return block;
    }
    if (type == L"spacer") {
        wuxc::Border spacer;
        spacer.Width(std::clamp(JsonNumber(node, L"width", 3.0), 0.0, 96.0));
        spacer.Height(std::clamp(JsonNumber(node, L"height", 1.0), 0.0, 480.0));
        return spacer;
    }
    if (type == L"divider") {
        wuxc::Border divider;
        divider.Width(std::max(1.0, JsonNumber(node, L"width", 1.0)));
        divider.Height(std::max(1.0, JsonNumber(node, L"height", 16.0)));
        divider.Background(wuxm::SolidColorBrush(ResolveDynamicColor(
            JsonString(node, L"color", L"#66FFFFFF"))));
        return divider;
    }

    double value = DynamicNumber(node, context, L"value", 0.0);
    double percent = value <= 1.0 ? value * 100.0 : value;
    percent = std::clamp(std::isfinite(percent) ? percent : 0.0, 0.0, 100.0);
    auto color = ResolveDynamicColor(JsonString(node, L"color", L"systemAccent"));
    auto outline = ResolveDynamicColor(JsonString(node, L"outlineColor", L"#99FFFFFF"));
    if (type == L"bar") {
        return MakeXMeterVerticalBar(percent, 0.0,
            std::clamp(JsonNumber(node, L"width", 8.0), 4.0, 48.0),
            color, color, outline);
    }
    if (type == L"pie") {
        double diameter = std::clamp(JsonNumber(node, L"diameter", 24.0), 8.0, 48.0);
        return MakeXMeterPie(percent, 0.0, diameter, color, color, outline);
    }
    if (type == L"progress" || type == L"sparkline") {
        double width = std::clamp(JsonNumber(node, L"width", 48.0), 8.0, 240.0);
        double height = std::clamp(JsonNumber(node, L"height", 4.0), 2.0, 24.0);
        wuxc::Grid track;
        track.Width(width);
        track.Height(height);
        track.Background(MakeBrush(0x30, 0xFF, 0xFF, 0xFF));
        wuxc::Border fill;
        fill.Width(width * percent / 100.0);
        fill.Height(height);
        fill.HorizontalAlignment(wux::HorizontalAlignment::Left);
        fill.Background(wuxm::SolidColorBrush(color));
        track.Children().Append(fill);
        return track;
    }
    if (type == L"image") {
        const double width = std::clamp(JsonNumber(node, L"width", 24.0), 1.0, 640.0);
        const double height = std::clamp(JsonNumber(node, L"height", 24.0), 1.0, 480.0);
        const auto source = DynamicStringProperty(node, context, L"source");
        wuxc::Border frame;
        frame.Width(width);
        frame.Height(height);
        frame.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(
            std::clamp(JsonNumber(node, L"radius", 0.0), 0.0, 24.0)));
        frame.Background(wuxm::SolidColorBrush(DynamicColorProperty(
            node, context, L"backgroundColor", L"#FF171B24")));
        ApplyDynamicElementLayout(frame, node);
        if (!source.empty() && FileExists(source)) {
            try {
                wuxmi::BitmapImage bitmap;
                bitmap.UriSource(wf::Uri(ToFileUri(source)));
                wuxc::Image image;
                image.Source(bitmap);
                image.Width(width);
                image.Height(height);
                const auto stretch = JsonString(node, L"stretch", L"uniformToFill");
                image.Stretch(stretch == L"uniform" ? wuxm::Stretch::Uniform
                              : stretch == L"fill" ? wuxm::Stretch::Fill
                              : wuxm::Stretch::UniformToFill);
                frame.Child(image);
            } catch (...) {
            }
        }
        return frame;
    }
    return MakeText(L"--", 10);
}

wdj::JsonObject ReadDynamicWidgetContext(const WidgetInstanceRuntime& instance) {
    wdj::JsonObject context;
    context.Insert(L"data", wdj::JsonObject());
    context.Insert(L"settings", wdj::JsonObject());
    try {
        std::wstring path = GetTaskbarWidgetsPath(
            (L"State\\" + instance.instanceId + L".json").c_str());
        std::wstring json = Utf8ToWide(ReadUtf8File(path));
        if (json.empty()) return context;
        auto snapshot = wdj::JsonObject::Parse(winrt::hstring(json));
        if (snapshot.HasKey(L"data")) context.SetNamedValue(L"data", snapshot.GetNamedValue(L"data"));
        if (snapshot.HasKey(L"settings")) context.SetNamedValue(L"settings", snapshot.GetNamedValue(L"settings"));
    } catch (...) {
    }
    return context;
}

bool ShowDynamicWidgetContextMenu(const std::wstring& widgetId,
                                  const std::wstring& instanceId) {
    const auto* definition = FindDynamicWidget(widgetId);
    if (!definition || !definition->expandedLayout ||
        _wcsicmp(definition->renderer.c_str(), L"native") != 0 ||
        _wcsicmp(definition->activation.c_str(), L"manual") != 0) {
        return false;
    }

    struct ContextAction {
        std::wstring label;
        std::wstring action;
    };
    std::vector<ContextAction> actions;
    try {
        WidgetInstanceRuntime instance;
        instance.id = instanceId;
        instance.instanceId = instanceId;
        instance.designId = widgetId;
        auto context = ReadDynamicWidgetContext(instance);

        std::function<void(const wdj::JsonObject&)> collect =
            [&](const wdj::JsonObject& node) {
                if (actions.size() >= 16) return;
                if (JsonString(node, L"type") == L"button") {
                    const auto action = JsonString(node, L"action");
                    if (!action.empty() && action != L"$close") {
                        actions.push_back(ContextAction{
                            DynamicStringProperty(
                                node, context, L"label",
                                DynamicStringProperty(
                                    node, context, L"text", L"Action")),
                            action});
                    }
                    return;
                }
                try {
                    auto children = node.GetNamedArray(L"children");
                    for (uint32_t index = 0; index < children.Size(); ++index) {
                        collect(children.GetObjectAt(index));
                    }
                } catch (...) {
                }
            };
        collect(definition->expandedLayout);
        if (actions.empty()) return false;

        HMENU menu = CreatePopupMenu();
        if (!menu) return false;
        constexpr UINT_PTR kFirstAction = 1200;
        constexpr UINT_PTR kSettingsAction = 1299;

        bool enabled = false;
        try {
            enabled = context.GetNamedObject(L"data")
                          .GetNamedBoolean(L"enabled", false);
        } catch (...) {
        }
        for (size_t index = 0; index < actions.size(); ++index) {
            UINT flags = MF_STRING;
            if ((actions[index].action == L"enable" && enabled) ||
                (actions[index].action == L"disable" && !enabled)) {
                flags |= MF_GRAYED;
            }
            AppendMenuW(menu, flags, kFirstAction + index,
                        actions[index].label.c_str());
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kSettingsAction, L"Widget Settings");

        POINT point{};
        GetCursorPos(&point);
        HWND owner = GetForegroundWindow();
        if (!owner) owner = GetDesktopWindow();
        SetForegroundWindow(owner);
        const UINT command = TrackPopupMenu(
            menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
            point.x, point.y, 0, owner, nullptr);
        DestroyMenu(menu);

        if (command >= kFirstAction &&
            command < kFirstAction + actions.size()) {
            const auto& action = actions[command - kFirstAction].action;
            if (action == L"$settings") {
                WriteTaskbarWidgetsCommand(L"openSettings", L"", widgetId);
            } else {
                WriteCommunityWidgetCommand(widgetId, instanceId, action);
            }
        } else if (command == kSettingsAction) {
            WriteTaskbarWidgetsCommand(L"openSettings", L"", widgetId);
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool ShowDynamicWidgetPopup(const wux::UIElement& anchor,
                            const std::wstring& widgetId,
                            const std::wstring& instanceId) {
    const auto* definition = FindDynamicWidget(widgetId);
    if (!definition || !definition->expandedLayout ||
        _wcsicmp(definition->renderer.c_str(), L"native") != 0) {
        return false;
    }
    HideDynamicWidgetPopup();
    try {
        WidgetInstanceRuntime instance;
        instance.id = instanceId;
        instance.instanceId = instanceId;
        instance.designId = widgetId;

        wuxc::Border shell;
        shell.Width(definition->expandedWidth);
        shell.Height(definition->expandedHeight);
        shell.Padding(wux::ThicknessHelper::FromUniformLength(12));
        shell.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(14));
        shell.Background(MakeBrush(0xFA, 0x08, 0x12, 0x20));
        shell.BorderBrush(MakeBrush(0x90, 0x22, 0xD3, 0xEE));
        shell.BorderThickness(wux::ThicknessHelper::FromUniformLength(1));
        shell.Child(BuildDynamicElement(
            definition->expandedLayout, ReadDynamicWidgetContext(instance), &instance));

        wuxc::Flyout popup;
        popup.Content(shell);
        HWND taskbar = FindCurrentProcessTaskbarWindow();
        RECT taskbarRect{};
        RECT monitorRect{};
        bool taskbarAtBottom = true;
        if (taskbar && GetWindowRect(taskbar, &taskbarRect)) {
            HMONITOR monitor =
                MonitorFromWindow(taskbar, MONITOR_DEFAULTTONEAREST);
            MONITORINFO monitorInfo{sizeof(monitorInfo)};
            if (GetMonitorInfo(monitor, &monitorInfo)) {
                monitorRect = monitorInfo.rcMonitor;
                taskbarAtBottom =
                    taskbarRect.top >= monitorRect.top +
                        (monitorRect.bottom - monitorRect.top) / 2;
            }
        }
        const bool expandUp = definition->expandDirection == L"up" ||
            (definition->expandDirection == L"auto" && taskbarAtBottom);
        popup.Placement(expandUp ? wuxcp::FlyoutPlacementMode::Top
                                 : wuxcp::FlyoutPlacementMode::Bottom);

        g_dynamicWidgetPopup = popup;
        g_dynamicWidgetPopupShell = shell;
        g_dynamicWidgetPopupInstance = instanceId;
        g_dynamicWidgetPopupSignature.clear();
        popup.ShowAt(anchor.as<wux::FrameworkElement>());
        Wh_Log(L"Native flyout ShowAt completed: %s; open=%d",
               widgetId.c_str(), popup.IsOpen() ? 1 : 0);
        return true;
    } catch (const winrt::hresult_error& error) {
        Wh_Log(L"Native flyout failed for %s: 0x%08X %s",
               widgetId.c_str(), static_cast<unsigned>(error.code().value),
               error.message().c_str());
        HideDynamicWidgetPopup();
        return false;
    } catch (...) {
        Wh_Log(L"Native flyout failed for %s with an unknown error.",
               widgetId.c_str());
        HideDynamicWidgetPopup();
        return false;
    }
}

std::wstring AppGroupItemInitial(const std::wstring& label) {
    for (wchar_t value : label) {
        if (value != L' ' && value != L'\t' && value != L'\r' &&
            value != L'\n') {
            return std::wstring(1, value);
        }
    }
    return L"+";
}

void SetAppGroupIcon(wux::UIElement const& root,
                     size_t index,
                     const AppGroupItemSnapshot* item) {
    const std::wstring suffix = std::to_wstring(index);
    const std::wstring imageName = L"TaskbarWidgetsAppGroupIcon" + suffix;
    const std::wstring fallbackName =
        L"TaskbarWidgetsAppGroupFallback" + suffix;
    auto imageElement = FindNamedFrameworkElement(root, imageName.c_str());
    auto image = imageElement ? imageElement.try_as<wuxc::Image>() : nullptr;
    auto fallback = FindNamedTextBlock(root, fallbackName.c_str());
    auto nativeSource = item && !item->appId.empty()
                            ? FindGroupedTaskbarIconSource(item->appId)
                            : nullptr;
    const bool hasFileImage = item && !item->iconPath.empty() &&
                              FileExists(item->iconPath);
    const bool hasImage = nativeSource || hasFileImage;

    if (fallback) {
        fallback.Text(item ? AppGroupItemInitial(item->label) : L"+");
        fallback.Visibility(hasImage ? wux::Visibility::Collapsed
                                     : wux::Visibility::Visible);
    }
    if (!image) {
        return;
    }

    if (!hasImage) {
        image.Source(nullptr);
        image.Tag(nullptr);
        image.Visibility(wux::Visibility::Collapsed);
        return;
    }
    try {
        if (nativeSource) {
            image.Source(nativeSource);
            image.Tag(nullptr);
        } else {
            SetNamedImageFileSource(root, imageName.c_str(), item->iconPath);
        }
        image.Visibility(wux::Visibility::Visible);
    } catch (...) {
        image.Source(nullptr);
        image.Tag(nullptr);
        image.Visibility(wux::Visibility::Collapsed);
        if (fallback) {
            fallback.Visibility(wux::Visibility::Visible);
        }
    }
}

void RefreshAppGroupPanel(wux::UIElement const& root) {
    const AppGroupSnapshot snapshot = ReadAppGroupSnapshot();
    // Populate the native taskbar icon cache before painting the compact stack.
    // On the first refresh the cache is otherwise still empty and the surface
    // stays on its text fallback until some unrelated state change occurs.
    ApplyGroupedTaskbarButtonVisibility(root);
    const size_t itemCount = snapshot.items.size();
    const size_t visibleCount = std::max<size_t>(1, std::min<size_t>(3, itemCount));
    for (size_t index = 0; index < 3; ++index) {
        const std::wstring frameName =
            L"TaskbarWidgetsAppGroupIconFrame" + std::to_wstring(index);
        const bool visible = index < visibleCount;
        SetNamedVisibility(root, frameName.c_str(),
                           visible ? wux::Visibility::Visible
                                    : wux::Visibility::Collapsed);
        SetAppGroupIcon(root, index,
                        index < itemCount ? &snapshot.items[index] : nullptr);
    }

    SetNamedText(root, L"TaskbarWidgetsAppGroupCountText",
                 std::to_wstring(itemCount));
    SetNamedVisibility(root, L"TaskbarWidgetsAppGroupCountBadge",
                       itemCount > 1 ? wux::Visibility::Visible
                                     : wux::Visibility::Collapsed);

    auto buttonElement =
        FindNamedFrameworkElement(root, L"TaskbarWidgetsAppGroupButton");
    if (auto button = buttonElement.try_as<wuxc::Button>()) {
        std::wstring accessibleName = snapshot.groupName + L", ";
        accessibleName += itemCount == 0
                              ? L"no applications configured"
                              : std::to_wstring(itemCount) +
                                    (itemCount == 1 ? L" application"
                                                    : L" applications");
        wuxa::AutomationProperties::SetName(button, accessibleName);
    }
}

wux::UIElement MakeAppGroupFlyoutIcon(const AppGroupItemSnapshot& item) {
    wuxc::Border frame;
    frame.Width(32);
    frame.Height(32);
    frame.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(4));
    frame.Background(MakeBrush(0x00, 0x00, 0x00, 0x00));
    frame.BorderThickness(wux::ThicknessHelper::FromUniformLength(0));

    if (!item.appId.empty()) {
        if (auto source = FindGroupedTaskbarIconSource(item.appId)) {
            wuxc::Image image;
            image.Width(28);
            image.Height(28);
            image.Stretch(wuxm::Stretch::Uniform);
            image.Source(source);
            frame.Child(image);
            return frame;
        }
    }

    if (!item.iconPath.empty() && FileExists(item.iconPath)) {
        try {
            wuxmi::BitmapImage source;
            source.UriSource(wf::Uri(ToFileUri(item.iconPath)));
            wuxc::Image image;
            image.Width(28);
            image.Height(28);
            image.Stretch(wuxm::Stretch::Uniform);
            frame.Child(image);
            image.Source(source);
            return frame;
        } catch (...) {
        }
    }

    auto initial = MakeText(AppGroupItemInitial(item.label).c_str(), 13, 0xF4);
    initial.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
    initial.HorizontalAlignment(wux::HorizontalAlignment::Center);
    initial.VerticalAlignment(wux::VerticalAlignment::Center);
    frame.Child(initial);
    return frame;
}

wux::UIElement MakeTaskbarFolderSlotContent(
    const AppGroupSnapshot& snapshot) {
    wuxc::Canvas canvas;
    canvas.Name(L"TaskbarWidgetsTaskbarFolderSlot");
    canvas.Width(32);
    canvas.Height(32);
    canvas.HorizontalAlignment(wux::HorizontalAlignment::Center);
    canvas.VerticalAlignment(wux::VerticalAlignment::Center);
    canvas.IsHitTestVisible(false);
    wuxma::ContentThemeTransition contentTransition;
    contentTransition.HorizontalOffset(8.0);
    canvas.Transitions().Append(contentTransition);

    const size_t count = std::min<size_t>(snapshot.items.size(), 4);
    for (size_t index = 0; index < count; ++index) {
        const bool compactGrid = count >= 3;
        const double size = compactGrid ? 14.0 : 20.0;
        double left = 0;
        double top = 0;
        if (compactGrid) {
            left = (index % 2) * 16.0 + 1.0;
            top = (index / 2) * 16.0 + 1.0;
        } else if (count == 2) {
            left = index == 0 ? 1.0 : 11.0;
            top = index == 0 ? 5.0 : 7.0;
        } else {
            left = 6.0;
            top = 6.0;
        }

        wuxc::Border tile;
        tile.Width(size);
        tile.Height(size);
        tile.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(
            compactGrid ? 3.0 : 5.0));
        tile.Background(MakeBrush(0x28, 0xFF, 0xFF, 0xFF));

        const auto& item = snapshot.items[index];
        bool hasIcon = false;
        if (!item.appId.empty()) {
            if (auto source = FindGroupedTaskbarIconSource(item.appId)) {
                wuxc::Image image;
                image.Width(size);
                image.Height(size);
                image.Stretch(wuxm::Stretch::Uniform);
                image.Source(source);
                tile.Child(image);
                hasIcon = true;
            }
        }
        if (!hasIcon && !item.iconPath.empty() && FileExists(item.iconPath)) {
            try {
                wuxmi::BitmapImage source;
                source.UriSource(wf::Uri(ToFileUri(item.iconPath)));
                wuxc::Image image;
                image.Width(size);
                image.Height(size);
                image.Stretch(wuxm::Stretch::Uniform);
                image.Source(source);
                tile.Child(image);
                hasIcon = true;
            } catch (...) {
            }
        }
        if (!hasIcon) {
            auto initial = MakeText(
                AppGroupItemInitial(item.label).c_str(),
                compactGrid ? 8 : 10, 0xF4);
            initial.HorizontalAlignment(wux::HorizontalAlignment::Center);
            initial.VerticalAlignment(wux::VerticalAlignment::Center);
            tile.Child(initial);
        }
        wuxc::Canvas::SetLeft(tile, left);
        wuxc::Canvas::SetTop(tile, top);
        canvas.Children().Append(tile);
    }
    wuxa::AutomationProperties::SetName(
        canvas, snapshot.groupName + L", " +
                    std::to_wstring(snapshot.items.size()) + L" applications");
    return canvas;
}

wux::UIElement MakeTaskbarFolderDropPreviewContent(
    const TaskbarFolderDropPreviewRequest& request,
    const wuxm::ImageSource& sourceIcon,
    const wuxm::ImageSource& targetIcon) {
    wuxc::Canvas canvas;
    canvas.Name(L"TaskbarWidgetsTaskbarFolderDropPreview");
    canvas.Width(32);
    canvas.Height(32);
    canvas.HorizontalAlignment(wux::HorizontalAlignment::Center);
    canvas.VerticalAlignment(wux::VerticalAlignment::Center);
    canvas.IsHitTestVisible(false);

    const std::array<wuxm::ImageSource, 2> icons{sourceIcon, targetIcon};
    const std::array<std::wstring, 2> labels{
        request.sourceLabel, request.targetLabel};
    for (size_t index = 0; index < icons.size(); ++index) {
        wuxc::Border tile;
        tile.Width(20);
        tile.Height(20);
        tile.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(5));
        tile.Background(MakeBrush(0x28, 0xFF, 0xFF, 0xFF));
        if (icons[index]) {
            wuxc::Image image;
            image.Width(20);
            image.Height(20);
            image.Stretch(wuxm::Stretch::Uniform);
            image.Source(icons[index]);
            tile.Child(image);
        } else {
            auto initial = MakeText(
                AppGroupItemInitial(labels[index]).c_str(), 10, 0xF4);
            initial.HorizontalAlignment(wux::HorizontalAlignment::Center);
            initial.VerticalAlignment(wux::VerticalAlignment::Center);
            tile.Child(initial);
        }
        wuxc::Canvas::SetLeft(tile, index == 0 ? 1.0 : 11.0);
        wuxc::Canvas::SetTop(tile, index == 0 ? 5.0 : 7.0);
        canvas.Children().Append(tile);
    }
    return canvas;
}

bool ShowAppGroupHoverStrip(const wux::UIElement& anchor,
                            const std::wstring& instanceId) {
    if (!anchor || instanceId.empty()) {
        return false;
    }
    if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) {
        return false;
    }

    HideDynamicWidgetPopup();
    HideAppGroupFlyout();
    HideAppGroupHoverStrip();
    try {
        const AppGroupSnapshot snapshot = ReadAppGroupSnapshot(instanceId);
        if (snapshot.items.empty()) {
            return false;
        }

        auto anchorElement = anchor.as<wux::FrameworkElement>();
        HWND taskbar = FindCurrentProcessTaskbarWindow();
        RECT taskbarRectangle{};
        const bool hasTaskbarRectangle =
            taskbar && GetWindowRect(taskbar, &taskbarRectangle);
        const double scale = taskbar
                                 ? static_cast<double>(GetDpiForWindow(taskbar)) /
                                       96.0
                                 : 1.0;
        const auto anchorPoint =
            anchorElement.TransformToVisual(nullptr).TransformPoint({0, 0});
        const double anchorWidth =
            anchorElement.ActualWidth() > 0 ? anchorElement.ActualWidth() : 44.0;
        const double buttonHeight =
            std::clamp(anchorElement.ActualHeight(), 40.0, 48.0);
        const double stripWidth =
            anchorWidth * static_cast<double>(snapshot.items.size());

        bool openLeft = false;
        if (hasTaskbarRectangle) {
            const double anchorScreenLeft =
                taskbarRectangle.left + anchorPoint.X * scale;
            const double anchorScreenRight =
                anchorScreenLeft + anchorWidth * scale;
            double leftBoundary = static_cast<double>(taskbarRectangle.left);
            double rightBoundary = static_cast<double>(taskbarRectangle.right);

            CachedTaskbarUiaButtons cached;
            {
                std::lock_guard lock(g_taskbarUiaCacheMutex);
                auto found = g_taskbarUiaButtonCache.find(taskbar);
                if (found != g_taskbarUiaButtonCache.end()) {
                    cached = found->second;
                }
            }
            auto isGroupedRectangle = [&](const RECT& rectangle) {
                for (const auto& app : cached.appButtons) {
                    if (!EqualRect(&rectangle, &app.rectangle)) {
                        continue;
                    }
                    for (const auto& item : snapshot.items) {
                        if (!item.appId.empty() &&
                            _wcsicmp(item.appId.c_str(), app.appId.c_str()) == 0) {
                            return true;
                        }
                    }
                }
                return false;
            };
            for (const RECT& obstacle : cached.rectangles) {
                if (isGroupedRectangle(obstacle)) {
                    continue;
                }
                if (obstacle.right <= anchorScreenLeft) {
                    leftBoundary = std::max(
                        leftBoundary, static_cast<double>(obstacle.right));
                } else if (obstacle.left >= anchorScreenRight) {
                    rightBoundary = std::min(
                        rightBoundary, static_cast<double>(obstacle.left));
                }
            }

            const double neededExtra =
                std::max(0.0, (stripWidth - anchorWidth) * scale);
            const double leftSpace =
                std::max(0.0, anchorScreenLeft - leftBoundary);
            const double rightSpace =
                std::max(0.0, rightBoundary - anchorScreenRight);
            const bool preferLeft =
                (anchorScreenLeft + anchorScreenRight) / 2.0 >=
                (taskbarRectangle.left + taskbarRectangle.right) / 2.0;
            if (preferLeft) {
                openLeft = leftSpace >= neededExtra || rightSpace < neededExtra;
            } else {
                openLeft = !(rightSpace >= neededExtra || leftSpace < neededExtra);
            }
        }

        wuxc::Border shell;
        shell.Name(L"TaskbarWidgetsAppGroupHoverStrip");
        shell.Width(stripWidth);
        shell.Height(buttonHeight);
        shell.Padding(wux::ThicknessHelper::FromUniformLength(0));
        shell.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(0));
        shell.Background(MakeBrush(0x00, 0x00, 0x00, 0x00));
        shell.BorderThickness(wux::ThicknessHelper::FromUniformLength(0));

        wuxc::StackPanel strip;
        strip.Orientation(wuxc::Orientation::Horizontal);
        strip.Width(stripWidth);
        strip.Height(buttonHeight);
        wuxma::EntranceThemeTransition entrance;
        entrance.FromHorizontalOffset(openLeft ? 12.0 : -12.0);
        entrance.IsStaggeringEnabled(true);
        strip.ChildrenTransitions().Append(entrance);
        for (const auto& item : snapshot.items) {
            wuxc::Button button;
            button.Width(anchorWidth);
            button.Height(buttonHeight);
            button.MinWidth(0);
            button.MinHeight(0);
            button.Padding(wux::ThicknessHelper::FromUniformLength(4));
            button.BorderThickness(wux::ThicknessHelper::FromUniformLength(0));
            button.Background(MakeBrush(0x01, 0x00, 0x00, 0x00));
            button.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(8));
            wuxa::AutomationProperties::SetAutomationId(
                button, L"TaskbarWidgetsAppGroupExpandedItem_" + item.itemId);
            wuxa::AutomationProperties::SetName(button, item.label);
            button.Content(MakeAppGroupFlyoutIcon(item));

            const std::wstring stableItemId = item.itemId;
            const std::wstring stableAppId = item.appId;
            button.Click([instanceId, stableItemId, stableAppId](
                             auto const&, wux::RoutedEventArgs const&) {
                const bool invoked = !stableAppId.empty() &&
                                     InvokeGroupedTaskbarApp(stableAppId);
                if (!invoked) {
                    WriteTaskbarFolderMemberCommand(
                        L"taskbarFolderLaunch", instanceId, stableItemId);
                }
                HideAppGroupHoverStrip();
            });
            wuxc::ToolTipService::SetToolTip(
                button, winrt::box_value(L"Right-click to remove from folder"));
            wuxc::MenuFlyout contextMenu;
            wuxc::MenuFlyoutItem removeItem;
            removeItem.Text(L"Remove from folder");
            removeItem.Click(
                [instanceId, stableItemId](auto const&, auto const&) {
                    WriteTaskbarFolderMemberCommand(
                        L"taskbarFolderRemove", instanceId, stableItemId);
                    HideAppGroupHoverStrip();
                });
            contextMenu.Items().Append(removeItem);
            contextMenu.Opened([](auto const&, auto const&) {
                g_pointerInsideAppGroupHoverPopup = true;
                if (g_appGroupHoverCloseTimer) {
                    g_appGroupHoverCloseTimer.Stop();
                }
            });
            contextMenu.Closed([](auto const&, auto const&) {
                g_pointerInsideAppGroupHoverPopup = false;
                ScheduleHideAppGroupHoverStrip();
            });
            button.ContextFlyout(contextMenu);
            strip.Children().Append(button);
        }
        shell.Child(strip);
        shell.PointerEntered([](auto const&, auto const&) {
            g_pointerInsideAppGroupHoverPopup = true;
            if (g_appGroupHoverCloseTimer) {
                g_appGroupHoverCloseTimer.Stop();
            }
        });
        shell.PointerExited([](auto const&, auto const&) {
            g_pointerInsideAppGroupHoverPopup = false;
            ScheduleHideAppGroupHoverStrip();
        });

        ShiftNativeTaskbarButtonsForFolderExpansion(
            anchor, std::max(0.0, stripWidth - anchorWidth), openLeft);

        const double popupLeft =
            openLeft ? anchorPoint.X - (stripWidth - anchorWidth)
                     : anchorPoint.X;
        const double popupTop =
            anchorPoint.Y +
            std::max(0.0, (anchorElement.ActualHeight() - buttonHeight) / 2.0);

        wuxcp::Popup popup;
        popup.XamlRoot(anchorElement.XamlRoot());
        popup.IsLightDismissEnabled(false);
        popup.HorizontalOffset(popupLeft);
        popup.VerticalOffset(popupTop);
        popup.Child(shell);
        g_appGroupHoverPopup = popup;
        popup.IsOpen(true);
        if (hasTaskbarRectangle) {
            g_appGroupHoverScreenRectangle.left =
                taskbarRectangle.left +
                static_cast<LONG>(std::floor(popupLeft * scale));
            g_appGroupHoverScreenRectangle.top =
                taskbarRectangle.top +
                static_cast<LONG>(std::floor(popupTop * scale));
            g_appGroupHoverScreenRectangle.right =
                g_appGroupHoverScreenRectangle.left +
                static_cast<LONG>(std::ceil(stripWidth * scale));
            g_appGroupHoverScreenRectangle.bottom =
                g_appGroupHoverScreenRectangle.top +
                static_cast<LONG>(std::ceil(buttonHeight * scale));
            g_appGroupHoverScreenRectangleValid = true;
        }
        Wh_Log(L"App group expanded horizontally to the %s with %u items",
               openLeft ? L"left" : L"right",
               static_cast<unsigned>(snapshot.items.size()));
        return true;
    } catch (const winrt::hresult_error& error) {
        Wh_Log(L"App group hover strip failed: 0x%08X %s",
               static_cast<unsigned>(error.code().value),
               error.message().c_str());
    } catch (...) {
        Wh_Log(L"App group hover strip failed with an unknown error");
    }
    HideAppGroupHoverStrip();
    return false;
}

bool ShowAppGroupFlyout(const wux::UIElement& anchor,
                        const std::wstring& instanceId) {
    if (!anchor || instanceId.empty()) {
        return false;
    }
    HideDynamicWidgetPopup();
    HideAppGroupFlyout();
    try {
        const AppGroupSnapshot snapshot = ReadAppGroupSnapshot(instanceId);
        const size_t itemCount = snapshot.items.size();
        const int columns = static_cast<int>(
            std::max<size_t>(1, std::min<size_t>(3, itemCount)));
        const int rows = static_cast<int>(
            std::max<size_t>(1, (itemCount + columns - 1) / columns));
        const double contentWidth = std::max(196.0, columns * 78.0 + 20.0);

        wuxc::Border shell;
        shell.Width(contentWidth);
        shell.Padding(wux::ThicknessHelper::FromUniformLength(10));
        shell.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(14));
        shell.Background(MakeBrush(0xFA, 0x08, 0x12, 0x20));
        shell.BorderBrush(MakeBrush(0x90, 0x38, 0xBD, 0xF8));
        shell.BorderThickness(wux::ThicknessHelper::FromUniformLength(1));

        wuxc::StackPanel content;
        content.Width(contentWidth - 20.0);
        content.Spacing(8);

        auto title = MakeText(snapshot.groupName.c_str(), 13, 0xFF);
        title.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
        title.HorizontalAlignment(wux::HorizontalAlignment::Left);
        title.TextAlignment(wux::TextAlignment::Left);
        content.Children().Append(title);

        std::wstring summary = itemCount == 0
                                   ? L"Add .lnk or .exe targets in Settings"
                                   : std::to_wstring(itemCount) +
                                         (itemCount == 1 ? L" application"
                                                         : L" applications");
        auto subtitle = MakeText(summary.c_str(), 9, 0xB8);
        subtitle.HorizontalAlignment(wux::HorizontalAlignment::Left);
        subtitle.TextAlignment(wux::TextAlignment::Left);
        content.Children().Append(subtitle);

        wuxc::Flyout popup;
        wuxc::Grid itemGrid;
        itemGrid.Width(contentWidth - 20.0);
        for (int column = 0; column < columns; ++column) {
            wuxc::ColumnDefinition definition;
            definition.Width(wux::GridLengthHelper::FromPixels(78));
            itemGrid.ColumnDefinitions().Append(definition);
        }
        for (int row = 0; row < rows; ++row) {
            wuxc::RowDefinition definition;
            definition.Height(wux::GridLengthHelper::FromPixels(68));
            itemGrid.RowDefinitions().Append(definition);
        }

        wuxc::Button firstButton{nullptr};
        for (size_t index = 0; index < itemCount; ++index) {
            const auto& item = snapshot.items[index];
            wuxc::Button button;
            button.Name(L"TaskbarWidgetsAppGroupItemButton");
            button.Width(72);
            button.Height(64);
            button.MinWidth(0);
            button.MinHeight(0);
            button.Padding(wux::ThicknessHelper::FromLengths(4, 4, 4, 3));
            button.Margin(wux::ThicknessHelper::FromUniformLength(2));
            button.BorderThickness(wux::ThicknessHelper::FromUniformLength(0));
            button.Background(MakeBrush(0x38, 0x47, 0x5D, 0x75));
            button.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(8));
            wuxa::AutomationProperties::SetAutomationId(
                button, L"TaskbarWidgetsAppGroupItem_" + item.itemId);
            wuxa::AutomationProperties::SetName(button, item.label);

            wuxc::StackPanel tile;
            tile.Spacing(3);
            tile.HorizontalAlignment(wux::HorizontalAlignment::Center);
            tile.Children().Append(MakeAppGroupFlyoutIcon(item));
            auto label = MakeText(item.label.c_str(), 9, 0xF0);
            label.Width(62);
            label.TextAlignment(wux::TextAlignment::Center);
            label.TextTrimming(wux::TextTrimming::CharacterEllipsis);
            label.TextWrapping(wux::TextWrapping::NoWrap);
            tile.Children().Append(label);
            button.Content(tile);

            const std::wstring stableItemId = item.itemId;
            button.Click([popup, instanceId, stableItemId](
                             auto const&, wux::RoutedEventArgs const&) {
                WriteTaskbarFolderMemberCommand(
                    L"taskbarFolderLaunch", instanceId, stableItemId);
                popup.Hide();
            });
            wuxc::Grid::SetColumn(button, static_cast<int>(index % columns));
            wuxc::Grid::SetRow(button, static_cast<int>(index / columns));
            itemGrid.Children().Append(button);
            if (!firstButton) {
                firstButton = button;
            }
        }
        if (itemCount > 0) {
            content.Children().Append(itemGrid);
        }

        wuxc::Button settingsButton;
        settingsButton.Name(L"TaskbarWidgetsAppGroupSettingsButton");
        settingsButton.Height(32);
        settingsButton.MinHeight(0);
        settingsButton.HorizontalAlignment(wux::HorizontalAlignment::Stretch);
        settingsButton.Content(winrt::box_value(
            winrt::hstring(itemCount == 0 ? L"Configure group"
                                          : L"Group settings")));
        wuxa::AutomationProperties::SetAutomationId(
            settingsButton, L"TaskbarWidgetsAppGroupSettingsButton");
        settingsButton.Click([popup](auto const&, wux::RoutedEventArgs const&) {
            WriteTaskbarWidgetsCommand(L"openSettings");
            popup.Hide();
        });
        content.Children().Append(settingsButton);
        shell.Child(content);
        popup.Content(shell);

        HWND taskbar = FindCurrentProcessTaskbarWindow();
        RECT taskbarRect{};
        RECT monitorRect{};
        bool taskbarAtBottom = true;
        if (taskbar && GetWindowRect(taskbar, &taskbarRect)) {
            HMONITOR monitor =
                MonitorFromWindow(taskbar, MONITOR_DEFAULTTONEAREST);
            MONITORINFO monitorInfo{sizeof(monitorInfo)};
            if (GetMonitorInfo(monitor, &monitorInfo)) {
                monitorRect = monitorInfo.rcMonitor;
                taskbarAtBottom =
                    taskbarRect.top >= monitorRect.top +
                        (monitorRect.bottom - monitorRect.top) / 2;
            }
        }
        popup.Placement(taskbarAtBottom ? wuxcp::FlyoutPlacementMode::Top
                                        : wuxcp::FlyoutPlacementMode::Bottom);
        g_appGroupFlyout = popup;
        popup.ShowAt(anchor.as<wux::FrameworkElement>());
        if (firstButton) {
            firstButton.Focus(wux::FocusState::Programmatic);
        } else {
            settingsButton.Focus(wux::FocusState::Programmatic);
        }
        Wh_Log(L"App group flyout opened for %s with %u items",
               instanceId.c_str(), static_cast<unsigned>(itemCount));
        return true;
    } catch (const winrt::hresult_error& error) {
        Wh_Log(L"App group flyout failed: 0x%08X %s",
               static_cast<unsigned>(error.code().value),
               error.message().c_str());
    } catch (...) {
        Wh_Log(L"App group flyout failed with an unknown error");
    }
    HideAppGroupFlyout();
    return false;
}

void UpdateDynamicWidgetPanel(wux::UIElement const& root,
                              const WidgetInstanceRuntime& instance) {
    auto definition = FindDynamicWidget(instance.designId);
    auto element = FindNamedFrameworkElement(root, L"TaskbarWidgetsDynamicPanel");
    auto panel = element ? element.try_as<wuxc::Border>() : nullptr;
    if (!panel || !definition) return;
    panel.Width(definition->width);
    panel.Height(definition->height);
    if (auto rootElement = root.try_as<wux::FrameworkElement>()) {
        rootElement.Width(definition->width);
        rootElement.Height(definition->height);
        rootElement.Margin(wux::ThicknessHelper::FromLengths(0, 0, 0, 0));
    }
    if (_wcsicmp(definition->renderer.c_str(), L"web") == 0) {
        panel.Background(MakeBrush(0, 0, 0, 0));
        panel.Child(nullptr);
        panel.Opacity(0.0);
        return;
    }
    panel.Opacity(1.0);
    std::wstring statePath = GetTaskbarWidgetsPath(
        (L"State\\" + instance.instanceId + L".json").c_str());
    std::wstring signature = instance.designId + L"|" +
        std::to_wstring(g_dynamicCatalogVersion) + L"|" +
        std::to_wstring(GetFileWriteVersion(statePath));
    auto tag = panel.Tag();
    if (tag && std::wstring(winrt::unbox_value_or<winrt::hstring>(tag, L"").c_str()) == signature) {
        return;
    }
    panel.Tag(winrt::box_value(winrt::hstring(signature)));
    try {
        auto context = ReadDynamicWidgetContext(instance);
        auto compact = BuildDynamicElement(definition->layout, context, &instance);
        if (_wcsicmp(definition->renderer.c_str(), L"native") == 0 &&
            definition->expandedLayout &&
            _wcsicmp(definition->activation.c_str(), L"manual") != 0) {
            wuxc::Button button;
            button.Name(L"TaskbarWidgetsNativeExpandButton");
            button.Width(definition->width);
            button.Height(definition->height);
            button.Padding(wux::ThicknessHelper::FromUniformLength(0));
            button.BorderThickness(wux::ThicknessHelper::FromUniformLength(0));
            button.Background(MakeBrush(0, 0, 0, 0));
            button.HorizontalContentAlignment(wux::HorizontalAlignment::Stretch);
            button.VerticalContentAlignment(wux::VerticalAlignment::Stretch);
            button.Content(compact);
            auto weakButton = winrt::make_weak(button);
            const std::wstring widgetId = instance.designId;
            const std::wstring instanceId = instance.instanceId;
            button.Click(
                [weakButton, widgetId, instanceId](
                    auto const&, wux::RoutedEventArgs const&) {
                    if (auto anchor = weakButton.get()) {
                        const bool opened = ShowDynamicWidgetPopup(
                            anchor.as<wux::UIElement>(), widgetId, instanceId);
                        Wh_Log(L"Native widget button click: %s; opened=%d",
                               widgetId.c_str(), opened ? 1 : 0);
                    }
                });
            panel.Child(button);
        } else {
            panel.Child(compact);
        }
        if (g_dynamicWidgetPopup && g_dynamicWidgetPopup.IsOpen() &&
            g_dynamicWidgetPopupShell &&
            g_dynamicWidgetPopupInstance == instance.instanceId &&
            definition->expandedLayout) {
            const std::wstring popupSignature =
                instance.designId + L"|" +
                std::to_wstring(GetFileWriteVersion(statePath));
            if (popupSignature != g_dynamicWidgetPopupSignature) {
                g_dynamicWidgetPopupShell.Child(BuildDynamicElement(
                    definition->expandedLayout, context, &instance));
                g_dynamicWidgetPopupSignature = popupSignature;
            }
        }
    } catch (...) {
        panel.Child(MakeText(L"--", 10));
    }
}

class MediaVisualizerReader {
public:
    ~MediaVisualizerReader() {
        if (frame_) UnmapViewOfFile(frame_);
        if (mapping_) CloseHandle(mapping_);
    }

    bool Read(media_visualizer::SharedFrame& result) {
        if (!frame_) {
            const auto now = std::chrono::steady_clock::now();
            if (now < nextOpenAttempt_) return false;
            nextOpenAttempt_ = now + std::chrono::seconds(1);
            mapping_ = OpenFileMappingW(FILE_MAP_READ, FALSE,
                                        media_visualizer::MappingName().c_str());
            if (!mapping_) return false;
            frame_ = static_cast<const media_visualizer::SharedFrame*>(
                MapViewOfFile(mapping_, FILE_MAP_READ, 0, 0,
                              sizeof(media_visualizer::SharedFrame)));
            if (!frame_) {
                CloseHandle(mapping_);
                mapping_ = nullptr;
                return false;
            }
        }

        if (!media_visualizer::CopyStableFrame(frame_, result)) return false;
        const auto now = GetTickCount64();
        return result.tickMilliseconds > 0 && now >= result.tickMilliseconds &&
               now - result.tickMilliseconds <= 1500;
    }

private:
    HANDLE mapping_{};
    const media_visualizer::SharedFrame* frame_{};
    std::chrono::steady_clock::time_point nextOpenAttempt_{};
};

thread_local MediaVisualizerReader g_mediaVisualizerReader;
void ArrangeMediaContent(wux::UIElement const& root,
                         const WidgetRuntimeSettings& settings) {
    auto contentElement = FindNamedFrameworkElement(
        root, L"TaskbarWidgetsMediaContent");
    auto content = contentElement ? contentElement.try_as<wuxc::Canvas>() : nullptr;
    auto mediaCard = FindNamedFrameworkElement(root, L"TaskbarWidgetsMediaCard");
    auto visualizerCard = FindNamedFrameworkElement(
        root, L"TaskbarWidgetsMediaVisualizerCard");
    auto controlTint = FindNamedFrameworkElement(
        root, L"TaskbarWidgetsMediaControlTint");
    auto cover = FindNamedFrameworkElement(root, L"TaskbarWidgetsMediaCover");
    auto text = FindNamedFrameworkElement(root, L"TaskbarWidgetsMediaText");
    auto previous = FindNamedFrameworkElement(
        root, L"TaskbarWidgetsMediaPreviousButton");
    auto play = FindNamedFrameworkElement(root, L"TaskbarWidgetsMediaPlayButton");
    auto next = FindNamedFrameworkElement(root, L"TaskbarWidgetsMediaNextButton");
    if (!content || !mediaCard || !visualizerCard || !controlTint ||
        !cover || !text ||
        !previous || !play || !next) {
        return;
    }

    const double mediaCardWidth =
        124.0 + (settings.mediaShowControls ? 90.0 : 0.0);
    mediaCard.Width(mediaCardWidth);
    content.Width(mediaCardWidth - 8.0);
    if (!settings.mediaShowVisualizer) {
        visualizerCard.Visibility(wux::Visibility::Collapsed);
    }
    controlTint.Visibility(settings.mediaShowControls
                               ? wux::Visibility::Visible
                               : wux::Visibility::Collapsed);
    wuxc::Canvas::SetLeft(
        controlTint,
        settings.mediaControlsPosition == L"left"
            ? 0.0
            : std::max(0.0, content.Width() - controlTint.Width()));
    wuxc::Canvas::SetTop(controlTint, 0.0);
    if (settings.mediaShowVisualizer &&
        settings.mediaVisualizerPosition == L"left") {
        wuxc::Canvas::SetLeft(visualizerCard, 0.0);
        wuxc::Canvas::SetLeft(mediaCard, 68.0);
    } else {
        wuxc::Canvas::SetLeft(mediaCard, 0.0);
        wuxc::Canvas::SetLeft(visualizerCard, mediaCardWidth + 4.0);
    }

    double cursor = 0.0;
    auto place = [&cursor](const wux::FrameworkElement& element,
                           double width,
                           double top = 0.0) {
        wuxc::Canvas::SetLeft(element, cursor);
        wuxc::Canvas::SetTop(element, top);
        cursor += width;
    };
    auto placeControls = [&]() {
        // FluentFlyout uses three transparent 32x32 controls and an 8 px
        // separator from the media information.
        cursor += settings.mediaControlsPosition == L"left" ? 2.0 : 6.0;
        place(previous, 28.0, 2.0);
        place(play, 28.0, 2.0);
        place(next, 28.0, 2.0);
        if (settings.mediaControlsPosition == L"left") cursor += 4.0;
    };

    if (settings.mediaShowControls &&
        settings.mediaControlsPosition == L"left") {
        placeControls();
    }
    place(cover, 32.0, 2.0);
    cursor += 6.0;
    place(text, 78.0, 1.0);
    if (settings.mediaShowControls &&
        settings.mediaControlsPosition != L"left") {
        placeControls();
    }
}

void ApplyMediaTheme(wux::UIElement const& root,
                     const WidgetRuntimeSettings& settings,
                     bool active,
                     const MediaSnapshot& media) {
    const bool darkMode = settings.mediaDarkMode;
    auto setWaveColor = [&root](winrt::Windows::UI::Color color) {
        for (int index = 1; index <= 20; ++index) {
            const std::wstring name =
                L"TaskbarWidgetsMediaWaveBar" + std::to_wstring(index);
            SetNamedBorderFill(root, name.c_str(), wuxm::SolidColorBrush(color));
        }
        SetNamedBorderFill(root, L"TaskbarWidgetsMediaWaveBaseline",
                           wuxm::SolidColorBrush(color));
    };
    SetNamedBorderFill(root, L"TaskbarWidgetsMediaPanel",
                       MakeBrush(0x00, 0x00, 0x00, 0x00));

    // FluentFlyout does not paint an always-on media/visualizer pill. The
    // taskbar remains the surface and the two cards only receive a very faint
    // white fill while hovered (installed in MakeMediaPanel).
    SetNamedBorderFill(root, L"TaskbarWidgetsMediaPlayButton",
                       MakeBrush(0x01, 0x00, 0x00, 0x00));

    winrt::Windows::UI::Color accent{0xFF, 0x00, 0x78, 0xD4};
    ParseHexColor(media.accentColor, accent);
    accent.A = 0xFF;

    // The sampled background colors are intentionally dark and vanished once
    // composited over a dark taskbar. The cover-derived accent retains the
    // same album identity while remaining visible at a controlled opacity.
    winrt::Windows::UI::Color controlTint = accent;
    SetNamedBorderFill(
        root, L"TaskbarWidgetsMediaControlTint",
        active
            ? MakeMediaControlsGradientBrush(
                  controlTint, settings.mediaControlsPosition == L"left",
                  darkMode ? 0x78 : 0x58)
            : MakeBrush(0x00, 0x00, 0x00, 0x00));

    if (darkMode) {
        SetNamedTextColor(root, L"TaskbarWidgetsMediaTitle",
                          winrt::Windows::UI::Color{0xFF, 0xFF, 0xFF, 0xFF});
        SetNamedTextColor(root, L"TaskbarWidgetsMediaTitleClone",
                          winrt::Windows::UI::Color{0xFF, 0xFF, 0xFF, 0xFF});
        SetNamedTextColor(root, L"TaskbarWidgetsMediaArtist",
                          winrt::Windows::UI::Color{0x80, 0xFF, 0xFF, 0xFF});
        const auto foreground =
            winrt::Windows::UI::Color{0xFF, 0xFF, 0xFF, 0xFF};
        SetNamedIconColor(root, L"TaskbarWidgetsMediaPreviousIcon", foreground);
        SetNamedIconColor(root, L"TaskbarWidgetsMediaPlayIcon", foreground);
        SetNamedIconColor(root, L"TaskbarWidgetsMediaNextIcon", foreground);
        setWaveColor(accent);
        return;
    }

    SetNamedTextColor(root, L"TaskbarWidgetsMediaTitle",
                      winrt::Windows::UI::Color{0xE4, 0x1C, 0x1C, 0x1C});
    SetNamedTextColor(root, L"TaskbarWidgetsMediaTitleClone",
                      winrt::Windows::UI::Color{0xE4, 0x1C, 0x1C, 0x1C});
    SetNamedTextColor(root, L"TaskbarWidgetsMediaArtist",
                      winrt::Windows::UI::Color{0x72, 0x1C, 0x1C, 0x1C});
    const auto foreground =
        winrt::Windows::UI::Color{0xE4, 0x1C, 0x1C, 0x1C};
    SetNamedIconColor(root, L"TaskbarWidgetsMediaPreviousIcon", foreground);
    SetNamedIconColor(root, L"TaskbarWidgetsMediaPlayIcon", foreground);
    SetNamedIconColor(root, L"TaskbarWidgetsMediaNextIcon", foreground);
    setWaveColor(accent);
}

void AnimateMediaWave(wux::UIElement const& root) {
    auto wave = FindNamedFrameworkElement(root, L"TaskbarWidgetsMediaWave");
    if (!wave || wave.Visibility() != wux::Visibility::Visible) {
        return;
    }

    media_visualizer::SharedFrame frame;
    const bool fresh = g_mediaVisualizerReader.Read(frame);
    const bool hasAudio = fresh && (frame.flags & 1u) != 0;
    const int barCount = static_cast<int>(std::clamp(
        g_mediaRuntimeSettings.mediaVisualizerBarCount, 1LL, 20LL));
    const float minimumDb =
        static_cast<float>(g_mediaRuntimeSettings.mediaVisualizerSensitivity) *
            -10.0f - 30.0f;
    const float maximumDb =
        static_cast<float>(g_mediaRuntimeSettings.mediaVisualizerPeakLevel) *
            10.0f - 30.0f;
    const double spacing = 2.0;
    // Keep FluentFlyout's 3x raster proportions inside the compact 56 px host.
    const double barWidth = std::max(
        1.0,
        std::floor((168.0 - 6.0 * static_cast<double>(barCount - 1) - 1.0) /
                   static_cast<double>(barCount)) /
            3.0);

    auto barsHost = FindNamedFrameworkElement(root, L"TaskbarWidgetsMediaWaveBars");
    if (barsHost) {
        barsHost.VerticalAlignment(
            g_mediaRuntimeSettings.mediaVisualizerCentered
                ? wux::VerticalAlignment::Center
                : wux::VerticalAlignment::Bottom);
    }

    bool hasVisibleBar = false;
    for (int index = 0; index < 20; ++index) {
        const std::wstring name =
            L"TaskbarWidgetsMediaWaveBar" + std::to_wstring(index + 1);
        auto bar = FindNamedFrameworkElement(root, name.c_str())
                       .try_as<wuxc::Border>();
        if (!bar) continue;
        if (index >= barCount) {
            bar.Visibility(wux::Visibility::Collapsed);
            continue;
        }

        bar.Visibility(wux::Visibility::Visible);
        bar.Width(barWidth);
        bar.Margin(wux::ThicknessHelper::FromLengths(
            index == 0 ? 0.0 : spacing, 0, 0, 0));
        bar.VerticalAlignment(g_mediaRuntimeSettings.mediaVisualizerCentered
                                  ? wux::VerticalAlignment::Center
                                  : wux::VerticalAlignment::Bottom);

        float level = 0.0f;
        if (fresh) {
            const std::size_t first = static_cast<std::size_t>(index) *
                                      media_visualizer::kBandCount / barCount;
            const std::size_t last = std::max(
                first + 1,
                static_cast<std::size_t>(index + 1) *
                    media_visualizer::kBandCount / barCount);
            float raw = 0.0f;
            for (std::size_t band = first;
                 band < std::min(last, media_visualizer::kBandCount); ++band) {
                raw = std::max(raw, frame.bands[band]);
            }
            const float db = raw * 100.0f - 100.0f;
            level = std::clamp((db - minimumDb) /
                                   std::max(1.0f, maximumDb - minimumDb),
                               0.0f, 1.0f);
        }
        const double targetHeight = hasAudio ? level * 32.0 : 0.0;
        const double currentHeight = std::max(0.0, bar.Height());
        const double height = targetHeight >= currentHeight
                                  ? targetHeight
                                  : currentHeight * 0.8 + targetHeight * 0.2;
        bar.Height(height < 0.15 ? 0.0 : height);
        const double radius = std::min(
            {2.0 / std::max(1.0, static_cast<double>(barCount) / 10.0),
             barWidth / 2.0,
             height / 2.0});
        bar.CornerRadius(wux::CornerRadiusHelper::FromUniformRadius(
            std::max(0.0, radius)));
        hasVisibleBar = hasVisibleBar || height > 0.32;
    }

    auto baseline = FindNamedFrameworkElement(
        root, L"TaskbarWidgetsMediaWaveBaseline");
    if (baseline) {
        baseline.VerticalAlignment(g_mediaRuntimeSettings.mediaVisualizerCentered
                                       ? wux::VerticalAlignment::Center
                                       : wux::VerticalAlignment::Bottom);
        const bool showBaseline = g_mediaRuntimeSettings.mediaVisualizerBaseline &&
            (!g_mediaRuntimeSettings.mediaVisualizerBaselineAutoHide || hasAudio);
        baseline.Visibility(showBaseline ? wux::Visibility::Visible
                                         : wux::Visibility::Collapsed);
    }

    if (auto visualizerCard = FindNamedFrameworkElement(
            root, L"TaskbarWidgetsMediaVisualizerCard")) {
        const bool persistentBaseline =
            g_mediaRuntimeSettings.mediaVisualizerBaseline &&
            !g_mediaRuntimeSettings.mediaVisualizerBaselineAutoHide;
        const bool showVisualizer =
            g_mediaRuntimeSettings.mediaShowVisualizer &&
            (hasVisibleBar || persistentBaseline);
        visualizerCard.Visibility(showVisualizer ? wux::Visibility::Visible
                                                  : wux::Visibility::Collapsed);
    }
}

void ApplySteamDownloadTheme(wux::UIElement const& root,
                             bool active,
                             bool hasCoverArt) {
    SetNamedBorderFill(root, L"TaskbarWidgetsSteamPanel",
                       MakeBrush(0xFF, 0x0B, 0x12, 0x20));
    if (!hasCoverArt) {
        SetNamedBorderFill(root, L"TaskbarWidgetsSteamBackdrop",
                           MakeBrush(0xFF, 0x0B, 0x12, 0x20));
        SetNamedBorderFill(root, L"TaskbarWidgetsSteamCover",
                           MakeMediaGradientBrush(
                               winrt::Windows::UI::Color{0xFF, 0x1B, 0x28, 0x38},
                               winrt::Windows::UI::Color{0xFF, 0x2A, 0x47, 0x5E}));
    }
    SetNamedTextColor(root, L"TaskbarWidgetsSteamTitle",
                      winrt::Windows::UI::Color{0xFF, 0xF8, 0xFA, 0xFC});
    SetNamedTextColor(root, L"TaskbarWidgetsSteamTitleClone",
                      winrt::Windows::UI::Color{0xFF, 0xF8, 0xFA, 0xFC});
    SetNamedTextColor(root, L"TaskbarWidgetsSteamDetail",
                      active ? winrt::Windows::UI::Color{0xFF, 0xCB, 0xD5, 0xE1}
                             : winrt::Windows::UI::Color{0xFF, 0x94, 0xA3, 0xB8});
    SetNamedTextColor(root, L"TaskbarWidgetsSteamMetric",
                      active ? winrt::Windows::UI::Color{0xFF, 0x66, 0xC0, 0xF4}
                             : winrt::Windows::UI::Color{0xFF, 0x94, 0xA3, 0xB8});
}

void SetDiscordPanelBackground(wux::UIElement const& root, bool enabled) {
    auto element = FindNamedFrameworkElement(root, L"TaskbarWidgetsDiscordPanel");
    auto border = element ? element.try_as<wuxc::Border>() : nullptr;
    if (!border) {
        return;
    }

    border.Background(enabled ? MakeBrush(0xF5, 0x11, 0x11, 0x11)
                              : MakeBrush(0x00, 0x00, 0x00, 0x00));
    border.BorderBrush(enabled ? MakeBrush(0xFF, 0x2D, 0x2D, 0x2D)
                               : MakeBrush(0x00, 0x00, 0x00, 0x00));
    border.BorderThickness(wux::ThicknessHelper::FromUniformLength(enabled ? 1 : 0));
}

void SetNamedVisibility(wux::UIElement const& root,
                        PCWSTR name,
                        wux::Visibility visibility) {
    auto element = FindNamedFrameworkElement(root, name);
    if (element && element.Visibility() != visibility) {
        element.Visibility(visibility);
    }
}

bool IsNamedVisible(wux::UIElement const& root, PCWSTR name) {
    auto element = FindNamedFrameworkElement(root, name);
    return element && element.Visibility() == wux::Visibility::Visible;
}

void SetRateLimitProgressVisual(wux::UIElement const& root,
                                double usedPercent) {
    constexpr double barWidth = 126.0;
    double remaining = GetRemainingPercent(usedPercent);
    auto color = GetRateLimitColor(remaining);

    SetNamedTextColor(root, L"TaskbarWidgetsTitle", color);

    auto fillElement = FindNamedFrameworkElement(root, L"TaskbarWidgetsLimitBarFill");
    if (fillElement) {
        fillElement.Width(remaining < 0 ? 0 : barWidth * remaining / 100.0);
        auto fill = fillElement.try_as<wuxc::Border>();
        if (fill) {
            fill.Background(wuxm::SolidColorBrush(color));
        }
    }

    auto trackElement = FindNamedFrameworkElement(root, L"TaskbarWidgetsLimitBarTrack");
    if (trackElement) {
        auto track = trackElement.try_as<wuxc::Grid>();
        if (track) {
            track.Background(MakeBrush(0x34, 0x94, 0xA3, 0xB8));
        }
    }
}

void SetSteamDownloadProgressVisual(wux::UIElement const& root,
                                    double progressPercent,
                                    bool active) {
    constexpr double barWidth = 38.0;
    double value = std::clamp(progressPercent, 0.0, 100.0);
    auto fillElement = FindNamedFrameworkElement(root, L"TaskbarWidgetsSteamProgressFill");
    if (fillElement) {
        fillElement.Width(active ? barWidth * value / 100.0 : 0.0);
        auto fill = fillElement.try_as<wuxc::Border>();
        if (fill) {
            fill.Background(active ? MakeBrush(0xFF, 0x66, 0xC0, 0xF4)
                                   : MakeBrush(0x77, 0x94, 0xA3, 0xB8));
        }
    }

    SetNamedOpacity(root, L"TaskbarWidgetsSteamProgressTrack", active ? 1.0 : 0.35);
}

struct TaskVisual {
    PCWSTR label;
    PCWSTR glyph;
    winrt::Windows::UI::Color color;
};

TaskVisual GetTaskVisual(const std::wstring& state,
                         const std::wstring& label) {
    if (_wcsicmp(state.c_str(), L"RUN") == 0) {
        return {label.empty() ? L"RUN" : label.c_str(), L"\xE768",
                {0xFF, 0x22, 0xC5, 0x5E}};
    }

    if (_wcsicmp(state.c_str(), L"TOOL") == 0) {
        return {label.empty() ? L"TOOL" : label.c_str(), L"\xE90F",
                {0xFF, 0xF5, 0x9E, 0x0B}};
    }

    if (_wcsicmp(state.c_str(), L"STOP") == 0) {
        return {label.empty() ? L"STOP" : label.c_str(), L"\xE711",
                {0xFF, 0xEF, 0x44, 0x44}};
    }

    if (_wcsicmp(label.c_str(), L"DONE") == 0) {
        return {L"DONE", L"\xE8FB", {0xFF, 0x38, 0xBD, 0xF8}};
    }

    return {label.empty() ? L"IDLE" : label.c_str(), L"\xE73E",
            {0xFF, 0x94, 0xA3, 0xB8}};
}

void SetTaskStateVisualNamed(wux::UIElement const& root,
                             PCWSTR iconName,
                             PCWSTR textName,
                             const std::wstring& state,
                             const std::wstring& label) {
    TaskVisual visual = GetTaskVisual(state, label);
    auto brush = wuxm::SolidColorBrush(visual.color);

    auto icon = FindNamedFontIcon(root, iconName);
    if (icon) {
        icon.Glyph(visual.glyph);
        icon.Foreground(brush);
    }

    auto text = FindNamedTextBlock(root, textName);
    if (text) {
        text.Text(visual.label);
        text.Foreground(brush);
    }
}

void SetTaskStateVisual(wux::UIElement const& root,
                        const std::wstring& state,
                        const std::wstring& label) {
    SetTaskStateVisualNamed(root, L"TaskbarWidgetsStateIcon",
                            L"TaskbarWidgetsStateText", state, label);
}

void UpdateExpandedTaskRows(wux::UIElement const& root,
                            const std::vector<std::wstring>& titles,
                            const std::wstring& state,
                            const std::wstring& label) {
    constexpr PCWSTR rowNames[] = {
        L"TaskbarWidgetsExpandedRow0",
        L"TaskbarWidgetsExpandedRow1",
        L"TaskbarWidgetsExpandedRow2",
        L"TaskbarWidgetsExpandedRow3",
        L"TaskbarWidgetsExpandedRow4"};
    constexpr PCWSTR titleNames[] = {
        L"TaskbarWidgetsExpandedTitle0",
        L"TaskbarWidgetsExpandedTitle1",
        L"TaskbarWidgetsExpandedTitle2",
        L"TaskbarWidgetsExpandedTitle3",
        L"TaskbarWidgetsExpandedTitle4"};
    constexpr PCWSTR iconNames[] = {
        L"TaskbarWidgetsExpandedIcon0",
        L"TaskbarWidgetsExpandedIcon1",
        L"TaskbarWidgetsExpandedIcon2",
        L"TaskbarWidgetsExpandedIcon3",
        L"TaskbarWidgetsExpandedIcon4"};
    constexpr PCWSTR stateNames[] = {
        L"TaskbarWidgetsExpandedState0",
        L"TaskbarWidgetsExpandedState1",
        L"TaskbarWidgetsExpandedState2",
        L"TaskbarWidgetsExpandedState3",
        L"TaskbarWidgetsExpandedState4"};

    for (uint32_t i = 0; i < ARRAYSIZE(rowNames); ++i) {
        if (i < titles.size()) {
            SetNamedVisibility(root, rowNames[i], wux::Visibility::Visible);
            SetNamedText(root, titleNames[i], titles[i]);
            SetTaskStateVisualNamed(root, iconNames[i], stateNames[i], state,
                                    label);
        } else {
            SetNamedVisibility(root, rowNames[i], wux::Visibility::Collapsed);
            SetNamedText(root, titleNames[i], L"");
            SetNamedText(root, stateNames[i], L"");
        }
    }
}

void ApplyWidgetOffset(wux::UIElement const& root,
                       const WidgetRuntimeSettings& settings) {
    double offset = static_cast<double>(
        std::clamp(settings.widgetMoveX, -640LL, 640LL));
    wuxm::TranslateTransform transform;
    transform.X(offset);
    transform.Y(0);
    root.RenderTransform(transform);
}

void SetExpandedMode(wux::UIElement const& root, bool expanded) {
    std::wstring activeDesign = GetWidgetDesignFromRoot(root);
    if (activeDesign != L"codex-status") {
        auto rootElement = root.try_as<wux::FrameworkElement>();
        if (rootElement) {
            if (activeDesign == L"media-player" ||
                activeDesign == L"steam-download") {
                rootElement.Width(230);
                rootElement.Height(44);
            } else if (activeDesign == L"discord-voice") {
                WidgetRuntimeSettings settings = ReadWidgetRuntimeSettings();
                bool channelTheme = settings.discordDisplayMode == L"channel";
                rootElement.Width(channelTheme ? 134 : 196);
                rootElement.Height(channelTheme ? 44 : 40);
            } else if (activeDesign == L"parking-lot") {
                rootElement.Width(112);
                rootElement.Height(24);
            } else if (activeDesign.rfind(L"system-", 0) == 0) {
                rootElement.Width(176);
                rootElement.Height(36);
            } else {
                rootElement.Width(240);
                rootElement.Height(36);
            }
        }
        SetNamedVisibility(root, L"TaskbarWidgetsCompactPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsExpandedPanel",
                           wux::Visibility::Collapsed);
        return;
    }

    if (expanded && GetCodexIdeProjectTitles().size() <= 1) {
        expanded = false;
    }

    auto rootElement = root.try_as<wux::FrameworkElement>();
    if (rootElement) {
        rootElement.Width(expanded ? 230 : 184);
        rootElement.Height(expanded ? 72 : 36);
    }

    SetNamedVisibility(root, L"TaskbarWidgetsCompactPanel",
                       expanded ? wux::Visibility::Collapsed
                                : wux::Visibility::Visible);
    SetNamedVisibility(root, L"TaskbarWidgetsExpandedPanel",
                       expanded ? wux::Visibility::Visible
                                 : wux::Visibility::Collapsed);
}

void UpdateTaskbarWidgetsWidgetRoot(wux::UIElement const& root,
                                  const WidgetInstanceRuntime& instance) {
    wuxm::TranslateTransform transform;
    transform.X(0);
    transform.Y(0);
    root.RenderTransform(transform);
    root.Visibility(wux::Visibility::Visible);
    auto rootElement = root.try_as<wux::FrameworkElement>();
    if (rootElement) {
        rootElement.Tag(winrt::box_value(winrt::hstring(instance.designId)));
        rootElement.DataContext(winrt::box_value(winrt::hstring(instance.instanceId)));
    }

    std::wstring activeDesign = instance.designId;
    bool isParkingLot = activeDesign == L"parking-lot";
    SetNamedVisibility(root, L"TaskbarWidgetsParkingLotPanel",
                       isParkingLot ? wux::Visibility::Visible
                                    : wux::Visibility::Collapsed);
    const bool isAppGroup = activeDesign == L"app-group";
    SetNamedVisibility(root, L"TaskbarWidgetsAppGroupButton",
                       isAppGroup ? wux::Visibility::Visible
                                  : wux::Visibility::Collapsed);
    bool isDynamic = FindDynamicWidget(activeDesign) != nullptr;
    SetNamedVisibility(root, L"TaskbarWidgetsDynamicPanel",
                       isDynamic ? wux::Visibility::Visible
                                 : wux::Visibility::Collapsed);
    if (isDynamic) {
        SetNamedVisibility(root, L"TaskbarWidgetsSystemPanel", wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsCompactPanel", wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsExpandedPanel", wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsWeatherPanel", wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsDiscordPanel", wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsMediaPanel", wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsSteamPanel", wux::Visibility::Collapsed);
        UpdateDynamicWidgetPanel(root, instance);
        return;
    }
    if (isAppGroup) {
        if (rootElement) {
            rootElement.Width(52);
            rootElement.Height(40);
            rootElement.Margin(wux::ThicknessHelper::FromLengths(4, 0, 4, 0));
        }
        SetNamedVisibility(root, L"TaskbarWidgetsSystemPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsCompactPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsExpandedPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsWeatherPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsDiscordPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsMediaPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsSteamPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsDynamicPanel",
                           wux::Visibility::Collapsed);
        RefreshAppGroupPanel(root);
        return;
    }
    if (isParkingLot) {
        if (rootElement) {
            rootElement.Width(64);
            rootElement.Height(32);
            rootElement.Margin(wux::ThicknessHelper::FromLengths(4, 0, 4, 0));
        }
        SetNamedVisibility(root, L"TaskbarWidgetsSystemPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsCompactPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsExpandedPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsWeatherPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsDiscordPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsMediaPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsSteamPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsDynamicPanel",
                           wux::Visibility::Collapsed);
        RefreshParkingLotPanel(root);
        return;
    }
    bool isSystemMetric = activeDesign == L"system-cpu" ||
                          activeDesign == L"system-storage" ||
                          activeDesign == L"system-disk-usage" ||
                          activeDesign == L"system-network" ||
                          activeDesign == L"system-memory";
    SetNamedVisibility(root, L"TaskbarWidgetsSystemPanel",
                       isSystemMetric ? wux::Visibility::Visible
                                      : wux::Visibility::Collapsed);
    if (isSystemMetric) {
        SetNamedVisibility(root, L"TaskbarWidgetsCompactPanel", wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsExpandedPanel", wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsWeatherPanel", wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsDiscordPanel", wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsMediaPanel", wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsSteamPanel", wux::Visibility::Collapsed);
        UpdateSystemMetricPanel(root, activeDesign);
        return;
    }
    if (activeDesign == L"media-player") {
        MediaSnapshot media = ReadMediaSnapshot();
        WidgetRuntimeSettings settings = ReadWidgetRuntimeSettings();
        g_mediaRuntimeSettings = settings;
        g_mediaScrollingEnabled = settings.mediaScrollingEnabled;
        g_mediaScrollingSpeed =
            static_cast<double>(settings.mediaScrollingSpeed);
        const bool hideMedia =
            (settings.mediaHideWhenInactive && !media.active) ||
            (settings.mediaAutoHidePaused && media.active && !media.playing);
        const double mediaWidth =
            134.0 + (settings.mediaShowVisualizer ? 68.0 : 0.0) +
            (settings.mediaShowControls ? 90.0 : 0.0);
        auto rootElement = root.try_as<wux::FrameworkElement>();
        if (rootElement) {
            rootElement.Width(hideMedia ? 0.0 : mediaWidth);
            rootElement.Height(44);
        }
        if (auto mediaPanel = FindNamedFrameworkElement(
                root, L"TaskbarWidgetsMediaPanel")) {
            mediaPanel.Width(mediaWidth - 10.0);
        }
        if (auto mediaLayout = FindNamedFrameworkElement(
                root, L"TaskbarWidgetsMediaLayout")) {
            mediaLayout.Width(mediaWidth - 10.0);
        }
        ArrangeMediaContent(root, settings);

        SetNamedVisibility(root, L"TaskbarWidgetsCompactPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsExpandedPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsWeatherPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsDiscordPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsSteamPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsMediaPanel",
                           hideMedia ? wux::Visibility::Collapsed
                                     : wux::Visibility::Visible);
        bool hasMediaText = !Trim(media.title).empty() || !Trim(media.artist).empty();
        if (auto mediaPanel = FindNamedFrameworkElement(
                root, L"TaskbarWidgetsMediaPanel")) {
            mediaPanel.Opacity(1.0);
        }
        SetMediaTitleText(root, hasMediaText
                                    ? (media.title.empty() ? L"Unknown media" : media.title)
                                    : L"No media");
        SetNamedText(root, L"TaskbarWidgetsMediaArtist",
                     hasMediaText
                         ? (media.artist.empty() ? L"Unknown artist" : media.artist)
                         : L"Open a player");
        SetNamedIconGlyph(root, L"TaskbarWidgetsMediaPlayIcon",
                          media.playing ? L"\x23F8" : L"\x25B6");
        SetNamedOpacity(root, L"TaskbarWidgetsMediaPreviousButton",
                        media.active && media.canPrevious ? 1.0 : 0.5);
        SetNamedOpacity(root, L"TaskbarWidgetsMediaPlayButton",
                        media.active && media.canToggle ? 1.0 : 0.5);
        SetNamedOpacity(root, L"TaskbarWidgetsMediaNextButton",
                        media.active && media.canNext ? 1.0 : 0.5);
        SetNamedOpacity(root, L"TaskbarWidgetsMediaWave", 1.0);
        SetNamedVisibility(root, L"TaskbarWidgetsMediaWave",
                           settings.mediaShowVisualizer
                               ? wux::Visibility::Visible
                               : wux::Visibility::Collapsed);
        const auto controlsVisibility = settings.mediaShowControls
                                            ? wux::Visibility::Visible
                                            : wux::Visibility::Collapsed;
        SetNamedVisibility(root, L"TaskbarWidgetsMediaPreviousButton",
                           controlsVisibility);
        SetNamedVisibility(root, L"TaskbarWidgetsMediaPlayButton",
                           controlsVisibility);
        SetNamedVisibility(root, L"TaskbarWidgetsMediaNextButton",
                           controlsVisibility);
        SetNamedVisibility(root, L"TaskbarWidgetsMediaPauseOverlay",
                           settings.mediaShowPauseOverlay && media.active &&
                                   !media.playing
                               ? wux::Visibility::Visible
                               : wux::Visibility::Collapsed);
        ApplyMediaTheme(root, settings, media.active || hasMediaText, media);
        SetNamedBorderImageBackground(root, L"TaskbarWidgetsMediaCover",
                                      media.coverPath);
        if (auto cover = FindNamedFrameworkElement(
                root, L"TaskbarWidgetsMediaCover").try_as<wuxc::Border>()) {
            if (auto brush = cover.Background()) {
                brush.Opacity(settings.mediaShowPauseOverlay && media.active &&
                                      !media.playing
                                  ? 0.4
                                  : 1.0);
            }
        }
        return;
    }

    if (activeDesign == L"steam-download") {
        SteamDownloadSnapshot steam = ReadSteamDownloadSnapshot();
        auto rootElement = root.try_as<wux::FrameworkElement>();
        if (rootElement) {
            rootElement.Width(230);
            rootElement.Height(44);
        }

        SetNamedVisibility(root, L"TaskbarWidgetsCompactPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsExpandedPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsWeatherPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsDiscordPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsMediaPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsSteamPanel",
                           wux::Visibility::Visible);

        std::wstring title = L"Steam Downloads";
        if (steam.loaded && !Trim(steam.title).empty()) {
            title = steam.title;
        }

        std::wstring detail = L"Veri bekleniyor";
        if (steam.loaded) {
            if (steam.active) {
                detail = !Trim(steam.detail).empty()
                             ? steam.detail
                             : (!Trim(steam.subtitle).empty() ? steam.subtitle
                                                              : L"Downloading");
            } else {
                detail = steam.steamRunning ? L"Indirme yok" : L"Steam kapali";
            }
        }

        std::wstring metric = L"--";
        if (steam.loaded && steam.active) {
            int percent = static_cast<int>(std::round(steam.progressPercent));
            metric = std::to_wstring(std::clamp(percent, 0, 100)) + L"%";
        }

        SetSteamTitleText(root, title);
        SetNamedText(root, L"TaskbarWidgetsSteamDetail", detail);
        SetNamedText(root, L"TaskbarWidgetsSteamMetric", metric);
        bool hasCoverArt = steam.loaded && steam.active &&
                           !steam.coverPath.empty() &&
                           FileExists(steam.coverPath);
        ApplySteamDownloadTheme(root, steam.loaded && steam.active, hasCoverArt);
        SetSteamDownloadProgressVisual(root, steam.progressPercent,
                                       steam.loaded && steam.active);
        if (hasCoverArt) {
            SetNamedBorderImageBackground(root, L"TaskbarWidgetsSteamCover",
                                          steam.coverPath);
            SetNamedBorderImageBackground(root, L"TaskbarWidgetsSteamBackdrop",
                                          steam.coverPath);
        }
        return;
    }

    if (activeDesign == L"discord-voice") {
        WidgetRuntimeSettings settings = ReadWidgetRuntimeSettings();
        DiscordVoiceSnapshot discord = ReadDiscordVoiceSnapshot();
        bool channelTheme = settings.discordDisplayMode == L"channel";
        auto rootElement = root.try_as<wux::FrameworkElement>();
        if (rootElement) {
            rootElement.Width(channelTheme ? 134 : 196);
            rootElement.Height(channelTheme ? 44 : 40);
        }
        auto discordPanel = FindNamedFrameworkElement(
            root, L"TaskbarWidgetsDiscordPanel");
        if (discordPanel) {
            discordPanel.Width(channelTheme ? 124 : 184);
            discordPanel.Height(channelTheme ? 44 : 40);
        }

        SetNamedVisibility(root, L"TaskbarWidgetsCompactPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsExpandedPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsWeatherPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsMediaPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsSteamPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsDiscordPanel",
                           wux::Visibility::Visible);
        SetNamedVisibility(root, L"TaskbarWidgetsDiscordAvatarsTheme",
                           channelTheme ? wux::Visibility::Collapsed
                                        : wux::Visibility::Visible);
        SetNamedVisibility(root, L"TaskbarWidgetsDiscordChannelTheme",
                           channelTheme ? wux::Visibility::Visible
                                        : wux::Visibility::Collapsed);
        SetDiscordPanelBackground(root, settings.discordBackgroundEnabled);
        std::wstring channelTitle = Trim(discord.channelName);
        if (!channelTitle.empty() && channelTitle.front() == L'\x26A1') {
            channelTitle = Trim(channelTitle.substr(1));
        }
        SetNamedText(root, L"TaskbarWidgetsDiscordChannelName",
                     channelTitle.empty() ? L"Voice" : channelTitle);

        for (int i = 0; i < 5; ++i) {
            std::wstring slotName = L"TaskbarWidgetsDiscordAvatarSlot" + std::to_wstring(i);
            std::wstring frameName = L"TaskbarWidgetsDiscordAvatarFrame" + std::to_wstring(i);
            std::wstring avatarName = L"TaskbarWidgetsDiscordAvatarEllipse" + std::to_wstring(i);
            std::wstring mutedName = L"TaskbarWidgetsDiscordAvatarMuted" + std::to_wstring(i);
            std::wstring channelSlotName = L"TaskbarWidgetsDiscordChannelAvatarSlot" + std::to_wstring(i);
            std::wstring channelFrameName = L"TaskbarWidgetsDiscordChannelAvatarFrame" + std::to_wstring(i);
            std::wstring channelAvatarName = L"TaskbarWidgetsDiscordChannelAvatarEllipse" + std::to_wstring(i);
            std::wstring channelMutedName = L"TaskbarWidgetsDiscordChannelAvatarMuted" + std::to_wstring(i);
            if (i < static_cast<int>(discord.users.size())) {
                const auto& user = discord.users[i];
                SetNamedVisibility(root, slotName.c_str(), wux::Visibility::Visible);
                SetNamedVisibility(root, channelSlotName.c_str(), wux::Visibility::Visible);
                std::wstring avatarPath = user.speaking && !user.animatedAvatarPath.empty()
                                              ? user.animatedAvatarPath
                                              : user.avatarPath;
                SetNamedEllipseImageFill(root, avatarName.c_str(), avatarPath);
                SetNamedEllipseImageFill(root, channelAvatarName.c_str(), avatarPath);
                SetNamedOpacity(root, avatarName.c_str(), 1.0);
                SetNamedOpacity(root, channelAvatarName.c_str(), 1.0);
                SetNamedBorderVisual(root, frameName.c_str(), user.speaking);
                SetNamedBorderVisual(root, channelFrameName.c_str(), user.speaking);
                auto muteVisibility = user.muted || user.deafened
                                          ? wux::Visibility::Visible
                                          : wux::Visibility::Collapsed;
                SetNamedVisibility(root, mutedName.c_str(), muteVisibility);
                SetNamedVisibility(root, channelMutedName.c_str(), muteVisibility);
            } else {
                SetNamedVisibility(root, slotName.c_str(), wux::Visibility::Collapsed);
                SetNamedVisibility(root, channelSlotName.c_str(), wux::Visibility::Collapsed);
            }
        }
        return;
    }

    if (activeDesign == L"weather-static") {
        WeatherSnapshot weather = ReadWeatherSnapshot(instance);
        auto rootElement = root.try_as<wux::FrameworkElement>();
        if (rootElement) {
            rootElement.Width(240);
            rootElement.Height(36);
        }

        SetNamedVisibility(root, L"TaskbarWidgetsCompactPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsExpandedPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsWeatherPanel",
                           wux::Visibility::Visible);
        SetNamedVisibility(root, L"TaskbarWidgetsDiscordPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsMediaPanel",
                           wux::Visibility::Collapsed);
        SetNamedVisibility(root, L"TaskbarWidgetsSteamPanel",
                           wux::Visibility::Collapsed);

        const bool showClock = instance.weatherClock != L"hidden";
        SetNamedVisibility(root, L"TaskbarWidgetsWeatherCondition",
                           showClock ? wux::Visibility::Visible : wux::Visibility::Collapsed);
        if (auto city = FindNamedFrameworkElement(root, L"TaskbarWidgetsWeatherCity")) {
            wuxc::Grid::SetRowSpan(city, showClock ? 1 : 2);
        }
        if (!weather.loaded) {
            SetNamedText(root, L"TaskbarWidgetsWeatherCity", instance.weatherCity);
            SetNamedText(root, L"TaskbarWidgetsWeatherCondition", L"");
            SetNamedText(root, L"TaskbarWidgetsWeatherTemp", L"--\x00B0");
            SetNamedImageSource(root, L"TaskbarWidgetsWeatherIcon",
                                L"weather\\cloud.png");
            return;
        }

        SetNamedText(root, L"TaskbarWidgetsWeatherCity", weather.location);
        SetNamedText(root, L"TaskbarWidgetsWeatherCondition",
                     FormatWeatherDate(weather.updatedAtUnix, instance.weatherClock));
        SetNamedText(root, L"TaskbarWidgetsWeatherTemp",
                     taskbar_widgets::FormatWeatherTemperature(weather.temperature, instance.weatherFahrenheit));
        SetNamedImageSource(root, L"TaskbarWidgetsWeatherIcon",
                            WeatherIconAsset(weather.weatherCode));
        return;
    }

    SetNamedVisibility(root, L"TaskbarWidgetsWeatherPanel",
                       wux::Visibility::Collapsed);
    SetNamedVisibility(root, L"TaskbarWidgetsDiscordPanel",
                       wux::Visibility::Collapsed);
    SetNamedVisibility(root, L"TaskbarWidgetsMediaPanel",
                       wux::Visibility::Collapsed);
    SetNamedVisibility(root, L"TaskbarWidgetsSteamPanel",
                       wux::Visibility::Collapsed);

    CodexStatusSnapshot snapshot = ReadCodexStatusSnapshot();
    if (!snapshot.loaded) {
        SetNamedVisibility(root, L"TaskbarWidgetsCompactPanel",
                           wux::Visibility::Visible);
        SetNamedVisibility(root, L"TaskbarWidgetsExpandedPanel",
                           wux::Visibility::Collapsed);
        SetNamedText(root, L"TaskbarWidgetsTitle", L"Codex");
        SetRateLimitProgressVisual(root, -1);
        SetTaskStateVisual(root, L"IDLE", L"IDLE");
        UpdateExpandedTaskRows(root, {}, L"IDLE", L"IDLE");
        SetNamedText(root, L"TaskbarWidgetsLimit", L"--");
        SetNamedText(root, L"TaskbarWidgetsReset", L"--");
        SetNamedText(root, L"TaskbarWidgetsWeek", L"--");
        SetNamedText(root, L"TaskbarWidgetsTokens", L"--");
        return;
    }

    std::vector<std::wstring> ideTitles = GetCodexIdeProjectTitles();
    if (auto codexRoot = root.try_as<wux::FrameworkElement>()) {
        codexRoot.Width(184);
        codexRoot.Height(36);
    }
    SetNamedVisibility(root, L"TaskbarWidgetsCompactPanel",
                       wux::Visibility::Visible);
    SetNamedVisibility(root, L"TaskbarWidgetsExpandedPanel",
                       wux::Visibility::Collapsed);

    if (!snapshot.taskProject.empty()) {
        SetNamedText(root, L"TaskbarWidgetsTitle", snapshot.taskProject);
    } else if (!snapshot.taskSource.empty()) {
        SetNamedText(root, L"TaskbarWidgetsTitle", snapshot.taskSource);
    } else if (!ideTitles.empty()) {
        uint32_t titleIndex = 0;
        if (ideTitles.size() > 1) {
            titleIndex = static_cast<uint32_t>(
                (CurrentUnixTime() / 5) % ideTitles.size());
        }

        SetNamedText(root, L"TaskbarWidgetsTitle",
                      ideTitles[titleIndex]);
    } else {
        SetNamedText(root, L"TaskbarWidgetsTitle", L"Codex");
    }

    SetTaskStateVisual(root, snapshot.taskState, snapshot.taskLabel);
    UpdateExpandedTaskRows(root, ideTitles, snapshot.taskState,
                           snapshot.taskLabel);
    SetRateLimitProgressVisual(root, snapshot.primaryUsedPercent);

    SetNamedText(root, L"TaskbarWidgetsLimit",
                 FormatRemainingPercent(snapshot.primaryUsedPercent));
    SetNamedText(root, L"TaskbarWidgetsReset",
                 FormatReset(snapshot.primaryResetsAtUnix));
    SetNamedText(root, L"TaskbarWidgetsWeek",
                 FormatRemainingPercent(snapshot.secondaryUsedPercent));
    SetNamedText(root, L"TaskbarWidgetsTokens",
                 FormatTokenCount(snapshot.tokens30d));
}

std::wstring BuildWidgetSignature(
    const std::vector<WidgetInstanceRuntime>& widgets) {
    std::wstring signature;
    for (const auto& widget : widgets) {
        if (!widget.enabled) {
            continue;
        }
        signature += widget.id;
        signature += L":";
        signature += widget.instanceId;
        signature += L":";
        signature += widget.designId;
        signature += L":";
        signature += std::to_wstring(widget.moveX);
        signature += L":";
        signature += std::to_wstring(widget.positionPct);
        signature += L";";
    }
    return signature;
}

void ClearPanelChildren(wuxc::Panel const& panel) {
    auto children = panel.Children();
    while (children.Size() > 0) {
        children.RemoveAt(children.Size() - 1);
    }
}

void RebuildWidgetHostIfNeeded(wux::UIElement const& root,
                               const std::vector<WidgetInstanceRuntime>& widgets) {
    auto rootElement = root.try_as<wux::FrameworkElement>();
    if (!rootElement) {
        return;
    }

    std::wstring signature = BuildWidgetSignature(widgets);
    auto currentTag = rootElement.Tag();
    auto currentSignature =
        currentTag ? winrt::unbox_value_or<winrt::hstring>(currentTag, L"") : L"";
    if (std::wstring(currentSignature.c_str()) == signature) {
        return;
    }

    auto hostElement = FindNamedFrameworkElement(root, L"TaskbarWidgetsWidgetHost");
    auto host = hostElement.try_as<wuxc::Canvas>();
    if (!host) {
        return;
    }

    g_widgetDragOverrides.clear();
    ClearPanelChildren(host);
    for (const auto& widget : widgets) {
        if (!widget.enabled) {
            continue;
        }
        auto childRoot = MakeTaskbarWidgetsWidgetRoot(widget);
        host.Children().Append(childRoot.as<wux::UIElement>());
    }

    rootElement.Tag(winrt::box_value(winrt::hstring(signature)));
}

double WidgetDesignWidth(const std::wstring& designId) {
    if (auto dynamic = FindDynamicWidget(designId)) {
        return dynamic->width;
    }
    if (designId.rfind(L"system-", 0) == 0) {
        return SystemMetricWidgetWidth(designId);
    }
    if (designId == L"media-player" ||
        designId == L"steam-download") {
        if (designId == L"media-player") {
            auto settings = ReadWidgetRuntimeSettings();
            const auto media = ReadMediaSnapshot();
            if ((settings.mediaHideWhenInactive && !media.active) ||
                (settings.mediaAutoHidePaused && media.active && !media.playing)) {
                return 0.0;
            }
            return 134.0 + (settings.mediaShowVisualizer ? 68.0 : 0.0) +
                   (settings.mediaShowControls ? 90.0 : 0.0);
        }
        return 230.0;
    }
    if (designId == L"discord-voice") {
        return ReadWidgetRuntimeSettings().discordDisplayMode == L"channel"
                   ? 134.0
                   : 196.0;
    }
    if (designId == L"parking-lot") {
        return 64.0;
    }
    if (designId == L"app-group") {
        return 52.0;
    }
    if (designId == L"weather-static") {
        return 240.0;
    }
    return 184.0;
}

double WidgetDesignHeight(const std::wstring& designId) {
    if (auto dynamic = FindDynamicWidget(designId)) {
        return dynamic->height;
    }
    if (designId.rfind(L"system-", 0) == 0) {
        return ReadSystemMetricWidgetSettings(designId).displayMode == L"text"
            ? SystemMetricTextRowHeight() * 2.0 : 24.0;
    }
    if (designId == L"media-player" ||
        designId == L"steam-download") {
        return 44.0;
    }
    if (designId == L"discord-voice") {
        return ReadWidgetRuntimeSettings().discordDisplayMode == L"channel"
                   ? 44.0
                   : 40.0;
    }
    if (designId == L"parking-lot") {
        return 32.0;
    }
    if (designId == L"app-group") {
        return 40.0;
    }
    return 36.0;
}

struct WidgetLayoutBounds {
    double minLeft = 0;
    double maxRight = 0;
    double width = 1;
};

WidgetLayoutBounds ComputeWidgetLayoutBounds(
    const std::vector<WidgetInstanceRuntime>& widgets) {
    WidgetLayoutBounds bounds;
    bool first = true;
    double minimumCollisionFreeWidth = 0.0;
    size_t enabledCount = 0;
    for (const auto& widget : widgets) {
        if (!widget.enabled) {
            continue;
        }
        double width = WidgetDesignWidth(widget.designId);
        minimumCollisionFreeWidth += width;
        ++enabledCount;
        double right = static_cast<double>(widget.moveX);
        double left = right - width;
        if (first) {
            bounds.minLeft = std::min(0.0, left);
            bounds.maxRight = std::max(0.0, right);
            first = false;
        } else {
            bounds.minLeft = std::min(bounds.minLeft, left);
            bounds.maxRight = std::max(bounds.maxRight, right);
        }
    }

    if (enabledCount > 1) {
        minimumCollisionFreeWidth += 8.0 * static_cast<double>(enabledCount - 1);
    }
    bounds.width = std::max(
        {1.0, bounds.maxRight - bounds.minLeft, minimumCollisionFreeWidth});
    return bounds;
}

std::wstring WebWidgetHostName(const std::wstring& instanceId) {
    std::wstring host = L"w-";
    for (wchar_t character : instanceId) {
        if ((character >= L'a' && character <= L'z') ||
            (character >= L'0' && character <= L'9') ||
            character == L'-') {
            host += character;
        } else if (character >= L'A' && character <= L'Z') {
            host += static_cast<wchar_t>(character - L'A' + L'a');
        } else {
            host += L'-';
        }
    }
    host += L".taskbarwidgets.local";
    return host;
}

void PublishWebWidgetGeometry(const std::string& json) {
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) return;
    std::wstring pipeName =
        L"\\\\.\\pipe\\TaskbarWidgets.RenderHost." + std::to_wstring(session);
    HANDLE pipe = CreateFile(
        pipeName.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return;
    DWORD length = static_cast<DWORD>(json.size());
    DWORD written = 0;
    if (length > 0 && length <= 256 * 1024 &&
        WriteFile(pipe, &length, sizeof(length), &written, nullptr) &&
        written == sizeof(length)) {
        WriteFile(pipe, json.data(), length, &written, nullptr);
    }
    CloseHandle(pipe);
}

void PublishWebWidgetSnapshot(const std::wstring& instanceId) {
    if (!IsSafeWidgetInstanceId(instanceId)) return;
    PublishWebWidgetGeometry(
        "{\"type\":\"snapshot\",\"instanceId\":\"" +
        JsonEscapeUtf8(instanceId) + "\"}");
}

void PublishWebWidgetLayout(
    const wux::UIElement& root,
    const wuxc::Canvas& host,
    const std::vector<WidgetInstanceRuntime>& widgets) {
    using Clock = std::chrono::steady_clock;
    static thread_local Clock::time_point nextLayoutCheck{};
    const auto now = Clock::now();
    if (now < nextLayoutCheck) return;
    nextLayoutCheck = now + std::chrono::milliseconds(100);

    HWND taskbar = FindCurrentProcessTaskbarWindow();
    if (!taskbar) return;
    RECT taskbarRect{};
    GetWindowRect(taskbar, &taskbarRect);
    HMONITOR monitor = MonitorFromWindow(taskbar, MONITOR_DEFAULTTONEAREST);
    MONITORINFOEX monitorInfo{sizeof(monitorInfo)};
    if (!GetMonitorInfo(monitor, &monitorInfo)) return;
    const RECT bounds = monitorInfo.rcMonitor;
    const bool taskbarAtBottom =
        taskbarRect.top >= bounds.top + (bounds.bottom - bounds.top) / 2;

    uint32_t childIndex = 0;
    for (const auto& widget : widgets) {
        if (!widget.enabled) continue;
        if (childIndex >= host.Children().Size()) break;
        auto child = host.Children().GetAt(childIndex++);
        const auto* definition = FindDynamicWidget(widget.designId);
        if (!definition || _wcsicmp(definition->renderer.c_str(), L"web") != 0) continue;
        try {
            auto point = child.TransformToVisual(nullptr).TransformPoint({0, 0});
            POINT screen{
                static_cast<LONG>(std::lround(point.X)),
                static_cast<LONG>(std::lround(point.Y))
            };
            ClientToScreen(taskbar, &screen);
            const double scale = static_cast<double>(GetDpiForWindow(taskbar)) / 96.0;
            const int width = std::max(1, static_cast<int>(std::lround(definition->width * scale)));
            const int height = std::max(1, static_cast<int>(std::lround(definition->height * scale)));
            const int expandedWidth = std::max(
                width, static_cast<int>(std::lround(definition->expandedWidth * scale)));
            const int expandedHeight = std::max(
                height, static_cast<int>(std::lround(definition->expandedHeight * scale)));
            int expandedX = screen.x + (width - expandedWidth) / 2;
            expandedX = std::clamp(
                expandedX, static_cast<int>(bounds.left),
                static_cast<int>(bounds.right) - expandedWidth);
            bool expandUp = definition->expandDirection == L"up" ||
                (definition->expandDirection == L"auto" && taskbarAtBottom);
            int expandedY = expandUp
                ? screen.y + height - expandedHeight
                : screen.y;
            expandedY = std::clamp(
                expandedY, static_cast<int>(bounds.top),
                static_cast<int>(bounds.bottom) - expandedHeight);

            std::wstring source = definition->sourcePath;
            std::replace(source.begin(), source.end(), L'\\', L'/');
            std::wstring entry = definition->webEntry;
            std::replace(entry.begin(), entry.end(), L'\\', L'/');
            const std::wstring hostName = WebWidgetHostName(widget.instanceId);
            std::string json =
                "{\"instanceId\":\"" + JsonEscapeUtf8(widget.instanceId) +
                "\",\"widgetId\":\"" + JsonEscapeUtf8(widget.designId) +
                "\",\"monitorId\":\"" + JsonEscapeUtf8(monitorInfo.szDevice) +
                "\",\"explorerPid\":" + std::to_string(GetCurrentProcessId()) +
                ",\"packagePath\":\"" + JsonEscapeUtf8(source) +
                "\",\"entry\":\"" + JsonEscapeUtf8(entry) +
                "\",\"hostName\":\"" + JsonEscapeUtf8(hostName) +
                "\",\"url\":\"https://" + JsonEscapeUtf8(hostName) + "/" +
                    JsonEscapeUtf8(entry) +
                "\",\"x\":" + std::to_string(screen.x - bounds.left) +
                ",\"y\":" + std::to_string(screen.y - bounds.top) +
                ",\"width\":" + std::to_string(width) +
                ",\"height\":" + std::to_string(height) +
                ",\"expandedRect\":{\"x\":" + std::to_string(expandedX - bounds.left) +
                ",\"y\":" + std::to_string(expandedY - bounds.top) +
                ",\"width\":" + std::to_string(expandedWidth) +
                ",\"height\":" + std::to_string(expandedHeight) +
                "},\"monitorX\":" + std::to_string(bounds.left) +
                ",\"monitorY\":" + std::to_string(bounds.top) +
                ",\"monitorRight\":" + std::to_string(bounds.right) +
                ",\"monitorBottom\":" + std::to_string(bounds.bottom) +
                ",\"dpi\":" + std::to_string(GetDpiForWindow(taskbar)) +
                ",\"visible\":true,\"storageAllowed\":" +
                    std::string(definition->storageAllowed ? "true" : "false") +
                ",\"webglAllowed\":" +
                    std::string(definition->webglAllowed ? "true" : "false") +
                ",\"continuousAnimationAllowed\":" +
                    std::string(definition->continuousAnimationAllowed ? "true" : "false") +
                ",\"activation\":\"" +
                    JsonEscapeUtf8(definition->activation) +
                "\",\"hoverDelayMs\":" + std::to_string(definition->hoverDelayMs) +
                ",\"collapseDelayMs\":" + std::to_string(definition->collapseDelayMs) +
                ",\"transitionMs\":" + std::to_string(definition->transitionMs) + "}";
            struct PublishedGeometry {
                std::string json;
                Clock::time_point lastPublished{};
            };
            static thread_local std::unordered_map<std::string, PublishedGeometry>
                publishedGeometries;
            const std::string publishKey =
                JsonEscapeUtf8(monitorInfo.szDevice) + ":" +
                JsonEscapeUtf8(widget.instanceId);
            auto& published = publishedGeometries[publishKey];
            if (published.json != json ||
                now - published.lastPublished >= std::chrono::seconds(1)) {
                PublishWebWidgetGeometry(json);
                published.json = std::move(json);
                published.lastPublished = now;
            }
        } catch (...) {
        }
    }
}

bool CollectTaskbarButtonObstacles(
    wux::DependencyObject const& node,
    wux::UIElement const& widgetRoot,
    double canvasWidth,
    std::vector<taskbar_widgets::HorizontalSpan>& obstacles) {
    if (!node ||
        reinterpret_cast<uintptr_t>(winrt::get_abi(node)) ==
            reinterpret_cast<uintptr_t>(winrt::get_abi(widgetRoot))) {
        return true;
    }

    try {
        auto button = node.try_as<wuxcp::ButtonBase>();
        auto element = node.try_as<wux::FrameworkElement>();
        if (button && element &&
            element.Visibility() == wux::Visibility::Visible) {
            const double width = element.ActualWidth();
            const double height = element.ActualHeight();
            if (width > 0.0 && width <= canvasWidth / 2.0 && height > 0.0) {
                const auto point = element.TransformToVisual(widgetRoot).TransformPoint({0, 0});
                const double top = static_cast<double>(point.Y);
                const double verticalOverlap =
                    std::min(48.0, top + height) - std::max(0.0, top);
                if (verticalOverlap * 2.0 >= height) {
                    constexpr double clearance = 4.0;
                    obstacles.push_back({
                        point.X - clearance,
                        point.X + width + clearance});
                }
            }
        }

        const int childCount = wuxm::VisualTreeHelper::GetChildrenCount(node);
        for (int index = 0; index < childCount; ++index) {
            if (!CollectTaskbarButtonObstacles(
                    wuxm::VisualTreeHelper::GetChild(node, index),
                    widgetRoot,
                    canvasWidth,
                    obstacles)) {
                return false;
            }
        }
        return true;
    } catch (...) {
        // The taskbar visual tree can mutate during enumeration. The next layout
        // pass retries with the new tree instead of destabilizing Explorer.
        return false;
    }
}

wux::DependencyObject FindTaskbarVisualRoot(
    wux::DependencyObject const& start) {
    wux::DependencyObject current = start;
    // A SystemTrayFrame parent is only one branch of the taskbar tree. Walk to
    // the XAML root first so running-app, Start, Search and Widgets buttons in
    // sibling branches are included in collision detection.
    for (int depth = 0; current && depth < 64; ++depth) {
        try {
            auto parent = wuxm::VisualTreeHelper::GetParent(current);
            if (!parent) {
                break;
            }
            current = parent;
        } catch (...) {
            break;
        }
    }
    return current;
}

struct HiddenTaskbarAppButton {
    winrt::weak_ref<wux::FrameworkElement> element;
    wuxm::ImageSource iconSource{nullptr};
    double width{};
    double minWidth{};
    double maxWidth{};
    double opacity{};
    wux::Thickness margin{};
    bool hitTestVisible{};
    wuxc::ContentControl contentControl{nullptr};
    wf::IInspectable originalContent{nullptr};
    wuxcp::Popup anchorPopup{nullptr};
    bool folderAnchor{};
    winrt::event_token pointerEntered{};
    winrt::event_token pointerExited{};
    winrt::event_token layoutUpdated{};
};

thread_local std::unordered_map<std::wstring, HiddenTaskbarAppButton>
    g_hiddenTaskbarAppButtons;
thread_local wux::DispatcherTimer g_taskbarFolderAnchorPositionTimer{nullptr};

struct ObservedTaskbarAppButton {
    InstanceHandle handle{};
    winrt::weak_ref<wux::FrameworkElement> element;
    HWND taskbar{};
    winrt::event_token pointerPressed{};
    winrt::event_token pointerMoved{};
    winrt::event_token pointerReleased{};
    winrt::event_token pointerCaptureLost{};
};

thread_local std::vector<ObservedTaskbarAppButton>
    g_observedTaskbarAppButtons;

struct ShiftedNativeTaskbarButton {
    winrt::weak_ref<wux::FrameworkElement> element;
    wuxm::Transform originalTransform{nullptr};
    wuxm::TranslateTransform shiftTransform{nullptr};
    double targetOffset{};
};

thread_local std::vector<ShiftedNativeTaskbarButton>
    g_shiftedNativeTaskbarButtons;
thread_local wux::DispatcherTimer g_nativeTaskbarShiftTimer{nullptr};
thread_local std::chrono::steady_clock::time_point
    g_nativeTaskbarShiftStarted;

void RestoreShiftedNativeTaskbarButtons() {
    if (g_nativeTaskbarShiftTimer) {
        g_nativeTaskbarShiftTimer.Stop();
    }
    for (auto& shifted : g_shiftedNativeTaskbarButtons) {
        if (auto element = shifted.element.get()) {
            try {
                element.RenderTransform(shifted.originalTransform);
            } catch (...) {
            }
        }
    }
    g_shiftedNativeTaskbarButtons.clear();
}

void ShiftNativeTaskbarButtonsForFolderExpansion(
    const wux::UIElement& anchor, double extraWidth, bool openLeft) {
    RestoreShiftedNativeTaskbarButtons();
    if (!anchor || extraWidth <= 0.0) {
        return;
    }
    auto anchorElement = anchor.try_as<wux::FrameworkElement>();
    if (!anchorElement) {
        return;
    }
    try {
        const auto anchorRoot = anchorElement.XamlRoot();
        const auto anchorPoint =
            anchorElement.TransformToVisual(nullptr).TransformPoint({0, 0});
        const auto anchorAbi = winrt::get_abi(anchorElement);
        const double targetOffset = openLeft ? -extraWidth : extraWidth;

        for (const auto& observed : g_observedTaskbarAppButtons) {
            auto element = observed.element.get();
            if (!element || winrt::get_abi(element) == anchorAbi ||
                element.ActualWidth() < 10.0 || element.Opacity() < 0.01 ||
                !element.IsHitTestVisible()) {
                continue;
            }
            if (winrt::get_abi(element.XamlRoot()) != winrt::get_abi(anchorRoot)) {
                continue;
            }
            const auto point =
                element.TransformToVisual(nullptr).TransformPoint({0, 0});
            if (std::abs(point.Y - anchorPoint.Y) > 8.0) {
                continue;
            }
            const bool onExpansionSide =
                openLeft ? point.X < anchorPoint.X : point.X > anchorPoint.X;
            if (!onExpansionSide) {
                continue;
            }

            auto original = element.RenderTransform();
            wuxm::TransformGroup group;
            if (original) {
                group.Children().Append(original);
            }
            wuxm::TranslateTransform shift;
            shift.X(0.0);
            group.Children().Append(shift);
            element.RenderTransform(group);
            g_shiftedNativeTaskbarButtons.push_back({
                winrt::make_weak(element), original, shift, targetOffset});
        }

        if (g_shiftedNativeTaskbarButtons.empty()) {
            return;
        }
        if (!g_nativeTaskbarShiftTimer) {
            wux::DispatcherTimer timer;
            timer.Interval(std::chrono::milliseconds(16));
            timer.Tick([](auto const& sender, auto const&) {
                constexpr double durationMs = 170.0;
                const double elapsed = static_cast<double>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() -
                        g_nativeTaskbarShiftStarted)
                        .count());
                const double progress = std::clamp(elapsed / durationMs, 0.0, 1.0);
                const double eased = 1.0 - std::pow(1.0 - progress, 3.0);
                for (auto& shifted : g_shiftedNativeTaskbarButtons) {
                    if (shifted.shiftTransform) {
                        shifted.shiftTransform.X(shifted.targetOffset * eased);
                    }
                }
                if (progress >= 1.0) {
                    sender.template as<wux::DispatcherTimer>().Stop();
                }
            });
            g_nativeTaskbarShiftTimer = timer;
        }
        g_nativeTaskbarShiftStarted = std::chrono::steady_clock::now();
        g_nativeTaskbarShiftTimer.Stop();
        g_nativeTaskbarShiftTimer.Start();
        Wh_Log(L"Taskbar folder shifted %u neighboring buttons by %.1f px",
               static_cast<unsigned>(g_shiftedNativeTaskbarButtons.size()),
               targetOffset);
    } catch (const winrt::hresult_error& error) {
        Wh_Log(L"Taskbar folder neighbor shift failed: 0x%08X %s",
               static_cast<unsigned>(error.code().value),
               error.message().c_str());
        RestoreShiftedNativeTaskbarButtons();
    } catch (...) {
        Wh_Log(L"Taskbar folder neighbor shift failed with an unknown error");
        RestoreShiftedNativeTaskbarButtons();
    }
}

void TryHideObservedTaskbarAppButton(
    const wux::FrameworkElement& element);
void RestoreHiddenTaskbarButton(HiddenTaskbarAppButton& hidden);
void ValidateTaskbarFolderLeasesFailOpen();
bool InvokeGroupedTaskbarApp(const std::wstring& appId);

void ObserveTaskbarAppButton(InstanceHandle handle,
                             const wux::FrameworkElement& element) {
    if (!g_taskbarFoldersRuntimeEnabled || !handle || !element) {
        return;
    }
    auto existing = std::find_if(
        g_observedTaskbarAppButtons.begin(),
        g_observedTaskbarAppButtons.end(),
        [handle](const auto& candidate) { return candidate.handle == handle; });
    if (existing == g_observedTaskbarAppButtons.end()) {
        ObservedTaskbarAppButton observed{
            handle, winrt::make_weak(element),
            FindCurrentProcessTaskbarWindow()};
        // Grouping is handled exclusively by the low-level mouse gesture
        // state machine. XAML PointerReleased also observes our synthetic
        // native-drag recovery input, so attaching a second gesture path here
        // can commit a folder while the physical button is still held.
        g_observedTaskbarAppButtons.push_back(std::move(observed));
        g_taskbarUiaRefreshRequested = true;
        if (HANDLE refreshEvent = g_refreshRequestEvent.load()) {
            SetEvent(refreshEvent);
        }
    }
    try {
        auto dispatcher = element.Dispatcher();
        if (dispatcher) {
            auto action = dispatcher.RunAsync(
                wuc::CoreDispatcherPriority::Low,
                wuc::DispatchedHandler([element]() {
                    TryHideObservedTaskbarAppButton(element);
                    ValidateTaskbarFolderLeasesFailOpen();
                }));
            (void)action;
        }
    } catch (...) {
    }
}

void DetachObservedTaskbarAppButton(ObservedTaskbarAppButton& observed) {
    auto element = observed.element.get();
    if (!element) {
        return;
    }
    try {
        if (observed.pointerPressed.value) {
            element.PointerPressed(observed.pointerPressed);
        }
        if (observed.pointerMoved.value) {
            element.PointerMoved(observed.pointerMoved);
        }
        if (observed.pointerReleased.value) {
            element.PointerReleased(observed.pointerReleased);
        }
        if (observed.pointerCaptureLost.value) {
            element.PointerCaptureLost(observed.pointerCaptureLost);
        }
    } catch (...) {
    }
}

void ForgetTaskbarAppButton(InstanceHandle handle) {
    if (!g_taskbarFoldersRuntimeEnabled) {
        return;
    }
    for (auto& candidate : g_observedTaskbarAppButtons) {
        if (candidate.handle == handle) {
            DetachObservedTaskbarAppButton(candidate);
        }
    }
    std::erase_if(g_observedTaskbarAppButtons,
                  [handle](const auto& candidate) {
                      return candidate.handle == handle ||
                             !candidate.element.get();
                  });
    g_taskbarUiaRefreshRequested = true;
    if (HANDLE refreshEvent = g_refreshRequestEvent.load()) {
        SetEvent(refreshEvent);
    }
}

std::wstring NormalizedAppId(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(), [](wchar_t ch) {
        return static_cast<wchar_t>(towlower(ch));
    });
    return value;
}

std::wstring HiddenTaskbarButtonKey(HWND taskbar, const std::wstring& appId) {
    return std::to_wstring(reinterpret_cast<uintptr_t>(taskbar)) + L"|" +
           NormalizedAppId(appId);
}

bool GetTaskbarElementScreenRectangle(
    const wux::FrameworkElement& element,
    HWND taskbar,
    RECT& rectangle) {
    if (!element || !taskbar) {
        return false;
    }
    RECT taskbarRectangle{};
    if (!GetWindowRect(taskbar, &taskbarRectangle)) {
        return false;
    }
    try {
        const auto point = element.TransformToVisual(nullptr).TransformPoint({0, 0});
        const double scale =
            static_cast<double>(GetDpiForWindow(taskbar)) / 96.0;
        const double width = element.ActualWidth();
        const double height = element.ActualHeight();
        if (width <= 0.0 || height <= 0.0) {
            return false;
        }
        rectangle.left = taskbarRectangle.left +
                         static_cast<LONG>(std::lround(point.X * scale));
        rectangle.top = taskbarRectangle.top +
                        static_cast<LONG>(std::lround(point.Y * scale));
        rectangle.right = rectangle.left +
                          static_cast<LONG>(std::lround(width * scale));
        rectangle.bottom = rectangle.top +
                           static_cast<LONG>(std::lround(height * scale));
        return rectangle.right > rectangle.left &&
               rectangle.bottom > rectangle.top;
    } catch (...) {
        return false;
    }
}

bool CollectTaskbarButtonElements(
    const wux::DependencyObject& node,
    std::vector<wux::FrameworkElement>& elements) {
    if (!node) {
        return true;
    }
    try {
        if (auto element = node.try_as<wux::FrameworkElement>()) {
            const auto runtimeClass = winrt::get_class_name(node);
            const double width = element.ActualWidth();
            const double height = element.ActualHeight();
            const bool taskListIdentity =
                runtimeClass == L"Taskbar.TaskListButton" ||
                element.Name() == L"TaskListButton";
            const bool taskbarButtonGeometry =
                width >= 40.0 && width <= 56.0 &&
                height >= 40.0 && height <= 52.0;
            if (taskListIdentity || taskbarButtonGeometry) {
                elements.push_back(element);
            }
        }
        const int childCount = wuxm::VisualTreeHelper::GetChildrenCount(node);
        for (int index = 0; index < childCount; ++index) {
            if (!CollectTaskbarButtonElements(
                    wuxm::VisualTreeHelper::GetChild(node, index), elements)) {
                return false;
            }
        }
        return true;
    } catch (...) {
        return false;
    }
}

wuxm::ImageSource FindTaskbarButtonIconSourcePass(
    const wux::DependencyObject& node,
    bool namedIconOnly) {
    if (!node) {
        return nullptr;
    }
    try {
        if (auto image = node.try_as<wuxc::Image>()) {
            auto element = image.try_as<wux::FrameworkElement>();
            if (element && image.Source()) {
                if (element.Name() == L"Icon") {
                    return image.Source();
                }
                const double width = element.ActualWidth();
                const double height = element.ActualHeight();
                if (!namedIconOnly && width >= 18.0 && width <= 40.0 &&
                    height >= 18.0 && height <= 40.0 &&
                    std::abs(width - height) <= 4.0) {
                    return image.Source();
                }
            }
        }
        const int childCount = wuxm::VisualTreeHelper::GetChildrenCount(node);
        for (int index = 0; index < childCount; ++index) {
            auto source = FindTaskbarButtonIconSourcePass(
                wuxm::VisualTreeHelper::GetChild(node, index), namedIconOnly);
            if (source) {
                return source;
            }
        }
    } catch (...) {
    }
    return nullptr;
}

wuxm::ImageSource FindTaskbarButtonIconSource(
    const wux::DependencyObject& node) {
    if (auto source = FindTaskbarButtonIconSourcePass(node, true)) {
        return source;
    }
    return FindTaskbarButtonIconSourcePass(node, false);
}

thread_local wuxcp::Popup g_taskbarFolderDropPreviewPopup{nullptr};
thread_local winrt::weak_ref<wux::FrameworkElement>
    g_taskbarFolderDropPreviewTarget;
thread_local double g_taskbarFolderDropPreviewTargetOpacity = 1.0;
thread_local wuxcp::Popup g_taskbarFolderDragProxyPopup{nullptr};

std::wstring GetObservedTaskbarAppId(
    const wux::FrameworkElement& element) {
    if (!element) {
        return {};
    }
    try {
        auto peer = wuxap::FrameworkElementAutomationPeer::FromElement(element);
        if (!peer) {
            peer = wuxap::FrameworkElementAutomationPeer::CreatePeerForElement(
                element);
        }
        if (!peer) {
            return {};
        }
        const std::wstring automationId = peer.GetAutomationId().c_str();
        constexpr std::wstring_view prefix = L"Appid: ";
        if (automationId.size() <= prefix.size() ||
            _wcsnicmp(automationId.c_str(), prefix.data(), prefix.size()) != 0) {
            return {};
        }
        return automationId.substr(prefix.size());
    } catch (...) {
        return {};
    }
}

void HideTaskbarFolderGroupPreviewOnCurrentThread() {
    if (auto target = g_taskbarFolderDropPreviewTarget.get()) {
        try {
            target.Opacity(g_taskbarFolderDropPreviewTargetOpacity);
        } catch (...) {
        }
    }
    if (g_taskbarFolderDropPreviewPopup) {
        try {
            g_taskbarFolderDropPreviewPopup.IsOpen(false);
            g_taskbarFolderDropPreviewPopup.Child(nullptr);
        } catch (...) {
        }
    }
    g_taskbarFolderDropPreviewPopup = nullptr;
    g_taskbarFolderDropPreviewTarget = {};
    g_taskbarFolderDropPreviewTargetOpacity = 1.0;
}

void HideTaskbarFolderDragProxyOnCurrentThread() {
    if (g_taskbarFolderDragProxyPopup) {
        try {
            g_taskbarFolderDragProxyPopup.IsOpen(false);
            g_taskbarFolderDragProxyPopup.Child(nullptr);
        } catch (...) {
        }
    }
    g_taskbarFolderDragProxyPopup = nullptr;
}

void HideTaskbarFolderDropPreviewOnCurrentThread() {
    HideTaskbarFolderGroupPreviewOnCurrentThread();
    HideTaskbarFolderDragProxyOnCurrentThread();
}

void ShowTaskbarFolderDropPreviewOnCurrentThread(
    const TaskbarFolderDropPreviewRequest& request) {
    wux::FrameworkElement sourceElement{nullptr};
    wux::FrameworkElement targetElement{nullptr};
    const auto sourceId = NormalizedAppId(request.sourceAppId);
    const auto targetId = NormalizedAppId(request.targetAppId);
    double sourceBestScore = std::numeric_limits<double>::max();
    double targetBestScore = std::numeric_limits<double>::max();
    RECT taskbarRectangle{};
    const bool hasTaskbarRectangle = request.targetTaskbar &&
        GetWindowRect(request.targetTaskbar, &taskbarRectangle);
    const double targetScale = request.targetTaskbar
        ? static_cast<double>(GetDpiForWindow(request.targetTaskbar)) / 96.0
        : 1.0;
    for (const auto& observed : g_observedTaskbarAppButtons) {
        auto element = observed.element.get();
        if (!element) {
            continue;
        }
        const auto appId = NormalizedAppId(GetObservedTaskbarAppId(element));
        if (appId != sourceId && appId != targetId) {
            continue;
        }
        double score = 0.0;
        if (hasTaskbarRectangle) {
            try {
                const auto elementPoint =
                    element.TransformToVisual(nullptr).TransformPoint({0, 0});
                const double expectedX =
                    (request.targetRectangle.left - taskbarRectangle.left) /
                    std::max(0.5, targetScale);
                const double expectedY =
                    (request.targetRectangle.top - taskbarRectangle.top) /
                    std::max(0.5, targetScale);
                score = std::abs(elementPoint.X - expectedX) +
                        std::abs(elementPoint.Y - expectedY);
                const auto rootSize = element.XamlRoot().Size();
                score += std::abs(
                    rootSize.Width -
                    (taskbarRectangle.right - taskbarRectangle.left) /
                        std::max(0.5, targetScale));
            } catch (...) {
                score = std::numeric_limits<double>::max();
            }
        }
        if (appId == sourceId && score < sourceBestScore) {
            sourceBestScore = score;
            sourceElement = element;
        }
        if (appId == targetId && score < targetBestScore) {
            targetBestScore = score;
            targetElement = element;
        }
    }
    if (!targetElement) {
        HideTaskbarFolderDropPreviewOnCurrentThread();
        return;
    }
    try {
        const auto point =
            targetElement.TransformToVisual(nullptr).TransformPoint({0, 0});
        const double width = targetElement.ActualWidth() > 0.0
                                 ? targetElement.ActualWidth()
                                 : 44.0;
        const double height = targetElement.ActualHeight() > 0.0
                                  ? targetElement.ActualHeight()
                                  : 48.0;
        const auto sourceIcon = sourceElement
                                    ? FindTaskbarButtonIconSource(sourceElement)
                                    : nullptr;
        const auto targetIcon = FindTaskbarButtonIconSource(targetElement);

        if (!request.ready) {
            HideTaskbarFolderGroupPreviewOnCurrentThread();
            if (!g_taskbarFolderDragProxyPopup) {
                wuxc::Grid proxy;
                proxy.Name(L"TaskbarWidgetsTaskbarFolderDragProxy");
                proxy.Width(width);
                proxy.Height(height);
                proxy.IsHitTestVisible(false);
                if (sourceIcon) {
                    wuxc::Image image;
                    image.Width(32);
                    image.Height(32);
                    image.Stretch(wuxm::Stretch::Uniform);
                    image.Source(sourceIcon);
                    proxy.Children().Append(image);
                } else {
                    auto initial = MakeText(
                        AppGroupItemInitial(request.sourceLabel).c_str(), 14, 0xF4);
                    initial.HorizontalAlignment(wux::HorizontalAlignment::Center);
                    initial.VerticalAlignment(wux::VerticalAlignment::Center);
                    proxy.Children().Append(initial);
                }
                wuxcp::Popup popup;
                popup.XamlRoot(targetElement.XamlRoot());
                popup.IsLightDismissEnabled(false);
                popup.IsHitTestVisible(false);
                popup.Child(proxy);
                g_taskbarFolderDragProxyPopup = popup;
                popup.IsOpen(true);
            }
            const double scale = request.targetTaskbar
                ? static_cast<double>(GetDpiForWindow(request.targetTaskbar)) / 96.0
                : 1.0;
            const double cursorX = point.X +
                (request.cursor.x - request.targetRectangle.left) /
                    std::max(0.5, scale);
            const double cursorY = point.Y +
                (request.cursor.y - request.targetRectangle.top) /
                    std::max(0.5, scale);
            g_taskbarFolderDragProxyPopup.HorizontalOffset(cursorX - width / 2.0);
            g_taskbarFolderDragProxyPopup.VerticalOffset(cursorY - height / 2.0);
            return;
        }

        HideTaskbarFolderDragProxyOnCurrentThread();
        HideTaskbarFolderGroupPreviewOnCurrentThread();

        wuxc::Grid overlay;
        overlay.Name(L"TaskbarWidgetsTaskbarFolderNativeDropPreview");
        overlay.Width(width);
        overlay.Height(height);
        overlay.IsHitTestVisible(false);
        overlay.Children().Append(MakeTaskbarFolderDropPreviewContent(
            request, sourceIcon, targetIcon));

        wuxcp::Popup popup;
        popup.XamlRoot(targetElement.XamlRoot());
        popup.IsLightDismissEnabled(false);
        popup.IsHitTestVisible(false);
        popup.HorizontalOffset(point.X);
        popup.VerticalOffset(point.Y);
        popup.Child(overlay);

        g_taskbarFolderDropPreviewTargetOpacity = targetElement.Opacity();
        g_taskbarFolderDropPreviewTarget = winrt::make_weak(targetElement);
        targetElement.Opacity(0.001);
        g_taskbarFolderDropPreviewPopup = popup;
        popup.IsOpen(true);
        Wh_Log(L"Native taskbar folder drop preview shown: %s -> %s",
               request.sourceAppId.c_str(), request.targetAppId.c_str());
    } catch (...) {
        HideTaskbarFolderDropPreviewOnCurrentThread();
    }
}

bool InstallTaskbarFolderAnchorOverlay(
    HiddenTaskbarAppButton& lease,
    const wux::FrameworkElement& element,
    const AppGroupSnapshot& snapshot) {
    if (!element || snapshot.items.size() < 2) {
        return false;
    }
    try {
        const auto anchorPoint =
            element.TransformToVisual(nullptr).TransformPoint({0, 0});
        const double width =
            element.ActualWidth() > 0.0 ? element.ActualWidth() : 44.0;
        const double height =
            element.ActualHeight() > 0.0 ? element.ActualHeight() : 48.0;

        // Taskbar.TaskListButton isn't a ContentControl on every Windows 11
        // build. Keep that native button as the real hit target and draw the
        // folder in a non-interactive popup over its existing layout slot.
        wuxc::Grid overlay;
        overlay.Name(L"TaskbarWidgetsTaskbarFolderOverlay");
        overlay.Width(width);
        overlay.Height(height);
        overlay.IsHitTestVisible(true);
        overlay.Background(MakeBrush(0x01, 0x00, 0x00, 0x00));
        overlay.HorizontalAlignment(wux::HorizontalAlignment::Center);
        overlay.VerticalAlignment(wux::VerticalAlignment::Center);
        overlay.Children().Append(MakeTaskbarFolderSlotContent(snapshot));
        overlay.PointerEntered(
            [element, instanceId = snapshot.instanceId](auto const&, auto const&) {
                ScheduleShowAppGroupHoverStrip(element, instanceId);
            });
        overlay.PointerExited(
            [](auto const&, auto const&) {
                ScheduleHideAppGroupHoverStrip();
            });

        wuxma::EntranceThemeTransition entrance;
        entrance.FromVerticalOffset(4.0);
        overlay.Transitions().Append(entrance);

        wuxcp::Popup popup;
        popup.XamlRoot(element.XamlRoot());
        popup.IsLightDismissEnabled(false);
        popup.IsHitTestVisible(true);
        popup.HorizontalOffset(anchorPoint.X);
        popup.VerticalOffset(anchorPoint.Y);
        popup.Child(overlay);
        overlay.PointerPressed(
            [element, popup, originalOpacity = lease.opacity](
                auto const&, wuxi::PointerRoutedEventArgs const& args) {
                const auto point = args.GetCurrentPoint(nullptr);
                if (!point.Properties().IsLeftButtonPressed()) {
                    return;
                }
                // Temporarily reveal the real TaskListButton, then replay the
                // press after this routed event returns. Windows receives a
                // normal native click/drag, so the entire folder can be moved
                // through the pinned-icon order.
                popup.IsOpen(false);
                element.Opacity(originalOpacity);
                args.Handled(true);
                if (auto dispatcher = element.Dispatcher()) {
                    auto action = dispatcher.RunAsync(
                        wuc::CoreDispatcherPriority::Low,
                        wuc::DispatchedHandler([]() {
                            INPUT input[2]{};
                            input[0].type = INPUT_MOUSE;
                            input[0].mi.dwFlags = MOUSEEVENTF_LEFTUP;
                            input[0].mi.dwExtraInfo = 0x5457464452414752ULL;
                            input[1].type = INPUT_MOUSE;
                            input[1].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
                            input[1].mi.dwExtraInfo = 0x5457464452414752ULL;
                            SendInput(ARRAYSIZE(input), input, sizeof(INPUT));
                        }));
                    (void)action;
                }
            });
        popup.IsOpen(true);

        lease.anchorPopup = popup;
        lease.folderAnchor = true;
        element.Width(lease.width);
        element.MinWidth(lease.minWidth);
        element.MaxWidth(lease.maxWidth);
        element.Margin(lease.margin);
        // Opacity doesn't participate in layout, so the original Windows
        // button keeps its exact slot and pointer/click behavior underneath.
        element.Opacity(0.001);
        element.IsHitTestVisible(true);
        EnsureTaskbarFolderAnchorPositionTimer();
        return true;
    } catch (const winrt::hresult_error& error) {
        Wh_Log(L"Taskbar folder anchor overlay failed: 0x%08X %s",
               static_cast<unsigned>(error.code().value),
               error.message().c_str());
    } catch (...) {
        Wh_Log(L"Taskbar folder anchor overlay failed with an unknown error");
    }
    if (lease.anchorPopup) {
        try {
            lease.anchorPopup.IsOpen(false);
            lease.anchorPopup.Child(nullptr);
        } catch (...) {
        }
        lease.anchorPopup = nullptr;
    }
    lease.folderAnchor = false;
    return false;
}

void TryHideObservedTaskbarAppButton(
    const wux::FrameworkElement& element) {
    if (!element) {
        return;
    }
    try {
        auto peer = wuxap::FrameworkElementAutomationPeer::FromElement(element);
        if (!peer) {
            peer = wuxap::FrameworkElementAutomationPeer::CreatePeerForElement(
                element);
        }
        if (!peer) {
            return;
        }
        std::wstring automationId = peer.GetAutomationId().c_str();
        constexpr std::wstring_view prefix = L"Appid: ";
        if (automationId.size() <= prefix.size() ||
            _wcsnicmp(automationId.c_str(), prefix.data(), prefix.size()) != 0) {
            return;
        }
        const std::wstring appId = automationId.substr(prefix.size());
        const std::wstring normalized = NormalizedAppId(appId);
        const auto folders = ReadTaskbarFoldersSnapshot();
        const auto matchingFolder = std::find_if(
            folders.folders.begin(), folders.folders.end(),
            [&normalized](const auto& folder) {
                return std::any_of(
                    folder.items.begin(), folder.items.end(),
                    [&normalized](const auto& item) {
                        return NormalizedAppId(item.appId) == normalized;
                    });
            });
        if (!folders.enabled || matchingFolder == folders.folders.end()) {
            return;
        }
        const AppGroupSnapshot& snapshot = *matchingFolder;
        std::vector<std::wstring> groupIds;
        for (const auto& item : snapshot.items) {
            if (!item.appId.empty()) {
                const auto candidate = NormalizedAppId(item.appId);
                if (std::find(groupIds.begin(), groupIds.end(), candidate) ==
                    groupIds.end()) {
                    groupIds.push_back(candidate);
                }
            }
        }
        if (groupIds.size() < 2 ||
            std::find(groupIds.begin(), groupIds.end(), normalized) ==
                groupIds.end()) {
            return;
        }

        HWND taskbar = FindCurrentProcessTaskbarWindow();
        if (!taskbar) {
            return;
        }
        const std::wstring key = HiddenTaskbarButtonKey(taskbar, appId);
        if (g_hiddenTaskbarAppButtons.contains(key)) {
            return;
        }

        HiddenTaskbarAppButton hidden{
            winrt::make_weak(element),
            FindTaskbarButtonIconSource(element),
            element.Width(), element.MinWidth(), element.MaxWidth(),
            element.Opacity(), element.Margin(), element.IsHitTestVisible()};
        auto [insertedLease, inserted] =
            g_hiddenTaskbarAppButtons.emplace(key, std::move(hidden));
        if (!inserted) {
            return;
        }
        auto& lease = insertedLease->second;
        if (normalized == groupIds.front()) {
            if (!InstallTaskbarFolderAnchorOverlay(lease, element, snapshot)) {
                RestoreHiddenTaskbarButton(lease);
                g_hiddenTaskbarAppButtons.erase(insertedLease);
                return;
            }
        } else {
            element.Width(0.01);
            element.MinWidth(0);
            element.MaxWidth(0.01);
            element.Margin(wux::ThicknessHelper::FromUniformLength(0));
            element.Opacity(0);
            element.IsHitTestVisible(false);
        }
        Wh_Log(L"Observed taskbar button grouped: %s", appId.c_str());
        if (lease.iconSource) {
            RefreshInsertedTaskbarWidgetsRoots();
        }
    } catch (const winrt::hresult_error& error) {
        Wh_Log(L"Observed taskbar button grouping failed: 0x%08X %s",
               static_cast<unsigned>(error.code().value),
               error.message().c_str());
    } catch (...) {
    }
}

void RestoreHiddenTaskbarButton(HiddenTaskbarAppButton& hidden) {
    auto element = hidden.element.get();
    if (!element) {
        return;
    }
    try {
        if (hidden.folderAnchor) {
            if (hidden.pointerEntered.value) {
                element.PointerEntered(hidden.pointerEntered);
            }
            if (hidden.pointerExited.value) {
                element.PointerExited(hidden.pointerExited);
            }
            if (hidden.contentControl) {
                hidden.contentControl.Content(hidden.originalContent);
            }
            if (hidden.anchorPopup) {
                hidden.anchorPopup.IsOpen(false);
                hidden.anchorPopup.Child(nullptr);
                hidden.anchorPopup = nullptr;
            }
        }
        element.Width(hidden.width);
        element.MinWidth(hidden.minWidth);
        element.MaxWidth(hidden.maxWidth);
        element.Opacity(hidden.opacity);
        element.Margin(hidden.margin);
        element.IsHitTestVisible(hidden.hitTestVisible);
    } catch (...) {
    }
}

void UpdateTaskbarFolderAnchorOverlayPositions() {
    for (auto& [_, hidden] : g_hiddenTaskbarAppButtons) {
        if (!hidden.folderAnchor || !hidden.anchorPopup) {
            continue;
        }
        auto element = hidden.element.get();
        if (!element) {
            continue;
        }
        try {
            const auto point =
                element.TransformToVisual(nullptr).TransformPoint({0, 0});
            // Popup offsets don't follow a TaskListButton when Windows reorders
            // or recenters the native task list. Update only after a meaningful
            // movement; avoiding UpdateLayout here prevents layout recursion in
            // Explorer's XAML tree.
            if (std::abs(hidden.anchorPopup.HorizontalOffset() - point.X) > 0.25) {
                hidden.anchorPopup.HorizontalOffset(point.X);
            }
            if (std::abs(hidden.anchorPopup.VerticalOffset() - point.Y) > 0.25) {
                hidden.anchorPopup.VerticalOffset(point.Y);
            }
        } catch (...) {
        }
    }
}

void EnsureTaskbarFolderAnchorPositionTimer() {
    if (!g_taskbarFolderAnchorPositionTimer) {
        wux::DispatcherTimer timer;
        timer.Interval(std::chrono::milliseconds(120));
        timer.Tick([](auto const&, auto const&) {
            const bool hasFolderAnchor = std::any_of(
                g_hiddenTaskbarAppButtons.begin(),
                g_hiddenTaskbarAppButtons.end(),
                [](const auto& entry) {
                    return entry.second.folderAnchor &&
                           entry.second.anchorPopup &&
                           entry.second.element.get();
                });
            if (!hasFolderAnchor) {
                if (g_taskbarFolderAnchorPositionTimer) {
                    g_taskbarFolderAnchorPositionTimer.Stop();
                }
                return;
            }
            UpdateTaskbarFolderAnchorOverlayPositions();
        });
        g_taskbarFolderAnchorPositionTimer = timer;
    }
    g_taskbarFolderAnchorPositionTimer.Start();
}

void RestoreTaskbarFolderAnchorOverlaysOnCurrentThread() {
    for (auto& [_, hidden] : g_hiddenTaskbarAppButtons) {
        if (!hidden.folderAnchor || !hidden.anchorPopup) {
            continue;
        }
        if (auto element = hidden.element.get()) {
            try {
                element.Opacity(0.001);
                hidden.anchorPopup.IsOpen(true);
            } catch (...) {
            }
        }
    }
    UpdateTaskbarFolderAnchorOverlayPositions();
}

void RestoreAllGroupedTaskbarButtons() {
    RestoreShiftedNativeTaskbarButtons();
    if (g_taskbarFolderAnchorPositionTimer) {
        g_taskbarFolderAnchorPositionTimer.Stop();
    }
    for (auto& [_, hidden] : g_hiddenTaskbarAppButtons) {
        RestoreHiddenTaskbarButton(hidden);
    }
    g_hiddenTaskbarAppButtons.clear();
}

void ValidateTaskbarFolderLeasesFailOpen() {
    const auto snapshot = ReadTaskbarFoldersSnapshot();
    if (!snapshot.enabled) {
        RestoreAllGroupedTaskbarButtons();
        return;
    }
    for (const auto& folder : snapshot.folders) {
        if (folder.items.size() < 2) {
            continue;
        }
        const std::wstring anchorId =
            NormalizedAppId(folder.items.front().appId);
        std::unordered_set<HWND> taskbarsWithMembers;
        for (const auto& [key, _] : g_hiddenTaskbarAppButtons) {
            const size_t separator = key.find(L'|');
            if (separator == std::wstring::npos) {
                continue;
            }
            const std::wstring appId = key.substr(separator + 1);
            const bool belongs = std::any_of(
                folder.items.begin(), folder.items.end(),
                [&appId](const auto& item) {
                    return NormalizedAppId(item.appId) == appId;
                });
            if (belongs) {
                const auto taskbarValue = static_cast<uintptr_t>(
                    std::wcstoull(key.substr(0, separator).c_str(), nullptr, 10));
                taskbarsWithMembers.insert(reinterpret_cast<HWND>(taskbarValue));
            }
        }
        for (HWND taskbar : taskbarsWithMembers) {
            const auto anchor = g_hiddenTaskbarAppButtons.find(
                HiddenTaskbarButtonKey(taskbar, anchorId));
            if (anchor != g_hiddenTaskbarAppButtons.end() &&
                anchor->second.folderAnchor) {
                continue;
            }
            for (const auto& item : folder.items) {
                const auto key = HiddenTaskbarButtonKey(taskbar, item.appId);
                const auto found = g_hiddenTaskbarAppButtons.find(key);
                if (found != g_hiddenTaskbarAppButtons.end()) {
                    RestoreHiddenTaskbarButton(found->second);
                    g_hiddenTaskbarAppButtons.erase(found);
                }
            }
            Wh_Log(L"Taskbar folder fail-open: anchor lease is unavailable");
        }
    }
    UpdateTaskbarFolderAnchorOverlayPositions();
}

void RefreshTaskbarFoldersFromObservedButtons() {
    HideAppGroupHoverStrip();
    RestoreAllGroupedTaskbarButtons();
    const auto snapshot = ReadTaskbarFoldersSnapshot();
    if (!snapshot.enabled) {
        ResetTaskbarFolderRuntimeStateOnCurrentThread();
        g_observedTaskbarAppButtons.clear();
        g_observedTaskbarAppButtons.shrink_to_fit();
        g_hiddenTaskbarAppButtons.rehash(0);
        g_shiftedNativeTaskbarButtons.clear();
        g_shiftedNativeTaskbarButtons.shrink_to_fit();
        g_taskbarFolderAnchorPositionTimer = nullptr;
        g_nativeTaskbarShiftTimer = nullptr;
        return;
    }

    std::erase_if(g_observedTaskbarAppButtons, [](const auto& observed) {
        return !observed.element.get();
    });
    for (const auto& observed : g_observedTaskbarAppButtons) {
        if (auto element = observed.element.get()) {
            TryHideObservedTaskbarAppButton(element);
        }
    }

    // Visual-tree diagnostics does not replay elements that were created while
    // the feature was disabled. Scan the already-owned taskbar roots once when
    // enabling so no disabled-state observer needs to be retained.
    for (const auto& module : g_insertedModules) {
        if (!module.root) {
            continue;
        }
        std::vector<wux::FrameworkElement> buttons;
        const auto visualRoot = FindTaskbarVisualRoot(
            module.root.as<wux::DependencyObject>());
        if (!visualRoot) {
            continue;
        }
        (void)CollectTaskbarButtonElements(visualRoot, buttons);
        for (const auto& button : buttons) {
            TryHideObservedTaskbarAppButton(button);
        }
    }
    ValidateTaskbarFolderLeasesFailOpen();
}

bool InvokeGroupedTaskbarApp(const std::wstring& appId) {
    const std::wstring normalized = NormalizedAppId(appId);
    for (auto& [key, hidden] : g_hiddenTaskbarAppButtons) {
        const size_t separator = key.find(L'|');
        if (separator == std::wstring::npos ||
            key.substr(separator + 1) != normalized) {
            continue;
        }
        auto element = hidden.element.get();
        if (!element) {
            continue;
        }
        try {
            auto peer = wuxap::FrameworkElementAutomationPeer::FromElement(element);
            if (!peer) {
                peer = wuxap::FrameworkElementAutomationPeer::CreatePeerForElement(
                    element);
            }
            if (!peer) {
                continue;
            }
            auto pattern = peer.GetPattern(wuxap::PatternInterface::Invoke);
            if (auto provider = pattern.try_as<wuxaprovider::IInvokeProvider>()) {
                provider.Invoke();
                return true;
            }
        } catch (const winrt::hresult_error& error) {
            Wh_Log(L"Grouped taskbar app invoke failed: 0x%08X %s",
                   static_cast<unsigned>(error.code().value),
                   error.message().c_str());
        } catch (...) {
        }
    }
    return false;
}

wuxm::ImageSource FindGroupedTaskbarIconSource(const std::wstring& appId) {
    const std::wstring normalized = NormalizedAppId(appId);
    for (const auto& [key, hidden] : g_hiddenTaskbarAppButtons) {
        const size_t separator = key.find(L'|');
        if (separator != std::wstring::npos &&
            key.substr(separator + 1) == normalized && hidden.iconSource) {
            return hidden.iconSource;
        }
    }
    return nullptr;
}

void AlignAppGroupRootToAnchor(wux::UIElement const& root,
                               HWND taskbar,
                               const std::wstring& anchorAppId) {
    if (!root || !taskbar || anchorAppId.empty()) {
        return;
    }
    const auto found = g_hiddenTaskbarAppButtons.find(
        HiddenTaskbarButtonKey(taskbar, anchorAppId));
    if (found == g_hiddenTaskbarAppButtons.end()) {
        return;
    }
    auto anchor = found->second.element.get();
    auto rootElement = root.try_as<wux::FrameworkElement>();
    auto host = rootElement
                    ? rootElement.Parent().try_as<wuxc::Canvas>()
                    : nullptr;
    auto taskbarWidgetsRoot = host
                                  ? host.Parent().try_as<wux::UIElement>()
                                  : nullptr;
    if (!anchor || !host || !taskbarWidgetsRoot) {
        return;
    }
    RECT taskbarRectangle{};
    RECT anchorRectangle{};
    if (!GetWindowRect(taskbar, &taskbarRectangle) ||
        !GetTaskbarElementScreenRectangle(
            anchor, taskbar, anchorRectangle)) {
        return;
    }
    try {
        const double scale =
            static_cast<double>(GetDpiForWindow(taskbar)) / 96.0;
        const auto rootPoint =
            taskbarWidgetsRoot.TransformToVisual(nullptr).TransformPoint({0, 0});
        const double rootScreenLeft =
            taskbarRectangle.left + rootPoint.X * scale;
        const double desiredLeft =
            (anchorRectangle.left - rootScreenLeft) / scale - 4.0;
        wuxc::Canvas::SetLeft(
            root,
            std::clamp(desiredLeft, 0.0,
                       std::max(0.0, host.ActualWidth() - 52.0)));
    } catch (...) {
    }
}

void ApplyGroupedTaskbarButtonVisibility(wux::UIElement const& root) {
    if (!root) {
        return;
    }
    HWND taskbar = FindCurrentProcessTaskbarWindow();
    if (!taskbar) {
        return;
    }

    const AppGroupSnapshot snapshot = ReadAppGroupSnapshot();
    std::unordered_set<std::wstring> groupedAppIds;
    std::wstring anchorAppId;
    for (const auto& item : snapshot.items) {
        if (!item.appId.empty()) {
            const auto normalized = NormalizedAppId(item.appId);
            if (anchorAppId.empty()) {
                anchorAppId = normalized;
            }
            groupedAppIds.insert(normalized);
        }
    }
    if (groupedAppIds.size() < 2) {
        groupedAppIds.clear();
    }

    const std::wstring keyPrefix =
        std::to_wstring(reinterpret_cast<uintptr_t>(taskbar)) + L"|";
    for (auto iterator = g_hiddenTaskbarAppButtons.begin();
         iterator != g_hiddenTaskbarAppButtons.end();) {
        if (iterator->first.rfind(keyPrefix, 0) != 0) {
            ++iterator;
            continue;
        }
        const std::wstring appId = iterator->first.substr(keyPrefix.size());
        auto element = iterator->second.element.get();
        bool stillAttached = false;
        if (element) {
            try {
                stillAttached =
                    wuxm::VisualTreeHelper::GetParent(element) != nullptr;
            } catch (...) {
            }
        }
        if (!groupedAppIds.contains(appId) || !stillAttached) {
            if (!groupedAppIds.contains(appId)) {
                RestoreHiddenTaskbarButton(iterator->second);
            }
            iterator = g_hiddenTaskbarAppButtons.erase(iterator);
        } else {
            try {
                if (appId == anchorAppId) {
                    element.Width(iterator->second.width);
                    element.MinWidth(iterator->second.minWidth);
                    element.MaxWidth(iterator->second.maxWidth);
                    element.Margin(iterator->second.margin);
                    element.Opacity(iterator->second.anchorPopup
                                        ? 0.001
                                        : iterator->second.opacity);
                    element.IsHitTestVisible(true);
                } else {
                    element.Width(0.01);
                    element.MinWidth(0);
                    element.MaxWidth(0.01);
                    element.Margin(wux::ThicknessHelper::FromUniformLength(0));
                    element.Opacity(0);
                    element.IsHitTestVisible(false);
                }
            } catch (...) {
            }
            ++iterator;
        }
    }
    if (groupedAppIds.empty()) {
        return;
    }

    UpdateTaskbarFolderAnchorOverlayPositions();

    AlignAppGroupRootToAnchor(root, taskbar, anchorAppId);

    const bool hasMissingElement = std::any_of(
        groupedAppIds.begin(), groupedAppIds.end(),
        [&](const std::wstring& appId) {
            return !g_hiddenTaskbarAppButtons.contains(keyPrefix + appId);
        });
    if (!hasMissingElement) {
        return;
    }

    std::vector<CachedTaskbarUiaButtons::AppButton> cachedApps;
    {
        std::lock_guard lock(g_taskbarUiaCacheMutex);
        auto found = g_taskbarUiaButtonCache.find(taskbar);
        if (found != g_taskbarUiaButtonCache.end()) {
            cachedApps = found->second.appButtons;
        }
    }

    std::vector<wux::FrameworkElement> candidates;
    auto visualRoot = FindTaskbarVisualRoot(root.as<wux::DependencyObject>());
    if (visualRoot) {
        (void)CollectTaskbarButtonElements(visualRoot, candidates);
    }
    std::erase_if(g_observedTaskbarAppButtons, [](const auto& observed) {
        return !observed.element.get();
    });
    for (const auto& observed : g_observedTaskbarAppButtons) {
        auto element = observed.element.get();
        if (!element) {
            continue;
        }
        const auto abi = winrt::get_abi(element);
        const bool alreadyPresent = std::any_of(
            candidates.begin(), candidates.end(),
            [abi](const auto& candidate) {
                return winrt::get_abi(candidate) == abi;
            });
        if (!alreadyPresent) {
            candidates.push_back(element);
        }
    }

    struct CandidateLocation {
        wux::FrameworkElement element{nullptr};
        RECT rectangle{};
    };
    std::vector<CandidateLocation> candidateLocations;
    for (const auto& candidate : candidates) {
        RECT rectangle{};
        if (GetTaskbarElementScreenRectangle(candidate, taskbar, rectangle)) {
            candidateLocations.push_back({candidate, rectangle});
        }
    }
    std::sort(candidateLocations.begin(), candidateLocations.end(),
              [](const auto& left, const auto& right) {
                  return left.rectangle.left < right.rectangle.left;
              });
    std::sort(cachedApps.begin(), cachedApps.end(),
              [](const auto& left, const auto& right) {
                  return left.rectangle.left < right.rectangle.left;
              });
    static thread_local std::unordered_set<std::wstring> loggedScans;
    std::wstring scanKey = keyPrefix;
    for (const auto& appId : groupedAppIds) {
        scanKey += appId + L";";
    }
    if (!cachedApps.empty() && !candidateLocations.empty() &&
        loggedScans.insert(scanKey).second) {
        Wh_Log(L"Taskbar group mapping scan: hwnd=%08X UIA apps=%zu XAML buttons=%zu",
               static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(taskbar)),
               cachedApps.size(), candidateLocations.size());
    }

    for (size_t appIndex = 0; appIndex < cachedApps.size(); ++appIndex) {
        const auto& app = cachedApps[appIndex];
        const std::wstring normalized = NormalizedAppId(app.appId);
        if (!groupedAppIds.contains(normalized)) {
            continue;
        }
        const std::wstring key = HiddenTaskbarButtonKey(taskbar, app.appId);
        if (g_hiddenTaskbarAppButtons.contains(key)) {
            continue;
        }

        wux::FrameworkElement match{nullptr};
        long bestDistance = 1000000;
        const long appCenterX = (app.rectangle.left + app.rectangle.right) / 2;
        const long appCenterY = (app.rectangle.top + app.rectangle.bottom) / 2;
        for (const auto& candidate : candidateLocations) {
            const auto& candidateRectangle = candidate.rectangle;
            const long candidateCenterX =
                (candidateRectangle.left + candidateRectangle.right) / 2;
            const long candidateCenterY =
                (candidateRectangle.top + candidateRectangle.bottom) / 2;
            const long distance = std::abs(candidateCenterX - appCenterX) +
                                  std::abs(candidateCenterY - appCenterY);
            if (distance < bestDistance && distance <= 24) {
                bestDistance = distance;
                match = candidate.element;
            }
        }
        if (!match && candidateLocations.size() == cachedApps.size() &&
            appIndex < candidateLocations.size()) {
            match = candidateLocations[appIndex].element;
        }
        if (!match) {
            Wh_Log(L"Taskbar group mapping missed %s (best distance %ld)",
                   app.appId.c_str(), bestDistance);
            continue;
        }

        HiddenTaskbarAppButton hidden{
            winrt::make_weak(match),
            FindTaskbarButtonIconSource(match),
            match.Width(), match.MinWidth(), match.MaxWidth(),
            match.Opacity(), match.Margin(), match.IsHitTestVisible()};
        auto [insertedLease, inserted] =
            g_hiddenTaskbarAppButtons.emplace(key, std::move(hidden));
        if (!inserted) {
            continue;
        }
        auto& lease = insertedLease->second;
        try {
            if (normalized == anchorAppId) {
                if (!InstallTaskbarFolderAnchorOverlay(lease, match, snapshot)) {
                    RestoreHiddenTaskbarButton(lease);
                    g_hiddenTaskbarAppButtons.erase(insertedLease);
                    continue;
                }
            } else {
                match.Width(0.01);
                match.MinWidth(0);
                match.MaxWidth(0.01);
                match.Margin(wux::ThicknessHelper::FromUniformLength(0));
                match.Opacity(0);
                match.IsHitTestVisible(false);
            }
        } catch (...) {
        }
        Wh_Log(L"Grouped taskbar button hidden: %s", app.appId.c_str());
    }
    AlignAppGroupRootToAnchor(root, taskbar, anchorAppId);
}

std::vector<HWND> EnumerateTaskbarWindowsForUia() {
    struct Context {
        DWORD processId;
        std::vector<HWND> windows;
    } context{GetCurrentProcessId(), {}};

    EnumWindows(
        [](HWND window, LPARAM parameter) -> BOOL {
            auto& context = *reinterpret_cast<Context*>(parameter);
            DWORD processId = 0;
            WCHAR className[64]{};
            if (GetWindowThreadProcessId(window, &processId) &&
                processId == context.processId &&
                GetClassName(window, className, ARRAYSIZE(className)) &&
                (_wcsicmp(className, L"Shell_TrayWnd") == 0 ||
                 _wcsicmp(className, L"Shell_SecondaryTrayWnd") == 0)) {
                context.windows.push_back(window);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&context));
    return context.windows;
}

bool ReadTaskbarUiaButtonRectangles(
    IUIAutomation* automation,
    HWND taskbar,
    bool includeFolderAppDetails,
    std::vector<RECT>& rectangles,
    std::vector<CachedTaskbarUiaButtons::AppButton>& appButtons,
    std::vector<RECT>& appGroupRectangles) {
    if (!automation || !taskbar || !IsWindow(taskbar)) {
        return false;
    }

    winrt::com_ptr<IUIAutomationElement> root;
    if (FAILED(automation->ElementFromHandle(taskbar, root.put())) || !root) {
        return false;
    }

    VARIANT value;
    VariantInit(&value);
    value.vt = VT_I4;
    value.lVal = UIA_ButtonControlTypeId;
    winrt::com_ptr<IUIAutomationCondition> condition;
    const HRESULT conditionResult = automation->CreatePropertyCondition(
        UIA_ControlTypePropertyId, value, condition.put());
    VariantClear(&value);
    if (FAILED(conditionResult) || !condition) {
        return false;
    }

    winrt::com_ptr<IUIAutomationElementArray> buttons;
    if (FAILED(root->FindAll(
            TreeScope_Descendants, condition.get(), buttons.put())) ||
        !buttons) {
        return false;
    }

    int length = 0;
    if (FAILED(buttons->get_Length(&length))) {
        return false;
    }

    RECT taskbarRect{};
    if (!GetWindowRect(taskbar, &taskbarRect) ||
        taskbarRect.right <= taskbarRect.left ||
        taskbarRect.bottom <= taskbarRect.top) {
        return false;
    }

    rectangles.clear();
    rectangles.reserve(static_cast<size_t>(std::max(0, length)));
    appButtons.clear();
    appButtons.reserve(static_cast<size_t>(std::max(0, length)));
    appGroupRectangles.clear();
    for (int index = 0; index < length; ++index) {
        winrt::com_ptr<IUIAutomationElement> button;
        if (FAILED(buttons->GetElement(index, button.put())) || !button) {
            continue;
        }

        std::wstring automationIdText;
        BSTR automationId = nullptr;
        if (SUCCEEDED(button->get_CurrentAutomationId(&automationId)) &&
            automationId) {
            automationIdText.assign(
                automationId, static_cast<size_t>(SysStringLen(automationId)));
            SysFreeString(automationId);
        }

        RECT rectangle{};
        if (FAILED(button->get_CurrentBoundingRectangle(&rectangle)) ||
            rectangle.right <= rectangle.left ||
            rectangle.bottom <= rectangle.top) {
            continue;
        }

        const LONG height = rectangle.bottom - rectangle.top;
        const LONG verticalOverlap =
            std::min(rectangle.bottom, taskbarRect.bottom) -
            std::max(rectangle.top, taskbarRect.top);
        if (verticalOverlap <= 0 || verticalOverlap * 2 < height) {
            continue;
        }

        if (automationIdText.rfind(L"TaskbarWidgets", 0) == 0) {
            if (_wcsicmp(automationIdText.c_str(),
                         L"TaskbarWidgetsAppGroupButton") == 0) {
                appGroupRectangles.push_back(rectangle);
            }
            continue;
        }

        rectangles.push_back(rectangle);

        if (!includeFolderAppDetails) {
            continue;
        }

        constexpr std::wstring_view appIdPrefix = L"Appid: ";
        if (automationIdText.size() <= appIdPrefix.size() ||
            _wcsnicmp(automationIdText.c_str(), appIdPrefix.data(),
                      appIdPrefix.size()) != 0) {
            continue;
        }

        std::wstring label;
        BSTR name = nullptr;
        if (SUCCEEDED(button->get_CurrentName(&name)) && name) {
            label.assign(name, static_cast<size_t>(SysStringLen(name)));
            SysFreeString(name);
        }
        label.erase(std::remove_if(label.begin(), label.end(), [](wchar_t value) {
                        return value < L' ';
                    }),
                    label.end());
        if (label.empty()) {
            label = automationIdText.substr(appIdPrefix.size());
        }
        if (label.size() > 80) {
            label.resize(80);
        }

        appButtons.push_back(CachedTaskbarUiaButtons::AppButton{
            rectangle,
            automationIdText.substr(appIdPrefix.size()),
            std::move(label)});
    }
    return true;
}

void RefreshTaskbarUiaButtonCache() {
    static thread_local winrt::com_ptr<IUIAutomation> automation;
    static thread_local std::unordered_map<HWND, size_t> loggedCounts;
    if (!automation) {
        if (FAILED(CoCreateInstance(
                CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(automation.put()))) ||
            !automation) {
            return;
        }
    }

    const auto now = std::chrono::steady_clock::now();
    for (HWND taskbar : EnumerateTaskbarWindowsForUia()) {
        std::vector<RECT> rectangles;
        std::vector<CachedTaskbarUiaButtons::AppButton> appButtons;
        std::vector<RECT> appGroupRectangles;
        if (!ReadTaskbarUiaButtonRectangles(
                automation.get(), taskbar,
                g_taskbarFoldersRuntimeEnabled,
                rectangles, appButtons,
                appGroupRectangles) ||
            rectangles.empty()) {
            continue;
        }
        const size_t count = rectangles.size();
        auto [logged, inserted] = loggedCounts.emplace(taskbar, count);
        if (inserted || logged->second != count) {
            logged->second = count;
            Wh_Log(L"UI Automation taskbar button scan: hwnd=%08X count=%zu",
                   static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(taskbar)),
                   count);
        }
        std::lock_guard lock(g_taskbarUiaCacheMutex);
        g_taskbarUiaButtonCache[taskbar] =
            CachedTaskbarUiaButtons{
                std::move(rectangles), std::move(appButtons),
                std::move(appGroupRectangles), now};
    }
}

struct TaskbarAppButtonHit {
    HWND taskbar{};
    CachedTaskbarUiaButtons::AppButton button;
};

bool PointInsideRectangle(const POINT& point, const RECT& rectangle) {
    return point.x >= rectangle.left && point.x < rectangle.right &&
           point.y >= rectangle.top && point.y < rectangle.bottom;
}

std::optional<TaskbarAppButtonHit> FindTaskbarAppButtonAtPoint(
    const POINT& point) {
    std::lock_guard lock(g_taskbarUiaCacheMutex);
    for (const auto& [taskbar, cached] : g_taskbarUiaButtonCache) {
        if (!IsWindow(taskbar) || !IsWindowVisible(taskbar)) {
            continue;
        }
        for (const auto& app : cached.appButtons) {
            if (PointInsideRectangle(point, app.rectangle)) {
                return TaskbarAppButtonHit{taskbar, app};
            }
        }
    }
    return std::nullopt;
}

std::optional<TaskbarAppButtonHit> FindTaskbarAppButtonById(
    HWND taskbar, const std::wstring& appId) {
    const auto normalized = NormalizedAppId(appId);
    std::lock_guard lock(g_taskbarUiaCacheMutex);
    const auto found = g_taskbarUiaButtonCache.find(taskbar);
    if (found == g_taskbarUiaButtonCache.end()) {
        return std::nullopt;
    }
    const auto button = std::find_if(
        found->second.appButtons.begin(), found->second.appButtons.end(),
        [&normalized](const auto& candidate) {
            return NormalizedAppId(candidate.appId) == normalized;
        });
    return button == found->second.appButtons.end()
               ? std::nullopt
               : std::optional<TaskbarAppButtonHit>{
                     TaskbarAppButtonHit{taskbar, *button}};
}

constexpr auto kTaskbarFolderGroupingDwell =
    std::chrono::milliseconds(550);

void CancelNativeTaskbarDrag(HWND taskbar, const POINT& point) {
    std::vector<HWND> windows;
    if (HWND pointWindow = WindowFromPoint(point)) {
        windows.push_back(pointWindow);
        if (HWND root = GetAncestor(pointWindow, GA_ROOT);
            root && root != pointWindow) {
            windows.push_back(root);
        }
    }
    if (taskbar &&
        std::find(windows.begin(), windows.end(), taskbar) == windows.end()) {
        windows.push_back(taskbar);
    }

    for (HWND window : windows) {
        DWORD_PTR ignored = 0;
        SendMessageTimeout(window, WM_CANCELMODE, 0, 0,
                           SMTO_ABORTIFHUNG | SMTO_NORMAL, 75, &ignored);
    }
}

bool ResumeNativeTaskbarDrag(
    const TaskbarAppButtonHit& source, const POINT& cursor) {
    const auto currentSource =
        FindTaskbarAppButtonById(source.taskbar, source.button.appId);
    if (!currentSource) {
        return false;
    }
    const RECT& rectangle = currentSource->button.rectangle;
    const POINT sourceCenter{
        (rectangle.left + rectangle.right) / 2,
        (rectangle.top + rectangle.bottom) / 2};
    INPUT release{};
    release.type = INPUT_MOUSE;
    release.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    release.mi.dwExtraInfo = 0x5457464452414752ULL;
    INPUT press{};
    press.type = INPUT_MOUSE;
    press.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    press.mi.dwExtraInfo = 0x5457464452414752ULL;

    // Restart the native drag from the original application's current slot,
    // then return the pointer to its physical position before the next frame.
    SetCursorPos(sourceCenter.x, sourceCenter.y);
    SendInput(1, &release, sizeof(INPUT));
    SendInput(1, &press, sizeof(INPUT));
    SetCursorPos(cursor.x, cursor.y);
    return true;
}

bool IsPointOverAppGroup(const POINT& point, HWND& taskbar) {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock(g_taskbarUiaCacheMutex);
    for (const auto& [candidate, cached] : g_taskbarUiaButtonCache) {
        if (now - cached.capturedAt > std::chrono::seconds(2)) {
            continue;
        }
        for (const RECT& rectangle : cached.appGroupRectangles) {
            if (PointInsideRectangle(point, rectangle)) {
                taskbar = candidate;
                return true;
            }
        }
    }
    return false;
}

void MoveAppGroupToTaskbarButton(const std::wstring& instanceId,
                                 HWND taskbar,
                                 const RECT& target) {
    RECT taskbarRectangle{};
    if (!taskbar || !GetWindowRect(taskbar, &taskbarRectangle)) {
        return;
    }
    const double taskbarWidth =
        static_cast<double>(taskbarRectangle.right - taskbarRectangle.left);
    if (taskbarWidth <= 52.0) {
        return;
    }
    const double scale = static_cast<double>(GetDpiForWindow(taskbar)) / 96.0;
    const double groupWidth = 52.0 * std::max(0.5, scale);
    const double usableWidth = std::max(
        groupWidth + 1.0,
        taskbarWidth - kTaskbarWidgetsOverlayMinRightReserve * scale);
    const double targetLeft =
        static_cast<double>(target.left - taskbarRectangle.left);
    const int anchorPercent = static_cast<int>(std::lround(std::clamp(
        targetLeft / std::max(1.0, usableWidth - groupWidth) * 100.0,
        0.0, 100.0)));
    WriteTaskbarWidgetsCommand(
        L"moveWidget", L"", instanceId, anchorPercent, 0);
}

void DispatchTaskbarFolderDropPreview(
    const TaskbarFolderDropPreviewRequest& request);
void DispatchRestoreTaskbarFolderAnchorOverlays();

HWND g_taskbarFolderDragPreviewWindow = nullptr;

void HideTaskbarFolderDragPreview() {
    DispatchTaskbarFolderDropPreview(TaskbarFolderDropPreviewRequest{});
    if (g_taskbarFolderDragPreviewWindow &&
        IsWindow(g_taskbarFolderDragPreviewWindow)) {
        ShowWindow(g_taskbarFolderDragPreviewWindow, SW_HIDE);
    }
}

void DestroyTaskbarFolderDragPreview() {
    HWND window = g_taskbarFolderDragPreviewWindow;
    g_taskbarFolderDragPreviewWindow = nullptr;
    if (window && IsWindow(window)) {
        PostMessage(window, WM_CLOSE, 0, 0);
    }
}

bool IsTaskbarFolderAnchorAppId(const std::wstring& appId) {
    const auto normalized = NormalizedAppId(appId);
    const auto folders = ReadTaskbarFoldersSnapshot();
    return std::any_of(
        folders.folders.begin(), folders.folders.end(),
        [&normalized](const auto& folder) {
            return folder.items.size() >= 2 &&
                   NormalizedAppId(folder.items.front().appId) == normalized;
        });
}

BYTE TaskbarFolderPreviewColorChannel(
    const std::wstring& appId, unsigned shift) {
    const size_t hash = std::hash<std::wstring>{}(NormalizedAppId(appId));
    return static_cast<BYTE>(90 + ((hash >> shift) & 0x7F));
}

void DrawTaskbarFolderDragPreview(
    const TaskbarAppButtonHit& source,
    const TaskbarAppButtonHit& target,
    double progress,
    bool ready) {
    constexpr int padding = 4;
    const int targetWidth = target.button.rectangle.right -
                            target.button.rectangle.left;
    const int targetHeight = target.button.rectangle.bottom -
                             target.button.rectangle.top;
    const int width = std::max(36, targetWidth + padding * 2);
    const int height = std::max(36, targetHeight + padding * 2);
    if (width <= 0 || height <= 0) {
        HideTaskbarFolderDragPreview();
        return;
    }

    if (!g_taskbarFolderDragPreviewWindow ||
        !IsWindow(g_taskbarFolderDragPreviewWindow)) {
        g_taskbarFolderDragPreviewWindow = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW |
                WS_EX_NOACTIVATE,
            L"STATIC", L"", WS_POPUP,
            target.button.rectangle.left - padding,
            target.button.rectangle.top - padding,
            width, height, nullptr, nullptr, GetModuleHandle(nullptr), nullptr);
        if (!g_taskbarFolderDragPreviewWindow) {
            return;
        }
    }

    std::vector<BYTE> pixels(
        static_cast<size_t>(width) * static_cast<size_t>(height) * 4, 0);
    gdi::Bitmap bitmap(width, height, width * 4,
                       PixelFormat32bppPARGB, pixels.data());
    gdi::Graphics graphics(&bitmap);
    graphics.SetSmoothingMode(gdi::SmoothingModeAntiAlias);
    graphics.Clear(gdi::Color(0, 0, 0, 0));

    progress = std::clamp(progress, 0.0, 1.0);
    const double eased = 1.0 - std::pow(1.0 - progress, 3.0);
    const float centerX = static_cast<float>(width) / 2.0f;
    const float centerY = static_cast<float>(height) / 2.0f;
    const float haloInset = 2.5f;

    gdi::SolidBrush halo(gdi::Color(
        ready ? 88 : static_cast<BYTE>(32 + progress * 38),
        ready ? 42 : 15, ready ? 185 : 92, ready ? 232 : 170));
    graphics.FillEllipse(
        &halo, haloInset, haloInset,
        static_cast<float>(width) - haloInset * 2.0f,
        static_cast<float>(height) - haloInset * 2.0f);

    gdi::Pen track(gdi::Color(105, 148, 163, 184), 2.0f);
    graphics.DrawEllipse(
        &track, haloInset, haloInset,
        static_cast<float>(width) - haloInset * 2.0f,
        static_cast<float>(height) - haloInset * 2.0f);
    gdi::Pen progressPen(
        gdi::Color(ready ? 255 : 225, 96, ready ? 235 : 190, 255),
        ready ? 3.0f : 2.5f);
    graphics.DrawArc(
        &progressPen, haloInset, haloInset,
        static_cast<float>(width) - haloInset * 2.0f,
        static_cast<float>(height) - haloInset * 2.0f,
        -90.0f, static_cast<float>(360.0 * progress));

    const float tileSize = ready ? 13.0f : 15.0f;
    const float separation = static_cast<float>(11.0 * (1.0 - eased) + 4.0);
    const float tileTop = centerY - tileSize / 2.0f;
    const auto sourceColor = gdi::Color(
        245,
        TaskbarFolderPreviewColorChannel(source.button.appId, 0),
        TaskbarFolderPreviewColorChannel(source.button.appId, 8),
        TaskbarFolderPreviewColorChannel(source.button.appId, 16));
    const auto targetColor = gdi::Color(
        245,
        TaskbarFolderPreviewColorChannel(target.button.appId, 0),
        TaskbarFolderPreviewColorChannel(target.button.appId, 8),
        TaskbarFolderPreviewColorChannel(target.button.appId, 16));
    gdi::SolidBrush sourceBrush(sourceColor);
    gdi::SolidBrush targetBrush(targetColor);
    graphics.FillRectangle(
        &sourceBrush, centerX - separation - tileSize / 2.0f,
        tileTop, tileSize, tileSize);
    graphics.FillRectangle(
        &targetBrush, centerX + separation - tileSize / 2.0f,
        tileTop, tileSize, tileSize);

    if (ready) {
        gdi::SolidBrush center(gdi::Color(245, 245, 250, 255));
        graphics.FillEllipse(&center, centerX - 2.0f, centerY - 2.0f,
                             4.0f, 4.0f);
    }

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* dibBits = nullptr;
    HDC screenDc = GetDC(nullptr);
    HDC memoryDc = CreateCompatibleDC(screenDc);
    HBITMAP dib = CreateDIBSection(
        screenDc, &info, DIB_RGB_COLORS, &dibBits, nullptr, 0);
    if (memoryDc && dib && dibBits) {
        std::memcpy(dibBits, pixels.data(), pixels.size());
        HGDIOBJ oldBitmap = SelectObject(memoryDc, dib);
        POINT destination{
            target.button.rectangle.left - padding,
            target.button.rectangle.top - padding};
        SIZE size{width, height};
        POINT sourcePoint{};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        UpdateLayeredWindow(
            g_taskbarFolderDragPreviewWindow, screenDc, &destination,
            &size, memoryDc, &sourcePoint, 0, &blend, ULW_ALPHA);
        SelectObject(memoryDc, oldBitmap);
        SetWindowPos(g_taskbarFolderDragPreviewWindow, HWND_TOPMOST,
                     destination.x, destination.y, width, height,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    if (dib) {
        DeleteObject(dib);
    }
    if (memoryDc) {
        DeleteDC(memoryDc);
    }
    if (screenDc) {
        ReleaseDC(nullptr, screenDc);
    }
}

struct TaskbarFolderMouseGestureState {
    bool leftDown{};
    bool dragging{};
    bool targetReady{};
    bool nativeDragSuspended{};
    bool previewShown{};
    bool sourceIsFolderAnchor{};
    bool nativeCancelConfirmed{};
    POINT startPoint{};
    POINT cursor{};
    std::optional<TaskbarAppButtonHit> source;
    std::optional<TaskbarAppButtonHit> target;
    std::chrono::steady_clock::time_point targetEnteredAt{};
    std::chrono::steady_clock::time_point nextGeometryRefresh{};
    UINT_PTR dwellTimer{};
};

TaskbarFolderMouseGestureState g_taskbarFolderMouseGesture;
bool g_taskbarFolderHideVisualRequested = false;
bool g_taskbarFolderRestoreAnchorRequested = false;
struct TaskbarFolderPendingCommit {
    TaskbarAppButtonHit source;
    TaskbarAppButtonHit target;
};
std::optional<TaskbarFolderPendingCommit> g_taskbarFolderPendingCommit;
constexpr ULONG_PTR kTaskbarFolderNativeDragRecoveryExtraInfo =
    0x5457464452414752ULL;

VOID CALLBACK TaskbarFolderDwellTimerProc(
    HWND, UINT, UINT_PTR, DWORD) {
    PollTaskbarAppGroupingGesture();
}

void ResetTaskbarFolderMouseGesture(bool restoreFolderAnchor) {
    if (g_taskbarFolderMouseGesture.previewShown) {
        g_taskbarFolderHideVisualRequested = true;
    }
    const bool sourceWasFolderAnchor =
        g_taskbarFolderMouseGesture.sourceIsFolderAnchor;
    const UINT_PTR dwellTimer = g_taskbarFolderMouseGesture.dwellTimer;
    g_taskbarFolderMouseGesture = {};
    if (dwellTimer) {
        KillTimer(nullptr, dwellTimer);
    }
    if (restoreFolderAnchor && sourceWasFolderAnchor) {
        g_taskbarFolderRestoreAnchorRequested = true;
    }
}

void ResetTaskbarFolderRuntimeStateOnCurrentThread() {
    ResetTaskbarFolderMouseGesture(false);
    g_taskbarFolderPendingCommit.reset();
    g_taskbarFolderHideVisualRequested = false;
    g_taskbarFolderRestoreAnchorRequested = false;
    HideTaskbarFolderDragPreview();
    DestroyTaskbarFolderDragPreview();
}

LRESULT CALLBACK TaskbarFolderMouseHookProc(
    int code, WPARAM message, LPARAM parameter) {
    if (code < 0 || !parameter || g_uninitializing ||
        !g_taskbarFoldersRuntimeEnabled) {
        return CallNextHookEx(nullptr, code, message, parameter);
    }

    const auto* mouse = reinterpret_cast<const MOUSEHOOKSTRUCT*>(parameter);
    if (mouse->dwExtraInfo == kTaskbarFolderNativeDragRecoveryExtraInfo) {
        return CallNextHookEx(nullptr, code, message, parameter);
    }

    auto& state = g_taskbarFolderMouseGesture;
    const POINT cursor = mouse->pt;
    if (message == WM_LBUTTONDOWN) {
        ResetTaskbarFolderMouseGesture();
        state.leftDown = true;
        state.startPoint = cursor;
        state.source = FindTaskbarAppButtonAtPoint(cursor);
        if (state.source && !ReadAppGroupSnapshot().loaded) {
            state.source.reset();
        }
        state.sourceIsFolderAnchor =
            state.source && IsTaskbarFolderAnchorAppId(
                                state.source->button.appId);
        state.nextGeometryRefresh =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
        state.cursor = cursor;
        g_taskbarUiaRefreshRequested = true;
        return CallNextHookEx(nullptr, code, message, parameter);
    }

    if (message == WM_MOUSEMOVE && state.leftDown && state.source) {
        const long long deltaX =
            static_cast<long long>(cursor.x) - state.startPoint.x;
        const long long deltaY =
            static_cast<long long>(cursor.y) - state.startPoint.y;
        if (deltaX * deltaX + deltaY * deltaY >= 100) {
            state.dragging = true;
        }
        if (!state.dragging || state.sourceIsFolderAnchor) {
            return CallNextHookEx(nullptr, code, message, parameter);
        }

        if (state.target) {
            if (PointInsideRectangle(cursor, state.target->button.rectangle)) {
                state.cursor = cursor;
                // The taskbar-thread hook suppresses only Explorer's native
                // reorder input; the system cursor remains untouched.
                return 1;
            }

            const bool resumeNativeDrag = state.nativeDragSuspended;
            if (state.previewShown) g_taskbarFolderHideVisualRequested = true;
            state.previewShown = false;
            state.targetReady = false;
            state.nativeDragSuspended = false;
            state.target.reset();
            if (resumeNativeDrag) {
                ResumeNativeTaskbarDrag(*state.source, cursor);
                Wh_Log(L"Taskbar folder preview cancelled; native drag resumed");
            }
            g_taskbarUiaRefreshRequested = true;
            return CallNextHookEx(nullptr, code, message, parameter);
        }

        const auto now = std::chrono::steady_clock::now();
        if (now >= state.nextGeometryRefresh) {
            g_taskbarUiaRefreshRequested = true;
            state.nextGeometryRefresh = now + std::chrono::milliseconds(150);
        }
        const auto target = FindTaskbarAppButtonAtPoint(cursor);
        if (target &&
            _wcsicmp(target->button.appId.c_str(),
                     state.source->button.appId.c_str()) != 0) {
            state.target = target;
            state.targetEnteredAt = now;
            state.cursor = cursor;
            state.targetReady = false;
            state.previewShown = false;
            state.nativeDragSuspended = true;
            if (!state.dwellTimer) {
                state.dwellTimer = SetTimer(
                    nullptr, 0, 50, TaskbarFolderDwellTimerProc);
            }
            if (HWND pointWindow = WindowFromPoint(cursor)) {
                PostMessage(pointWindow, WM_CANCELMODE, 0, 0);
                if (HWND root = GetAncestor(pointWindow, GA_ROOT);
                    root && root != pointWindow) {
                    PostMessage(root, WM_CANCELMODE, 0, 0);
                }
            }
            if (state.source->taskbar) {
                PostMessage(state.source->taskbar, WM_CANCELMODE, 0, 0);
            }
            return 1;
        }
        return CallNextHookEx(nullptr, code, message, parameter);
    }

    if (message == WM_LBUTTONUP && state.leftDown) {
        const auto source = state.source;
        const auto target = state.target;
        const bool commit = state.dragging && source && target &&
            state.targetReady && state.nativeDragSuspended &&
            PointInsideRectangle(cursor, target->button.rectangle) &&
            _wcsicmp(source->button.appId.c_str(),
                     target->button.appId.c_str()) != 0;
        if (state.previewShown) g_taskbarFolderHideVisualRequested = true;
        if (commit) {
            g_taskbarFolderPendingCommit =
                TaskbarFolderPendingCommit{*source, *target};
        }
        ResetTaskbarFolderMouseGesture();
        PollTaskbarAppGroupingGesture();
        return CallNextHookEx(nullptr, code, message, parameter);
    }

    return CallNextHookEx(nullptr, code, message, parameter);
}

void PollTaskbarAppGroupingGesture() {
    if (g_taskbarFolderHideVisualRequested) {
        g_taskbarFolderHideVisualRequested = false;
        HideTaskbarFolderDragPreview();
    }
    if (g_taskbarFolderRestoreAnchorRequested) {
        g_taskbarFolderRestoreAnchorRequested = false;
        DispatchRestoreTaskbarFolderAnchorOverlays();
    }
    if (g_taskbarFolderPendingCommit) {
        const auto commit = std::move(*g_taskbarFolderPendingCommit);
        g_taskbarFolderPendingCommit.reset();
        WriteTaskbarFolderGroupCommand(
            commit.source.button.appId, commit.source.button.label,
            commit.target.button.appId, commit.target.button.label);
        Wh_Log(L"Taskbar folder physical drop: %s -> %s",
               commit.source.button.appId.c_str(),
               commit.target.button.appId.c_str());
    }

    auto& state = g_taskbarFolderMouseGesture;
    if (!g_taskbarFoldersRuntimeEnabled) {
        ResetTaskbarFolderMouseGesture();
        return;
    }
    if (!state.leftDown ||
        !state.dragging || !state.source || !state.target ||
        state.sourceIsFolderAnchor) {
        return;
    }
    if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0) {
        ResetTaskbarFolderMouseGesture();
        return;
    }
    if (!state.nativeCancelConfirmed) {
        CancelNativeTaskbarDrag(state.source->taskbar, state.cursor);
        state.nativeCancelConfirmed = true;
        Wh_Log(L"Taskbar folder dwell started: %s -> %s",
               state.source->button.appId.c_str(),
               state.target->button.appId.c_str());
    }
    if (!state.targetReady &&
        std::chrono::steady_clock::now() - state.targetEnteredAt >=
            kTaskbarFolderGroupingDwell) {
        state.targetReady = true;
        Wh_Log(L"Taskbar folder dwell ready: %s -> %s",
               state.source->button.appId.c_str(),
               state.target->button.appId.c_str());
    }
    DispatchTaskbarFolderDropPreview(
        TaskbarFolderDropPreviewRequest{
            true,
            state.source->button.appId,
            state.source->button.label,
            state.target->button.appId,
            state.target->button.label,
            state.target->taskbar,
            state.target->button.rectangle,
            state.cursor,
            state.targetReady});
    state.previewShown = true;
}

std::vector<taskbar_widgets::HorizontalSpan> GetTaskbarButtonObstacles(
    wux::UIElement const& taskbarWidgetsRoot,
    double canvasWidth,
    bool refresh) {
    if (!taskbarWidgetsRoot) {
        return {};
    }

    const auto now = std::chrono::steady_clock::now();
    if (HWND taskbar = FindCurrentProcessTaskbarWindow()) {
        std::vector<RECT> rectangles;
        std::vector<CachedTaskbarUiaButtons::AppButton> appButtons;
        {
            std::lock_guard lock(g_taskbarUiaCacheMutex);
            auto found = g_taskbarUiaButtonCache.find(taskbar);
            if (found != g_taskbarUiaButtonCache.end() &&
                now - found->second.capturedAt < std::chrono::seconds(30)) {
                rectangles = found->second.rectangles;
                appButtons = found->second.appButtons;
            }
        }

        if (!rectangles.empty()) {
            try {
                RECT taskbarRect{};
                if (GetWindowRect(taskbar, &taskbarRect)) {
                    const double scale =
                        static_cast<double>(GetDpiForWindow(taskbar)) / 96.0;
                    auto rootPoint = taskbarWidgetsRoot.TransformToVisual(nullptr)
                                         .TransformPoint({0, 0});
                    const double rootScreenLeft =
                        static_cast<double>(taskbarRect.left) +
                        static_cast<double>(rootPoint.X) * scale;
                    const taskbar_widgets::ScreenRectangle band{
                        static_cast<double>(taskbarRect.left),
                        static_cast<double>(taskbarRect.top),
                        static_cast<double>(taskbarRect.right),
                        static_cast<double>(taskbarRect.bottom)};
                    std::vector<taskbar_widgets::HorizontalSpan> projected;
                    projected.reserve(rectangles.size());
                    std::unordered_set<std::wstring> groupedAppIds;
                    const auto group = ReadAppGroupSnapshot();
                    for (const auto& item : group.items) {
                        if (!item.appId.empty()) {
                            groupedAppIds.insert(NormalizedAppId(item.appId));
                        }
                    }
                    if (groupedAppIds.size() < 2) {
                        groupedAppIds.clear();
                    }
                    for (const RECT& rectangle : rectangles) {
                        const bool grouped = std::any_of(
                            appButtons.begin(), appButtons.end(),
                            [&](const auto& app) {
                                return EqualRect(&rectangle, &app.rectangle) &&
                                       groupedAppIds.contains(
                                           NormalizedAppId(app.appId));
                            });
                        if (grouped) {
                            continue;
                        }
                        auto span =
                            taskbar_widgets::ProjectScreenObstacleToCanvas(
                                taskbar_widgets::ScreenRectangle{
                                    static_cast<double>(rectangle.left),
                                    static_cast<double>(rectangle.top),
                                    static_cast<double>(rectangle.right),
                                    static_cast<double>(rectangle.bottom)},
                                band, rootScreenLeft, scale, canvasWidth, 4.0);
                        if (span) {
                            projected.push_back(*span);
                        }
                    }
                    if (!projected.empty()) {
                        return projected;
                    }
                }
            } catch (...) {
                // Fall through to the in-process XAML scan until the next UIA
                // cache refresh. Never perform UIA work on the pointer thread.
            }
        }
    }

    auto& cached =
        g_taskbarObstacleCache[WidgetElementKey(taskbarWidgetsRoot)];
    if (refresh) {
        auto rootElement =
            taskbarWidgetsRoot.try_as<wux::DependencyObject>();
        auto visualRoot = FindTaskbarVisualRoot(rootElement);
        std::vector<taskbar_widgets::HorizontalSpan> scanned;
        const bool scanComplete = visualRoot &&
            CollectTaskbarButtonObstacles(
                visualRoot, taskbarWidgetsRoot, canvasWidth, scanned);
        if (scanComplete && !scanned.empty()) {
            cached = CachedTaskbarObstacles{std::move(scanned), now};
        }
    }

    if (!cached.spans.empty() &&
        now - cached.capturedAt < std::chrono::seconds(30)) {
        return cached.spans;
    }
    return {};
}

void RefreshTaskbarObstacleCacheForDrag(
    wux::UIElement const& draggedWidget,
    wuxc::Canvas const& host) {
    (void)draggedWidget;
    auto taskbarWidgetsRoot = host.Parent().try_as<wux::UIElement>();
    if (!taskbarWidgetsRoot) {
        return;
    }
    (void)GetTaskbarButtonObstacles(
        taskbarWidgetsRoot, host.ActualWidth(), true);
}

std::vector<taskbar_widgets::HorizontalSpan> BuildLiveDragObstacles(
    wux::UIElement const& draggedWidget,
    wuxc::Canvas const& host) {
    auto taskbarWidgetsRoot = host.Parent().try_as<wux::UIElement>();
    auto obstacles = GetTaskbarButtonObstacles(
        taskbarWidgetsRoot, host.ActualWidth(), false);

    constexpr double widgetClearance = 4.0;
    const auto draggedKey = WidgetElementKey(draggedWidget);
    for (auto const& child : host.Children()) {
        if (WidgetElementKey(child) == draggedKey ||
            child.Visibility() != wux::Visibility::Visible) {
            continue;
        }
        auto element = child.try_as<wux::FrameworkElement>();
        if (!element) {
            continue;
        }
        const double left = wuxc::Canvas::GetLeft(child);
        const double width = element.ActualWidth() > 0.0
                                 ? element.ActualWidth()
                                 : element.Width();
        if (!std::isfinite(left) || !std::isfinite(width) || width <= 0.0) {
            continue;
        }
        obstacles.push_back({
            left - widgetClearance,
            left + width + widgetClearance});
    }
    return obstacles;
}

void ApplyWidgetCanvasLayout(wux::UIElement const& root,
                             const std::vector<WidgetInstanceRuntime>& widgets) {
    auto rootElement = root.try_as<wux::FrameworkElement>();
    auto hostElement = FindNamedFrameworkElement(root, L"TaskbarWidgetsWidgetHost");
    auto host = hostElement.try_as<wuxc::Canvas>();
    if (!rootElement || !host) {
        return;
    }

    WidgetLayoutBounds bounds = ComputeWidgetLayoutBounds(widgets);
    double canvasWidth = rootElement.ActualWidth();
    if (canvasWidth < 10.0 && rootElement.Width() > 10.0) {
        canvasWidth = rootElement.Width();
    }
    if (canvasWidth < 10.0) {
        canvasWidth = bounds.width;
        rootElement.Width(canvasWidth);
    }
    rootElement.Height(48);
    host.Width(canvasWidth);
    host.Height(48);

    // Match TaskbarQuota's last-known-good strategy: a transient XAML tree
    // mutation must not make widgets jump on top of app icons.
    std::vector<taskbar_widgets::HorizontalSpan> obstacles =
        GetTaskbarButtonObstacles(root, canvasWidth, true);

    uint32_t childIndex = 0;
    for (const auto& widget : widgets) {
        if (!widget.enabled) {
            continue;
        }
        if (childIndex >= host.Children().Size()) {
            break;
        }

        auto child = host.Children().GetAt(childIndex);
        double width = WidgetDesignWidth(widget.designId);
        double height = WidgetDesignHeight(widget.designId);
        double left = 0;
        if (widget.positionPct >= 0) {
            left = taskbar_widgets::IndependentLeftForWidget(
                taskbar_widgets::PositionedWidget{
                    width, static_cast<int>(widget.positionPct),
                    static_cast<int>(widget.moveX)},
                canvasWidth);
        } else {
            left = canvasWidth + static_cast<double>(widget.moveX) - width;
        }
        auto overrideIt = g_widgetDragOverrides.find(WidgetElementKey(child));
        if (overrideIt != g_widgetDragOverrides.end()) {
            auto& dragOverride = overrideIt->second;
            const bool configurationApplied =
                dragOverride.awaitingConfig &&
                widget.positionPct == dragOverride.anchorPercent &&
                widget.moveX == dragOverride.offsetPx;
            const bool expired = dragOverride.awaitingConfig &&
                std::chrono::steady_clock::now() >= dragOverride.expiresAt;
            if (configurationApplied || expired) {
                g_widgetDragOverrides.erase(overrideIt);
            } else {
                left = dragOverride.left;
            }
        }
        left = std::clamp(left, 0.0, std::max(0.0, canvasWidth - width));
        constexpr double widgetClearance = 4.0;
        const auto placed = taskbar_widgets::PlaceAndReserve(
            left, 0.0, canvasWidth, width, obstacles, widgetClearance);
        if (!placed.has_value()) {
            child.Visibility(wux::Visibility::Collapsed);
            ++childIndex;
            continue;
        }

        left = *placed;
        child.Visibility(wux::Visibility::Visible);
        double top = std::max(0.0, (48.0 - height) / 2.0);
        wuxc::Canvas::SetLeft(child, left);
        wuxc::Canvas::SetTop(child, top);
        ++childIndex;
    }
    PublishWebWidgetLayout(root, host, widgets);
}

void UpdateTaskbarWidgetsRoot(wux::UIElement const& root) {
    std::vector<WidgetInstanceRuntime> widgets = ReadWidgetInstances();
    bool hasEnabledWidget = std::any_of(
        widgets.begin(), widgets.end(),
        [](const WidgetInstanceRuntime& widget) { return widget.enabled; });
    if (!hasEnabledWidget) {
        if (auto rootElement = root.try_as<wux::FrameworkElement>()) {
            rootElement.Tag(nullptr);
            rootElement.Width(1);
        }
        if (auto hostElement = FindNamedFrameworkElement(root, L"TaskbarWidgetsWidgetHost")) {
            if (auto host = hostElement.try_as<wuxc::Canvas>()) {
                ClearPanelChildren(host);
                host.Width(1);
            }
        }
        root.Visibility(wux::Visibility::Collapsed);
        return;
    }

    root.Visibility(wux::Visibility::Visible);
    RebuildWidgetHostIfNeeded(root, widgets);
    ApplyWidgetCanvasLayout(root, widgets);

    auto hostElement = FindNamedFrameworkElement(root, L"TaskbarWidgetsWidgetHost");
    auto host = hostElement.try_as<wuxc::Canvas>();
    if (!host) {
        return;
    }

    uint32_t childIndex = 0;
    for (const auto& widget : widgets) {
        if (!widget.enabled) {
            continue;
        }
        if (childIndex >= host.Children().Size()) {
            break;
        }
        UpdateTaskbarWidgetsWidgetRoot(host.Children().GetAt(childIndex), widget);
        ++childIndex;
    }
}

void RefreshInsertedTaskbarWidgetsRoots() {
    for (auto const& module : g_insertedModules) {
        if (module.root) {
            auto rootElement = module.root.try_as<wux::FrameworkElement>();
            if (rootElement && module.parent && module.trayElement) {
                ApplyTaskbarWidgetsAnchorMargin(rootElement, module.parent,
                                              module.trayElement);
            }
            UpdateTaskbarWidgetsRoot(module.root);
        }
    }
}

void RefreshInsertedWidgetState(const std::wstring& instanceId) {
    const auto widgets = ReadWidgetInstances();
    for (auto const& module : g_insertedModules) {
        if (!module.root) continue;
        auto hostElement =
            FindNamedFrameworkElement(module.root, L"TaskbarWidgetsWidgetHost");
        auto host = hostElement.try_as<wuxc::Canvas>();
        if (!host) continue;

        uint32_t childIndex = 0;
        for (const auto& widget : widgets) {
            if (!widget.enabled) continue;
            if (childIndex >= host.Children().Size()) break;
            auto child = host.Children().GetAt(childIndex++);
            if (_wcsicmp(widget.instanceId.c_str(), instanceId.c_str()) == 0) {
                const auto* definition = FindDynamicWidget(widget.designId);
                if (definition &&
                    _wcsicmp(definition->renderer.c_str(), L"web") == 0) {
                    break;
                }
                UpdateTaskbarWidgetsWidgetRoot(child, widget);
                break;
            }
        }
    }
}

wux::DispatcherTimer StartTaskbarWidgetsTimer(wux::UIElement const& root,
                                            wuxc::Grid const& parent,
                                            wux::FrameworkElement const& trayElement) {
    wux::DispatcherTimer timer;
    timer.Interval(std::chrono::milliseconds(33));
    auto weakLayoutRoot = winrt::make_weak(root);
    timer.Tick([weakLayoutRoot,
                nextCollisionPass = std::chrono::steady_clock::time_point{}]
               (auto const&, auto const&) mutable {
        try {
            AnimateTaskbarWidgetMarquees();
            if (auto currentRoot = weakLayoutRoot.get()) {
                AnimateMediaWave(currentRoot);
            }
            const auto now = std::chrono::steady_clock::now();
            if (now >= nextCollisionPass) {
                nextCollisionPass = now + std::chrono::milliseconds(100);
                if (auto currentRoot = weakLayoutRoot.get()) {
                    ApplyWidgetCanvasLayout(currentRoot, ReadWidgetInstances());
                }
            }
        } catch (winrt::hresult_error const& ex) {
            Wh_Log(L"TaskbarWidgets animation failed: 0x%08X %s", ex.code(),
                   ex.message().c_str());
        } catch (...) {
            Wh_Log(L"TaskbarWidgets animation failed with unknown exception");
        }
    });
    auto rootElement = root.try_as<wux::FrameworkElement>();
    if (rootElement && parent && trayElement) {
        ApplyTaskbarWidgetsAnchorMargin(rootElement, parent, trayElement);
    }
    UpdateTaskbarWidgetsRoot(root);
    if (rootElement && parent && trayElement) {
        auto weakRoot = winrt::make_weak(rootElement);
        auto weakParent = winrt::make_weak(parent);
        auto weakTray = winrt::make_weak(trayElement);
        trayElement.SizeChanged(
            [weakRoot, weakParent, weakTray](auto const&, auto const&) {
                try {
                    auto currentRoot = weakRoot.get();
                    auto currentParent = weakParent.get();
                    auto currentTray = weakTray.get();
                    if (!currentRoot || !currentParent || !currentTray) return;
                    ApplyTaskbarWidgetsAnchorMargin(
                        currentRoot, currentParent, currentTray);
                    UpdateTaskbarWidgetsRoot(currentRoot);
                } catch (...) {
                }
            });
    }
    timer.Start();
    return timer;
}

bool FindTaskbarWidgetsChild(wuxc::Grid const& parent,
                           wux::UIElement& root,
                           uint32_t& childIndex) {
    childIndex = 0;
    for (auto const& child : parent.Children()) {
        auto element = child.try_as<wux::FrameworkElement>();
        if (element && element.Name() == L"TaskbarWidgetsRoot") {
            root = child;
            return true;
        }

        ++childIndex;
    }

    return false;
}

bool HasCurrentTaskbarWidgetsChild(wux::UIElement const& root) {
    return FindNamedFrameworkElement(root, kTaskbarWidgetsLayoutMarkerName) != nullptr;
}

bool HasTaskbarWidgetsChild(wuxc::Grid const& parent) {
    wux::UIElement root{nullptr};
    uint32_t childIndex = 0;
    return FindTaskbarWidgetsChild(parent, root, childIndex);
}

void RemoveInsertedModule(InsertedModule& module) {
    try {
        if (module.timer) {
            module.timer.Stop();
            module.timer = nullptr;
        }

        if (module.parent && module.root) {
            auto children = module.parent.Children();
            uint32_t childIndex = 0;
            if (children.IndexOf(module.root, childIndex)) {
                children.RemoveAt(childIndex);
            }
        }

        if (module.parent && module.insertedGridColumn) {
            auto children = module.parent.Children();
            for (auto const& child : children) {
                auto frameworkElement = child.try_as<wux::FrameworkElement>();
                if (!frameworkElement) {
                    continue;
                }

                int column = wuxc::Grid::GetColumn(frameworkElement);
                if (column > static_cast<int>(module.insertedColumn)) {
                    wuxc::Grid::SetColumn(frameworkElement, column - 1);
                }
            }

            auto columns = module.parent.ColumnDefinitions();
            if (module.insertedColumn < columns.Size()) {
                columns.RemoveAt(module.insertedColumn);
            }
        }
    } catch (winrt::hresult_error const& ex) {
        Wh_Log(L"TaskbarWidgets cleanup failed: 0x%08X %s", ex.code(),
               ex.message().c_str());
    }
}

void CleanupAllInsertedModules() {
    HideAppGroupFlyout();
    HideAppGroupHoverStrip();
    HideDynamicWidgetPopup();
    RestoreAllGroupedTaskbarButtons();
    for (auto& observed : g_observedTaskbarAppButtons) {
        DetachObservedTaskbarAppButton(observed);
    }
    g_observedTaskbarAppButtons.clear();
    for (auto& module : g_insertedModules) {
        RemoveInsertedModule(module);
    }

    g_insertedModules.clear();
}

void CleanupInsertedModuleForAnchor(InstanceHandle handle) {
    auto it = std::remove_if(
        g_insertedModules.begin(), g_insertedModules.end(),
        [handle](InsertedModule& module) {
            if (module.anchorHandle != handle) {
                return false;
            }

            RemoveInsertedModule(module);
            return true;
        });

    g_insertedModules.erase(it, g_insertedModules.end());
}

double GetOverlayRightReserve(wuxc::Grid const& parent,
                              wux::FrameworkElement const& trayElement) {
    double trayWidth = trayElement.ActualWidth();
    if (trayWidth < 120.0) {
        trayWidth = 190.0;
    }

    double rightReserve =
        std::max(kTaskbarWidgetsOverlayMinRightReserve,
                 trayWidth + kTaskbarWidgetsOverlayTrayGap);

    double parentWidth = parent.ActualWidth();
    if (parentWidth > 320.0) {
        double maxReserve = parentWidth - kTaskbarWidgetsMaxWidgetWidth - 20.0;
        if (maxReserve > 24.0) {
            rightReserve = std::min(rightReserve, maxReserve);
        }
    }

    return rightReserve;
}

void ApplyTaskbarWidgetsAnchorMargin(wux::FrameworkElement const& root,
                                   wuxc::Grid const& parent,
                                   wux::FrameworkElement const& trayElement) {
    if (parent.ColumnDefinitions().Size() == 0) {
        double rightReserve = GetOverlayRightReserve(parent, trayElement);
        double parentWidth = parent.ActualWidth();
        double availableWidth = parentWidth > rightReserve + 32.0
                                    ? parentWidth - rightReserve - 8.0
                                    : 1.0;
        availableWidth = std::max(1.0, availableWidth);
        if (std::fabs(root.Width() - availableWidth) > 0.5) {
            root.Width(availableWidth);
            root.Height(48);
        }
        auto current = root.Margin();
        if (std::fabs(current.Left) > 0.5 ||
            std::fabs(current.Top) > 0.5 ||
            std::fabs(current.Right - rightReserve) > 0.5 ||
            std::fabs(current.Bottom) > 0.5) {
            root.Margin(
                wux::ThicknessHelper::FromLengths(0, 0, rightReserve, 0));
            Wh_Log(L"Right-aligning TaskbarWidgetsRoot with reserved tray area %.1f",
                   rightReserve);
        }
        return;
    }

    auto current = root.Margin();
    if (std::fabs(current.Left - 6.0) > 0.5 ||
        std::fabs(current.Top) > 0.5 ||
        std::fabs(current.Right - kTaskbarWidgetsExplicitColumnRightGap) > 0.5 ||
        std::fabs(current.Bottom) > 0.5) {
        root.Margin(wux::ThicknessHelper::FromLengths(
            6, 0, kTaskbarWidgetsExplicitColumnRightGap, 0));
    }
}

bool TryInsertNextToSystemTray(InstanceHandle handle,
                               wux::FrameworkElement const& element,
                               PCWSTR typeName) {
    if (!typeName || wcscmp(typeName, L"SystemTray.SystemTrayFrame") != 0) {
        return false;
    }

    auto parent = element.Parent().try_as<wuxc::Grid>();
    if (!parent) {
        Wh_Log(L"SystemTray.SystemTrayFrame parent is not a Grid");
        return false;
    }

    wux::UIElement existingRoot{nullptr};
    uint32_t existingRootIndex = 0;
    if (FindTaskbarWidgetsChild(parent, existingRoot, existingRootIndex)) {
        if (HasCurrentTaskbarWidgetsChild(existingRoot)) {
            Wh_Log(L"TaskbarWidgetsRoot already exists for this taskbar parent");
            return true;
        }

        auto existingElement = existingRoot.try_as<wux::FrameworkElement>();
        auto replacementRoot = MakeTaskbarWidgetsRoot();
        if (existingElement) {
            wuxc::Grid::SetColumn(replacementRoot,
                                  wuxc::Grid::GetColumn(existingElement));
            wuxc::Grid::SetRow(replacementRoot,
                               wuxc::Grid::GetRow(existingElement));
        }
        ApplyTaskbarWidgetsAnchorMargin(replacementRoot, parent, element);

        wuxc::Canvas::SetZIndex(replacementRoot, 10000);

        auto children = parent.Children();
        children.RemoveAt(existingRootIndex);
        children.InsertAt(existingRootIndex, replacementRoot.as<wux::UIElement>());
        auto timer = StartTaskbarWidgetsTimer(
            replacementRoot.as<wux::UIElement>(), parent, element);

        g_insertedModules.push_back(InsertedModule{
            .anchorHandle = handle,
            .parent = parent,
            .trayElement = element,
            .root = replacementRoot.as<wux::UIElement>(),
            .timer = timer,
            .insertedColumn = existingElement
                                  ? static_cast<uint32_t>(std::max(
                                        0, wuxc::Grid::GetColumn(existingElement)))
                                  : 0,
            .insertedGridColumn = false,
        });

        Wh_Log(L"Replaced stale TaskbarWidgetsRoot with current layout");
        return true;
    }

    auto trayElement = element.as<wux::UIElement>();
    auto children = parent.Children();
    uint32_t trayChildIndex = 0;
    if (!children.IndexOf(trayElement, trayChildIndex)) {
        Wh_Log(L"SystemTray.SystemTrayFrame was not found in parent children");
        return false;
    }

    int trayColumn = wuxc::Grid::GetColumn(element);
    if (trayColumn < 0) {
        trayColumn = 0;
    }

    auto columns = parent.ColumnDefinitions();
    uint32_t columnCount = columns.Size();
    uint32_t targetColumn = 0;
    bool insertedGridColumn = false;

    if (columnCount == 0) {
        Wh_Log(L"Taskbar grid has no explicit columns; using right-aligned "
               L"tray margin layout");
        targetColumn = 0;
    } else if (trayColumn > static_cast<int>(columnCount)) {
        Wh_Log(L"Taskbar grid tray column %d exceeds column count %u; "
               L"inserting at end",
               trayColumn, columnCount);
        targetColumn = columnCount;
    } else {
        targetColumn = static_cast<uint32_t>(trayColumn);
    }

    if (columnCount > 0) {
        wuxc::ColumnDefinition column;
        column.Width(wux::GridLengthHelper::Auto());
        columns.InsertAt(targetColumn, column);
        insertedGridColumn = true;

        for (auto const& child : children) {
            auto frameworkElement = child.try_as<wux::FrameworkElement>();
            if (!frameworkElement) {
                continue;
            }

            int columnIndex = wuxc::Grid::GetColumn(frameworkElement);
            if (columnIndex >= static_cast<int>(targetColumn)) {
                wuxc::Grid::SetColumn(frameworkElement, columnIndex + 1);
            }
        }
    }

    auto root = MakeTaskbarWidgetsRoot();
    ApplyTaskbarWidgetsAnchorMargin(root, parent, element);

    // Prefer a real auto-width taskbar grid slot before the system tray when
    // explicit columns exist. Otherwise use right alignment with tray margin,
    // because adding a first column to the no-column parent centers the module.
    wuxc::Grid::SetColumn(root, targetColumn);
    wuxc::Grid::SetRow(root, wuxc::Grid::GetRow(element));
    wuxc::Canvas::SetZIndex(root, 10000);

    children.InsertAt(trayChildIndex, root.as<wux::UIElement>());
    auto timer = StartTaskbarWidgetsTimer(root.as<wux::UIElement>(), parent, element);

    g_insertedModules.push_back(InsertedModule{
        .anchorHandle = handle,
        .parent = parent,
        .trayElement = element,
        .root = root.as<wux::UIElement>(),
        .timer = timer,
        .insertedColumn = targetColumn,
        .insertedGridColumn = insertedGridColumn,
    });

    Wh_Log(L"Inserted TaskbarWidgetsRoot anchored to SystemTray.SystemTrayFrame");
    return true;
}

void ScheduleInsertNextToSystemTray(InstanceHandle handle,
                                    wux::FrameworkElement const& element,
                                    PCWSTR typeName) {
    if (!typeName || wcscmp(typeName, L"SystemTray.SystemTrayFrame") != 0) {
        return;
    }

    try {
        std::wstring stableTypeName = typeName;
        auto dispatcher = element.Dispatcher();
        if (!dispatcher) {
            Wh_Log(L"SystemTray.SystemTrayFrame has no dispatcher");
            return;
        }

        // Adding children while XAML Diagnostics reports a tree mutation can
        // destabilize Explorer on some builds. Queue the real insertion so the
        // taskbar tree finishes its current mutation first.
        auto action = dispatcher.RunAsync(
            wuc::CoreDispatcherPriority::Low,
            wuc::DispatchedHandler([handle, element, stableTypeName]() {
                TryInsertNextToSystemTray(handle, element,
                                          stableTypeName.c_str());
            }));
        (void)action;
    } catch (winrt::hresult_error const& ex) {
        Wh_Log(L"Failed to schedule TaskbarWidgets insertion: 0x%08X %s",
               ex.code(), ex.message().c_str());
    }
}

class VisualTreeWatcher
    : public winrt::implements<VisualTreeWatcher,
                               IVisualTreeServiceCallback2,
                               winrt::non_agile> {
public:
    explicit VisualTreeWatcher(winrt::com_ptr<IUnknown> site)
        : m_xamlDiagnostics(site.as<IXamlDiagnostics>()) {
        Wh_Log(L"TaskbarWidgets VisualTreeWatcher constructing");

        HANDLE thread = CreateThread(
            nullptr, 0,
            [](LPVOID parameter) -> DWORD {
                auto watcher = reinterpret_cast<VisualTreeWatcher*>(parameter);
                HRESULT hr =
                    watcher->m_xamlDiagnostics.as<IVisualTreeService3>()
                        ->AdviseVisualTreeChange(watcher);
                watcher->Release();
                if (FAILED(hr)) {
                    Wh_Log(L"AdviseVisualTreeChange failed: 0x%08X", hr);
                }
                return 0;
            },
            this, 0, nullptr);

        if (thread) {
            AddRef();
            CloseHandle(thread);
        }
    }

    void UnadviseVisualTreeChange() {
        HRESULT hr = m_xamlDiagnostics.as<IVisualTreeService3>()
                         ->UnadviseVisualTreeChange(this);
        if (FAILED(hr)) {
            Wh_Log(L"UnadviseVisualTreeChange failed: 0x%08X", hr);
        }
    }

private:
    wf::IInspectable FromHandle(InstanceHandle handle) {
        wf::IInspectable object;
        winrt::check_hresult(m_xamlDiagnostics->GetIInspectableFromHandle(
            handle,
            reinterpret_cast<::IInspectable**>(winrt::put_abi(object))));
        return object;
    }

    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(
        ParentChildRelation,
        VisualElement element,
        VisualMutationType mutationType) noexcept override {
        try {
            if (!g_initializedForThread) {
                return S_OK;
            }

            if (mutationType == Add) {
                auto inspectable = FromHandle(element.Handle);
                auto frameworkElement =
                    inspectable.try_as<wux::FrameworkElement>();
                if (frameworkElement) {
                    if (element.Type &&
                        wcscmp(element.Type, L"Taskbar.TaskListButton") == 0) {
                        ObserveTaskbarAppButton(
                            element.Handle, frameworkElement);
                    }
                    ScheduleInsertNextToSystemTray(
                        element.Handle, frameworkElement, element.Type);
                }
            } else if (mutationType == Remove) {
                ForgetTaskbarAppButton(element.Handle);
                CleanupInsertedModuleForAnchor(element.Handle);
            }
        } catch (winrt::hresult_error const& ex) {
            Wh_Log(L"OnVisualTreeChange failed: 0x%08X %s", ex.code(),
                   ex.message().c_str());
        } catch (...) {
            Wh_Log(L"OnVisualTreeChange failed with unknown exception");
        }

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnElementStateChanged(
        InstanceHandle,
        VisualElementState,
        LPCWSTR) noexcept override {
        return S_OK;
    }

    winrt::com_ptr<IXamlDiagnostics> m_xamlDiagnostics;
};

winrt::com_ptr<VisualTreeWatcher> g_visualTreeWatcher;

// {3A94E3F0-8D88-4725-9FE0-8C9F45529701}
static constexpr CLSID CLSID_TaskbarWidgetsTap = {
    0x3a94e3f0,
    0x8d88,
    0x4725,
    {0x9f, 0xe0, 0x8c, 0x9f, 0x45, 0x52, 0x97, 0x01}};

class TaskbarWidgetsTap
    : public winrt::implements<TaskbarWidgetsTap, IObjectWithSite,
                               winrt::non_agile> {
public:
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* site) noexcept override {
        try {
            Wh_Log(L"TaskbarWidgetsTap::SetSite site=%p", site);

            if (g_visualTreeWatcher) {
                g_visualTreeWatcher->UnadviseVisualTreeChange();
                g_visualTreeWatcher = nullptr;
            }

            m_site.copy_from(site);
            if (m_site) {
                // Some XAML Diagnostics examples balance the module refcount added by
                // InitializeXamlDiagnosticsEx with FreeLibrary here. On this
                // Windows 11 build, the minimal TAP path crashed right after
                // InitializeXamlDiagnosticsEx succeeded. Keep the extra module
                // reference for now; stability is more important than allowing
                // immediate unload in Milestone 1.
                g_visualTreeWatcher = winrt::make_self<VisualTreeWatcher>(m_site);
            }

            return S_OK;
        } catch (...) {
            return winrt::to_hresult();
        }
    }

    HRESULT STDMETHODCALLTYPE GetSite(REFIID riid, void** site) noexcept override {
        if (!site) {
            return E_POINTER;
        }

        *site = nullptr;
        if (!m_site) {
            return E_FAIL;
        }

        return m_site.as(riid, site);
    }

private:
    winrt::com_ptr<IUnknown> m_site;
};

template <typename T>
class SimpleFactory : public winrt::implements<SimpleFactory<T>, IClassFactory> {
public:
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer,
                                             REFIID riid,
                                             void** object) noexcept override {
        if (outer) {
            return CLASS_E_NOAGGREGATION;
        }

        return winrt::make<T>().as(riid, object);
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL) noexcept override {
        return S_OK;
    }
};

extern "C" __declspec(dllexport) HRESULT __stdcall DllGetClassObject(
    REFCLSID clsid,
    REFIID riid,
    void** object) {
    Wh_Log(L"DllGetClassObject called");

    if (!IsEqualCLSID(clsid, CLSID_TaskbarWidgetsTap)) {
        Wh_Log(L"DllGetClassObject unknown CLSID");
        return CLASS_E_CLASSNOTAVAILABLE;
    }

    return winrt::make<SimpleFactory<TaskbarWidgetsTap>>().as(riid, object);
}

extern "C" __declspec(dllexport) HRESULT __stdcall DllCanUnloadNow() {
    return winrt::get_module_lock() ? S_FALSE : S_OK;
}

using PFN_INITIALIZE_XAML_DIAGNOSTICS_EX =
    decltype(&InitializeXamlDiagnosticsEx);

HRESULT InjectTaskbarWidgetsTap() noexcept {
    HMODULE module = GetCurrentModuleHandle();
    if (!module) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    WCHAR location[MAX_PATH]{};
    DWORD length = GetModuleFileName(module, location, ARRAYSIZE(location));
    if (length == 0 || length >= ARRAYSIZE(location)) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    HMODULE xaml = LoadLibraryEx(L"Windows.UI.Xaml.dll", nullptr,
                                 LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!xaml) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    auto initializeXamlDiagnostics =
        reinterpret_cast<PFN_INITIALIZE_XAML_DIAGNOSTICS_EX>(
            GetProcAddress(xaml, "InitializeXamlDiagnosticsEx"));
    if (!initializeXamlDiagnostics) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    g_inInjectTaskbarWidgetsTap = true;

    HRESULT hr = E_FAIL;
    for (int i = 0; i < 10000; ++i) {
        WCHAR connectionName[64]{};
        wsprintf(connectionName, L"VisualDiagConnection%d", i + 1);
        hr = initializeXamlDiagnostics(connectionName, GetCurrentProcessId(), L"",
                                       location, CLSID_TaskbarWidgetsTap, nullptr);
        if (hr != HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) {
            break;
        }
    }

    g_inInjectTaskbarWidgetsTap = false;
    return hr;
}

void InitializeForCurrentThread() {
    if (g_initializedForThread) {
        return;
    }

    g_initializedForThread = true;
    Wh_Log(L"Initialized TaskbarWidgets for XAML thread %u",
           GetCurrentThreadId());
}

void UninitializeForCurrentThread() {
    ResetTaskbarFolderMouseGesture(false);
    CleanupAllInsertedModules();
    g_initializedForThread = false;
}

void InitializeTapOnce() {
    if (g_uninitializing) {
        return;
    }

    if (g_tapInitialized.exchange(true)) {
        return;
    }

    Wh_Log(L"InjectTaskbarWidgetsTap starting");
    HRESULT hr = InjectTaskbarWidgetsTap();
    if (FAILED(hr)) {
        Wh_Log(L"InjectTaskbarWidgetsTap failed: 0x%08X", hr);
        g_tapInitialized = false;
        return;
    }

    Wh_Log(L"InjectTaskbarWidgetsTap completed: 0x%08X", hr);
}

using RunFromWindowThreadProc = void(WINAPI*)(PVOID parameter);

bool RunFromWindowThread(HWND window,
                         RunFromWindowThreadProc proc,
                         PVOID procParam) {
    static const UINT registeredMessage =
        RegisterWindowMessage(L"TaskbarWidgets_RunFromWindowThread");

    struct RunParam {
        RunFromWindowThreadProc proc;
        PVOID procParam;
    };

    DWORD threadId = GetWindowThreadProcessId(window, nullptr);
    if (!threadId) {
        return false;
    }

    if (threadId == GetCurrentThreadId()) {
        proc(procParam);
        return true;
    }

    HHOOK hook = SetWindowsHookEx(
        WH_CALLWNDPROC,
        [](int code, WPARAM wParam, LPARAM lParam) -> LRESULT {
            if (code == HC_ACTION) {
                auto cwp = reinterpret_cast<const CWPSTRUCT*>(lParam);
                if (cwp->message == registeredMessage) {
                    auto param = reinterpret_cast<RunParam*>(cwp->lParam);
                    param->proc(param->procParam);
                }
            }

            return CallNextHookEx(nullptr, code, wParam, lParam);
        },
        nullptr, threadId);
    if (!hook) {
        return false;
    }

    RunParam param{proc, procParam};
    SendMessage(window, registeredMessage, 0, reinterpret_cast<LPARAM>(&param));
    UnhookWindowsHookEx(hook);
    return true;
}

HWND FindCurrentProcessTaskbarWindow() {
    struct SearchContext {
        DWORD processId{};
        DWORD threadId{};
        HWND matchingTaskbar{};
        HWND primaryFallback{};
        HWND anyFallback{};
    } context{
        GetCurrentProcessId(),
        GetCurrentThreadId(),
        nullptr,
        nullptr,
        nullptr
    };
    EnumWindows(
        [](HWND window, LPARAM parameter) -> BOOL {
            auto& context = *reinterpret_cast<SearchContext*>(parameter);
            DWORD processId = 0;
            WCHAR className[64]{};
            if (GetWindowThreadProcessId(window, &processId) &&
                processId == context.processId &&
                GetClassName(window, className, ARRAYSIZE(className))) {
                const bool primary = _wcsicmp(className, L"Shell_TrayWnd") == 0;
                const bool secondary =
                    _wcsicmp(className, L"Shell_SecondaryTrayWnd") == 0;
                if (!primary && !secondary) return TRUE;

                if (!context.anyFallback) context.anyFallback = window;
                if (primary) context.primaryFallback = window;

                bool ownsCurrentThread =
                    GetWindowThreadProcessId(window, nullptr) == context.threadId;
                if (!ownsCurrentThread) {
                    struct ChildContext {
                        DWORD threadId;
                        bool found;
                    } childContext{context.threadId, false};
                    EnumChildWindows(
                        window,
                        [](HWND child, LPARAM childParameter) -> BOOL {
                            auto& childContext =
                                *reinterpret_cast<ChildContext*>(childParameter);
                            if (GetWindowThreadProcessId(child, nullptr) ==
                                childContext.threadId) {
                                childContext.found = true;
                                return FALSE;
                            }
                            return TRUE;
                        },
                        reinterpret_cast<LPARAM>(&childContext));
                    ownsCurrentThread = childContext.found;
                }
                if (ownsCurrentThread) {
                    context.matchingTaskbar = window;
                    return FALSE;
                }
            }

            return TRUE;
        },
        reinterpret_cast<LPARAM>(&context));
    if (context.matchingTaskbar) return context.matchingTaskbar;
    if (context.primaryFallback) return context.primaryFallback;
    return context.anyFallback;
}

HWND GetTaskbarUiWindow() {
    HWND taskbar = FindCurrentProcessTaskbarWindow();
    if (!taskbar) {
        return nullptr;
    }

    return FindWindowEx(taskbar, nullptr,
                        L"Windows.UI.Composition.DesktopWindowContentBridge",
                        nullptr);
}

LRESULT CALLBACK Win32ProofWindowProc(HWND window,
                                      UINT message,
                                      WPARAM wParam,
                                      LPARAM lParam) {
    switch (message) {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(window, &ps);

            RECT rect;
            GetClientRect(window, &rect);

            HBRUSH background = CreateSolidBrush(RGB(90, 32, 32));
            FillRect(dc, &rect, background);
            DeleteObject(background);

            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(248, 250, 252));

            HFONT font = CreateFont(
                -12, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
            HGDIOBJ oldFont = SelectObject(dc, font);

            RECT cpuIcon{8, 9, 18, 19};
            HBRUSH cpuBrush = CreateSolidBrush(RGB(56, 189, 248));
            FillRect(dc, &cpuIcon, cpuBrush);
            DeleteObject(cpuBrush);

            RECT ramIcon{82, 9, 92, 19};
            HBRUSH ramBrush = CreateSolidBrush(RGB(52, 211, 153));
            FillRect(dc, &ramIcon, ramBrush);
            DeleteObject(ramBrush);

            RECT textRect{24, 0, 156, rect.bottom};
            DrawText(dc, L"CPU --%    RAM --%", -1, &textRect,
                     DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);

            SelectObject(dc, oldFont);
            DeleteObject(font);

            EndPaint(window, &ps);
            return 0;
        }
    }

    return DefWindowProc(window, message, wParam, lParam);
}

void PositionWin32ProofWindow() {
    if (!g_win32ProofWindow) {
        return;
    }

    HWND parent = g_win32ProofParent ? g_win32ProofParent : GetParent(g_win32ProofWindow);
    if (!parent) {
        return;
    }

    RECT rect;
    if (!GetClientRect(parent, &rect)) {
        return;
    }

    constexpr int width = 220;
    constexpr int height = 32;
    int x = std::max<int>(8, static_cast<int>(rect.right) - 650);
    int y = std::max<int>(0, (static_cast<int>(rect.bottom) - height) / 2);

    SetWindowPos(g_win32ProofWindow, HWND_TOP, x, y, width, height,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_FRAMECHANGED);
    InvalidateRect(g_win32ProofWindow, nullptr, TRUE);
    UpdateWindow(g_win32ProofWindow);
}

void CreateWin32ProofModule() {
    if (g_win32ProofWindow) {
        PositionWin32ProofWindow();
        return;
    }

    HWND taskbar = FindCurrentProcessTaskbarWindow();
    HWND taskbarUi = GetTaskbarUiWindow();
    HWND parent = taskbarUi ? taskbarUi : taskbar;
    if (!parent) {
        Wh_Log(L"Win32 proof module skipped: no taskbar parent found");
        return;
    }

    g_win32ProofParent = parent;

    WCHAR parentClass[128]{};
    GetClassName(parent, parentClass, ARRAYSIZE(parentClass));
    RECT parentRect{};
    GetClientRect(parent, &parentRect);
    Wh_Log(L"Creating Win32 proof module parent=%s size=%dx%d",
           parentClass, parentRect.right - parentRect.left,
           parentRect.bottom - parentRect.top);

    constexpr PCWSTR className = L"TaskbarWidgetsWin32Proof";

    static bool classRegistered = false;
    if (!classRegistered) {
        WNDCLASS windowClass{};
        windowClass.lpfnWndProc = Win32ProofWindowProc;
        windowClass.hInstance = GetCurrentModuleHandle();
        windowClass.lpszClassName = className;
        windowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);

        if (!RegisterClass(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            Wh_Log(L"RegisterClass failed for Win32 proof module: %u",
                   GetLastError());
            return;
        }

        classRegistered = true;
    }

    g_win32ProofWindow = CreateWindowEx(
        WS_EX_NOACTIVATE, className, L"TaskbarWidgets",
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
        0, 0, 220, 32, parent, nullptr, GetCurrentModuleHandle(), nullptr);
    if (!g_win32ProofWindow) {
        Wh_Log(L"CreateWindowEx failed for Win32 proof module: %u",
               GetLastError());
        return;
    }

    PositionWin32ProofWindow();
    Wh_Log(L"Created Win32 child proof module inside Shell_TrayWnd");
}

std::vector<HWND> GetXamlHostWindows() {
    std::vector<HWND> windows;
    EnumWindows(
        [](HWND window, LPARAM parameter) -> BOOL {
            DWORD processId = 0;
            WCHAR className[64]{};
            if (GetWindowThreadProcessId(window, &processId) &&
                processId == GetCurrentProcessId() &&
                GetClassName(window, className, ARRAYSIZE(className)) &&
                (_wcsicmp(className, L"XamlExplorerHostIslandWindow") == 0 ||
                 _wcsicmp(className, L"Shell_InputSwitchTopLevelWindow") == 0)) {
                reinterpret_cast<std::vector<HWND>*>(parameter)->push_back(window);
            }

            return TRUE;
        },
        reinterpret_cast<LPARAM>(&windows));
    return windows;
}

void DispatchTaskbarFolderDropPreview(
    const TaskbarFolderDropPreviewRequest& request) {
    std::vector<HWND> windows;
    if (HWND taskbarUi = GetTaskbarUiWindow()) {
        windows.push_back(taskbarUi);
    }
    const auto xamlHosts = GetXamlHostWindows();
    windows.insert(windows.end(), xamlHosts.begin(), xamlHosts.end());
    std::vector<DWORD> visitedThreads;
    for (HWND window : windows) {
        const DWORD threadId = GetWindowThreadProcessId(window, nullptr);
        if (!threadId ||
            std::find(visitedThreads.begin(), visitedThreads.end(), threadId) !=
                visitedThreads.end()) {
            continue;
        }
        visitedThreads.push_back(threadId);
        RunFromWindowThread(
            window,
            [](PVOID parameter) {
                const auto& preview =
                    *reinterpret_cast<const TaskbarFolderDropPreviewRequest*>(
                        parameter);
                if (preview.show) {
                    ShowTaskbarFolderDropPreviewOnCurrentThread(preview);
                } else {
                    HideTaskbarFolderDropPreviewOnCurrentThread();
                }
            },
            const_cast<TaskbarFolderDropPreviewRequest*>(&request));
    }
}

void DispatchRestoreTaskbarFolderAnchorOverlays() {
    std::vector<HWND> windows;
    if (HWND taskbarUi = GetTaskbarUiWindow()) {
        windows.push_back(taskbarUi);
    }
    const auto xamlHosts = GetXamlHostWindows();
    windows.insert(windows.end(), xamlHosts.begin(), xamlHosts.end());
    std::vector<DWORD> visitedThreads;
    for (HWND window : windows) {
        const DWORD threadId = GetWindowThreadProcessId(window, nullptr);
        if (!threadId ||
            std::find(visitedThreads.begin(), visitedThreads.end(), threadId) !=
                visitedThreads.end()) {
            continue;
        }
        visitedThreads.push_back(threadId);
        RunFromWindowThread(
            window,
            [](PVOID) { RestoreTaskbarFolderAnchorOverlaysOnCurrentThread(); },
            nullptr);
    }
}

bool InitializeExistingTaskbarThreads() {
    bool foundAny = false;

    if (HWND taskbarUi = GetTaskbarUiWindow()) {
        foundAny = true;
        Wh_Log(L"Found taskbar DesktopWindowContentBridge");
        RunFromWindowThread(taskbarUi,
                            [](PVOID) { InitializeForCurrentThread(); },
                            nullptr);
    }

    for (HWND xamlHost : GetXamlHostWindows()) {
        foundAny = true;
        Wh_Log(L"Found XAML host window: %08X",
               static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(xamlHost)));
        RunFromWindowThread(xamlHost,
                            [](PVOID) { InitializeForCurrentThread(); },
                            nullptr);
    }

    if (foundAny) {
        return true;
    } else {
        Wh_Log(L"No taskbar XAML host was found yet");
        return false;
    }
}

void ScheduleDelayedInitialization(DWORD delayMs) {
    if (g_uninitializing) {
        return;
    }

    if (g_delayedInitializationScheduled.exchange(true)) {
        return;
    }

    HANDLE thread = CreateThread(
        nullptr, 0,
        [](LPVOID parameter) -> DWORD {
            DWORD delayMs = static_cast<DWORD>(
                reinterpret_cast<ULONG_PTR>(parameter));
            Sleep(delayMs);

            g_delayedInitializationScheduled = false;
            if (g_uninitializing) {
                return 0;
            }

            Wh_Log(L"Delayed initialization running");
            if (InitializeExistingTaskbarThreads()) {
                InitializeTapOnce();
            } else {
                ScheduleDelayedInitialization(2000);
            }

            return 0;
        },
        reinterpret_cast<LPVOID>(static_cast<ULONG_PTR>(delayMs)), 0, nullptr);

    if (thread) {
        CloseHandle(thread);
    } else {
        g_delayedInitializationScheduled = false;
        Wh_Log(L"Failed to create delayed initialization thread");
    }
}

void OnWindowCreated(HWND window,
                     HWND parent,
                     LPCWSTR className,
                     PCSTR functionName) {
    WCHAR createdClassName[64]{};
    if (parent &&
        GetClassName(window, createdClassName, ARRAYSIZE(createdClassName)) &&
        _wcsicmp(createdClassName,
                 L"Windows.UI.Composition.DesktopWindowContentBridge") == 0) {
        WCHAR parentClassName[64]{};
        if (GetClassName(parent, parentClassName, ARRAYSIZE(parentClassName)) &&
            _wcsicmp(parentClassName, L"Shell_TrayWnd") == 0) {
            Wh_Log(L"Taskbar XAML bridge created via %S", functionName);
            InitializeForCurrentThread();
            ScheduleDelayedInitialization(3000);
            return;
        }
    }

    BOOL textualClassName =
        ((reinterpret_cast<ULONG_PTR>(className) & ~static_cast<ULONG_PTR>(0xffff)) !=
         0);
    if (textualClassName &&
        (_wcsicmp(className, L"XamlExplorerHostIslandWindow") == 0 ||
         _wcsicmp(className, L"Shell_InputSwitchTopLevelWindow") == 0)) {
        Wh_Log(L"Taskbar XAML host created via %S", functionName);
        InitializeForCurrentThread();
        ScheduleDelayedInitialization(3000);
    }
}

using CreateWindowExW_t = decltype(&CreateWindowExW);
CreateWindowExW_t CreateWindowExW_Original = nullptr;

HWND WINAPI CreateWindowExW_Hook(DWORD exStyle,
                                 LPCWSTR className,
                                 LPCWSTR windowName,
                                 DWORD style,
                                 int x,
                                 int y,
                                 int width,
                                 int height,
                                 HWND parent,
                                 HMENU menu,
                                 HINSTANCE instance,
                                 PVOID parameter) {
    HWND window = CreateWindowExW_Original(exStyle, className, windowName, style,
                                           x, y, width, height, parent, menu,
                                           instance, parameter);
    if (window) {
        OnWindowCreated(window, parent, className, __FUNCTION__);
    }

    return window;
}

using CreateWindowInBand_t = HWND(WINAPI*)(DWORD exStyle,
                                           LPCWSTR className,
                                           LPCWSTR windowName,
                                           DWORD style,
                                           int x,
                                           int y,
                                           int width,
                                           int height,
                                           HWND parent,
                                           HMENU menu,
                                           HINSTANCE instance,
                                           PVOID parameter,
                                           DWORD band);
CreateWindowInBand_t CreateWindowInBand_Original = nullptr;

HWND WINAPI CreateWindowInBand_Hook(DWORD exStyle,
                                    LPCWSTR className,
                                    LPCWSTR windowName,
                                    DWORD style,
                                    int x,
                                    int y,
                                    int width,
                                    int height,
                                    HWND parent,
                                    HMENU menu,
                                    HINSTANCE instance,
                                    PVOID parameter,
                                    DWORD band) {
    HWND window = CreateWindowInBand_Original(
        exStyle, className, windowName, style, x, y, width, height, parent, menu,
        instance, parameter, band);
    if (window) {
        OnWindowCreated(window, parent, className, __FUNCTION__);
    }

    return window;
}

using CreateWindowInBandEx_t = HWND(WINAPI*)(DWORD exStyle,
                                             LPCWSTR className,
                                             LPCWSTR windowName,
                                             DWORD style,
                                             int x,
                                             int y,
                                             int width,
                                             int height,
                                             HWND parent,
                                             HMENU menu,
                                             HINSTANCE instance,
                                             PVOID parameter,
                                             DWORD band,
                                             DWORD typeFlags);
CreateWindowInBandEx_t CreateWindowInBandEx_Original = nullptr;

HWND WINAPI CreateWindowInBandEx_Hook(DWORD exStyle,
                                      LPCWSTR className,
                                      LPCWSTR windowName,
                                      DWORD style,
                                      int x,
                                      int y,
                                      int width,
                                      int height,
                                      HWND parent,
                                      HMENU menu,
                                      HINSTANCE instance,
                                      PVOID parameter,
                                      DWORD band,
                                      DWORD typeFlags) {
    HWND window = CreateWindowInBandEx_Original(
        exStyle, className, windowName, style, x, y, width, height, parent, menu,
        instance, parameter, band, typeFlags);
    if (window) {
        OnWindowCreated(window, parent, className, __FUNCTION__);
    }

    return window;
}

using LoadLibraryExW_t = decltype(&LoadLibraryExW);
LoadLibraryExW_t LoadLibraryExW_Original = nullptr;

HMODULE WINAPI LoadLibraryExW_Hook(LPCWSTR fileName,
                                   HANDLE file,
                                   DWORD flags) {
    HMODULE module = LoadLibraryExW_Original(fileName, file, flags);
    if (module && fileName) {
        PCWSTR baseName = wcsrchr(fileName, L'\\');
        baseName = baseName ? baseName + 1 : fileName;
        if (_wcsicmp(baseName, L"Windows.UI.Xaml.dll") == 0) {
            Wh_Log(L"Windows.UI.Xaml.dll loaded");
            ScheduleDelayedInitialization(3000);
        }
    }

    return module;
}

BOOL Wh_ModInit() {
    Wh_Log(L"TaskbarWidgets product hook init");
    g_uninitializing = false;
    if (!g_gdiplusToken) {
        gdi::GdiplusStartupInput startupInput{};
        gdi::Status status =
            gdi::GdiplusStartup(&g_gdiplusToken, &startupInput, nullptr);
        if (status != gdi::Ok) {
            g_gdiplusToken = 0;
            Wh_Log(L"GdiplusStartup failed: %d", static_cast<int>(status));
        }
    }
    return TRUE;
}

void Wh_ModAfterInit() {
    Wh_Log(L"TaskbarWidgets after init");
    ScheduleDelayedInitialization(3000);
}

void Wh_ModUninit() {
    if (g_uninitializing.exchange(true)) {
        return;
    }

    Wh_Log(L"TaskbarWidgets uninit");
    if (HANDLE refreshEvent = g_refreshRequestEvent.load()) {
        SetEvent(refreshEvent);
    }

    if (g_weatherMenuWindow && IsWindow(g_weatherMenuWindow)) {
        DestroyWindow(g_weatherMenuWindow);
        g_weatherMenuWindow = nullptr;
    }

    if (g_win32ProofWindow) {
        DestroyWindow(g_win32ProofWindow);
        g_win32ProofWindow = nullptr;
    }

    if (g_visualTreeWatcher) {
        g_visualTreeWatcher->UnadviseVisualTreeChange();
        g_visualTreeWatcher = nullptr;
    }

    if (HWND taskbarUi = GetTaskbarUiWindow()) {
        RunFromWindowThread(taskbarUi,
                            [](PVOID) { UninitializeForCurrentThread(); },
                            nullptr);
    }

    for (HWND xamlHost : GetXamlHostWindows()) {
        RunFromWindowThread(xamlHost,
                            [](PVOID) { UninitializeForCurrentThread(); },
                            nullptr);
    }

    g_tapInitialized = false;

    if (g_gdiplusToken) {
        gdi::GdiplusShutdown(g_gdiplusToken);
        g_gdiplusToken = 0;
    }
}

std::wstring GetShutdownEventName() {
    WCHAR name[128]{};
    swprintf_s(name, L"Local\\TaskbarWidgetsHookShutdown_%u", GetCurrentProcessId());
    return name;
}

std::wstring GetLoadEventName() {
    WCHAR name[128]{};
    swprintf_s(name, L"Local\\TaskbarWidgetsHookLoad_%u", GetCurrentProcessId());
    return name;
}

struct TaskbarWidgetRefreshRequest {
    bool full{};
    std::vector<std::wstring> instanceIds;
};

void RefreshExistingTaskbarThreads(const TaskbarWidgetRefreshRequest& request) {
    std::vector<HWND> windows;
    if (HWND taskbarUi = GetTaskbarUiWindow()) {
        windows.push_back(taskbarUi);
    }
    for (HWND xamlHost : GetXamlHostWindows()) {
        windows.push_back(xamlHost);
    }

    std::vector<DWORD> refreshedThreads;
    for (HWND window : windows) {
        const DWORD threadId = GetWindowThreadProcessId(window, nullptr);
        if (!threadId ||
            std::find(refreshedThreads.begin(), refreshedThreads.end(), threadId) !=
                refreshedThreads.end()) {
            continue;
        }
        refreshedThreads.push_back(threadId);
        RunFromWindowThread(
            window,
            [](PVOID parameter) {
                const auto& request =
                    *reinterpret_cast<const TaskbarWidgetRefreshRequest*>(parameter);
                if (request.full) {
                    RefreshInsertedTaskbarWidgetsRoots();
                    RefreshTaskbarFoldersFromObservedButtons();
                    return;
                }
                for (const auto& instanceId : request.instanceIds) {
                    if (_wcsicmp(instanceId.c_str(),
                                 L"taskbar-folders") == 0) {
                        RefreshTaskbarFoldersFromObservedButtons();
                    } else {
                        RefreshInsertedWidgetState(instanceId);
                    }
                }
            },
            const_cast<TaskbarWidgetRefreshRequest*>(&request));
    }
}

TaskbarWidgetRefreshRequest ParseTaskbarWidgetChanges(
    const BYTE* buffer, DWORD bytes) {
    TaskbarWidgetRefreshRequest request;
    DWORD offset = 0;
    while (offset < bytes) {
        auto information = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(
            buffer + offset);
        std::wstring relative(
            information->FileName,
            information->FileNameLength / sizeof(wchar_t));
        std::transform(relative.begin(), relative.end(), relative.begin(),
                       [](wchar_t character) {
                           return static_cast<wchar_t>(towlower(character));
                       });

        if (relative == L"config.json" ||
            relative == L"runtime\\widgetcatalog.json") {
            request.full = true;
        } else if (relative.rfind(L"state\\", 0) == 0 &&
                   relative.size() > 11 &&
                   relative.ends_with(L".json")) {
            constexpr std::wstring_view weatherPrefix = L"state\\weather-static\\instance-";
            const size_t prefixLength = relative.starts_with(weatherPrefix) ? weatherPrefix.size() : 6;
            std::wstring instanceId =
                relative.substr(prefixLength, relative.size() - prefixLength - 5);
            if (IsSafeWidgetInstanceId(instanceId) &&
                std::find(request.instanceIds.begin(), request.instanceIds.end(),
                          instanceId) == request.instanceIds.end()) {
                request.instanceIds.push_back(std::move(instanceId));
            }
        }

        if (!information->NextEntryOffset) break;
        offset += information->NextEntryOffset;
    }
    return request;
}

void CALLBACK TaskbarWidgetWindowEvent(
    HWINEVENTHOOK, DWORD, HWND window, LONG objectId, LONG, DWORD, DWORD) {
    if (objectId != OBJID_WINDOW || !window || g_uninitializing) return;
    WCHAR title[512]{};
    if (GetWindowText(window, title, ARRAYSIZE(title)) <= 0) {
        return;
    }
    const std::wstring_view titleView(title);
    if (titleView.find(L"Antigravity") == std::wstring_view::npos &&
        titleView.find(L"Visual Studio Code") == std::wstring_view::npos &&
        titleView.find(L"Code - Insiders") == std::wstring_view::npos) {
        return;
    }
    if (HANDLE refreshEvent = g_refreshRequestEvent.load()) {
        SetEvent(refreshEvent);
    }
}

DWORD WINAPI TaskbarWidgetsRuntimeThread(LPVOID) {
    const HRESULT comResult =
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninitializeCom =
        comResult == S_OK || comResult == S_FALSE;
    const std::wstring dataDirectory = GetTaskbarWidgetsRootPath();
    HANDLE directory = CreateFile(
        dataDirectory.c_str(), FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    HANDLE directoryEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
    HANDLE refreshEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    g_refreshRequestEvent = refreshEvent;
    HWINEVENTHOOK windowEvent = SetWinEventHook(
        EVENT_OBJECT_NAMECHANGE, EVENT_OBJECT_NAMECHANGE, nullptr,
        TaskbarWidgetWindowEvent, 0, 0,
        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    std::unordered_map<DWORD, HHOOK> taskbarFolderMouseHooks;
    auto ensureTaskbarFolderMouseHooks = [&]() {
        if (!g_taskbarFoldersRuntimeEnabled) {
            return;
        }
        std::vector<HWND> windows;
        if (HWND taskbarUi = GetTaskbarUiWindow()) {
            windows.push_back(taskbarUi);
        }
        for (HWND xamlHost : GetXamlHostWindows()) {
            windows.push_back(xamlHost);
        }
        for (HWND window : windows) {
            const DWORD threadId = GetWindowThreadProcessId(window, nullptr);
            if (!threadId || taskbarFolderMouseHooks.contains(threadId)) {
                continue;
            }
            HHOOK hook = SetWindowsHookEx(
                WH_MOUSE, TaskbarFolderMouseHookProc, nullptr, threadId);
            if (hook) {
                taskbarFolderMouseHooks.emplace(threadId, hook);
                Wh_Log(L"Taskbar folder mouse hook installed for UI thread %u",
                       threadId);
            } else {
                Wh_Log(L"Taskbar folder mouse hook failed for UI thread %u: %u",
                       threadId, GetLastError());
            }
        }
    };
    auto removeTaskbarFolderMouseHooks = [&]() {
        for (const auto& [_, hook] : taskbarFolderMouseHooks) {
            UnhookWindowsHookEx(hook);
        }
        taskbarFolderMouseHooks.clear();
        taskbarFolderMouseHooks.rehash(0);
        std::lock_guard lock(g_taskbarUiaCacheMutex);
        for (auto& [_, cached] : g_taskbarUiaButtonCache) {
            cached.appButtons.clear();
            cached.appButtons.shrink_to_fit();
        }
    };

    std::vector<BYTE> notificationBuffer(64 * 1024);
    OVERLAPPED overlapped{};
    overlapped.hEvent = directoryEvent;
    bool watchPending = false;
    auto armWatcher = [&]() {
        if (directory == INVALID_HANDLE_VALUE || !directoryEvent) return false;
        ResetEvent(directoryEvent);
        DWORD ignored = 0;
        BOOL result = ReadDirectoryChangesW(
            directory, notificationBuffer.data(),
            static_cast<DWORD>(notificationBuffer.size()), TRUE,
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE |
                FILE_NOTIFY_CHANGE_SIZE,
            &ignored, &overlapped, nullptr);
        return result || GetLastError() == ERROR_IO_PENDING;
    };
    watchPending = armWatcher();

    auto nextMaintenance = std::chrono::steady_clock::time_point{};
    g_taskbarFoldersRuntimeEnabled = ReadTaskbarFoldersSnapshot().enabled;
    while (!g_uninitializing) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= nextMaintenance) {
            InitializeExistingTaskbarThreads();
            InitializeTapOnce();
            if (g_taskbarFoldersRuntimeEnabled) {
                ensureTaskbarFolderMouseHooks();
            }
            g_taskbarUiaRefreshRequested = true;
            nextMaintenance = now + std::chrono::seconds(5);
        }
        if (g_taskbarUiaRefreshRequested.exchange(false)) {
            RefreshTaskbarUiaButtonCache();
        }
        const auto nextWake = nextMaintenance;
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            nextWake - std::chrono::steady_clock::now());
        const DWORD waitMilliseconds = static_cast<DWORD>(
            std::clamp<long long>(remaining.count(), 1, 500));
        HANDLE events[] = {directoryEvent, refreshEvent};
        DWORD eventCount = 0;
        if (directoryEvent) events[eventCount++] = directoryEvent;
        if (refreshEvent) events[eventCount++] = refreshEvent;
        DWORD waitResult = eventCount
            ? WaitForMultipleObjects(eventCount, events, FALSE, waitMilliseconds)
            : WAIT_TIMEOUT;
        if (g_uninitializing) break;

        if (directoryEvent && waitResult == WAIT_OBJECT_0) {
            DWORD transferred = 0;
            if (watchPending &&
                GetOverlappedResult(directory, &overlapped, &transferred, FALSE) &&
                transferred > 0) {
                auto request = ParseTaskbarWidgetChanges(
                    notificationBuffer.data(), transferred);
                if (request.full || !request.instanceIds.empty()) {
                    const bool taskbarFoldersChanged =
                        request.full || std::any_of(
                            request.instanceIds.begin(), request.instanceIds.end(),
                            [](const std::wstring& instanceId) {
                                return _wcsicmp(instanceId.c_str(),
                                                L"taskbar-folders") == 0;
                            });
                    if (taskbarFoldersChanged) {
                        const bool enabled =
                            ReadTaskbarFoldersSnapshot().enabled;
                        g_taskbarFoldersRuntimeEnabled = enabled;
                        if (enabled) {
                            ensureTaskbarFolderMouseHooks();
                        } else {
                            removeTaskbarFolderMouseHooks();
                        }
                    }
                    RefreshDynamicWidgetCatalog();
                    const auto instances = ReadWidgetInstances();
                    std::vector<std::wstring> nativeInstanceIds;
                    for (const auto& instanceId : request.instanceIds) {
                        bool webRenderer = false;
                        const auto instance = std::find_if(
                            instances.begin(), instances.end(),
                            [&instanceId](const WidgetInstanceRuntime& candidate) {
                                return _wcsicmp(
                                    candidate.instanceId.c_str(),
                                    instanceId.c_str()) == 0;
                            });
                        if (instance != instances.end()) {
                            const auto* definition =
                                FindDynamicWidget(instance->designId);
                            webRenderer = definition &&
                                _wcsicmp(
                                    definition->renderer.c_str(), L"web") == 0;
                        }
                        if (webRenderer) {
                            PublishWebWidgetSnapshot(instanceId);
                        } else {
                            nativeInstanceIds.push_back(instanceId);
                        }
                    }
                    request.instanceIds = std::move(nativeInstanceIds);
                    if (request.full || !request.instanceIds.empty()) {
                        RefreshExistingTaskbarThreads(request);
                    }
                }
            }
            ZeroMemory(&overlapped, sizeof(overlapped));
            overlapped.hEvent = directoryEvent;
            watchPending = armWatcher();
        } else {
            const DWORD refreshIndex = directoryEvent ? 1 : 0;
            if (refreshEvent &&
                waitResult == WAIT_OBJECT_0 + refreshIndex) {
                RefreshExistingTaskbarThreads(
                    TaskbarWidgetRefreshRequest{
                        false, {L"codex-status"}});
            }
        }
    }

    HideTaskbarFolderDragPreview();
    if (g_taskbarFolderDragPreviewWindow &&
        IsWindow(g_taskbarFolderDragPreviewWindow)) {
        DestroyWindow(g_taskbarFolderDragPreviewWindow);
    }
    g_taskbarFolderDragPreviewWindow = nullptr;
    g_refreshRequestEvent = nullptr;
    removeTaskbarFolderMouseHooks();
    if (windowEvent) UnhookWinEvent(windowEvent);
    if (watchPending && directory != INVALID_HANDLE_VALUE) {
        CancelIoEx(directory, &overlapped);
    }
    if (directory != INVALID_HANDLE_VALUE) CloseHandle(directory);
    if (directoryEvent) CloseHandle(directoryEvent);
    if (refreshEvent) CloseHandle(refreshEvent);
    if (uninitializeCom) CoUninitialize();
    return 0;
}

HANDLE StartTaskbarWidgetsRuntime() {
    Wh_ModInit();
    Wh_ModAfterInit();

    HANDLE runtimeThread =
        CreateThread(nullptr, 0, TaskbarWidgetsRuntimeThread, nullptr, 0, nullptr);
    if (!runtimeThread) {
        Wh_Log(L"Failed to create runtime maintenance thread: %u", GetLastError());
    }
    return runtimeThread;
}

DWORD WINAPI TaskbarWidgetsControlThread(LPVOID) {
    std::wstring shutdownEventName = GetShutdownEventName();
    std::wstring loadEventName = GetLoadEventName();
    HANDLE shutdownEvent =
        CreateEvent(nullptr, TRUE, FALSE, shutdownEventName.c_str());
    HANDLE loadEvent = CreateEvent(nullptr, FALSE, FALSE, loadEventName.c_str());

    HANDLE runtimeThread = StartTaskbarWidgetsRuntime();
    bool runtimeActive = true;

    if (!shutdownEvent || !loadEvent) {
        Wh_Log(L"Failed to create runtime control events: %u", GetLastError());
        if (shutdownEvent) {
            CloseHandle(shutdownEvent);
        }
        if (loadEvent) {
            CloseHandle(loadEvent);
        }
        if (runtimeThread) {
            CloseHandle(runtimeThread);
        }
        return 0;
    }

    Wh_Log(L"Runtime control events ready: %s ; %s", shutdownEventName.c_str(),
           loadEventName.c_str());

    HANDLE events[] = {shutdownEvent, loadEvent};
    for (;;) {
        DWORD result = WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, INFINITE);
        if (result == WAIT_OBJECT_0) {
            ResetEvent(shutdownEvent);
            if (taskbar_widgets::RuntimeActionForSignal(
                    runtimeActive,
                    taskbar_widgets::RuntimeControlSignal::Shutdown) !=
                taskbar_widgets::RuntimeControlAction::Stop) {
                continue;
            }

            Wh_Log(L"Runtime unload event signaled");
            Wh_ModUninit();
            if (runtimeThread) {
                WaitForSingleObject(runtimeThread, 7000);
                CloseHandle(runtimeThread);
                runtimeThread = nullptr;
            }
            runtimeActive = false;
            Wh_Log(L"Runtime stopped; waiting for load event");
        } else if (result == WAIT_OBJECT_0 + 1) {
            if (taskbar_widgets::RuntimeActionForSignal(
                    runtimeActive,
                    taskbar_widgets::RuntimeControlSignal::Load) !=
                taskbar_widgets::RuntimeControlAction::Start) {
                continue;
            }

            Wh_Log(L"Runtime load event signaled");
            runtimeThread = StartTaskbarWidgetsRuntime();
            runtimeActive = true;
        } else {
            Wh_Log(L"Runtime control wait failed: %u", GetLastError());
            break;
        }
    }

    if (runtimeThread) {
        CloseHandle(runtimeThread);
    }
    CloseHandle(loadEvent);
    CloseHandle(shutdownEvent);
    return 0;
}

extern "C" __declspec(dllexport) DWORD __stdcall TaskbarWidgetsHookVersion() {
    return 1;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hookModule = reinterpret_cast<HMODULE>(instance);
        DisableThreadLibraryCalls(instance);
        HANDLE thread = CreateThread(nullptr, 0, TaskbarWidgetsControlThread,
                                     nullptr, 0, nullptr);
        if (thread) {
            CloseHandle(thread);
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        if (!g_uninitializing) {
            Wh_ModUninit();
        }
    }

    return TRUE;
}
