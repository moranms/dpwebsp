/*
 * dpproxy - logging stand-in for DirectPlay itself (dplayx.dll / dplay.dll).
 *
 * Copy it into the game folder as dplayx.dll AND dplay.dll (the build makes
 * both). The game loads it instead of Windows' DirectPlay; it loads the real
 * <system>\dplayx.dll, forwards every call, and writes dpproxy.log with each
 * call's arguments and result. The DirectPlay 1 interface (IDirectPlay) that
 * DirectPlayCreate returns is wrapped method by method.
 *
 * Purpose: find which call returns DPERR_INVALIDPARAMS in HoMM2's
 * dpnetwin.cpp, and which dpwsockx.dll DirectPlay actually loads.
 *
 * Build: Win32 (x86) only.
 */
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <intrin.h>
#include "h2list.h"

#pragma intrinsic(_ReturnAddress)

/* case-insensitive strstr */
static const char* StrStrIA_(const char* hay, const char* needle)
{
    size_t n = strlen(needle);
    for (; *hay; hay++)
        if (!_strnicmp(hay, needle, n))
            return hay;
    return NULL;
}

/* ---- logging ---------------------------------------------------------- */

static HMODULE          g_self, g_real;
static char             g_dir[MAX_PATH];
static CRITICAL_SECTION g_cs;
static FILE*            g_log;

static void LOG(const char* fmt, ...)
{
    va_list ap;
    EnterCriticalSection(&g_cs);
    if (!g_log)
    {
        char path[MAX_PATH];
        snprintf(path, sizeof(path), "%sdpproxy.log", g_dir);
        g_log = fopen(path, "a");
    }
    if (g_log)
    {
        fprintf(g_log, "[%10lu] [%5lu] ", GetTickCount(), GetCurrentThreadId());
        va_start(ap, fmt);
        vfprintf(g_log, fmt, ap);
        va_end(ap);
        fputc('\n', g_log);
        fflush(g_log);
    }
    LeaveCriticalSection(&g_cs);
}

static void HEX(const char* label, const void* data, DWORD size)
{
    const unsigned char* p = data;
    char line[16 * 3 + 1];
    DWORD n = size > 256 ? 256 : size;
    if (!p)
        return;
    for (DWORD off = 0; off < n; off += 16)
    {
        int len = 0;
        for (DWORD i = off; i < off + 16 && i < n; i++)
            len += snprintf(line + len, sizeof(line) - len, "%02X ", p[i]);
        LOG("    %s+%04lX: %s", label, off, line);
    }
}

static const char* GUIDS(const GUID* g, char* buf)
{
    if (!g) return "(null)";
    sprintf(buf, "{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
            g->Data1, g->Data2, g->Data3, g->Data4[0], g->Data4[1], g->Data4[2],
            g->Data4[3], g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
    return buf;
}

static const char* ERRS(HRESULT hr)
{
    static char buf[32];
    switch ((DWORD)hr)
    {
    case 0x00000000: return "DP_OK";
    case 0x80004005: return "DPERR_GENERIC";
    case 0x80070057: return "DPERR_INVALIDPARAMS";
    case 0x8007000E: return "DPERR_OUTOFMEMORY";
    case 0x80004001: return "DPERR_UNSUPPORTED";
    case 0x80004002: return "DPERR_NOINTERFACE";
    case 0x8000000A: return "DPERR_PENDING";
    }
    if (((DWORD)hr & 0xFFFF0000) == 0x88770000)
    {
        static const struct { int code; const char* name; } t[] = {
            {5,"ALREADYINITIALIZED"},{10,"ACCESSDENIED"},{20,"ACTIVEPLAYERS"},
            {30,"BUFFERTOOSMALL"},{40,"CANTADDPLAYER"},{50,"CANTCREATEGROUP"},
            {60,"CANTCREATEPLAYER"},{70,"CANTCREATESESSION"},{80,"CAPSNOTAVAILABLEYET"},
            {90,"EXCEPTION"},{120,"INVALIDFLAGS"},{130,"INVALIDOBJECT"},
            {150,"INVALIDPLAYER"},{155,"INVALIDGROUP"},{160,"NOCAPS"},
            {170,"NOCONNECTION"},{190,"NOMESSAGES"},{200,"NONAMESERVERFOUND"},
            {210,"NOPLAYERS"},{220,"NOSESSIONS"},{230,"SENDTOOBIG"},{240,"TIMEOUT"},
            {250,"UNAVAILABLE"},{270,"BUSY"},{280,"USERCANCEL"},
            {290,"CANNOTCREATESERVER"},{300,"PLAYERLOST"},{310,"SESSIONLOST"},
            {320,"UNINITIALIZED"},{330,"NONEWPLAYERS"},{340,"INVALIDPASSWORD"},
            {350,"CONNECTING"},{1040,"NOSERVICEPROVIDER"},{1080,"SERVICEPROVIDERLOADED"}};
        for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++)
            if (t[i].code == (int)(hr & 0xFFFF))
            {
                snprintf(buf, sizeof(buf), "DPERR_%s", t[i].name);
                return buf;
            }
    }
    snprintf(buf, sizeof(buf), "0x%08lX", (DWORD)hr);
    return buf;
}

/* Which dpwsockx.dll (if any) is loaded right now, and from where. */
static void log_providers(const char* when)
{
    static const char* names[] = { "dpwsockx.dll", "dpmodemx.dll", "dpwebsp.dll" };
    for (unsigned i = 0; i < 3; i++)
    {
        HMODULE m = GetModuleHandleA(names[i]);
        char path[MAX_PATH] = "";
        if (m)
        {
            GetModuleFileNameA(m, path, MAX_PATH);
            LOG("  [%s] %s loaded from %s", when, names[i], path);
        }
    }
}

/* ---- DirectPlay 1 structures ------------------------------------------ */

typedef DWORD DPID;

