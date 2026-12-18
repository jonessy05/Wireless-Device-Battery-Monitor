#include "offset_dialog.h"
#include "i18n.h"
#include "prompt_dialog.h"

#include <cwchar>
#include <string>

// The custom taskbar position: the same Windows 11 style prompt as the rename dialog (prompt_dialog.h).
namespace {

// Whole number in range, optional leading minus; anything else is rejected.
bool ParseOffset(const wchar_t* text, int& out) {
    while (*text == L' ') text++;
    if (!*text) return false;
    wchar_t* end = nullptr;
    long v = wcstol(text, &end, 10);
    while (end && *end == L' ') end++;
    if (!end || *end || v < kMinTaskbarOffset || v > kMaxTaskbarOffset) return false;
    out = (int)v;
    return true;
}

}  // namespace

bool PromptTaskbarOffset(HWND owner, int current, int& result) {
    prompt_dialog::Options options;
    options.title = T(L"Position on the taskbar");
    options.label = T(L"Pixels from the notification area (negative moves it closer):");
    options.text = std::to_wstring(current);
    options.maxLength = 6;
    options.check = [](const std::wstring& text) {
        int value = 0;
        if (ParseOffset(text.c_str(), value)) return std::wstring();
        return TF(L"Enter a whole number from {min} to {max}.",
                  { { L"min", std::to_wstring(kMinTaskbarOffset) }, { L"max", std::to_wstring(kMaxTaskbarOffset) } });
    };
    if (!prompt_dialog::Run(owner, options)) return false;
    return ParseOffset(options.text.c_str(), result);
}
