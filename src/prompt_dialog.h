#pragma once
// A small modal prompt in the style of a Windows 11 content dialog: a label, one text box, an inline error
// line, and Save / Cancel in a footer. Used by the rename and taskbar-position dialogs.
#include <windows.h>

#include <functional>
#include <string>

namespace prompt_dialog {

struct Options {
    std::wstring title;  // window caption
    std::wstring label;  // above the text box
    std::wstring text;   // initial text; the entered text when Run() returns true
    int maxLength = 64;
    // Returns an empty string when the text can be saved, otherwise the message shown under the text box.
    std::function<std::wstring(const std::wstring&)> check;
};

// Shows the prompt centred on the monitor under the mouse and waits; true when the user saved.
bool Run(HWND owner, Options& options);

}  // namespace prompt_dialog