typedef struct
{
    DWORD dwSize;
    GUID  guidSession;
    DWORD dwSession, dwMaxPlayers, dwCurrentPlayers, dwFlags;
    char  szSessionName[32];
    char  szUserField[16];
    DWORD dwReserved1;
    char  szPassword[16];
    DWORD dwReserved2;
    DWORD dwUser1, dwUser2, dwUser3, dwUser4;
} DPSESSIONDESC;   /* 124 bytes */

static void log_sd(const char* what, const DPSESSIONDESC* sd)
{
    char g[64];
    if (!sd)
    {
        LOG("  %s: (null)", what);
        return;
    }
    LOG("  %s: dwSize=%lu (expected %u) guid=%s session=%lu max=%lu cur=%lu flags=0x%08lX",
        what, sd->dwSize, (unsigned)sizeof(DPSESSIONDESC), GUIDS(&sd->guidSession, g),
        sd->dwSession, sd->dwMaxPlayers, sd->dwCurrentPlayers, sd->dwFlags);
    LOG("  %s: name=\"%.32s\" reserved1=0x%08lX reserved2=0x%08lX user=%08lX %08lX %08lX %08lX",
        what, sd->szSessionName, sd->dwReserved1, sd->dwReserved2,
        sd->dwUser1, sd->dwUser2, sd->dwUser3, sd->dwUser4);
    HEX("sd", sd, sd->dwSize && sd->dwSize < 512 ? sd->dwSize : sizeof(DPSESSIONDESC));
}

/* ---- IDirectPlay wrapper --------------------------------------------- */

typedef struct DP1 DP1;
typedef BOOL (CALLBACK *ENUMSESSCB1)(DPSESSIONDESC*, LPVOID, LPDWORD, DWORD);
typedef BOOL (CALLBACK *ENUMPLAYERSCB1)(DPID, LPSTR, LPSTR, DWORD, LPVOID);

typedef struct
{
    HRESULT (WINAPI *QueryInterface)(DP1*, REFIID, void**);
    ULONG   (WINAPI *AddRef)(DP1*);
    ULONG   (WINAPI *Release)(DP1*);
    HRESULT (WINAPI *AddPlayerToGroup)(DP1*, DPID, DPID);
    HRESULT (WINAPI *Close)(DP1*);
    HRESULT (WINAPI *CreatePlayer)(DP1*, DPID*, LPSTR, LPSTR, LPHANDLE);
    HRESULT (WINAPI *CreateGroup)(DP1*, DPID*, LPSTR, LPSTR);
    HRESULT (WINAPI *DeletePlayerFromGroup)(DP1*, DPID, DPID);
    HRESULT (WINAPI *DestroyPlayer)(DP1*, DPID);
    HRESULT (WINAPI *DestroyGroup)(DP1*, DPID);
    HRESULT (WINAPI *EnableNewPlayers)(DP1*, BOOL);
    HRESULT (WINAPI *EnumGroupPlayers)(DP1*, DPID, ENUMPLAYERSCB1, LPVOID, DWORD);
    HRESULT (WINAPI *EnumGroups)(DP1*, DWORD, ENUMPLAYERSCB1, LPVOID, DWORD);
    HRESULT (WINAPI *EnumPlayers)(DP1*, DWORD, ENUMPLAYERSCB1, LPVOID, DWORD);
    HRESULT (WINAPI *EnumSessions)(DP1*, DPSESSIONDESC*, DWORD, ENUMSESSCB1, LPVOID, DWORD);
    HRESULT (WINAPI *GetCaps)(DP1*, void*);
    HRESULT (WINAPI *GetMessageCount)(DP1*, DPID, LPDWORD);
    HRESULT (WINAPI *GetPlayerCaps)(DP1*, DPID, void*);
    HRESULT (WINAPI *GetPlayerName)(DP1*, DPID, LPSTR, LPDWORD, LPSTR, LPDWORD);
    HRESULT (WINAPI *Initialize)(DP1*, LPGUID);
    HRESULT (WINAPI *Open)(DP1*, DPSESSIONDESC*);
    HRESULT (WINAPI *Receive)(DP1*, DPID*, DPID*, DWORD, LPVOID, LPDWORD);
    HRESULT (WINAPI *SaveSession)(DP1*, LPSTR);
    HRESULT (WINAPI *Send)(DP1*, DPID, DPID, DWORD, LPVOID, DWORD);
    HRESULT (WINAPI *SetPlayerName)(DP1*, DPID, LPSTR, LPSTR);
} DP1VTBL;

struct DP1 { const DP1VTBL* lpVtbl; DP1* real; };

#define R(w) ((w)->real)
#define RV(w) ((w)->real->lpVtbl)
#define RET(name, hr) do { LOG("  IDirectPlay::%s -> %s", name, ERRS(hr)); return hr; } while (0)


