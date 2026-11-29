/*
 * dpwebsp - "Internet Lobby" DirectPlay service provider: LAN play for now.
 *
 * Two ways to be loaded:
 *   1. Under its own GUID (regsvr32 dpwebsp.dll): a new connection type in
 *      DirectPlay's list. Games that show that list can use it; HoMM2 has a
 *      fixed menu, so there dpproxy (dplayx.dll) lists it in the game.
 *   2. As dpwsockx.dll in the game folder (or via "regsvr32 /n /i:ipx"):
 *      DirectPlay loads it when the game picks IPX. For IPX, IpxMode in
 *      dpwebsp.ini decides:
 *        lobby       - our own provider: LAN play (net.c)
 *        passthrough - forward everything to the real dpwsockx.dll and log it
 *      Other providers that live in dpwsockx.dll (DirectPlay TCP/IP) are
 *      always passed through.
 *
 * Lobby mode (net.c): UDP broadcast to find games on the local network, one
 * TCP connection from each guest to the host, host relays by player id.
 *
 * Build: Win32 (x86) only. DirectPlay service providers are 32-bit.
 */
#include <windows.h>
#include <stddef.h>
#include <stdio.h>
#include <stdarg.h>
#include "common.h"

/* ---- identity --------------------------------------------------------- */

#define SP_NAME_A  "Internet Lobby (WebSocket) for DirectPlay"
#define SP_NAME_W L"Internet Lobby (WebSocket) for DirectPlay"
#define SP_GUID_W L"{E3945F72-6E05-41F3-AA57-C4ABA3EDF265}"
#define SP_REGKEY L"SOFTWARE\\Microsoft\\DirectPlay\\Service Providers\\" SP_NAME_W

#define SP_VERSION_MINOR 0x0001

/* ---- settings (dpwebsp.ini, section [dpwebsp]) ------------------------ */

HMODULE g_self;
char    g_dir[MAX_PATH];                /* folder of this DLL, with trailing '\' */
char    g_ini[MAX_PATH];                /* dpwebsp.ini */
int     g_popup;                        /* Popup=1: message box when SPInit runs */
int     g_hexbytes = 64;                /* HexBytes: how much of each message to dump */
DWORD   g_header = 16;                  /* HeaderSize: dwSPHeaderSize we request */
static int     g_ipx_passthrough;       /* IpxMode=passthrough */
static char    g_realpath[MAX_PATH];    /* RealProvider: path of the real dpwsockx.dll */

/* ---- logging ---------------------------------------------------------- */

static CRITICAL_SECTION g_logcs;
static FILE*            g_log;

static void log_open(void)
{
    char path[MAX_PATH];
    if (g_log)
        return;
    snprintf(path, sizeof(path), "%sdpwebsp.log", g_dir);
    g_log = fopen(path, "a");
}

void logf_(const char* fmt, ...)
{
    va_list ap;
    EnterCriticalSection(&g_logcs);
    log_open();
    if (g_log)
    {
        fprintf(g_log, "[%10lu] [%5lu] ", GetTickCount(), GetCurrentThreadId());
        va_start(ap, fmt);
        vfprintf(g_log, fmt, ap);
        va_end(ap);
        fputc('\n', g_log);
        fflush(g_log);
    }
    LeaveCriticalSection(&g_logcs);
}

void log_hex(const char* label, const void* data, DWORD size)
{
    const unsigned char* p = (const unsigned char*)data;
    DWORD n = size < (DWORD)g_hexbytes ? size : (DWORD)g_hexbytes;
    char line[16 * 3 + 1];
    if (!p || !n)
        return;
    for (DWORD off = 0; off < n; off += 16)
    {
        int len = 0;
        for (DWORD i = off; i < off + 16 && i < n; i++)
            len += snprintf(line + len, sizeof(line) - len, "%02X ", p[i]);
        LOG("    %s+%04lX: %s", label, off, line);
    }
    if (n < size)
        LOG("    %s ... (%lu more bytes)", label, size - n);
}

