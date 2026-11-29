/*
 * h2list.c - a scrolling list in Heroes of Might and Magic II's own UI.
 *
 * It reuses the game's file requester, the list Load Game shows (class
 * ctor 0x40BD50). That requester lists files, so each item becomes an empty
 * file "<item>.GMC" in a temp folder of our own. In "load" mode (2) it only
 * reads the names (FindFirstFile), sorts them, and copies the chosen one to
 * 0x5240B0 (the game's current save name, which we put back afterwards).
 * On OKAY it reads the number of humans from the extension's last character
 * (.GM4 = 4) and asks about computer players if that differs; campaign saves
 * (.GMC) skip that check, hence the extension.
 *
 * Only for the GOG HEROES2W.EXE: the code at every address is checked first.
 */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "h2list.h"
#include "seh.h"

#define H2_GAME_HWND      0x005136E8
#define H2_CURSOR_OBJ     0x00523100
#define H2_SCREEN_OBJ     0x00523EE4
#define H2_CURSOR_MODE    0x004F19B0    /* 0 = mono: plain Windows cursor */
#define H2_IAT_SHOWCURSOR 0x00539688    /* the game's import of ShowCursor */
#define H2_REQ_CTOR       0x0040BD50    /* thiscall(x, y, mode, pattern, dir, pattern) */
#define H2_REQ_SIZE       0x42F
#define H2_REQ_SEL        0x41A         /* selected index */
#define H2_REQ_COUNT      0x412
#define H2_REQ_NAMES      0x29E         /* entries of 351 bytes, name first */
#define H2_REQ_ENTRY      351
#define H2_WINMGR         0x00524A5C    /* window manager; run(obj) at 0x4D17A0 -> button id */
#define H2_WIN_RUN        0x004D17A0
#define H2_NEW            0x004DE5F0    /* operator new (cdecl) */
#define H2_DELETE         0x004DE600    /* operator delete (cdecl) */
#define H2_SAVENAME       0x005240B0
#define H2_TITLE_LOAD     0x004EDF04    /* Load Game's list title in .data, 14 bytes */
#define H2_OKAY           0x7802
#define H2_MAX_ITEMS      64
#define H2_MSGBOX         0x00439960    /* __fastcall(text, type, 8 more); type 1 = OKAY */

typedef void  (__fastcall *H2MSGBOXPROC)(const char*, int, int, int, int, int, int, int, int, int);

typedef void* (__fastcall *H2REQCTOR)(void* self, void* edx, int x, int y, int mode,
                                      const char* pattern, const char* dir, const char* pattern2);
typedef int   (__fastcall *H2WINRUN)(void* mgr, void* edx, void* obj);
typedef void* (__cdecl *H2NEWPROC)(size_t);
typedef void  (__cdecl *H2DELPROC)(void*);
typedef int   (WINAPI *H2SHOWCURSORPROC)(BOOL);

static void nolog(const char* fmt, ...) { (void)fmt; }

#ifndef _MSC_VER
/* ---- SEH_TRY for GCC (seh.h) ---------------------------------------------
   A vectored exception handler sees a crash before anything else. If the
   crashing thread is inside an SEH_TRY block, it jumps back to that block's
   SEH_EXCEPT part, and the thread's SEH chain (which the crash may have
   left deeper inside the game's frames) is put back as it was. */
#if defined(__GNUC__) && !defined(__clang__)
#define SEH_THREAD __thread
#else
#define SEH_THREAD __declspec(thread)
#endif
static SEH_THREAD SEHFRAME* t_seh_top;