static HRESULT WINAPI w_QueryInterface(DP1* w, REFIID riid, void** out)
{
    char g[64];
    HRESULT hr = RV(w)->QueryInterface(R(w), riid, out);
    LOG("IDirectPlay::QueryInterface %s", GUIDS(riid, g));
    if (SUCCEEDED(hr) && out && *out == (void*)R(w))
        *out = w;   /* same interface: hand back the wrapper (real ref already taken) */
    RET("QueryInterface", hr);
}
static ULONG WINAPI w_AddRef(DP1* w) { return RV(w)->AddRef(R(w)); }
static ULONG WINAPI w_Release(DP1* w)
{
    ULONG n = RV(w)->Release(R(w));
    LOG("IDirectPlay::Release -> %lu", n);
    if (!n)
        HeapFree(GetProcessHeap(), 0, w);
    return n;
}
static HRESULT WINAPI w_AddPlayerToGroup(DP1* w, DPID g, DPID p)
{
    LOG("IDirectPlay::AddPlayerToGroup group=%lu player=%lu", g, p);
    RET("AddPlayerToGroup", RV(w)->AddPlayerToGroup(R(w), g, p));
}
static HRESULT WINAPI w_Close(DP1* w)
{
    LOG("IDirectPlay::Close");
    RET("Close", RV(w)->Close(R(w)));
}
static HRESULT WINAPI w_CreatePlayer(DP1* w, DPID* id, LPSTR nick, LPSTR formal, LPHANDLE ev)
{
    HRESULT hr;
    LOG("IDirectPlay::CreatePlayer nick=\"%s\" formal=\"%s\" event=%p",
        nick ? nick : "(null)", formal ? formal : "(null)", ev);
    hr = RV(w)->CreatePlayer(R(w), id, nick, formal, ev);
    if (SUCCEEDED(hr) && id)
        LOG("  id=%lu", *id);
    /* for dpwebsp: a host names itself with this in its answers to searches */
    if (SUCCEEDED(hr) && nick && nick[0])
        SetEnvironmentVariableA("DPWEBSP_PLAYER", nick);
    RET("CreatePlayer", hr);
}
static HRESULT WINAPI w_CreateGroup(DP1* w, DPID* id, LPSTR nick, LPSTR formal)
{
    LOG("IDirectPlay::CreateGroup nick=\"%s\"", nick ? nick : "(null)");
    RET("CreateGroup", RV(w)->CreateGroup(R(w), id, nick, formal));
}
static HRESULT WINAPI w_DeletePlayerFromGroup(DP1* w, DPID g, DPID p)
{
    LOG("IDirectPlay::DeletePlayerFromGroup group=%lu player=%lu", g, p);
    RET("DeletePlayerFromGroup", RV(w)->DeletePlayerFromGroup(R(w), g, p));
}
static HRESULT WINAPI w_DestroyPlayer(DP1* w, DPID p)
{
    LOG("IDirectPlay::DestroyPlayer %lu", p);
    RET("DestroyPlayer", RV(w)->DestroyPlayer(R(w), p));
}
static HRESULT WINAPI w_DestroyGroup(DP1* w, DPID g)
{
    LOG("IDirectPlay::DestroyGroup %lu", g);
    RET("DestroyGroup", RV(w)->DestroyGroup(R(w), g));
}
static HRESULT WINAPI w_EnableNewPlayers(DP1* w, BOOL b)
{
    LOG("IDirectPlay::EnableNewPlayers %d", b);
    RET("EnableNewPlayers", RV(w)->EnableNewPlayers(R(w), b));
}
static HRESULT WINAPI w_EnumGroupPlayers(DP1* w, DPID g, ENUMPLAYERSCB1 cb, LPVOID ctx, DWORD f)
{
    LOG("IDirectPlay::EnumGroupPlayers group=%lu flags=0x%08lX", g, f);
    RET("EnumGroupPlayers", RV(w)->EnumGroupPlayers(R(w), g, cb, ctx, f));
}
static HRESULT WINAPI w_EnumGroups(DP1* w, DWORD s, ENUMPLAYERSCB1 cb, LPVOID ctx, DWORD f)
{
    LOG("IDirectPlay::EnumGroups session=%lu flags=0x%08lX", s, f);
    RET("EnumGroups", RV(w)->EnumGroups(R(w), s, cb, ctx, f));
}
static HRESULT WINAPI w_EnumPlayers(DP1* w, DWORD s, ENUMPLAYERSCB1 cb, LPVOID ctx, DWORD f)
{
    LOG("IDirectPlay::EnumPlayers session=%lu flags=0x%08lX", s, f);
    RET("EnumPlayers", RV(w)->EnumPlayers(R(w), s, cb, ctx, f));
}

typedef struct { ENUMSESSCB1 cb; LPVOID ctx; } SESSCTX;
static BOOL CALLBACK on_session(DPSESSIONDESC* sd, LPVOID ctx, LPDWORD timeout, DWORD flags)
{
    SESSCTX* c = ctx;
    BOOL r;
    LOG("  EnumSessions callback flags=0x%08lX timeout=%lu", flags, timeout ? *timeout : 0);
    if (sd)
        log_sd("found", sd);
    r = c->cb(sd, c->ctx, timeout, flags);
    LOG("  game callback returned %d", r);
    return r;
}
/* HoMM2 calls EnumSessions synchronously on its main thread (timeout 2000 or
   5000 ms), over and over while "Waiting On Host" is shown, and only handles
   input between calls - so its CANCEL button practically never sees a click.
   It returns FALSE on the timeout callback and simply calls again, so a short
   timeout just makes it loop faster. LAN replies take milliseconds. */
#define H2_ENUM_TIMEOUT        500
#define DPENUMSESSIONS_ASYNC_  0x00000010

static BOOL is_heroes2(void)
{
    static int checked, yes;
    if (!checked)
    {
        char path[MAX_PATH] = { 0 };
        const char* name;
        GetModuleFileNameA(NULL, path, sizeof(path));
        name = strrchr(path, '\\');
        yes = _stricmp(name ? name + 1 : path, "HEROES2W.EXE") == 0;
        checked = 1;
    }
    return yes;
}

/* HoMM2 uses the GUID of the provider it picked as its DirectPlay
   application GUID (guidSession in Open and EnumSessions; it copies [0x522B90]
   at 0x40558E). DirectPlay only answers searches for the same application,
   so two PCs that picked different entries for the same provider (dpwebsp's
   own entry and the IPX entry pointing at it) never see each other. Always
   use the standard IPX GUID, the one the game's original IPX button uses. */
static const GUID H2_APP_GUID = { 0x685BC400, 0x9D2C, 0x11CF, { 0xA9, 0xCD, 0x00, 0xAA, 0x00, 0x68, 0x86, 0xE3 } };

static DPSESSIONDESC* h2_app_guid(const DPSESSIONDESC* in, DPSESSIONDESC* copy)
{
    char a[64], b[64];
    if (!in || !is_heroes2() || in->dwSize != sizeof(DPSESSIONDESC) ||
        IsEqualGUID(&in->guidSession, &H2_APP_GUID))
        return (DPSESSIONDESC*)in;
    *copy = *in;
    copy->guidSession = H2_APP_GUID;
    LOG("  HoMM2: application GUID %s -> %s", GUIDS(&in->guidSession, a), GUIDS(&copy->guidSession, b));
    return copy;
}

