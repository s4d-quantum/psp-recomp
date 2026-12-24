/* The slot list of the save dialog as a Windows dialog; see save_dialog_win.h. */

#include "save_dialog_win.h"

#include "platform.h"
#include "save_host.h"

#include <stdio.h>
#include <string.h>
#include <windows.h>

#ifndef SR_GAME_TITLE
#define SR_GAME_TITLE "PSP Recomp"
#endif

#define IDC_SLOTS 1001
#define IDC_DETAIL 1002
#define ARM_TIMER 1u
#define ARM_CHECK_MS 50u

/* Results of the dialog function; -1 and 0 are Windows' own for a failure. */
enum { RESULT_CANCELLED = 1, RESULT_FAILED, RESULT_FIRST_ENTRY };

#define CLIENT_WIDTH 480
#define CLIENT_HEIGHT 366

typedef struct SaveDialog {
    const SrSavePicker *picker;
    int armed; /* Enter was let go since the dialog opened */
} SaveDialog;

#pragma pack(push, 2)
typedef struct EmptyDialogTemplate {
    DLGTEMPLATE dialog;
    WORD menu;
    WORD window_class;
    WCHAR title;
} EmptyDialogTemplate;
#pragma pack(pop)

static const wchar_t *action(const SrSavePicker *picker) {
    switch (picker->kind) {
    case SR_SAVE_PICKER_SAVE: return L"Save";
    case SR_SAVE_PICKER_DELETE: return L"Delete";
    default: return L"Load";
    }
}

/* What does not fit is cut off. */
static void to_wide(const char *text, wchar_t *out, int size) {
    memset(out, 0, (size_t)size * sizeof(*out));
    if (!MultiByteToWideChar(CP_UTF8, 0, text, -1, out, size)) out[size - 1] = 0;
}