static void guid_str(const GUID* g, char* out, size_t n)
{
    if (!g) { snprintf(out, n, "(null)"); return; }
    snprintf(out, n, "{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
             g->Data1, g->Data2, g->Data3, g->Data4[0], g->Data4[1], g->Data4[2],
             g->Data4[3], g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
}

/* ---- per-callback logging --------------------------------------------- */

static void log_sgbuffers(const SGBUFFER* b, DWORD n)
{
    for (DWORD i = 0; b && i < n; i++)
    {
        char label[16];
        snprintf(label, sizeof(label), "buf%lu", i);
        log_hex(label, b[i].pData, b[i].len);
    }
}

static void lg_EnumSessions(void* p)
{
    DPSP_ENUMSESSIONSDATA* d = p;
    LOG("EnumSessions msg=%p size=%lu returnStatus=%d", d->lpMessage, d->dwMessageSize, d->bReturnStatus);
    log_hex("msg", d->lpMessage, d->dwMessageSize);
}
static void lg_Reply(void* p)
{
    DPSP_REPLYDATA* d = p;
    LOG("Reply hdr=%p size=%lu nameServer=%lu", d->lpSPMessageHeader, d->dwMessageSize, d->idNameServer);
    log_hex("hdr", d->lpSPMessageHeader, g_header);
    log_hex("msg", d->lpMessage, d->dwMessageSize);
}
static void lg_Send(void* p)
{
    DPSP_SENDDATA* d = p;
    LOG("Send flags=0x%08lX to=%lu from=%lu size=%lu system=%d",
        d->dwFlags, d->idPlayerTo, d->idPlayerFrom, d->dwMessageSize, d->bSystemMessage);
    log_hex("msg", d->lpMessage, d->dwMessageSize);
}
static void lg_SendToGroup(void* p)
{
    DPSP_SENDTOGROUPDATA* d = p;
    LOG("SendToGroup flags=0x%08lX group=%lu from=%lu size=%lu",
        d->dwFlags, d->idGroupTo, d->idPlayerFrom, d->dwMessageSize);
    log_hex("msg", d->lpMessage, d->dwMessageSize);
}
static void lg_SendEx(void* p)
{
    DPSP_SENDEXDATA* d = p;
    LOG("SendEx flags=0x%08lX to=%lu from=%lu size=%lu buffers=%lu prio=%lu timeout=%lu system=%d",
        d->dwFlags, d->idPlayerTo, d->idPlayerFrom, d->dwMessageSize, d->cBuffers,
        d->dwPriority, d->dwTimeout, d->bSystemMessage);
    log_sgbuffers(d->lpSendBuffers, d->cBuffers);
}
static void lg_SendToGroupEx(void* p)
{
    DPSP_SENDTOGROUPEXDATA* d = p;
    LOG("SendToGroupEx flags=0x%08lX group=%lu from=%lu size=%lu buffers=%lu",
        d->dwFlags, d->idGroupTo, d->idPlayerFrom, d->dwMessageSize, d->cBuffers);
    log_sgbuffers(d->lpSendBuffers, d->cBuffers);
}
static void lg_AddPlayerToGroup(void* p)
{
    DPSP_ADDPLAYERTOGROUPDATA* d = p;
    LOG("AddPlayerToGroup player=%lu group=%lu", d->idPlayer, d->idGroup);
}
static void lg_RemovePlayerFromGroup(void* p)
{
    DPSP_REMOVEPLAYERFROMGROUPDATA* d = p;
    LOG("RemovePlayerFromGroup player=%lu group=%lu", d->idPlayer, d->idGroup);
}
static void lg_CreatePlayer(void* p)
{
    DPSP_CREATEPLAYERDATA* d = p;
    LOG("CreatePlayer id=%lu flags=0x%08lX hdr=%p", d->idPlayer, d->dwFlags, d->lpSPMessageHeader);
    log_hex("hdr", d->lpSPMessageHeader, g_header);
}
static void lg_DeletePlayer(void* p)
{
    DPSP_DELETEPLAYERDATA* d = p;
    LOG("DeletePlayer id=%lu flags=0x%08lX", d->idPlayer, d->dwFlags);
}
static void lg_CreateGroup(void* p)
{
    DPSP_CREATEGROUPDATA* d = p;
    LOG("CreateGroup id=%lu flags=0x%08lX hdr=%p", d->idGroup, d->dwFlags, d->lpSPMessageHeader);
}
static void lg_DeleteGroup(void* p)
{
    DPSP_DELETEGROUPDATA* d = p;
    LOG("DeleteGroup id=%lu flags=0x%08lX", d->idGroup, d->dwFlags);
}
static void lg_GetAddress(void* p)
{
    DPSP_GETADDRESSDATA* d = p;
    LOG("GetAddress player=%lu flags=0x%08lX", d->idPlayer, d->dwFlags);
}
static void lg_GetAddressChoices(void* p) { (void)p; LOG("GetAddressChoices"); }
static void lg_GetCaps(void* p)
{
    DPSP_GETCAPSDATA* d = p;
    LOG("GetCaps player=%lu flags=0x%08lX capsSize=%lu",
        d->idPlayer, d->dwFlags, d->lpCaps ? d->lpCaps->dwSize : 0);
}
static void lg_Open(void* p)
{
    DPSP_OPENDATA* d = p;
    LOG("Open create=%d hdr=%p returnStatus=%d openFlags=0x%08lX sessionFlags=0x%08lX",
        d->bCreate, d->lpSPMessageHeader, d->bReturnStatus, d->dwOpenFlags, d->dwSessionFlags);
    log_hex("hdr", d->lpSPMessageHeader, g_header);
}
static void lg_Close(void* p)       { (void)p; LOG("Close"); }
static void lg_Shutdown(void* p)    { (void)p; LOG("Shutdown"); }
static void lg_CloseEx(void* p)     { (void)p; LOG("CloseEx"); }
static void lg_ShutdownEx(void* p)  { (void)p; LOG("ShutdownEx"); }
static void lg_Cancel(void* p)
{
    DPSP_CANCELDATA* d = p;
    LOG("Cancel flags=0x%08lX count=%lu", d->dwFlags, d->cSPMsgID);
}
static void lg_GetMessageQueue(void* p)
{
    DPSP_GETMESSAGEQUEUEDATA* d = p;
    LOG("GetMessageQueue flags=0x%08lX from=%lu to=%lu", d->dwFlags, d->idFrom, d->idTo);
}

/* ---- passthrough mode: wrap the real dpwsockx.dll ---------------------- */

static DPSP_SPCALLBACKS g_real;          /* the real provider's table */
static HMODULE          g_realdll;

#define PASS(name) \
    static HRESULT WINAPI pt_##name(void* p) \
    { \
        HRESULT hr; \
        lg_##name(p); \
        hr = g_real.name(p); \
        LOG("  %s -> 0x%08lX", #name, hr); \
        return hr; \
    }
PASS(EnumSessions) PASS(Reply) PASS(Send) PASS(AddPlayerToGroup) PASS(Close)
PASS(CreateGroup) PASS(CreatePlayer) PASS(DeleteGroup) PASS(DeletePlayer)
PASS(GetAddress) PASS(GetCaps) PASS(Open) PASS(RemovePlayerFromGroup)
PASS(SendToGroup) PASS(Shutdown) PASS(CloseEx) PASS(ShutdownEx)
PASS(GetAddressChoices) PASS(SendEx) PASS(SendToGroupEx) PASS(Cancel)
PASS(GetMessageQueue)
#undef PASS

#define HAS_FIELD(cb, field) \
    ((cb)->dwSize >= offsetof(DPSP_SPCALLBACKS, field) + sizeof((cb)->field))

static HRESULT init_passthrough(LPSPINITDATA d)
{
    char path[MAX_PATH];
    LPDPSP_SPCALLBACKS cb = d->lpCB;
    HRESULT (WINAPI *real_init)(LPSPINITDATA);
    HRESULT hr;
    DWORD n;

    if (!g_realdll)
    {
        if (g_realpath[0])
            snprintf(path, sizeof(path), "%s", g_realpath);
        else
        {
            /* System32 in a 32-bit process is redirected to SysWOW64. */
            GetSystemDirectoryA(path, MAX_PATH);
            strncat(path, "\\dpwsockx.dll", sizeof(path) - strlen(path) - 1);
        }
        g_realdll = LoadLibraryA(path);
        if (!g_realdll || g_realdll == g_self)
        {
            LOG("passthrough: cannot load real provider %s (error %lu)", path, GetLastError());
            g_realdll = NULL;
            return DPERR_UNAVAILABLE;
        }
        LOG("passthrough: loaded %s", path);
    }
    real_init = (HRESULT (WINAPI*)(LPSPINITDATA))GetProcAddress(g_realdll, "SPInit");
    if (!real_init)
    {
        LOG("passthrough: real provider has no SPInit");
        return DPERR_UNAVAILABLE;
    }

    hr = real_init(d);
    LOG("passthrough: real SPInit -> 0x%08lX (headerSize=%lu version=0x%08lX)",
        hr, d->dwSPHeaderSize, d->dwSPVersion);
    if (FAILED(hr))
        return hr;

    /* Keep the real table, then put a logging wrapper in front of every
       entry the real provider filled in. Entries it left NULL stay NULL. */
    n = cb->dwSize < sizeof(g_real) ? cb->dwSize : sizeof(g_real);
    memcpy(&g_real, cb, n);
    g_header = d->dwSPHeaderSize;
#define WRAP(field) do { if (HAS_FIELD(cb, field) && cb->field) cb->field = pt_##field; } while (0)
    WRAP(EnumSessions); WRAP(Reply); WRAP(Send); WRAP(AddPlayerToGroup); WRAP(Close);
    WRAP(CreateGroup); WRAP(CreatePlayer); WRAP(DeleteGroup); WRAP(DeletePlayer);
    WRAP(GetAddress); WRAP(GetCaps); WRAP(Open); WRAP(RemovePlayerFromGroup);
    WRAP(SendToGroup); WRAP(Shutdown); WRAP(CloseEx); WRAP(ShutdownEx);
    WRAP(GetAddressChoices); WRAP(SendEx); WRAP(SendToGroupEx); WRAP(Cancel);
    WRAP(GetMessageQueue);
#undef WRAP
    return hr;
}

/* ---- entry point called by DirectPlay --------------------------------- */

static const GUID SP_GUID        = { 0xE3945F72, 0x6E05, 0x41F3, { 0xAA, 0x57, 0xC4, 0xAB, 0xA3, 0xED, 0xF2, 0x65 } };
static const GUID DPSPGUID_IPX   = { 0x685BC400, 0x9D2C, 0x11CF, { 0xA9, 0xCD, 0x00, 0xAA, 0x00, 0x68, 0x86, 0xE3 } };
static const GUID DPSPGUID_TCPIP = { 0x36E95EE0, 0x8577, 0x11CF, { 0x96, 0x0C, 0x00, 0x80, 0xC7, 0x53, 0x4E, 0x82 } };

HRESULT WINAPI SPInit(LPSPINITDATA d)
{
    char exe[MAX_PATH], guid[64];
    const char* which;
    int lobby;
    HRESULT hr;

    GetModuleFileNameA(NULL, exe, sizeof(exe));
    LOG("==== SPInit from %s", exe);
    if (!d || !d->lpCB)
    {
        LOG("SPInit: no init data -> GENERIC");
        return DPERR_GENERIC;
    }
    guid_str(d->lpGuid, guid, sizeof(guid));
    LOG("SPInit name=\"%ls\" guid=%s reserved1=0x%08lX reserved2=0x%08lX",
        d->lpszName ? d->lpszName : L"(null)", guid, d->dwReserved1, d->dwReserved2);
    LOG("SPInit address=%p addressSize=%lu callbackTableSize=%lu (full table=%u)",
        d->lpAddress, d->dwAddressSize, d->lpCB->dwSize, (unsigned)sizeof(DPSP_SPCALLBACKS));

    if (d->lpGuid && IsEqualGUID(d->lpGuid, &SP_GUID))
        which = "own GUID", lobby = 1;
    else if (d->lpGuid && IsEqualGUID(d->lpGuid, &DPSPGUID_IPX))
        which = "IPX", lobby = !g_ipx_passthrough;
    else if (d->lpGuid && IsEqualGUID(d->lpGuid, &DPSPGUID_TCPIP))
        which = "DirectPlay TCP/IP", lobby = 0;
    else
        which = "unknown provider", lobby = 0;

    LOG("SPInit: %s -> %s mode", which, lobby ? "lobby" : "passthrough");
    hr = lobby ? net_init(d) : init_passthrough(d);
    LOG("SPInit -> 0x%08lX (headerSize=%lu version=0x%08lX)", hr, d->dwSPHeaderSize, d->dwSPVersion);
    return hr;
}

/* ---- registration (regsvr32) ------------------------------------------ */

static LONG set_sz(HKEY k, const wchar_t* name, const wchar_t* val)
{
    return RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)val,
                          (DWORD)((wcslen(val) + 1) * sizeof(wchar_t)));
}