static HRESULT WINAPI w_EnumSessions(DP1* w, DPSESSIONDESC* sd, DWORD timeout, ENUMSESSCB1 cb, LPVOID ctx, DWORD f)
{
    SESSCTX c = { cb, ctx };
    DPSESSIONDESC copy;
    LOG("IDirectPlay::EnumSessions timeout=%lu flags=0x%08lX", timeout, f);
    if (is_heroes2() && !(f & DPENUMSESSIONS_ASYNC_) && (timeout == 0 || timeout > H2_ENUM_TIMEOUT))
    {
        timeout = H2_ENUM_TIMEOUT;
        LOG("  HoMM2: timeout shortened to %lu ms so the game stays responsive", timeout);
    }
    sd = h2_app_guid(sd, &copy);
    log_sd("filter", sd);
    log_providers("EnumSessions");
    RET("EnumSessions", RV(w)->EnumSessions(R(w), sd, timeout, cb ? on_session : NULL, cb ? &c : ctx, f));
}
static HRESULT WINAPI w_GetCaps(DP1* w, void* caps)
{
    HRESULT hr;
    LOG("IDirectPlay::GetCaps dwSize=%lu", caps ? *(DWORD*)caps : 0);
    hr = RV(w)->GetCaps(R(w), caps);
    if (SUCCEEDED(hr) && caps)
        HEX("caps", caps, *(DWORD*)caps);
    RET("GetCaps", hr);
}
static HRESULT WINAPI w_GetMessageCount(DP1* w, DPID p, LPDWORD n)
{
    HRESULT hr = RV(w)->GetMessageCount(R(w), p, n);
    if (FAILED(hr))
        LOG("IDirectPlay::GetMessageCount player=%lu -> %s", p, ERRS(hr));
    return hr;
}
static HRESULT WINAPI w_GetPlayerCaps(DP1* w, DPID p, void* caps)
{
    LOG("IDirectPlay::GetPlayerCaps player=%lu dwSize=%lu", p, caps ? *(DWORD*)caps : 0);
    RET("GetPlayerCaps", RV(w)->GetPlayerCaps(R(w), p, caps));
}
static HRESULT WINAPI w_GetPlayerName(DP1* w, DPID p, LPSTR a, LPDWORD an, LPSTR b, LPDWORD bn)
{
    LOG("IDirectPlay::GetPlayerName player=%lu", p);
    RET("GetPlayerName", RV(w)->GetPlayerName(R(w), p, a, an, b, bn));
}
static HRESULT WINAPI w_Initialize(DP1* w, LPGUID g)
{
    char s[64];
    LOG("IDirectPlay::Initialize %s", GUIDS(g, s));
    RET("Initialize", RV(w)->Initialize(R(w), g));
}
static HRESULT WINAPI w_Open(DP1* w, DPSESSIONDESC* sd)
{
    HRESULT hr;
    DPSESSIONDESC copy;
    LOG("IDirectPlay::Open");
    sd = h2_app_guid(sd, &copy);
    log_sd("open", sd);
    hr = RV(w)->Open(R(w), sd);
    log_providers("Open");
    RET("Open", hr);
}
/* HoMM2 ignores every DirectPlay system message (its receive loop at
   0x404F1C skips sender 0), so when the host leaves it never learns: it keeps
   resending to the host's deleted player every 5 s, forever. Once the session
   is lost and the game's sends start failing, say so in the game's own box
   and close the game instead of leaving it frozen. */
#define DPSYS_SESSIONLOST_ 0x0031
#define H2_DEAD_SENDS      2
static volatile LONG g_h2_session_lost;
static int           g_h2_dead_sends;

static void h2_host_gone(void)
{
    LOG("HoMM2: the session is gone and the game is stuck sending to it: closing the game");
    if (!h2ui_message("{Network Game}\n\nThe connection to the host was lost, or the host closed the game.\n\n"
                      "Heroes II will now close.", LOG))
        LOG("HoMM2: could not show the message");
    if (g_log)
        fflush(g_log);
    ExitProcess(0);
}

static HRESULT WINAPI w_Receive(DP1* w, DPID* from, DPID* to, DWORD f, LPVOID data, LPDWORD size)
{
    HRESULT hr = RV(w)->Receive(R(w), from, to, f, data, size);
    if (hr == S_OK && from && *from == 0 && data && size && *size >= 4 &&
        *(DWORD*)data == DPSYS_SESSIONLOST_ && is_heroes2())
    {
        g_h2_session_lost = 1;
        g_h2_dead_sends = 0;
        LOG("HoMM2: DirectPlay reports the session lost");
    }
    if (hr != (HRESULT)0x887700BE)   /* DPERR_NOMESSAGES: polled constantly, not logged */
    {
        LOG("IDirectPlay::Receive flags=0x%08lX -> %s from=%lu to=%lu size=%lu", f, ERRS(hr),
            from ? *from : 0, to ? *to : 0, size ? *size : 0);
        if (SUCCEEDED(hr) && size)
            HEX("rx", data, *size);
    }
    return hr;
}
static HRESULT WINAPI w_SaveSession(DP1* w, LPSTR s)
{
    LOG("IDirectPlay::SaveSession \"%s\"", s ? s : "(null)");
    RET("SaveSession", RV(w)->SaveSession(R(w), s));
}
static HRESULT WINAPI w_Send(DP1* w, DPID from, DPID to, DWORD f, LPVOID data, DWORD size)
{
    HRESULT hr;
    LOG("IDirectPlay::Send from=%lu to=%lu flags=0x%08lX size=%lu", from, to, f, size);
    HEX("tx", data, size);
    hr = RV(w)->Send(R(w), from, to, f, data, size);
    if (g_h2_session_lost && FAILED(hr) && ++g_h2_dead_sends >= H2_DEAD_SENDS)
    {
        LOG("  IDirectPlay::Send -> %s", ERRS(hr));
        h2_host_gone();
    }
    RET("Send", hr);
}
static HRESULT WINAPI w_SetPlayerName(DP1* w, DPID p, LPSTR a, LPSTR b)
{
    LOG("IDirectPlay::SetPlayerName player=%lu \"%s\"", p, a ? a : "(null)");
    RET("SetPlayerName", RV(w)->SetPlayerName(R(w), p, a, b));
}

