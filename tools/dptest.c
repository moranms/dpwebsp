/*
 * dptest - check the dpwebsp service provider without the game.
 *
 *   dptest            list every DirectPlay connection type (like a game's menu)
 *   dptest load       also create a DirectPlay object on dpwebsp (runs SPInit)
 *   dptest enum       ... and search for sessions for 1 second (EnumSessions)
 *   dptest host       ... and host a session until you press Enter
 *   dptest join       ... search, join the first session found, stay until Enter
 *
 * Two-window LAN test: "dptest host" in one console, "dptest join" in another
 * (same PC or another PC on the network). Set JoinDialog = 0 in dpwebsp.ini to
 * skip the join dialog.
 *
 * Add "ipx" to use the built-in IPX provider instead, e.g. "dptest enum ipx".
 * With dpwebsp.dll copied next to dptest.exe as dpwsockx.dll, that tests the
 * game-folder takeover exactly as HoMM2 would trigger it.
 *
 * Build (x86 Developer Command Prompt):  cl /W3 dptest.c ole32.lib
 * Must be 32-bit: DirectPlay is 32-bit only.
 */
#include <windows.h>
#include <stdio.h>
#include <string.h>

static const GUID SP_GUID = { 0xE3945F72, 0x6E05, 0x41F3, { 0xAA, 0x57, 0xC4, 0xAB, 0xA3, 0xED, 0xF2, 0x65 } };
static const GUID DPSPGUID_IPX = { 0x685BC400, 0x9D2C, 0x11CF, { 0xA9, 0xCD, 0x00, 0xAA, 0x00, 0x68, 0x86, 0xE3 } };
static const GUID IID_IDirectPlay2A = { 0x9d460580, 0xa822, 0x11cf, { 0x96, 0x0c, 0x00, 0x80, 0xc7, 0x53, 0x4e, 0x82 } };
/* any fixed GUID works as an "application" for the test */
static const GUID APP_GUID = { 0x5A1C0DE5, 0x0002, 0x4D0D, { 0x90, 0x00, 0x48, 0x4F, 0x4D, 0x4D, 0x32, 0x00 } };

typedef struct
{
    DWORD dwSize, dwFlags;
    GUID  guidInstance, guidApplication;
    DWORD dwMaxPlayers, dwCurrentPlayers;
    LPSTR lpszSessionNameA, lpszPasswordA;
    DWORD dwReserved1, dwReserved2, dwUser1, dwUser2, dwUser3, dwUser4;
} DPSESSIONDESC2;

typedef BOOL (CALLBACK *ENUMDPCB)(LPGUID, LPSTR, DWORD, DWORD, LPVOID);
typedef HRESULT (WINAPI *PDirectPlayEnumerateA)(ENUMDPCB, LPVOID);
typedef HRESULT (WINAPI *PDirectPlayCreate)(LPGUID, IUnknown**, IUnknown*);
typedef BOOL (CALLBACK *ENUMSESSCB)(const DPSESSIONDESC2*, LPDWORD, DWORD, LPVOID);

/* IDirectPlay2A vtable slots (0-2 are IUnknown) */
enum { DP2_CLOSE = 4, DP2_ENUMSESSIONS = 13, DP2_OPEN = 24 };
typedef HRESULT (WINAPI *PClose)(void*);
typedef HRESULT (WINAPI *PEnumSessions)(void*, DPSESSIONDESC2*, DWORD, ENUMSESSCB, LPVOID, DWORD);
typedef HRESULT (WINAPI *POpen)(void*, DPSESSIONDESC2*, DWORD);
#define VT(obj, slot) ((*(void***)(obj))[slot])

#define DPOPEN_CREATE            0x00000002
#define DPENUMSESSIONS_AVAILABLE 0x00000001

static int g_found;
static DPSESSIONDESC2 g_first;
static int g_have_first;
#define DPOPEN_JOIN 0x00000001
typedef HRESULT (WINAPI *PCreatePlayer)(void*, DWORD*, void*, HANDLE, LPVOID, DWORD, DWORD);
enum { DP2_CREATEPLAYER = 6 };
typedef struct { DWORD dwSize, dwFlags; LPSTR lpszShortNameA, lpszLongNameA; } DPNAME;

static BOOL CALLBACK on_sp(LPGUID g, LPSTR name, DWORD major, DWORD minor, LPVOID ctx)
{
    (void)ctx;
    int ours = g && IsEqualGUID(g, &SP_GUID);
    int ipx = g && IsEqualGUID(g, &DPSPGUID_IPX);
    printf("  %s %-50s v%lu.%lu {%08lX-...}\n", ours ? "->" : ipx ? "ip" : "  ", name, major, minor, g ? g->Data1 : 0);
    g_found |= ours;
    return TRUE;
}

static BOOL CALLBACK on_session(const DPSESSIONDESC2* sd, LPDWORD timeout, DWORD flags, LPVOID ctx)
{
    (void)timeout; (void)ctx;
    if (flags & 1) /* DPESC_TIMEDOUT */
        return FALSE;
    printf("  session: %s (%lu/%lu players)\n", sd && sd->lpszSessionNameA ? sd->lpszSessionNameA : "(unnamed)",
           sd ? sd->dwCurrentPlayers : 0, sd ? sd->dwMaxPlayers : 0);
    if (sd && !g_have_first)
    {
        g_first = *sd;
        g_first.lpszSessionNameA = NULL;
        g_first.lpszPasswordA = NULL;
        g_have_first = 1;
    }
    return TRUE;
}

