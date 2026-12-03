#pragma once

#include <cwchar>
#include <string>

namespace taskbar_widgets {

inline std::wstring FormatWeatherTemperature(double celsius, bool fahrenheit) {
    wchar_t buffer[24]{};
    std::swprintf(buffer, sizeof(buffer) / sizeof(buffer[0]), L"%.0f\u00B0%lc",
                  fahrenheit ? celsius * 9.0 / 5.0 + 32.0 : celsius,
                  fahrenheit ? L'F' : L'C');
    return buffer;
}

}  // namespace taskbar_widgets