static const DP1VTBL g_vtbl = {
    w_QueryInterface, w_AddRef, w_Release, w_AddPlayerToGroup, w_Close,
    w_CreatePlayer, w_CreateGroup, w_DeletePlayerFromGroup, w_DestroyPlayer,
    w_DestroyGroup, w_EnableNewPlayers, w_EnumGroupPlayers, w_EnumGroups,
    w_EnumPlayers, w_EnumSessions, w_GetCaps, w_GetMessageCount, w_GetPlayerCaps,
    w_GetPlayerName, w_Initialize, w_Open, w_Receive, w_SaveSession, w_Send,
    w_SetPlayerName
};

/* ---- exports ---------------------------------------------------------- */

static FARPROC real(const char* name)
{
    if (!g_real)
    {
        char path[MAX_PATH];
        GetSystemDirectoryA(path, MAX_PATH);              /* SysWOW64 for 32-bit */
        strncat(path, "\\dplayx.dll", sizeof(path) - strlen(path) - 1);
        g_real = LoadLibraryA(path);
        LOG("loaded real DirectPlay %s -> %p (error %lu)", path, g_real, g_real ? 0 : GetLastError());
        if (g_real == g_self)
            g_real = NULL;
    }
    return g_real ? GetProcAddress(g_real, name) : NULL;
}

DWORD gdwDPlaySPRefCount;   /* exported data, as in the real dplayx.dll */

typedef BOOL (CALLBACK *ENUMDPCBA)(LPGUID, LPSTR, DWORD, DWORD, LPVOID);
typedef struct { ENUMDPCBA cb; LPVOID ctx; } ENUMCTX;

static BOOL CALLBACK on_sp(LPGUID g, LPSTR name, DWORD major, DWORD minor, LPVOID ctx)
{
    ENUMCTX* c = ctx;
    char s[64];
    BOOL r = c->cb(g, name, major, minor, c->ctx);
    LOG("  provider %s \"%s\" v%lu.%lu -> game returned %d", GUIDS(g, s), name, major, minor, r);
    return r;
}

/* ---- HoMM2: connection picker ----------------------------------------- */
/*
 * HEROES2W.EXE (GOG) builds its network menu from STPNET2.BIN: IPX, TCP/IP,
 * NETBIOS, CANCEL. IPX and TCP/IP both use DirectPlay: the game calls
 * DirectPlayEnumerateA (0x40486B) and keeps the GUID of the first provider
 * whose name contains "IPX" (IPX button) or "TCP" (TCP/IP button).
 *
 * 1. Picker: when the IPX button was pressed ([0x4F31B4] == 1), we list the
 *    installed providers in the game's own YES/NO box and hand the game only
 *    the chosen one, named so that it matches "IPX".
 *
 * Settings, [HoMM2] in dpwebsp.ini: ProviderPicker=1,
 * PickerHide= (comma-separated name parts to leave out), LastProvider= (kept
 * by us).
 */
#define H2_NET_TYPE        0x004F31B4   /* 1 IPX, 2 TCP/IP, 3 NETBIOS        */
#define H2_SCREEN_OBJ      0x00523EE4   /* +0x5A: id of the button that closed a box */
#define H2_CURSOR_MODE     0x004F19B0   /* 0 = mono (Windows cursor)          */
#define H2_IAT_SHOWCURSOR  0x00539688
#define H2_MSGBOX          0x00439960   /* __fastcall(text, type, 8 more); type 2 = YES/NO */
#define H2_YES             0x7805

typedef void  (__fastcall *H2MSGBOXPROC)(const char*, int, int, int, int, int, int, int, int, int);
typedef int   (WINAPI *H2SHOWCURSORPROC)(BOOL);

static const GUID GUID_IPX_SP  = { 0x685BC400, 0x9D2C, 0x11CF, { 0xA9, 0xCD, 0x00, 0xAA, 0x00, 0x68, 0x86, 0xE3 } };
static const GUID GUID_DPWEBSP = { 0xE3945F72, 0x6E05, 0x41F3, { 0xAA, 0x57, 0xC4, 0xAB, 0xA3, 0xED, 0xF2, 0x65 } };

static int h2_ini_int(const char* key, int def)
{
    char ini[MAX_PATH];
    snprintf(ini, sizeof(ini), "%sdpwebsp.ini", g_dir);
    return GetPrivateProfileIntA("HoMM2", key, def, ini);
}

static void h2_ini_str(const char* key, char* out, DWORD size)
{
    char ini[MAX_PATH];
    snprintf(ini, sizeof(ini), "%sdpwebsp.ini", g_dir);
    GetPrivateProfileStringA("HoMM2", key, "", out, size, ini);
}