int main(int argc, char** argv)
{
    const char* mode = argc > 1 ? argv[1] : "list";
    int use_ipx = argc > 2 && !strcmp(argv[2], "ipx");
    const GUID* target = use_ipx ? &DPSPGUID_IPX : &SP_GUID;
    int join = !strcmp(mode, "join");
    int level = !strcmp(mode, "host") ? 3 : (join || !strcmp(mode, "enum")) ? 2 : !strcmp(mode, "load") ? 1 : 0;
    HMODULE dp;
    IUnknown* unk = NULL;
    void* dp2 = NULL;
    HRESULT hr;

    CoInitialize(NULL);
    dp = LoadLibraryA("dplayx.dll");
    if (!dp)
    {
        printf("dplayx.dll not found (error %lu).\n"
               "Turn on DirectPlay: Control Panel > Programs > Turn Windows features on or off >\n"
               "Legacy Components > DirectPlay.\n", GetLastError());
        return 1;
    }

    PDirectPlayEnumerateA enumerate = (PDirectPlayEnumerateA)GetProcAddress(dp, "DirectPlayEnumerateA");
    PDirectPlayCreate create = (PDirectPlayCreate)GetProcAddress(dp, "DirectPlayCreate");
    if (!enumerate || !create)
    {
        printf("dplayx.dll is missing DirectPlayEnumerateA/DirectPlayCreate.\n");
        return 1;
    }

    printf("DirectPlay connection types:\n");
    hr = enumerate(on_sp, NULL);
    printf("DirectPlayEnumerateA -> 0x%08lX\n", hr);
    if (!g_found && !use_ipx)
    {
        printf("\ndpwebsp is NOT registered. Run, as administrator:\n"
               "  C:\\Windows\\SysWOW64\\regsvr32.exe <full path>\\dpwebsp.dll\n");
        return 2;
    }
    if (g_found)
        printf("dpwebsp is registered under its own GUID.\n");
    if (level < 1)
        return 0;

    hr = create((LPGUID)target, &unk, NULL);
    printf("DirectPlayCreate(%s) -> 0x%08lX  (SPInit should now be in dpwebsp.log)\n",
           use_ipx ? "IPX" : "dpwebsp", hr);
    if (FAILED(hr) || !unk)
        return 3;

    hr = unk->lpVtbl->QueryInterface(unk, &IID_IDirectPlay2A, &dp2);
    printf("QueryInterface(IDirectPlay2A) -> 0x%08lX\n", hr);

    if (SUCCEEDED(hr) && level == 2)   /* enum and join only; hosting does not search */
    {
        DPSESSIONDESC2 sd = { sizeof(sd) };
        sd.guidApplication = APP_GUID;
        hr = ((PEnumSessions)VT(dp2, DP2_ENUMSESSIONS))(dp2, &sd, 1500, on_session, NULL, DPENUMSESSIONS_AVAILABLE);
        printf("EnumSessions -> 0x%08lX, %s\n", hr, g_have_first ? "found a session" : "no sessions found");
    }

    if (SUCCEEDED(hr) && join)
    {
        if (!g_have_first)
            printf("nothing to join. Is \"dptest host\" running, and the firewall allowing it?\n");
        else
        {
            DPNAME name = { sizeof(name), 0, "dptest guest", NULL };
            DWORD id = 0;
            g_first.dwSize = sizeof(g_first);
            hr = ((POpen)VT(dp2, DP2_OPEN))(dp2, &g_first, DPOPEN_JOIN);
            printf("Open(DPOPEN_JOIN) -> 0x%08lX\n", hr);
            if (SUCCEEDED(hr))
            {
                hr = ((PCreatePlayer)VT(dp2, DP2_CREATEPLAYER))(dp2, &id, &name, NULL, NULL, 0, 0);
                printf("CreatePlayer -> 0x%08lX (id %lu)\nJoined. Press Enter to leave.\n", hr, id);
                getchar();
                ((PClose)VT(dp2, DP2_CLOSE))(dp2);
            }
        }
    }

    if (SUCCEEDED(hr) && level >= 3)
    {
        DPSESSIONDESC2 sd = { sizeof(sd) };
        sd.guidApplication = APP_GUID;
        sd.dwMaxPlayers = 6;
        sd.lpszSessionNameA = "dptest session";
        hr = ((POpen)VT(dp2, DP2_OPEN))(dp2, &sd, DPOPEN_CREATE);
        printf("Open(DPOPEN_CREATE) -> 0x%08lX\n", hr);
        if (SUCCEEDED(hr))
        {
            DPNAME name = { sizeof(name), 0, "dptest host", NULL };
            DWORD id = 0;
            hr = ((PCreatePlayer)VT(dp2, DP2_CREATEPLAYER))(dp2, &id, &name, NULL, NULL, 0, 0);
            printf("CreatePlayer -> 0x%08lX (id %lu)\nHosting. Press Enter to stop.\n", hr, id);
            getchar();
            hr = ((PClose)VT(dp2, DP2_CLOSE))(dp2);
            printf("Close -> 0x%08lX\n", hr);
        }
    }

    if (dp2)
        ((IUnknown*)dp2)->lpVtbl->Release((IUnknown*)dp2);
    unk->lpVtbl->Release(unk);
    printf("done.\n");
    return 0;
}
