#include "rename_dialog.h"
#include "device_aliases.h"
#include "i18n.h"
#include "prompt_dialog.h"

// The device name editor: a Windows 11 style prompt (prompt_dialog.h) with the name and its rules.
bool PromptDeviceName(HWND owner, const std::wstring& currentName, std::wstring& result) {
    prompt_dialog::Options options;
    options.title = T(L"Rename device");
    options.label = T(L"Device display name:");
    options.text = currentName;
    options.maxLength = static_cast<int>(aliases::kMaxNameLength);
    options.check = [](const std::wstring& text) {
        return aliases::ValidName(aliases::Trim(text)) ? std::wstring() : std::wstring(T(L"Enter a name (1-64 characters)."));
    };
    if (!prompt_dialog::Run(owner, options)) return false;
    result = aliases::Trim(options.text);
    return true;
}