/* the GOG HEROES2W.EXE these addresses belong to */
static BOOL h2_exe_ok(void)
{
    static int checked, ok;
    if (!checked)
    {
        checked = 1;
        __try
        {
            ok = is_heroes2() && GetModuleHandleA(NULL) == (HMODULE)0x00400000 &&
                 h2_hash((void*)H2_MSGBOX, 9) == 0xC8F8BEDA50B72AF5ull;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
        if (is_heroes2())
            LOG("HoMM2: %s", ok ? "known HEROES2W.EXE, menu extras enabled" : "unknown HEROES2W.EXE build, menu extras off");
    }
    return ok;
}

/* -- the picker -- */

#define H2_MAX_SP 16
typedef struct { GUID guid; char name[128]; } H2SP;
typedef struct { H2SP sp[H2_MAX_SP]; int n; } H2SPLIST;

static BOOL CALLBACK h2_collect(LPGUID g, LPSTR name, DWORD major, DWORD minor, LPVOID ctx)
{
    H2SPLIST* l = ctx;
    char s[64];
    (void)major; (void)minor;
    LOG("  provider %s \"%s\"", GUIDS(g, s), name ? name : "");
    if (g && l->n < H2_MAX_SP)
    {
        l->sp[l->n].guid = *g;
        snprintf(l->sp[l->n].name, sizeof(l->sp[0].name), "%s", name ? name : "?");
        l->n++;
    }
    return TRUE;
}

/* Registry path of the provider with this GUID ("" if not found). */
static void h2_sp_path(const GUID* g, char* out, DWORD size)
{
    HKEY root, k;
    char want[64], sub[256], guid[64];
    out[0] = 0;
    GUIDS(g, want);
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\DirectPlay\\Service Providers", 0, KEY_READ, &root))
        return;
    for (DWORD i = 0; !out[0]; i++)
    {
        DWORD n = sizeof(sub), gs = sizeof(guid), ps = size, t;
        if (RegEnumKeyExA(root, i, sub, &n, NULL, NULL, NULL, NULL))
            break;
        if (RegOpenKeyExA(root, sub, 0, KEY_READ, &k))
            continue;
        if (!RegQueryValueExA(k, "Guid", NULL, &t, (BYTE*)guid, &gs) && !_stricmp(guid, want))
            if (RegQueryValueExA(k, "Path", NULL, &t, (BYTE*)out, &ps))
                out[0] = 0;
        RegCloseKey(k);
    }
    RegCloseKey(root);
}

/* PickerHide: comma-separated parts of names to leave out */
static BOOL h2_hidden_by_ini(const char* name)
{
    char hide[256], *tok, *ctx = NULL;
    h2_ini_str("PickerHide", hide, sizeof(hide));
    for (tok = strtok_s(hide, ",", &ctx); tok; tok = strtok_s(NULL, ",", &ctx))
    {
        while (*tok == ' ') tok++;
        if (*tok && StrStrIA_(name, tok))
            return TRUE;
    }
    return FALSE;
}

static BOOL h2_hidden(const H2SPLIST* l, int i)
{
    const H2SP* p = &l->sp[i];
    /* When `regsvr32 /i:ipx` pointed the standard IPX entry at dpwebsp, it is
       the same provider as dpwebsp's own entry: list it once, as IPX, so that
       every PC uses the same (standard) GUID. */
    if (IsEqualGUID(&p->guid, &GUID_DPWEBSP))
    {
        char path[MAX_PATH];
        for (int j = 0; j < l->n; j++)
            if (IsEqualGUID(&l->sp[j].guid, &GUID_IPX_SP))
            {
                h2_sp_path(&GUID_IPX_SP, path, sizeof(path));
                LOG("HoMM2: IPX entry points at \"%s\"%s", path,
                    StrStrIA_(path, "dpwebsp") ? ": listing dpwebsp once, as IPX" : "");
                if (StrStrIA_(path, "dpwebsp"))
                    return TRUE;
            }
    }
    return h2_hidden_by_ini(p->name);
}

/* "Internet TCP/IP Connection For DirectPlay" -> "Internet TCP/IP Connection" */
static void h2_pretty(const char* in, char* out, size_t size)
{
    static const char* tails[] = { " for DirectPlay", " for DPlay" };
    size_t n;
    snprintf(out, size, "%s", in);
    n = strlen(out);
    for (unsigned i = 0; i < 2; i++)
    {
        size_t t = strlen(tails[i]);
        if (n > t && !_stricmp(out + n - t, tails[i]))
            out[n - t] = 0;
    }
}

static BOOL h2_ask(const char* text)
{
    __try
    {
        ((H2MSGBOXPROC)H2_MSGBOX)(text, 2, -1, -1, -1, 0, -1, 0, -1, 0);
        return *(int*)(*(BYTE**)H2_SCREEN_OBJ + 0x5A) == H2_YES;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        LOG("HoMM2: exception in the message box");
        return TRUE;
    }
}

/* Returns the chosen index, or -1 to leave the enumeration alone. */
static int h2_pick(H2SPLIST* l)
{
    int order[H2_MAX_SP], n = 0, shown = 0, pick = -1;
    char last[64] = "", s[64], text[512], pretty[128];
    h2_ini_str("LastProvider", last, sizeof(last));
    for (int i = 0; i < l->n; i++)                  /* last choice first */
        if (!h2_hidden(l, i) && last[0] && !_stricmp(GUIDS(&l->sp[i].guid, s), last))
            order[n++] = i;
    for (int i = 0; i < l->n; i++)
        if (!h2_hidden(l, i) && !(last[0] && !_stricmp(GUIDS(&l->sp[i].guid, s), last)))
            order[n++] = i;
    if (n == 0)
        return -1;
    if (n == 1)
        pick = order[0];

    if (pick < 0 && *(int*)H2_CURSOR_MODE == 0)       /* mono cursor may be hidden here */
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
    /* There is no way back from here (no provider = the game's DPERR_INVALIDPARAMS
       error), so NO moves on to the next one and the list goes round. */
    for (int k = 0; pick < 0; k = (k + 1) % n)
    {
        h2_pretty(l->sp[order[k]].name, pretty, sizeof(pretty));
        snprintf(text, sizeof(text),
                 "{DirectPlay}\n\nConnect using:\n\n%s\n\n(%d of %d. Choose NO to see the next one.)",
                 pretty, k + 1, n);
        if (h2_ask(text))
            pick = order[k];
    }
    while (shown-- > 0)
        (*(H2SHOWCURSORPROC*)H2_IAT_SHOWCURSOR)(FALSE);

    {
        char ini[MAX_PATH];
        snprintf(ini, sizeof(ini), "%sdpwebsp.ini", g_dir);
        WritePrivateProfileStringA("HoMM2", "LastProvider", GUIDS(&l->sp[pick].guid, s), ini);
    }
    return pick;
}

/* -- skip the IPX/TCP/NETBIOS menu and pick from a list ---------------------
 *
 * The protocol menu (0x4BA950) builds its dialog, loads us (LoadLibrary at
 * 0x4BAA83) and then runs the dialog: call 0x4C7A20 at 0x4BAAEA. We point that
 * call at h2_netmenu_stub, which lists the connections in the game's own
 * scrolling list (h2list.c) and then tells the menu which button was
 * "pressed": 1 = IPX (our DirectPlay slot), 2 = TCP/IP, 0x7801 = CANCEL.
 */
#define H2_NETMENU_CALL   0x004BAAEA    /* the menu's call to H2_DLG_RUN */
#define H2_DLG_RUN        0x004C7A20
#define H2_CANCEL         0x7801

static GUID  g_h2_chosen;
static BOOL  g_h2_have_choice;
static BYTE  g_h2_call_orig[5];
static BOOL  g_h2_call_patched;

/* The TCP/IP button is not DirectPlay: type 2 runs the game's own Winsock
   code (0x46D805 -> 0x45EF50, its own "Enter the host IP address." prompt),
   which only talks to other players using it. It gets its own entry. */
#define H2_NATIVE_TCP_NAME "TCP-IP (Heroes II)"
#define H2_NATIVE_TCP_KEY  "native-tcpip"
static const GUID GUID_DP_TCPIP = { 0x36E95EE0, 0x8577, 0x11CF, { 0x96, 0x0C, 0x00, 0x80, 0xC7, 0x53, 0x4E, 0x82 } };

/* Returns 1 = DirectPlay connection chosen (g_h2_chosen), 2 = the game's own
   TCP/IP, 0 = cancelled, -1 = couldn't show it. */
static int h2_list_pick(void)
{
    static H2SPLIST list;
    static char text[H2_MAX_SP + 1][128];
    const char* items[H2_MAX_SP + 1];
    int idx[H2_MAX_SP + 1], n = 0, initial = 0, r;     /* idx -1 = the game's own TCP/IP */
    char last[64], s[64], ini[MAX_PATH];
    HRESULT (WINAPI *f)(ENUMDPCBA, LPVOID) = (void*)real("DirectPlayEnumerateA");

    g_h2_have_choice = FALSE;
    list.n = 0;
    if (!h2list_available(LOG) || !f || FAILED(f(h2_collect, &list)))
        return -1;
    h2_ini_str("LastProvider", last, sizeof(last));
    for (int i = 0; i < list.n; i++)
    {
        if (h2_hidden(&list, i))
            continue;
        h2_pretty(list.sp[i].name, text[n], sizeof(text[n]));
        if (IsEqualGUID(&list.sp[i].guid, &GUID_DP_TCPIP))
            strncat(text[n], " (DirectPlay)", sizeof(text[n]) - strlen(text[n]) - 1);
        if (last[0] && !_stricmp(GUIDS(&list.sp[i].guid, s), last))
            initial = n;
        idx[n++] = i;
    }
    if (!h2_hidden_by_ini(H2_NATIVE_TCP_NAME))
    {
        snprintf(text[n], sizeof(text[n]), "%s", H2_NATIVE_TCP_NAME);
        if (!_stricmp(last, H2_NATIVE_TCP_KEY))
            initial = n;
        idx[n++] = -1;
    }
    for (int k = 0; k < n; k++)
        items[k] = text[k];

    r = h2list_choose("Connect with:", items, n, initial, LOG);
    if (r == H2LIST_UNAVAILABLE)
        return -1;
    if (r < 0)
        return 0;
    snprintf(ini, sizeof(ini), "%sdpwebsp.ini", g_dir);
    if (idx[r] < 0)
    {
        WritePrivateProfileStringA("HoMM2", "LastProvider", H2_NATIVE_TCP_KEY, ini);
        LOG("HoMM2: chose the game's own TCP/IP");
        return 2;
    }
    g_h2_chosen = list.sp[idx[r]].guid;
    g_h2_have_choice = TRUE;
    WritePrivateProfileStringA("HoMM2", "LastProvider", GUIDS(&g_h2_chosen, s), ini);
    LOG("HoMM2: chose %s \"%s\"", s, list.sp[idx[r]].name);
    return 1;
}

/* Stands in for the protocol menu's dialog run (thiscall, 3 args). */
static void __fastcall h2_netmenu_stub(BYTE* screen, void* edx, void* dlg, void* handler, int arg)
{
    int r = h2_list_pick();
    if (r < 0)
    {
        LOG("HoMM2: connection list not available, showing the network menu");
        ((void (__fastcall *)(BYTE*, void*, void*, void*, int))H2_DLG_RUN)(screen, edx, dlg, handler, arg);
        return;
    }
    /* the menu's button ids: 1 = IPX (our DirectPlay slot), 2 = TCP/IP */
    *(int*)(screen + 0x5A) = r == 2 ? 2 : r == 1 ? 1 : H2_CANCEL;
}

static void h2_patch_netmenu(BOOL on)
{
    BYTE* p = (BYTE*)H2_NETMENU_CALL;
    DWORD old;
    if (!h2_exe_ok() || (on && (g_h2_call_patched || !h2_ini_int("SkipNetworkMenu", 1))) ||
        (!on && !g_h2_call_patched))
        return;
    if (on && h2_hash(p, 5) != 0x20D88139DE6762DFull)   /* the call to H2_DLG_RUN */
    {
        LOG("HoMM2: network menu call not as expected, not skipped");
        return;
    }
    if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old))
        return;
    if (on)
    {
        memcpy(g_h2_call_orig, p, 5);
        *(DWORD*)(p + 1) = (DWORD)(BYTE*)h2_netmenu_stub - (DWORD)(p + 5);
        g_h2_call_patched = TRUE;
        LOG("HoMM2: network menu replaced by the connection list");
    }
    else
    {
        memcpy(p, g_h2_call_orig, 5);
        g_h2_call_patched = FALSE;
    }
    VirtualProtect(p, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 5);
}