static HWND add_control(
    HWND dialog, const wchar_t *class_name, const wchar_t *text, DWORD style,
    int x, int y, int width, int height, int identifier) {
    HWND control = CreateWindowExW(
        0, class_name, text, WS_CHILD | WS_VISIBLE | style, x, y, width, height, dialog,
        (HMENU)(INT_PTR)identifier, GetModuleHandleW(NULL), NULL);
    if (control)
        SendMessageW(control, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
    return control;
}

static int selected_entry(HWND dialog) {
    HWND list = GetDlgItem(dialog, IDC_SLOTS);
    LRESULT row = SendMessageW(list, LB_GETCURSEL, 0, 0);
    return row == LB_ERR ? -1 : (int)SendMessageW(list, LB_GETITEMDATA, (WPARAM)row, 0);
}

static void show_detail(HWND dialog, const SrSavePicker *picker) {
    int index = selected_entry(dialog);
    wchar_t text[sizeof(picker->entries[0].detail)];
    to_wide(index >= 0 ? picker->entries[index].detail : "", text, sizeof(text) / sizeof(text[0]));
    SetDlgItemTextW(dialog, IDC_DETAIL, text);
}

static int add_rows(HWND list, const SrSavePicker *picker) {
    for (int i = 0; i < picker->count; i++) {
        const SrSavePickerEntry *entry = &picker->entries[i];
        char line[256], date[32] = "";
        wchar_t wide[256];
        if (!sr_save_picker_can_choose(picker, i)) continue;
        if (entry->exists) sr_save_host_date(entry->modified, date, sizeof(date));
        snprintf(line, sizeof(line), "%s\t%s\t%s", entry->name,
                 entry->exists ? date : "(empty)", entry->exists ? entry->title : "");
        to_wide(line, wide, sizeof(wide) / sizeof(wide[0]));
        LRESULT row = SendMessageW(list, LB_ADDSTRING, 0, (LPARAM)wide);
        if (row == LB_ERR || row == LB_ERRSPACE) return 0;
        SendMessageW(list, LB_SETITEMDATA, (WPARAM)row, (LPARAM)i);
        if (i == picker->cursor) SendMessageW(list, LB_SETCURSEL, (WPARAM)row, 0);
    }
    if (SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR) SendMessageW(list, LB_SETCURSEL, 0, 0);
    return 1;
}

static int build(HWND dialog, const SrSavePicker *picker) {
    static const int tabs[] = {40, 130}; /* dialog units */
    RECT bounds = {0, 0, CLIENT_WIDTH, CLIENT_HEIGHT};
    wchar_t text[64];
    AdjustWindowRectEx(
        &bounds, (DWORD)GetWindowLongPtrW(dialog, GWL_STYLE), FALSE,
        (DWORD)GetWindowLongPtrW(dialog, GWL_EXSTYLE));
    int width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
    SetWindowPos(
        dialog, NULL, (GetSystemMetrics(SM_CXSCREEN) - width) / 2,
        (GetSystemMetrics(SM_CYSCREEN) - height) / 2, width, height, SWP_NOZORDER);
    SetWindowTextW(dialog, L"" SR_GAME_TITLE);

    _snwprintf(text, sizeof(text) / sizeof(text[0]), L"%ls: choose a slot.", action(picker));
    add_control(dialog, L"STATIC", text, 0, 16, 14, 448, 18, 0);
    HWND list = add_control(
        dialog, L"LISTBOX", L"",
        WS_TABSTOP | WS_BORDER | WS_VSCROLL | LBS_NOTIFY | LBS_USETABSTOPS,
        16, 36, 448, 196, IDC_SLOTS);
    if (!list) return 0;
    SendMessageW(list, LB_SETTABSTOPS, sizeof(tabs) / sizeof(tabs[0]), (LPARAM)tabs);
    if (!add_rows(list, picker)) return 0;
    add_control(dialog, L"STATIC", L"", SS_NOPREFIX, 16, 240, 448, 76, IDC_DETAIL);
    add_control(
        dialog, L"BUTTON", action(picker), WS_TABSTOP | BS_DEFPUSHBUTTON, 298, 326, 80, 27, IDOK);
    add_control(
        dialog, L"BUTTON", L"Cancel", WS_TABSTOP | BS_PUSHBUTTON, 384, 326, 80, 27, IDCANCEL);
    show_detail(dialog, picker);
    SetFocus(list);
    return 1;
}

static int confirmed(HWND dialog, const SrSavePicker *picker, int index) {
    const SrSavePickerEntry *entry = &picker->entries[index];
    wchar_t text[128], name[sizeof(entry->name)];
    if (picker->kind == SR_SAVE_PICKER_LOAD || !entry->exists) return 1;
    to_wide(entry->name, name, sizeof(name) / sizeof(name[0]));
    _snwprintf(text, sizeof(text) / sizeof(text[0]),
               picker->kind == SR_SAVE_PICKER_SAVE ? L"Overwrite the save in slot %ls?"
                                                   : L"Delete the save in slot %ls?", name);
    return MessageBoxW(
               dialog, text, L"" SR_GAME_TITLE,
               MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES;
}

static INT_PTR CALLBACK dialog_proc(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam) {
    SaveDialog *state = (SaveDialog *)GetWindowLongPtrW(dialog, GWLP_USERDATA);
    if (message == WM_INITDIALOG) {
        state = (SaveDialog *)lparam;
        SetWindowLongPtrW(dialog, GWLP_USERDATA, (LONG_PTR)state);
        if (!build(dialog, state->picker)) {
            EndDialog(dialog, RESULT_FAILED);
            return TRUE;
        }
        /* The key press that opened the dialog in the game must not also answer it. */
        if (!SetTimer(dialog, ARM_TIMER, ARM_CHECK_MS, NULL)) state->armed = 1;
        return FALSE; /* the focus is set */
    }
    if (!state) return FALSE;
    if (message == WM_TIMER && wparam == ARM_TIMER) {
        if (GetAsyncKeyState(VK_RETURN) & 0x8000) return TRUE;
        state->armed = 1;
        KillTimer(dialog, ARM_TIMER);
        return TRUE;
    }
    if (message == WM_CLOSE) {
        EndDialog(dialog, RESULT_CANCELLED);
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;
    if (LOWORD(wparam) == IDC_SLOTS && HIWORD(wparam) == LBN_SELCHANGE) {
        show_detail(dialog, state->picker);
        return TRUE;
    }
    if (LOWORD(wparam) == IDOK ||
        (LOWORD(wparam) == IDC_SLOTS && HIWORD(wparam) == LBN_DBLCLK)) {
        int index = selected_entry(dialog);
        if (state->armed && index >= 0 && confirmed(dialog, state->picker, index))
            EndDialog(dialog, RESULT_FIRST_ENTRY + index);
        return TRUE;
    }
    if (LOWORD(wparam) == IDCANCEL) {
        EndDialog(dialog, RESULT_CANCELLED);
        return TRUE;
    }
    return FALSE;
}

int sr_save_dialog_show(const SrSavePicker *picker) {
    SaveDialog state = {picker, 0};
    union {
        EmptyDialogTemplate box;
        DWORD align; /* Windows wants it so; the packed struct is not */
    } empty;
    int choices = 0;
    for (int i = 0; i < picker->count; i++) choices += sr_save_picker_can_choose(picker, i);
    if (!choices) return SR_SAVE_DIALOG_UNAVAILABLE;
    memset(&empty, 0, sizeof(empty));
    empty.box.dialog.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFOREGROUND;
    INT_PTR result = DialogBoxIndirectParamW(
        GetModuleHandleW(NULL), &empty.box.dialog, GetActiveWindow(), dialog_proc,
        (LPARAM)&state);
    if (result >= RESULT_FIRST_ENTRY) return (int)(result - RESULT_FIRST_ENTRY);
    return result == RESULT_CANCELLED ? SR_SAVE_DIALOG_CANCELLED : SR_SAVE_DIALOG_UNAVAILABLE;
}
