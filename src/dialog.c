/*
 * dialog.c - asks a guest for the server to join, the first time the game
 * searches for sessions: in HoMM2's own text box (InGameDialog, the GOG
 * HEROES2W.EXE only), otherwise in a "Join a network game" window on top of
 * the game. "LAN" or nothing = search the local network.
 */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "common.h"
#include "resource.h"
#include "h2list.h"

typedef struct { char* addr; int len; } JOINCTX;

/* The game's main window: the largest visible top-level window of this process. */
static BOOL CALLBACK find_game_window(HWND w, LPARAM lp)
{
    DWORD pid;
    RECT r;
    HWND* best = (HWND*)lp;
    GetWindowThreadProcessId(w, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(w) || GetWindow(w, GW_OWNER))
        return TRUE;
    GetWindowRect(w, &r);
    if (!*best)
        *best = w;
    else
    {
        RECT b;
        GetWindowRect(*best, &b);
        if ((r.right - r.left) * (r.bottom - r.top) > (b.right - b.left) * (b.bottom - b.top))
            *best = w;
    }
    return TRUE;
}

static INT_PTR CALLBACK join_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    JOINCTX* c = (JOINCTX*)GetWindowLongPtrA(dlg, DWLP_USER);
    switch (msg)
    {
    case WM_INITDIALOG:
    {
        HWND owner = GetWindow(dlg, GW_OWNER);
        SetWindowLongPtrA(dlg, DWLP_USER, lp);
        c = (JOINCTX*)lp;
        SetDlgItemTextA(dlg, IDC_ADDR, c->addr);
        /* Centre over the game and stay above it (it may be fullscreen). */
        if (owner)
        {
            RECT o, d;
            GetWindowRect(owner, &o);
            GetWindowRect(dlg, &d);
            SetWindowPos(dlg, HWND_TOPMOST,
                         o.left + ((o.right - o.left) - (d.right - d.left)) / 2,
                         o.top + ((o.bottom - o.top) - (d.bottom - d.top)) / 2,
                         0, 0, SWP_NOSIZE);
        }
        else
            SetWindowPos(dlg, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        SetForegroundWindow(dlg);
        SetFocus(GetDlgItem(dlg, IDC_ADDR));
        SendDlgItemMessageA(dlg, IDC_ADDR, EM_SETSEL, 0, -1);
        return FALSE;   /* we set the focus ourselves */
    }
    case WM_SETCURSOR:
        SetCursor(LoadCursor(NULL, IDC_ARROW));
        SetWindowLongPtrA(dlg, DWLP_MSGRESULT, TRUE);
        return TRUE;
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK)
        {
            GetDlgItemTextA(dlg, IDC_ADDR, c->addr, c->len);
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if (LOWORD(wp) == IDCANCEL)
        {
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

/* Cursor calls go straight to user32: cnc-ddraw (and similar wrappers) may
   hook the game's ShowCursor/ClipCursor/SetCursor, and our changes must
   neither be swallowed by those hooks nor confuse their bookkeeping. */
typedef int     (WINAPI *PShowCursor)(BOOL);
typedef BOOL    (WINAPI *PClipCursor)(const RECT*);
typedef BOOL    (WINAPI *PGetClipCursor)(LPRECT);
typedef HCURSOR (WINAPI *PSetCursor)(HCURSOR);
typedef HCURSOR (WINAPI *PGetCursor)(void);

/* ---- Heroes of Might and Magic II: the game's own text box ------------------
   HEROES2W.EXE (GOG build) has one text-entry dialog, used for "Enter the host
   IP address.", the high score name, save names etc. It is drawn by the game
   itself, so it looks right and works in fullscreen without freeing the mouse.

   void __fastcall prompt(const char* text,   // ecx: message shown
                          char* buf,          // edx: receives the input
                          int max_len,        // buffer size incl. the 0
                          const char* initial,// starting text (NULL = "")
                          int okay_button,    // 1 = show the OKAY button
                          int flag);          // 0 = mode used with OKAY (see below)

   The edit field writes straight into buf. Enter (with text) or OKAY closes
   the box; there is no Cancel (the game hides its CANCEL button, id 0x7801,
   in this dialog). Button ids as in the game's message boxes:
   0x7801 CANCEL, 0x7802 OKAY, 0x7805/0x7806 YES/NO.

   The only game call that shows OKAY (the network player name, 0x46D71E)
   passes okay_button=1, flag=0; with flag=1 OKAY is drawn but can't be
   clicked, so we do the same as that call. */
#define H2_PROMPT        0x004CAEF0
#define H2_GAME_HWND     0x005136E8   /* HWND of the game window      */
#define H2_CURSOR_OBJ    0x00523100   /* cursor object (UI is set up) */
#define H2_SCREEN_OBJ    0x00523EE4   /* screen object                */
#define H2_MAX_LEN       40           /* longest any game caller uses */
#define H2_CURSOR_MODE   0x004F19B0   /* 1 = colour (drawn by the game), 0 = mono (Windows cursor) */
#define H2_IAT_SHOWCURSOR 0x00539688  /* the game's import of user32!ShowCursor */

typedef int (WINAPI *H2SHOWCURSORPROC)(BOOL);

typedef void (__fastcall *H2PROMPTPROC)(const char*, char*, int, const char*, int, int);

static BOOL h2_prompt_usable(void)
{
    char path[MAX_PATH] = { 0 };
    const char* name;
    HWND game;
    BOOL ok = FALSE;

    GetModuleFileNameA(NULL, path, sizeof(path));
    name = strrchr(path, '\\');
    name = name ? name + 1 : path;
    if (_stricmp(name, "HEROES2W.EXE") != 0 || GetModuleHandleA(NULL) != (HMODULE)0x00400000)
        return FALSE;

    __try
    {
        game = *(HWND*)H2_GAME_HWND;
        ok = h2_hash((void*)H2_PROMPT, 11) == 0x8B0E7FA4BB53417Eull &&
             *(void**)H2_CURSOR_OBJ != NULL &&
             *(void**)H2_SCREEN_OBJ != NULL &&
             game && IsWindow(game) &&
             /* the dialog runs the game's own message/redraw loop */
             GetWindowThreadProcessId(game, NULL) == GetCurrentThreadId();
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        ok = FALSE;
    }
    if (!ok)
        LOG("dialog: HoMM2 text box not usable here (thread %lu), using the window", GetCurrentThreadId());
    return ok;
}

/* Returns -1 = not available (use the window), 1 = OK (the box has no Cancel). */
static int h2_join_prompt(char* addr, int addrlen)
{
    char buf[H2_MAX_LEN + 8];
    char initial[H2_MAX_LEN];
    char* s;
    char* e;
    int shown = 0;

    if (!GetPrivateProfileIntA("dpwebsp", "InGameDialog", 1, g_ini) || !h2_prompt_usable())
        return -1;

    snprintf(initial, sizeof(initial), "%s", addr[0] ? addr : "LAN");

    /* In mono mode the game shows/hides its cursor with plain ShowCursor()
       (0x4CE9D0 / 0x4CEA00), and it hides it while searching for games - the
       text box only un-hides the colour cursor. Show it the way the game
       does: through the game's own import, so a ShowCursor hook such as
       cnc-ddraw's keeps its count right. Undone after the box closes. */
    if (*(int*)H2_CURSOR_MODE == 0)
    {
        H2SHOWCURSORPROC show = *(H2SHOWCURSORPROC*)H2_IAT_SHOWCURSOR;
        int count = show(TRUE);
        shown = 1;
        while (count < 0 && shown < 32)
        {
            count = show(TRUE);
            shown++;
        }
        LOG("dialog: mono cursor shown (%d call%s)", shown, shown == 1 ? "" : "s");
    }

    memset(buf, 0, sizeof(buf));
    LOG("dialog: using the HoMM2 text box (initial \"%s\")", initial);
    ((H2PROMPTPROC)H2_PROMPT)(
        "Enter the server address (name or IP, optionally :port), or LAN to search the local network.",
        buf, H2_MAX_LEN, initial, 1, 0);
    buf[H2_MAX_LEN - 1] = 0;

    if (shown)
    {
        H2SHOWCURSORPROC show = *(H2SHOWCURSORPROC*)H2_IAT_SHOWCURSOR;
        while (shown-- > 0)
            show(FALSE);
    }

    /* trim spaces; LAN (or nothing) = search the local network */
    for (s = buf; *s == ' '; s++);
    e = s + strlen(s);
    while (e > s && e[-1] == ' ') *--e = 0;
    if (!_stricmp(s, "LAN") || !strcmp(s, "*"))
        s = "";

    snprintf(addr, addrlen, "%s", s);
    LOG("dialog: HoMM2 text box -> \"%s\"", addr);
    return 1;
}

BOOL join_dialog(char* addr, int addrlen)
{
    JOINCTX c = { addr, addrlen };
    HWND owner = NULL;
    char last[256];
    INT_PTR r;
    RECT clip;
    BOOL clipped;
    int shown = 0, count;
    HCURSOR old_cursor;
    HMODULE u32 = GetModuleHandleA("user32.dll");
    PShowCursor    pShowCursor    = (PShowCursor)(void*)GetProcAddress(u32, "ShowCursor");
    PClipCursor    pClipCursor    = (PClipCursor)(void*)GetProcAddress(u32, "ClipCursor");
    PGetClipCursor pGetClipCursor = (PGetClipCursor)(void*)GetProcAddress(u32, "GetClipCursor");
    PSetCursor     pSetCursor     = (PSetCursor)(void*)GetProcAddress(u32, "SetCursor");
    PGetCursor     pGetCursor     = (PGetCursor)(void*)GetProcAddress(u32, "GetCursor");

    /* Start from what was typed last time. */
    GetPrivateProfileStringA("dpwebsp", "LastJoin", "", last, sizeof(last), g_ini);
    if (!addr[0])
        snprintf(addr, addrlen, "%s", last);

    /* HoMM2: ask in the game's own text box when possible */
    switch (h2_join_prompt(addr, addrlen))
    {
    case 0:
        return FALSE;
    case 1:
        WritePrivateProfileStringA("dpwebsp", "LastJoin", addr, g_ini);
        return TRUE;
    }

    EnumWindows(find_game_window, (LPARAM)&owner);

    /* Free the mouse, make the Windows cursor visible (the game may have
       hidden it several times over), remember what to put back. */
    old_cursor = pGetCursor();
    clipped = pGetClipCursor(&clip);
    pClipCursor(NULL);
    count = pShowCursor(TRUE);
    shown = 1;
    while (count < 0 && shown < 32)
    {
        count = pShowCursor(TRUE);
        shown++;
    }
    pSetCursor(LoadCursor(NULL, IDC_ARROW));
    LOG("dialog: cursor shown (%d call%s), clip %s", shown, shown == 1 ? "" : "s",
        clipped ? "saved" : "none");

    r = DialogBoxParamA(g_self, MAKEINTRESOURCEA(IDD_JOIN), owner, join_proc, (LPARAM)&c);

    /* Put everything back exactly as it was. */
    while (shown-- > 0)
        pShowCursor(FALSE);
    pSetCursor(old_cursor);
    if (clipped)
        pClipCursor(&clip);
    if (owner)
    {
        POINT pt;
        SetForegroundWindow(owner);
        /* Let the game set its own cursor again. */
        GetCursorPos(&pt);
        SendMessageA(owner, WM_SETCURSOR, (WPARAM)owner, MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
        SetCursorPos(pt.x, pt.y);
    }

    if (r != IDOK)
        return FALSE;
    /* trim spaces */
    {
        char* s = addr;
        char* e;
        while (*s == ' ') s++;
        memmove(addr, s, strlen(s) + 1);
        e = addr + strlen(addr);
        while (e > addr && e[-1] == ' ') *--e = 0;
    }
    WritePrivateProfileStringA("dpwebsp", "LastJoin", addr, g_ini);
    return TRUE;
}