static HRESULT enumerate(const char* fn, ENUMDPCBA cb, LPVOID ctx)
{
    HRESULT (WINAPI *f)(ENUMDPCBA, LPVOID) = (void*)real(fn);
    ENUMCTX c = { cb, ctx };
    HRESULT hr;
    LOG("%s", fn);
    if (!f)
        return E_FAIL;
    if (cb && h2_exe_ok() && *(int*)H2_NET_TYPE == 1 && g_h2_have_choice)
    {
        static GUID g;                      /* the game keeps a pointer to the GUID */
        static char name[32];               /* and upper-cases the name in place    */
        char s[64];
        g = g_h2_chosen;
        snprintf(name, sizeof(name), "IPX slot");
        LOG("  HoMM2: DirectPlay connection from the list -> %s", GUIDS(&g, s));
        cb(&g, name, 6, 0, ctx);
        return S_OK;
    }
    if (cb && h2_exe_ok() && *(int*)H2_NET_TYPE == 1 && h2_ini_int("ProviderPicker", 1))
    {
        static H2SPLIST list;               /* the game keeps a pointer to the GUID */
        static char name[160];              /* and upper-cases the name in place    */
        int i;
        list.n = 0;
        hr = f(h2_collect, &list);
        LOG("  %s -> %s (%d providers)", fn, ERRS(hr), list.n);
        if (SUCCEEDED(hr) && (i = h2_pick(&list)) >= 0)
        {
            char s[64];
            snprintf(name, sizeof(name), "IPX slot: %s", list.sp[i].name);
            LOG("  HoMM2: DirectPlay button -> %s \"%s\"", GUIDS(&list.sp[i].guid, s), list.sp[i].name);
            cb(&list.sp[i].guid, name, 6, 0, ctx);
            return hr;
        }
        LOG("  HoMM2: nothing to pick from, normal enumeration");
    }
    hr = f(cb ? on_sp : NULL, cb ? &c : ctx);
    LOG("  %s -> %s", fn, ERRS(hr));
    return hr;
}