static LONG CALLBACK seh_handler(EXCEPTION_POINTERS* e)
{
    SEHFRAME* f = t_seh_top;
    switch (e->ExceptionRecord->ExceptionCode)
    {
    case EXCEPTION_ACCESS_VIOLATION:
    case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_PRIV_INSTRUCTION:
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case EXCEPTION_DATATYPE_MISALIGNMENT:
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
    case EXCEPTION_IN_PAGE_ERROR:
        if (f)
            __builtin_longjmp(f->jb, 1);
        break;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void seh_enter(SEHFRAME* f)
{
    f->seh_list = ((NT_TIB*)NtCurrentTeb())->ExceptionList;
    f->prev = t_seh_top;
    t_seh_top = f;
    f->veh = AddVectoredExceptionHandler(1, seh_handler);
}

void seh_leave(SEHFRAME* f)
{
    ((NT_TIB*)NtCurrentTeb())->ExceptionList = f->seh_list;
    if (f->veh)
        RemoveVectoredExceptionHandler(f->veh);
    t_seh_top = f->prev;
}
#endif

unsigned __int64 h2_hash(const void* addr, size_t n)
{
    volatile unsigned __int64 h = 0xCBF29CE484222325ull;
    SEH_TRY
        const BYTE* p = addr;
        while (n--)
        {
            h ^= *p++;
            h *= 0x100000001B3ull;
        }
    SEH_EXCEPT
        return 0;
    SEH_END
    return h;
}

static BOOL code_ok(void)
{
    static int checked, ok;
    if (!checked)
    {
        char path[MAX_PATH] = { 0 };
        const char* name;
        GetModuleFileNameA(NULL, path, sizeof(path));
        name = strrchr(path, '\\');
        name = name ? name + 1 : path;
        checked = 1;
        ok = !_stricmp(name, "HEROES2W.EXE") && GetModuleHandleA(NULL) == (HMODULE)0x00400000 &&
             h2_hash((void*)H2_REQ_CTOR, 12) == 0x7F7099547DD57F48ull &&
             h2_hash((void*)H2_WIN_RUN, 9) == 0x19F03E08352FA7D7ull &&
             h2_hash((void*)H2_TITLE_LOAD, 14) == 0x7E4153BDBB652C5Eull;
    }
    return ok;
}

BOOL h2list_available(H2LOGFN log)
{
    volatile BOOL ok = FALSE;
    if (!log) log = nolog;
    if (!code_ok())
        return FALSE;
    SEH_TRY
        HWND game = *(HWND*)H2_GAME_HWND;
        ok = *(void**)H2_CURSOR_OBJ && *(void**)H2_SCREEN_OBJ && *(void**)H2_WINMGR &&
             game && IsWindow(game) && GetWindowThreadProcessId(game, NULL) == GetCurrentThreadId();
    SEH_EXCEPT
        ok = FALSE;
    SEH_END
    if (!ok)
        log("h2list: the game's list can't be shown here (thread %lu)", GetCurrentThreadId());
    return ok;
}

/* item -> file name: no \ / : * ? " < > | */
static void file_name(const char* in, char* out, size_t size)
{
    size_t n = 0;
    for (; *in && n + 1 < size; in++)
        out[n++] = strchr("\\/:*?\"<>|", *in) ? '-' : *in;
    out[n] = 0;
}

static void clear_dir(const char* dir)
{
    char path[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    snprintf(path, sizeof(path), "%s*.GMC", dir);
    if ((h = FindFirstFileA(path, &fd)) == INVALID_HANDLE_VALUE)
        return;
    do
    {
        snprintf(path, sizeof(path), "%s%s", dir, fd.cFileName);
        DeleteFileA(path);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

int h2list_choose(const char* title, const char* const* items, int n, int initial, H2LOGFN log)
{
    static char names[H2_MAX_ITEMS][112];
    char dir[MAX_PATH], path[MAX_PATH], saved[260], old_title[14], new_title[14];
    int made = 0, shown = 0;
    volatile int result = H2LIST_UNAVAILABLE;
    BYTE* req;

    if (!log) log = nolog;
    if (n <= 0 || !h2list_available(log))
        return H2LIST_UNAVAILABLE;
    if (n > H2_MAX_ITEMS)
        n = H2_MAX_ITEMS;

    /* our own folder, per process: one empty file per item */
    GetTempPathA(sizeof(dir), dir);
    snprintf(dir + strlen(dir), sizeof(dir) - strlen(dir), "dpwebsp-list-%lu\\", GetCurrentProcessId());
    CreateDirectoryA(dir, NULL);
    clear_dir(dir);
    for (int i = 0; i < n; i++)
    {
        HANDLE fh;
        file_name(items[i], names[i], sizeof(names[i]));
        snprintf(path, sizeof(path), "%s%s.GMC", dir, names[i]);
        fh = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (fh == INVALID_HANDLE_VALUE)
        {
            log("h2list: cannot list \"%s\" (error %lu)", items[i], GetLastError());
            names[i][0] = 0;
            continue;
        }
        CloseHandle(fh);
        made++;
    }
    if (!made)
    {
        RemoveDirectoryA(dir);
        return H2LIST_UNAVAILABLE;
    }

    /* mono cursor mode: the game may have hidden the Windows cursor */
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
    }

    snprintf(saved, sizeof(saved), "%s", (const char*)H2_SAVENAME);
    memcpy(old_title, (void*)H2_TITLE_LOAD, sizeof(old_title));
    memset(new_title, 0, sizeof(new_title));
    snprintf(new_title, sizeof(new_title), "%s", title);
    SEH_TRY
        memcpy((void*)H2_TITLE_LOAD, new_title, sizeof(new_title));
        req = ((H2NEWPROC)H2_NEW)(H2_REQ_SIZE);
        if (req)
        {
            int id, sel = H2LIST_CANCELLED;
            ((H2REQCTOR)H2_REQ_CTOR)(req, NULL, 0xC8, 0x3A, 2, "*.GMC", dir, "*.GMC");
            /* the entries are sorted by name: find where ours went */
            if (initial >= 0 && initial < n && names[initial][0])
                for (int e = 0; e < *(int*)(req + H2_REQ_COUNT); e++)
                    if (!_stricmp(*(char**)(req + H2_REQ_NAMES) + e * H2_REQ_ENTRY, names[initial]))
                        *(int*)(req + H2_REQ_SEL) = e;
            id = ((H2WINRUN)H2_WIN_RUN)(*(void**)H2_WINMGR, NULL, req);
            if (id == H2_OKAY)
            {
                const char* got = (const char*)H2_SAVENAME;
                for (int k = 0; k < n && sel < 0; k++)
                {
                    size_t len = strlen(names[k]);
                    if (len && !_strnicmp(got, names[k], len) && (got[len] == 0 || got[len] == '.'))
                        sel = k;
                }
            }
            log("h2list: \"%s\" -> button 0x%X, \"%s\" = item %d", title, id, (const char*)H2_SAVENAME, sel);
            ((H2DELPROC)H2_DELETE)(req);
            result = sel;
        }
    SEH_EXCEPT
        log("h2list: exception in the game's list");
        result = H2LIST_UNAVAILABLE;
    SEH_END
    memcpy((void*)H2_TITLE_LOAD, old_title, sizeof(old_title));
    strcpy((char*)H2_SAVENAME, saved);

    while (shown-- > 0)
        (*(H2SHOWCURSORPROC*)H2_IAT_SHOWCURSOR)(FALSE);
    clear_dir(dir);
    RemoveDirectoryA(dir);
    return result;
}

/* Show the Windows cursor in mono mode (the game may have hidden it); returns
   how many ShowCursor(TRUE) calls to undo. */
static int cursor_show(void)
{
    int shown = 0;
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
    }
    return shown;
}

BOOL h2ui_message(const char* text, H2LOGFN log)
{
    static char buf[1024];             /* the game may keep or change the text */
    volatile BOOL ok = FALSE;
    int shown;
    if (!log) log = nolog;
    if (!h2list_available(log))
        return FALSE;
    if (h2_hash((void*)H2_MSGBOX, 9) != 0xC8F8BEDA50B72AF5ull)
        return FALSE;
    snprintf(buf, sizeof(buf), "%s", text);
    shown = cursor_show();
    SEH_TRY
        ((H2MSGBOXPROC)H2_MSGBOX)(buf, 1, -1, -1, -1, 0, -1, 0, -1, 0);
        ok = TRUE;
    SEH_EXCEPT
        log("h2ui: exception in the game's message box");
    SEH_END
    while (shown-- > 0)
        (*(H2SHOWCURSORPROC*)H2_IAT_SHOWCURSOR)(FALSE);
    return ok;
}