static LONG set_dw(HKEY k, const wchar_t* name, DWORD val)
{
    return RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE*)&val, sizeof(val));
}

STDAPI DllRegisterServer(void)
{
    wchar_t path[MAX_PATH];
    HKEY k;
    LONG err;

    GetModuleFileNameW(g_self, path, MAX_PATH);
    /* KEY_WOW64_32KEY: always the 32-bit view (WOW6432Node on 64-bit Windows),
       which is where 32-bit DirectPlay looks, whichever regsvr32 is used. */
    err = RegCreateKeyExW(HKEY_LOCAL_MACHINE, SP_REGKEY, 0, NULL, 0,
                          KEY_WRITE | KEY_WOW64_32KEY, NULL, &k, NULL);
    if (err != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(err);   /* 5 = access denied: run as administrator */

    if (!err) err = set_sz(k, L"Guid", SP_GUID_W);
    if (!err) err = set_sz(k, L"Path", path);
    if (!err) err = set_sz(k, L"DescriptionA", SP_NAME_W);
    if (!err) err = set_sz(k, L"DescriptionW", SP_NAME_W);
    if (!err) err = set_dw(k, L"dwReserved1", 0);
    if (!err) err = set_dw(k, L"dwReserved2", 0);
    RegCloseKey(k);
    LOG("DllRegisterServer path=%ls -> %ld", path, err);
    return err ? HRESULT_FROM_WIN32(err) : S_OK;
}

STDAPI DllUnregisterServer(void)
{
    LONG err = RegDeleteKeyExW(HKEY_LOCAL_MACHINE, SP_REGKEY, KEY_WOW64_32KEY, 0);
    LOG("DllUnregisterServer -> %ld", err);
    if (err == ERROR_FILE_NOT_FOUND)
        return S_OK;
    return err ? HRESULT_FROM_WIN32(err) : S_OK;
}

/* ---- IPX entry (regsvr32 /n /i:ipx dpwebsp.dll) ----------------------- */
/* Windows Vista and later have no IPX provider, so DirectPlay's list has no
   IPX entry and HoMM2 ends up calling DirectPlayCreate(NULL) ->
   DPERR_INVALIDPARAMS. This adds "IPX Connection For DirectPlay" with the
   standard IPX GUID, pointing at this DLL. If an IPX entry already exists,
   its Path is redirected instead and the original saved.
   "regsvr32 /u /n /i:ipx dpwebsp.dll" undoes either. */

#define DP_SP_ROOT   L"SOFTWARE\\Microsoft\\DirectPlay\\Service Providers"
#define IPX_NAME_W   L"IPX Connection For DirectPlay"
#define IPX_GUID_W   L"{685BC400-9D2C-11CF-A9CD-00AA006886E3}"
#define SAVED_PATH_W L"dpwebsp_OriginalPath"
#define CREATED_W    L"dpwebsp_Created"

static LONG open_ipx_key(HKEY* out, wchar_t* name, DWORD namelen)
{
    HKEY root;
    wchar_t guid[64];
    LONG err = RegOpenKeyExW(HKEY_LOCAL_MACHINE, DP_SP_ROOT, 0,
                             KEY_READ | KEY_WOW64_32KEY, &root);
    if (err)
        return err;
    for (DWORD i = 0; ; i++)
    {
        DWORD n = namelen, sz = sizeof(guid), type;
        HKEY k;
        err = RegEnumKeyExW(root, i, name, &n, NULL, NULL, NULL, NULL);
        if (err)
            break;
        if (RegOpenKeyExW(root, name, 0, KEY_READ | KEY_SET_VALUE | KEY_WOW64_32KEY, &k))
            continue;
        if (!RegQueryValueExW(k, L"Guid", NULL, &type, (BYTE*)guid, &sz) &&
            type == REG_SZ && !_wcsicmp(guid, IPX_GUID_W))
        {
            RegCloseKey(root);
            *out = k;
            return ERROR_SUCCESS;
        }
        RegCloseKey(k);
    }
    RegCloseKey(root);
    return err == ERROR_NO_MORE_ITEMS ? ERROR_FILE_NOT_FOUND : err;
}

STDAPI DllInstall(BOOL install, PCWSTR cmd)
{
    wchar_t self[MAX_PATH], path[MAX_PATH], name[256];
    DWORD sz = sizeof(path), type, created = 0, csz = sizeof(created);
    HKEY k;
    LONG err;

    if (!cmd || _wcsicmp(cmd, L"ipx"))
        return E_INVALIDARG;
    GetModuleFileNameW(g_self, self, MAX_PATH);
    err = open_ipx_key(&k, name, 256);

    if (install)
    {
        if (err == ERROR_FILE_NOT_FOUND)
        {
            /* No IPX provider (normal on Vista and later): create one. */
            err = RegCreateKeyExW(HKEY_LOCAL_MACHINE, DP_SP_ROOT L"\\" IPX_NAME_W, 0, NULL, 0,
                                  KEY_WRITE | KEY_WOW64_32KEY, NULL, &k, NULL);
            if (err)
            {
                LOG("DllInstall: cannot create IPX entry -> %ld (5 = run as administrator)", err);
                return HRESULT_FROM_WIN32(err);
            }
            if (!err) err = set_sz(k, L"Guid", IPX_GUID_W);
            if (!err) err = set_sz(k, L"Path", self);
            if (!err) err = set_sz(k, L"DescriptionA", IPX_NAME_W);
            if (!err) err = set_sz(k, L"DescriptionW", IPX_NAME_W);
            if (!err) err = set_dw(k, L"dwReserved1", 0);
            if (!err) err = set_dw(k, L"dwReserved2", 0);
            if (!err) err = set_dw(k, CREATED_W, 1);
            LOG("DllInstall: created IPX entry -> %ls -> %ld", self, err);
        }
        else if (!err)
        {
            /* Existing IPX entry: save its Path once, then redirect it. */
            if (RegQueryValueExW(k, SAVED_PATH_W, NULL, &type, (BYTE*)path, &sz) &&
                RegQueryValueExW(k, CREATED_W, NULL, &type, (BYTE*)&created, &csz))
            {
                sz = sizeof(path);
                err = RegQueryValueExW(k, L"Path", NULL, &type, (BYTE*)path, &sz);
                if (!err) err = set_sz(k, SAVED_PATH_W, path);
            }
            if (!err) err = set_sz(k, L"Path", self);
            LOG("DllInstall: IPX entry \"%ls\" redirected to %ls -> %ld", name, self, err);
        }
        else
            LOG("DllInstall: cannot open DirectPlay providers -> %ld", err);
    }
    else
    {
        if (err == ERROR_FILE_NOT_FOUND)
            return S_OK;                                   /* nothing to undo */
        if (!err && !RegQueryValueExW(k, CREATED_W, NULL, &type, (BYTE*)&created, &csz) && created)
        {
            RegCloseKey(k);
            k = NULL;
            {
                wchar_t full[512];
                swprintf(full, 512, L"%ls\\%ls", DP_SP_ROOT, name);
                err = RegDeleteKeyExW(HKEY_LOCAL_MACHINE, full, KEY_WOW64_32KEY, 0);
            }
            LOG("DllInstall: removed IPX entry we created -> %ld", err);
        }
        else if (!err)
        {
            err = RegQueryValueExW(k, SAVED_PATH_W, NULL, &type, (BYTE*)path, &sz);
            if (!err) err = set_sz(k, L"Path", path);
            if (!err) RegDeleteValueW(k, SAVED_PATH_W);
            if (err == ERROR_FILE_NOT_FOUND) err = 0;
            LOG("DllInstall: IPX entry restored -> %ld", err);
        }
    }
    if (k)
        RegCloseKey(k);
    return err ? HRESULT_FROM_WIN32(err) : S_OK;
}

/* ---- DllMain ---------------------------------------------------------- */

static void load_settings(void)
{
    char* ini = g_ini;
    snprintf(g_ini, sizeof(g_ini), "%sdpwebsp.ini", g_dir);
    g_popup    = GetPrivateProfileIntA("dpwebsp", "Popup", 0, ini);
    g_hexbytes = GetPrivateProfileIntA("dpwebsp", "HexBytes", 64, ini);
    g_header   = GetPrivateProfileIntA("dpwebsp", "HeaderSize", 16, ini);
    {
        char mode[32];
        GetPrivateProfileStringA("dpwebsp", "IpxMode", "lobby", mode, sizeof(mode), ini);
        g_ipx_passthrough = !_stricmp(mode, "passthrough");
    }
    GetPrivateProfileStringA("dpwebsp", "RealProvider", "", g_realpath, sizeof(g_realpath), ini);
    if (g_hexbytes < 0) g_hexbytes = 0;
    if (g_header > 256) g_header = 256;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
    {
        char* slash;
        g_self = inst;
        DisableThreadLibraryCalls(inst);
        InitializeCriticalSection(&g_logcs);
        GetModuleFileNameA(inst, g_dir, sizeof(g_dir));
        slash = strrchr(g_dir, '\\');
        if (slash) slash[1] = 0; else g_dir[0] = 0;
        load_settings();
    }
    else if (reason == DLL_PROCESS_DETACH)
    {
        if (g_log)
        {
            LOG("unloaded");
            fclose(g_log);
            g_log = NULL;
        }
        DeleteCriticalSection(&g_logcs);
    }
    return TRUE;
}