HRESULT WINAPI DirectPlayEnumerateA(ENUMDPCBA cb, LPVOID ctx) { return enumerate("DirectPlayEnumerateA", cb, ctx); }
HRESULT WINAPI DirectPlayEnumerate(ENUMDPCBA cb, LPVOID ctx)  { return enumerate("DirectPlayEnumerateA", cb, ctx); }

HRESULT WINAPI DirectPlayEnumerateW(LPVOID cb, LPVOID ctx)
{
    HRESULT (WINAPI *f)(LPVOID, LPVOID) = (void*)real("DirectPlayEnumerateW");
    LOG("DirectPlayEnumerateW (not traced)");
    return f ? f(cb, ctx) : E_FAIL;
}

HRESULT WINAPI DirectPlayCreate(LPGUID g, DP1** out, IUnknown* outer)
{
    HRESULT (WINAPI *f)(LPGUID, DP1**, IUnknown*) = (void*)real("DirectPlayCreate");
    char exe[MAX_PATH], s[64];
    HRESULT hr;
    GetModuleFileNameA(NULL, exe, MAX_PATH);
    LOG("==== DirectPlayCreate from %s", exe);
    LOG("  guid=%s out=%p outer=%p", GUIDS(g, s), out, outer);
    if (!f)
        return E_FAIL;
    hr = f(g, out, outer);
    log_providers("DirectPlayCreate");
    if (SUCCEEDED(hr) && out && *out)
    {
        DP1* w = HeapAlloc(GetProcessHeap(), 0, sizeof(DP1));
        if (w)
        {
            w->lpVtbl = &g_vtbl;
            w->real = *out;
            *out = w;
        }
    }
    LOG("  DirectPlayCreate -> %s", ERRS(hr));
    return hr;
}

HRESULT WINAPI DirectPlayLobbyCreateA(LPGUID g, void** out, IUnknown* outer, LPVOID data, DWORD size)
{
    HRESULT (WINAPI *f)(LPGUID, void**, IUnknown*, LPVOID, DWORD) = (void*)real("DirectPlayLobbyCreateA");
    HRESULT hr = f ? f(g, out, outer, data, size) : E_FAIL;
    LOG("DirectPlayLobbyCreateA -> %s (not traced further)", ERRS(hr));
    return hr;
}

HRESULT WINAPI DirectPlayLobbyCreateW(LPGUID g, void** out, IUnknown* outer, LPVOID data, DWORD size)
{
    HRESULT (WINAPI *f)(LPGUID, void**, IUnknown*, LPVOID, DWORD) = (void*)real("DirectPlayLobbyCreateW");
    HRESULT hr = f ? f(g, out, outer, data, size) : E_FAIL;
    LOG("DirectPlayLobbyCreateW -> %s (not traced further)", ERRS(hr));
    return hr;
}

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void** out)
{
    HRESULT (WINAPI *f)(REFCLSID, REFIID, void**) = (void*)real("DllGetClassObject");
    char a[64], b[64];
    HRESULT hr = f ? f(clsid, riid, out) : E_FAIL;
    LOG("DllGetClassObject clsid=%s iid=%s -> %s (COM path, not traced further)",
        GUIDS(clsid, a), GUIDS(riid, b), ERRS(hr));
    return hr;
}

HRESULT WINAPI DllCanUnloadNow(void)
{
    HRESULT (WINAPI *f)(void) = (void*)real("DllCanUnloadNow");
    return f ? f() : S_FALSE;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        char* slash;
        char name[MAX_PATH];
        g_self = inst;
        DisableThreadLibraryCalls(inst);
        InitializeCriticalSection(&g_cs);
        GetModuleFileNameA(inst, g_dir, MAX_PATH);
        strcpy(name, g_dir);
        slash = strrchr(g_dir, '\\');
        if (slash) slash[1] = 0; else g_dir[0] = 0;
        LOG("dpproxy attached as %s", name);
        h2_patch_netmenu(TRUE);
    }
    else if (reason == DLL_PROCESS_DETACH && !reserved)
    {
        h2_patch_netmenu(FALSE);  /* FreeLibrary, not process exit */
    }
    if (reason == DLL_PROCESS_DETACH && g_log)
    {
        LOG("dpproxy detached");
        fclose(g_log);
        g_log = NULL;
    }
    return TRUE;
}
