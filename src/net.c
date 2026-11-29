/*
 * net.c - LAN transport for the dpwebsp DirectPlay service provider.
 *
 * Roles
 *   Host  (IDirectPlay::Open with DPOPEN_CREATE)
 *         UDP socket on Port: answers session searches.
 *         TCP listener on Port: one connection per guest.
 *         Relays guest-to-guest traffic, routing by DirectPlay player id.
 *   Guest (IDirectPlay::EnumSessions, then Open with DPOPEN_JOIN)
 *         UDP socket on a free port: broadcasts session searches.
 *         One TCP connection to the host, carrying everything after the search.
 *
 * The 16-byte SP header
 *   DirectPlay reserves g_header bytes in front of every message for us and
 *   hands the header of a received message back to us later (in Reply, in
 *   Open when joining, in CreatePlayer for remote players). On receive we
 *   overwrite it with the message's return address (SPHDR), so those later
 *   calls know where to send.
 *
 * TCP framing
 *   FRAME (16 bytes) + payload. payload = a complete DirectPlay message,
 *   including the 16 header bytes.
 */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "common.h"
#include "h2list.h"

/* ---- wire structures --------------------------------------------------- */

#define HDR_MAGIC   0x50533248u          /* "H2SP" */
#define HF_UDP      0x0001               /* message arrived by UDP: reply by UDP */

#pragma pack(push, 1)
typedef struct
{
    DWORD magic;
    DWORD ip;        /* IPv4 of the sender, network order */
    WORD  port;      /* UDP/TCP port of the sender, network order */
    WORD  flags;     /* HF_* */
    DWORD client;    /* sender's client id: 1 = host, 2.. = guests, 0 = unknown */
} SPHDR;

typedef struct
{
    DWORD len;       /* payload bytes after this frame header */
    DWORD kind;      /* K_* */
    DWORD from;      /* client id of the original sender */
    DWORD to;        /* K_DATA: destination player id, TO_ALL, or 0 = name server */
} FRAME;
#pragma pack(pop)

#define K_WELCOME   1                    /* host -> guest: "to" = your client id */
#define K_DATA      2
#define TO_ALL      0xFFFFFFFFu
#define HOST_ID     1u
#define MAX_CONNS   16
#define MAX_FRAME   (1u << 20)

typedef struct { DWORD magic; DWORD client; } PLAYERDATA;   /* stored per player */

/* ---- IDirectPlaySP (only the methods we call) -------------------------- */

typedef struct { void** lpVtbl; } ISP;
typedef HRESULT (WINAPI *PGetSPPlayerData)(ISP*, DPID, LPVOID*, LPDWORD, DWORD);
typedef HRESULT (WINAPI *PHandleMessage)(ISP*, LPVOID, DWORD, LPVOID);
typedef HRESULT (WINAPI *PSetSPPlayerData)(ISP*, DPID, LPVOID, DWORD, DWORD);
#define ISP_GETSPPLAYERDATA 8
#define ISP_HANDLEMESSAGE   9
#define ISP_SETSPPLAYERDATA 10
#define DPGET_LOCAL 1
#define DPSET_LOCAL 1
#define DPLAYI_PLAYER_PLAYERLOCAL 0x00000008

/* ---- state (one DirectPlay object at a time) --------------------------- */

typedef struct
{
    SOCKET           s;
    DWORD            id;
    BOOL             used;
    CRITICAL_SECTION send_cs;
    unsigned char*   buf;
    DWORD            have, cap;
} CONN;

static ISP*             g_isp;
static CRITICAL_SECTION g_lock;          /* sockets and connection table */
static BOOL             g_lock_init;
static HANDLE           g_thread;
static volatile LONG    g_stop;
static BOOL             g_wsa;

static BOOL   g_host;
static DWORD  g_self_id;                 /* our client id; 0 until known */
static WORD   g_port = 47650;
static SOCKET g_udp = INVALID_SOCKET;
static SOCKET g_listen = INVALID_SOCKET;
static CONN   g_conns[MAX_CONNS];        /* host: guests. guest: [0] = host */
static DWORD  g_next_id = 2;

/* Held-back "player deleted" messages (HoldPlayerDelete). */
#define MAX_HELD 32
typedef struct { DWORD due; DWORD size; unsigned char* msg; } HELD;
static HELD   g_held[MAX_HELD];
static DWORD  g_hold_ms;                 /* 0 = deliver at once */

static BOOL   g_asked;                   /* join dialog shown for this object */
static char   g_join[256];               /* "" = broadcast, else host[:port] */

/* Guest: the games that answered a search, for the player to choose from
   (GameList, HoMM2 only). Until a choice is made their answers are kept
   here instead of going to DirectPlay; after it, only the chosen host's do. */
#define MAX_FOUND        16
#define DP_ENUMSESSIONSREPLY 1           /* DirectPlay command id */
typedef struct { DWORD ip; WORD port; DWORD cur, max; char name[64]; char host[64]; } FOUND;

/* The host tags its answers to a search with who is hosting: a trailer
   after the DirectPlay message, "<text>\0" + WORD length of that + "H2HI".
   The guest takes it off again before DirectPlay sees the message. The text
   is the host's player name (DPWEBSP_PLAYER, set by dpproxy) and PC name. */
#define HI_MAGIC 0x49483248u             /* "H2HI" */
static FOUND          g_found[MAX_FOUND];
static int            g_nfound;
static DWORD          g_found_first;     /* tick of the first answer */
static volatile LONG  g_listmode;        /* collecting answers for the list */
static volatile LONG  g_picked;          /* a game was chosen: g_pick_ip/port */
static DWORD          g_pick_ip;
static WORD           g_pick_port;
static int            g_list_seen;       /* games known when the list was cancelled */

/* ---- small helpers ----------------------------------------------------- */

static const char* ipstr(DWORD ip_net, WORD port_net, char* buf)
{
    unsigned char* b = (unsigned char*)&ip_net;
    sprintf(buf, "%u.%u.%u.%u:%u", b[0], b[1], b[2], b[3], ntohs(port_net));
    return buf;
}

/* DirectPlay command id of a message, for the log (0 = app/game data). */
static unsigned dp_cmd(const unsigned char* msg, DWORD size)
{
    if (size >= g_header + 8 && !memcmp(msg + g_header, "play", 4))
        return msg[g_header + 4] | (msg[g_header + 5] << 8);
    return 0;
}

static void stamp_self(void* msg)
{
    SPHDR* h = msg;
    memset(h, 0, sizeof(*h));
    h->magic = HDR_MAGIC;
    h->client = g_self_id;
}

static HRESULT deliver(unsigned char* msg, DWORD size)
{
    if (!g_isp || size <= g_header)
        return DPERR_GENERIC;
    return ((PHandleMessage)g_isp->lpVtbl[ISP_HANDLEMESSAGE])(g_isp, msg + g_header, size - g_header, msg);
}

#define DPSP_MSG_DELETEPLAYER 0x000B

/* Deliver now, or (for DirectPlay's "player deleted") hold it for g_hold_ms. */
static void deliver_or_hold(unsigned char* msg, DWORD size)
{
    if (g_hold_ms && dp_cmd(msg, size) == DPSP_MSG_DELETEPLAYER)
    {
        for (int i = 0; i < MAX_HELD; i++)
            if (!g_held[i].msg)
            {
                g_held[i].msg = malloc(size);
                if (!g_held[i].msg)
                    break;
                memcpy(g_held[i].msg, msg, size);
                g_held[i].size = size;
                g_held[i].due = GetTickCount() + g_hold_ms;
                LOG("net: holding \"player deleted\" for %lu ms", g_hold_ms);
                return;
            }
    }
    deliver(msg, size);
}

static void release_held(BOOL drop)
{
    DWORD now = GetTickCount();
    for (int i = 0; i < MAX_HELD; i++)
        if (g_held[i].msg && (drop || (LONG)(now - g_held[i].due) >= 0))
        {
            if (!drop)
            {
                LOG("net: delivering held \"player deleted\"");
                deliver(g_held[i].msg, g_held[i].size);
            }
            free(g_held[i].msg);
            g_held[i].msg = NULL;
        }
}

static DWORD player_client(DPID id)
{
    PLAYERDATA* pd = NULL;
    DWORD size = 0;
    if (!g_isp)
        return 0;
    if (FAILED(((PGetSPPlayerData)g_isp->lpVtbl[ISP_GETSPPLAYERDATA])(g_isp, id, (LPVOID*)&pd, &size, DPGET_LOCAL)))
        return 0;
    if (!pd || size < sizeof(*pd) || pd->magic != HDR_MAGIC)
        return 0;
    return pd->client;
}

static BOOL send_all(SOCKET s, const void* data, int len)
{
    const char* p = data;
    while (len > 0)
    {
        int n = send(s, p, len, 0);
        if (n <= 0)
            return FALSE;
        p += n;
        len -= n;
    }
    return TRUE;
}

static BOOL send_frame(CONN* c, DWORD kind, DWORD from, DWORD to, const void* data, DWORD len)
{
    FRAME f = { len, kind, from, to };
    BOOL ok = FALSE;
    EnterCriticalSection(&c->send_cs);
    if (c->used && c->s != INVALID_SOCKET)
        ok = send_all(c->s, &f, sizeof(f)) && (!len || send_all(c->s, data, (int)len));
    LeaveCriticalSection(&c->send_cs);
    return ok;
}

static CONN* conn_by_id(DWORD id)
{
    for (int i = 0; i < MAX_CONNS; i++)
        if (g_conns[i].used && g_conns[i].id == id)
            return &g_conns[i];
    return NULL;
}

static void conn_close(CONN* c, const char* why)
{
    EnterCriticalSection(&c->send_cs);
    if (c->used)
    {
        LOG("net: connection to client %lu closed (%s)", c->id, why);
        closesocket(c->s);
        c->s = INVALID_SOCKET;
        c->used = FALSE;
        c->have = 0;
    }
    LeaveCriticalSection(&c->send_cs);
}

static CONN* conn_add(SOCKET s, DWORD id)
{
    for (int i = 0; i < MAX_CONNS; i++)
    {
        CONN* c = &g_conns[i];
        if (!c->used)
        {
            EnterCriticalSection(&c->send_cs);
            c->s = s;
            c->id = id;
            c->have = 0;
            c->used = TRUE;
            LeaveCriticalSection(&c->send_cs);
            return c;
        }
    }
    return NULL;
}

/* Close our side politely: send FIN, keep reading (the network thread still
   delivers any last messages, e.g. "player left"), and wait for the peer to
   close too. A plain closesocket() with unread data would send a reset,
   which can make the other side drop messages it already received. */
static void close_gracefully(void)
{
    BOOL any = FALSE;
    for (int i = 0; i < MAX_CONNS; i++)
    {
        CONN* c = &g_conns[i];
        EnterCriticalSection(&c->send_cs);
        if (c->used && c->s != INVALID_SOCKET)
        {
            shutdown(c->s, SD_SEND);
            any = TRUE;
        }
        LeaveCriticalSection(&c->send_cs);
    }
    if (!any)
        return;
    if (g_thread && GetCurrentThreadId() != GetThreadId(g_thread))
    {
        for (int waited = 0; waited < 1000; waited += 20)
        {
            BOOL open = FALSE;
            for (int i = 0; i < MAX_CONNS; i++)
                open |= g_conns[i].used;
            if (!open)
            {
                LOG("net: all connections closed cleanly after %d ms", waited);
                return;
            }
            Sleep(20);
        }
        LOG("net: peers did not close within 1 s, closing anyway");
    }
}

static void close_all(void)
{
    close_gracefully();
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < MAX_CONNS; i++)
        conn_close(&g_conns[i], "session closed");
    if (g_udp != INVALID_SOCKET) { closesocket(g_udp); g_udp = INVALID_SOCKET; }
    if (g_listen != INVALID_SOCKET) { closesocket(g_listen); g_listen = INVALID_SOCKET; }
    g_host = FALSE;
    g_self_id = 0;
    g_next_id = 2;
    LeaveCriticalSection(&g_lock);
}

/* ---- host: routing ------------------------------------------------------ */

/* Host received (or produced) a message for player "to". Forward it to the
   guest that owns the player, or to every guest when unknown or TO_ALL.
   Returns TRUE if the host itself should also handle it. */
static BOOL host_route(DWORD from, DWORD to, const unsigned char* msg, DWORD size)
{
    DWORD owner;
    if (to == TO_ALL)
        owner = 0;
    else if (to == 0)
        return TRUE;                      /* name server = the host */
    else
    {
        owner = player_client(to);
        if (owner == HOST_ID)
            return TRUE;
        if (owner)
        {
            CONN* c = conn_by_id(owner);
            if (c && owner != from)
                send_frame(c, K_DATA, from, to, msg, size);
            return FALSE;
        }
    }
    /* TO_ALL or unknown owner: every guest except the sender, plus the host. */
    for (int i = 0; i < MAX_CONNS; i++)
        if (g_conns[i].used && g_conns[i].id != from)
            send_frame(&g_conns[i], K_DATA, from, to, msg, size);
    return TRUE;
}

/* ---- network thread ---------------------------------------------------- */

static unsigned char g_udpbuf[65536];

/* Remember a game that answered our search. body = the DirectPlay
   EnumSessionsReply: 8-byte envelope, DPSESSIONDESC2 (80 bytes), DWORD offset
   of the session name, then the name in UTF-16. */
static void found_add(DWORD ip, WORD port, const unsigned char* body, int len, const char* host)
{
    FOUND f = { 0 };
    char a[32];
    if (host)
        snprintf(f.host, sizeof(f.host), "%s", host);
    int i;
    f.ip = ip;
    f.port = port;
    if (len >= 92)
    {
        DWORD off = *(const DWORD*)(body + 88);
        int chars;
        f.max = *(const DWORD*)(body + 8 + 40);
        f.cur = *(const DWORD*)(body + 8 + 44);
        if (off < 92 || off >= (DWORD)len)
            off = 92;
        chars = (len - (int)off) / 2;
        if (chars > 0)
        {
            WCHAR w[64];
            int k;
            for (k = 0; k < chars && k < 63; k++)
            {
                w[k] = (WCHAR)(body[off + 2 * k] | (body[off + 2 * k + 1] << 8));
                if (!w[k])
                    break;
            }
            w[k] = 0;
            WideCharToMultiByte(CP_ACP, 0, w, -1, f.name, sizeof(f.name), "?", NULL);
        }
    }
    EnterCriticalSection(&g_lock);
    for (i = 0; i < g_nfound; i++)
        if (g_found[i].ip == ip && g_found[i].port == port)
            break;
    if (i == g_nfound && g_nfound < MAX_FOUND)
    {
        if (!g_nfound)
            g_found_first = GetTickCount();
        g_nfound++;
        LOG("net: found game \"%s\" hosted by \"%s\" (%lu/%lu players) at %s", f.name, f.host, f.cur, f.max,
            ipstr(ip, port, a));
        log_hex("reply", body, (DWORD)len);
    }
    if (i < MAX_FOUND)
        g_found[i] = f;
    LeaveCriticalSection(&g_lock);
}

static void found_reset(void)
{
    EnterCriticalSection(&g_lock);
    g_nfound = 0;
    g_list_seen = 0;
    g_picked = 0;
    LeaveCriticalSection(&g_lock);
}

/* Guest: take the host's trailer off a received message; returns the new size. */
static int strip_host_info(unsigned char* msg, int n, char* host, size_t size)
{
    DWORD magic;
    WORD len;
    host[0] = 0;
    if (n < (int)g_header + 6)
        return n;
    memcpy(&magic, msg + n - 4, 4);
    memcpy(&len, msg + n - 6, 2);
    if (magic != HI_MAGIC || len == 0 || len > 200 || n - 6 - len < (int)g_header + 8 || msg[n - 7] != 0)
        return n;
    snprintf(host, size, "%s", (const char*)(msg + n - 6 - len));
    return n - 6 - len;
}

/* Host: the trailer for an answer to a search. Returns its size (0 = none). */
static int host_info(unsigned char* out, int room)
{
    char player[64] = { 0 }, pc[64] = { 0 }, text[160];
    DWORD pcn = sizeof(pc);
    WORD len;
    GetEnvironmentVariableA("DPWEBSP_PLAYER", player, sizeof(player));
    GetComputerNameA(pc, &pcn);
    if (player[0] && pc[0])
        snprintf(text, sizeof(text), "%.24s (%.20s)", player, pc);
    else
        snprintf(text, sizeof(text), "%.24s", player[0] ? player : pc);
    len = (WORD)(strlen(text) + 1);
    if (len < 2 || len + 6 > room)
        return 0;
    memcpy(out, text, len);
    memcpy(out + len, &len, 2);
    {
        DWORD m = HI_MAGIC;
        memcpy(out + len + 2, &m, 4);
    }
    return len + 6;
}

static void on_udp(void)
{
    char hostinfo[64];
    struct sockaddr_in from;
    int fromlen = sizeof(from);
    char a[32];
    int n = recvfrom(g_udp, (char*)g_udpbuf, sizeof(g_udpbuf), 0, (struct sockaddr*)&from, &fromlen);
    SPHDR* h = (SPHDR*)g_udpbuf;
    if (n <= (int)g_header)
        return;
    LOG("net: udp %d bytes from %s cmd=%u", n, ipstr(from.sin_addr.s_addr, from.sin_port, a),
        dp_cmd(g_udpbuf, n));
    if (!g_host)
        n = strip_host_info(g_udpbuf, n, hostinfo, sizeof(hostinfo));
    if (!g_host && dp_cmd(g_udpbuf, n) == DP_ENUMSESSIONSREPLY && !g_picked)
    {
        found_add(from.sin_addr.s_addr, from.sin_port, g_udpbuf + g_header, n - g_header, hostinfo);
        if (g_listmode)
            return;                       /* kept for the list */
    }
    if (!g_host && g_listmode && dp_cmd(g_udpbuf, n) == DP_ENUMSESSIONSREPLY)
    {
        if (from.sin_addr.s_addr != g_pick_ip || from.sin_port != g_pick_port)
            return;                       /* another game: not the one chosen */
    }
    /* Return address: reply by UDP to exactly where it came from. For a
       guest, this header (from the host's answer) is what Open(join) gets. */
    h->magic = HDR_MAGIC;
    h->ip = from.sin_addr.s_addr;
    h->port = from.sin_port;
    h->flags = HF_UDP;
    h->client = 0;
    {
        unsigned cmd = dp_cmd(g_udpbuf, n);
        HRESULT hr;
        if (g_host && cmd == 2)           /* a session search: what it asks for */
            log_hex("search", g_udpbuf + g_header, n - g_header);
        hr = deliver(g_udpbuf, n);
        if (hr != DP_OK || (g_host && cmd == 2))
            LOG("net: DirectPlay took udp cmd=%u -> 0x%08lX", cmd, (DWORD)hr);
    }
}

static void on_accept(void)
{
    SOCKET s = accept(g_listen, NULL, NULL);
    struct sockaddr_in peer;
    int len = sizeof(peer);
    char a[32];
    BOOL one = TRUE;
    CONN* c;
    DWORD id;
    if (s == INVALID_SOCKET)
        return;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char*)&one, sizeof(one));
    getpeername(s, (struct sockaddr*)&peer, &len);
    EnterCriticalSection(&g_lock);
    id = g_next_id++;
    c = conn_add(s, id);
    LeaveCriticalSection(&g_lock);
    if (!c)
    {
        LOG("net: guest %s refused, too many connections", ipstr(peer.sin_addr.s_addr, peer.sin_port, a));
        closesocket(s);
        return;
    }
    LOG("net: guest %s connected as client %lu", ipstr(peer.sin_addr.s_addr, peer.sin_port, a), id);
    send_frame(c, K_WELCOME, HOST_ID, id, NULL, 0);
}

static void on_frame(CONN* c, FRAME* f, unsigned char* payload)
{
    SPHDR* h = (SPHDR*)payload;
    BOOL local = TRUE;
    if (f->kind != K_DATA || f->len <= g_header)
        return;
    if (dp_cmd(payload, f->len))
        LOG("net: from client %lu: DirectPlay cmd %u, %lu bytes, to %lu",
            c->id, dp_cmd(payload, f->len), f->len, f->to);
    if (g_host)
    {
        f->from = c->id;                  /* a guest can only speak for itself */
        local = host_route(f->from, f->to, payload, f->len);
    }
    if (!local)
        return;
    memset(h, 0, sizeof(*h));
    h->magic = HDR_MAGIC;
    h->client = f->from;                  /* reply / route back to the original sender */
    deliver_or_hold(payload, f->len);
}

static void on_tcp(CONN* c)
{
    int n;
    if (c->cap - c->have < 65536)
    {
        DWORD cap = c->cap ? c->cap * 2 : 131072;
        unsigned char* nb = realloc(c->buf, cap);
        if (!nb) { conn_close(c, "out of memory"); return; }
        c->buf = nb;
        c->cap = cap;
    }
    n = recv(c->s, (char*)c->buf + c->have, (int)(c->cap - c->have), 0);
    if (n <= 0)
    {
        char why[64];
        if (n == 0)
            snprintf(why, sizeof(why), "closed by peer");
        else
            snprintf(why, sizeof(why), "receive error %d%s", WSAGetLastError(),
                     WSAGetLastError() == WSAECONNRESET ? " = connection reset" : "");
        conn_close(c, why);
        return;
    }
    c->have += n;
    while (c->have >= sizeof(FRAME))
    {
        FRAME f;
        memcpy(&f, c->buf, sizeof(f));
        if (f.len > MAX_FRAME) { conn_close(c, "bad frame"); return; }
        if (c->have < sizeof(FRAME) + f.len)
            break;
        on_frame(c, &f, c->buf + sizeof(FRAME));
        if (!c->used)
            return;
        c->have -= sizeof(FRAME) + f.len;
        memmove(c->buf, c->buf + sizeof(FRAME) + f.len, c->have);
    }
}

static DWORD WINAPI net_thread(LPVOID arg)
{
    (void)arg;
    LOG("net: thread started");
    while (!g_stop)
    {
        fd_set rd;
        release_held(FALSE);
        struct timeval tv = { 0, 100000 };
        int count = 0;
        FD_ZERO(&rd);
        EnterCriticalSection(&g_lock);
        if (g_udp != INVALID_SOCKET)    { FD_SET(g_udp, &rd); count++; }
        if (g_listen != INVALID_SOCKET) { FD_SET(g_listen, &rd); count++; }
        for (int i = 0; i < MAX_CONNS; i++)
            if (g_conns[i].used) { FD_SET(g_conns[i].s, &rd); count++; }
        LeaveCriticalSection(&g_lock);
        if (!count)
        {
            Sleep(50);
            continue;
        }
        if (select(0, &rd, NULL, NULL, &tv) <= 0)
            continue;
        /* Messages are handed to DirectPlay without holding g_lock, because
           DirectPlay may call straight back into Reply/Send. */
        if (g_udp != INVALID_SOCKET && FD_ISSET(g_udp, &rd))
            on_udp();
        if (g_listen != INVALID_SOCKET && FD_ISSET(g_listen, &rd))
            on_accept();
        for (int i = 0; i < MAX_CONNS; i++)
            if (g_conns[i].used && FD_ISSET(g_conns[i].s, &rd))
                on_tcp(&g_conns[i]);
    }
    release_held(TRUE);
    LOG("net: thread stopped");
    return 0;
}

static void ensure_thread(void)
{
    if (!g_thread)
    {
        g_stop = 0;
        g_thread = CreateThread(NULL, 0, net_thread, NULL, 0, NULL);
    }
}

/* ---- sockets ----------------------------------------------------------- */

static SOCKET udp_open(WORD port_host_order)
{
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in a = { 0 };
    BOOL one = TRUE;
    if (s == INVALID_SOCKET)
        return s;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, (char*)&one, sizeof(one));
    {
        /* Don't let ICMP "port unreachable" (e.g. the 127.0.0.1 search with no
           local host) surface as WSAECONNRESET on later receives. */
        BOOL off = FALSE;
        DWORD ret = 0;
        WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &off, sizeof(off),
                 NULL, 0, &ret, NULL, NULL);
    }
    a.sin_family = AF_INET;
    a.sin_port = htons(port_host_order);
    if (bind(s, (struct sockaddr*)&a, sizeof(a)))
    {
        LOG("net: cannot bind UDP port %u (error %d)", port_host_order, WSAGetLastError());
        closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

static void log_local_addresses(void)
{
    char name[256];
    struct addrinfo hints = { 0 }, *res, *p;
    if (gethostname(name, sizeof(name)))
        return;
    hints.ai_family = AF_INET;
    if (getaddrinfo(name, NULL, &hints, &res))
        return;
    for (p = res; p; p = p->ai_next)
    {
        char a[32];
        LOG("net: this host is reachable at %s",
            ipstr(((struct sockaddr_in*)p->ai_addr)->sin_addr.s_addr, htons(g_port), a));
    }
    freeaddrinfo(res);
}

static HRESULT host_start(void)
{
    struct sockaddr_in a = { 0 };
    close_all();
    EnterCriticalSection(&g_lock);
    g_udp = udp_open(g_port);
    g_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    a.sin_family = AF_INET;
    a.sin_port = htons(g_port);
    if (g_udp == INVALID_SOCKET || g_listen == INVALID_SOCKET ||
        bind(g_listen, (struct sockaddr*)&a, sizeof(a)) || listen(g_listen, 8))
    {
        LOG("net: cannot host on port %u (error %d). Another host on this PC, or blocked?",
            g_port, WSAGetLastError());
        LeaveCriticalSection(&g_lock);
        close_all();
        return DPERR_CANNOTCREATESERVER;
    }
    g_host = TRUE;
    g_self_id = HOST_ID;
    LeaveCriticalSection(&g_lock);
    LOG("net: hosting on UDP+TCP port %u", g_port);
    log_local_addresses();
    ensure_thread();
    return DP_OK;
}

static HRESULT guest_connect(const SPHDR* h)
{
    struct sockaddr_in a = { 0 };
    SOCKET s;
    u_long nb = 1;
    fd_set wr;
    struct timeval tv = { 5, 0 };
    int err = 0, errlen = sizeof(err);
    DWORD timeout = 5000, zero = 0;
    FRAME f;
    int got = 0;
    char as[32];
    BOOL one = TRUE;

    if (!h || h->magic != HDR_MAGIC || !h->ip)
    {
        LOG("net: join without a host address (no session chosen from a search?)");
        return DPERR_UNAVAILABLE;
    }
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = h->ip;
    a.sin_port = h->port;                  /* host uses the same port for UDP and TCP */
    LOG("net: connecting to host %s", ipstr(h->ip, h->port, as));

    s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ioctlsocket(s, FIONBIO, &nb);
    connect(s, (struct sockaddr*)&a, sizeof(a));
    FD_ZERO(&wr);
    FD_SET(s, &wr);
    if (select(0, NULL, &wr, NULL, &tv) <= 0 ||
        getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&err, &errlen) || err)
    {
        LOG("net: connect failed (error %d)", err ? err : WSAETIMEDOUT);
        closesocket(s);
        return DPERR_NOCONNECTION;
    }
    nb = 0;
    ioctlsocket(s, FIONBIO, &nb);
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char*)&one, sizeof(one));

    /* Wait for the host to assign our client id. */
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char*)&timeout, sizeof(timeout));
    while (got < (int)sizeof(f))
    {
        int n = recv(s, (char*)&f + got, sizeof(f) - got, 0);
        if (n <= 0)
            break;
        got += n;
    }
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char*)&zero, sizeof(zero));
    if (got != (int)sizeof(f) || f.kind != K_WELCOME || f.len)
    {
        LOG("net: host did not welcome us");
        closesocket(s);
        return DPERR_NOCONNECTION;
    }

    EnterCriticalSection(&g_lock);
    for (int i = 0; i < MAX_CONNS; i++)
        conn_close(&g_conns[i], "replaced");
    conn_add(s, HOST_ID);
    g_self_id = f.to;
    LeaveCriticalSection(&g_lock);
    LOG("net: joined, our client id is %lu", g_self_id);
    ensure_thread();
    return DP_OK;
}

/* Send a session search: broadcast, or to the address from the dialog. */
static void send_search(void* msg, DWORD size)
{
    struct sockaddr_in a = { 0 };
    char as[32];
    a.sin_family = AF_INET;

    if (g_join[0])
    {
        char host[256], *colon;
        struct addrinfo hints = { 0 }, *res;
        WORD port = g_port;
        snprintf(host, sizeof(host), "%s", g_join);
        colon = strrchr(host, ':');
        if (colon)
        {
            *colon = 0;
            port = (WORD)atoi(colon + 1);
        }
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo(host, NULL, &hints, &res))
        {
            LOG("net: cannot resolve \"%s\"", host);
            return;
        }
        a.sin_addr = ((struct sockaddr_in*)res->ai_addr)->sin_addr;
        a.sin_port = htons(port);
        freeaddrinfo(res);
        sendto(g_udp, msg, (int)size, 0, (struct sockaddr*)&a, sizeof(a));
        LOG("net: search sent to %s", ipstr(a.sin_addr.s_addr, a.sin_port, as));
        return;
    }
    a.sin_port = htons(g_port);
    a.sin_addr.s_addr = INADDR_BROADCAST;
    sendto(g_udp, msg, (int)size, 0, (struct sockaddr*)&a, sizeof(a));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);   /* a host on this same PC */
    sendto(g_udp, msg, (int)size, 0, (struct sockaddr*)&a, sizeof(a));
    LOG("net: search broadcast on port %u", g_port);
}

/* ---- guest: choose among the games found ------------------------------- */

/* Called on the game's thread from EnumSessions, which HoMM2 repeats every
   half second while it waits ("Waiting On Host"). Once games have had
   GameListWait ms to answer, list them in the game's own list, even just one
   (GameListAlways = 0 joins a single game without asking). CANCEL keeps waiting; the
   list comes back when another game answers. */
static void choose_game(void)
{
    static char text[MAX_FOUND][112];
    const char* items[MAX_FOUND];
    FOUND f[MAX_FOUND];
    int n, r;
    DWORD first, wait = GetPrivateProfileIntA("dpwebsp", "GameListWait", 1500, g_ini);
    char a[32];

    EnterCriticalSection(&g_lock);
    n = g_nfound;
    first = g_found_first;
    memcpy(f, g_found, sizeof(FOUND) * n);
    LeaveCriticalSection(&g_lock);
    if (n == 0 || n == g_list_seen || GetTickCount() - first < wait)
        return;

    if (n == 1 && !GetPrivateProfileIntA("dpwebsp", "GameListAlways", 1, g_ini))
        r = 0;
    else
    {
        for (int i = 0; i < n; i++)
        {
            unsigned char* b = (unsigned char*)&f[i].ip;
            /* HoMM2 names every session alike ("Heroes2 - Players 1-6"), so
               the host's name comes first when the host sent one */
            int len = snprintf(text[i], sizeof(text[i]), "%.48s - %lu of %lu players - %u.%u.%u.%u",
                               f[i].host[0] ? f[i].host : f[i].name[0] ? f[i].name : "Game",
                               f[i].cur, f[i].max, b[0], b[1], b[2], b[3]);
            if (ntohs(f[i].port) != g_port && len > 0 && len < (int)sizeof(text[i]))
                snprintf(text[i] + len, sizeof(text[i]) - len, " port %u", ntohs(f[i].port));
            items[i] = text[i];
        }
        r = h2list_choose("Join a game:", items, n, 0, logf_);
    }
    if (r == H2LIST_UNAVAILABLE)
    {
        LOG("net: game list unavailable, the game will join the first host that answers");
        g_listmode = 0;
        return;
    }
    if (r < 0)
    {
        g_list_seen = n;
        LOG("net: game list cancelled; still waiting, it comes back when another game answers");
        return;
    }
    g_pick_ip = f[r].ip;
    g_pick_port = f[r].port;
    g_picked = 1;
    {
        unsigned char* b = (unsigned char*)&f[r].ip;
        snprintf(g_join, sizeof(g_join), "%u.%u.%u.%u:%u", b[0], b[1], b[2], b[3], ntohs(f[r].port));
    }
    LOG("net: joining \"%s\" at %s", f[r].name, ipstr(f[r].ip, f[r].port, a));
}

/* ---- DirectPlay callbacks ---------------------------------------------- */

static HRESULT WINAPI cb_EnumSessions(void* p)
{
    DPSP_ENUMSESSIONSDATA* d = p;
    LOG("EnumSessions size=%lu", d->dwMessageSize);
    if (!g_asked)
    {
        int show = GetPrivateProfileIntA("dpwebsp", "JoinDialog", 1, g_ini);
        GetPrivateProfileStringA("dpwebsp", "JoinAddress", "", g_join, sizeof(g_join), g_ini);
        if (show && !join_dialog(g_join, sizeof(g_join)))
        {
            LOG("EnumSessions: join cancelled in dialog");
            return DPERR_USERCANCEL;
        }
        g_asked = TRUE;
        LOG("EnumSessions: searching %s", g_join[0] ? g_join : "the local network");
        found_reset();
        g_listmode = GetPrivateProfileIntA("dpwebsp", "GameList", 1, g_ini) && h2list_available(logf_);
        if (g_listmode)
            LOG("EnumSessions: the games found will be listed to choose from");
    }
    if (g_listmode && !g_picked)
        choose_game();
    EnterCriticalSection(&g_lock);
    if (g_udp == INVALID_SOCKET)
        g_udp = udp_open(0);
    LeaveCriticalSection(&g_lock);
    if (g_udp == INVALID_SOCKET)
        return DPERR_GENERIC;
    ensure_thread();
    stamp_self(d->lpMessage);
    send_search(d->lpMessage, d->dwMessageSize);
    return DP_OK;
}

static HRESULT WINAPI cb_Reply(void* p)
{
    DPSP_REPLYDATA* d = p;
    const SPHDR* to = d->lpSPMessageHeader;
    char as[32];
    if (!to || to->magic != HDR_MAGIC)
    {
        LOG("Reply: no return address");
        return DPERR_GENERIC;
    }
    stamp_self(d->lpMessage);
    if (to->flags & HF_UDP)
    {
        struct sockaddr_in a = { 0 };
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = to->ip;
        a.sin_port = to->port;
        static unsigned char buf[4096];
        int size = (int)d->dwMessageSize, extra = 0;
        a.sin_family = AF_INET;
        if (dp_cmd(d->lpMessage, d->dwMessageSize) == DP_ENUMSESSIONSREPLY && size < (int)sizeof(buf) - 256)
        {
            memcpy(buf, d->lpMessage, size);
            extra = host_info(buf + size, (int)sizeof(buf) - size);
        }
        if (extra)
            sendto(g_udp, (const char*)buf, size + extra, 0, (struct sockaddr*)&a, sizeof(a));
        else
            sendto(g_udp, d->lpMessage, size, 0, (struct sockaddr*)&a, sizeof(a));
        LOG("Reply: %lu bytes cmd=%u by UDP to %s", d->dwMessageSize,
            dp_cmd(d->lpMessage, d->dwMessageSize), ipstr(to->ip, to->port, as));
        return DP_OK;
    }
    {
        CONN* c = conn_by_id(g_host ? to->client : HOST_ID);
        LOG("Reply: %lu bytes cmd=%u to client %lu", d->dwMessageSize,
            dp_cmd(d->lpMessage, d->dwMessageSize), to->client);
        if (!c)
            return DPERR_NOCONNECTION;
        /* "to" = 0: the receiving side hands it to its name server or system player */
        send_frame(c, K_DATA, g_self_id, 0, d->lpMessage, d->dwMessageSize);
    }
    return DP_OK;
}

static HRESULT WINAPI cb_Send(void* p)
{
    DPSP_SENDDATA* d = p;
    LOG("Send to=%lu from=%lu size=%lu cmd=%u flags=0x%08lX", d->idPlayerTo, d->idPlayerFrom,
        d->dwMessageSize, dp_cmd(d->lpMessage, d->dwMessageSize), d->dwFlags);
    log_hex("msg", d->lpMessage, d->dwMessageSize);
    stamp_self(d->lpMessage);
    if (g_host)
        host_route(HOST_ID, d->idPlayerTo, d->lpMessage, d->dwMessageSize);
    else
    {
        CONN* c = conn_by_id(HOST_ID);
        if (!c)
            return DPERR_NOCONNECTION;
        send_frame(c, K_DATA, g_self_id, d->idPlayerTo, d->lpMessage, d->dwMessageSize);
    }
    return DP_OK;
}

static HRESULT WINAPI cb_SendToGroup(void* p)
{
    DPSP_SENDTOGROUPDATA* d = p;
    LOG("SendToGroup group=%lu from=%lu size=%lu cmd=%u", d->idGroupTo, d->idPlayerFrom,
        d->dwMessageSize, dp_cmd(d->lpMessage, d->dwMessageSize));
    log_hex("msg", d->lpMessage, d->dwMessageSize);
    stamp_self(d->lpMessage);
    if (g_host)
    {
        for (int i = 0; i < MAX_CONNS; i++)
            if (g_conns[i].used)
                send_frame(&g_conns[i], K_DATA, HOST_ID, TO_ALL, d->lpMessage, d->dwMessageSize);
    }
    else
    {
        CONN* c = conn_by_id(HOST_ID);
        if (!c)
            return DPERR_NOCONNECTION;
        send_frame(c, K_DATA, g_self_id, TO_ALL, d->lpMessage, d->dwMessageSize);
    }
    return DP_OK;
}

static HRESULT WINAPI cb_CreatePlayer(void* p)
{
    DPSP_CREATEPLAYERDATA* d = p;
    const SPHDR* h = d->lpSPMessageHeader;
    PLAYERDATA pd = { HDR_MAGIC, 0 };
    if (d->dwFlags & DPLAYI_PLAYER_PLAYERLOCAL)
        pd.client = g_self_id;
    else if (h && h->magic == HDR_MAGIC)
        pd.client = h->client;
    LOG("CreatePlayer id=%lu flags=0x%08lX -> client %lu", d->idPlayer, d->dwFlags, pd.client);
    if (pd.client && g_isp)
        ((PSetSPPlayerData)g_isp->lpVtbl[ISP_SETSPPLAYERDATA])(g_isp, d->idPlayer, &pd, sizeof(pd), DPSET_LOCAL);
    return DP_OK;
}

static HRESULT WINAPI cb_DeletePlayer(void* p)
{
    DPSP_DELETEPLAYERDATA* d = p;
    LOG("DeletePlayer id=%lu", d->idPlayer);
    return DP_OK;
}

static HRESULT WINAPI cb_Group(void* p) { (void)p; return DP_OK; }

static HRESULT WINAPI cb_GetCaps(void* p)
{
    DPSP_GETCAPSDATA* d = p;
    if (!d->lpCaps)
        return DPERR_GENERIC;
    d->lpCaps->dwFlags           = 0x00000020 | 0x00000040;   /* guaranteed: optimized + supported (TCP) */
    d->lpCaps->dwMaxBufferSize   = 65000;
    d->lpCaps->dwMaxQueueSize    = 0;
    d->lpCaps->dwMaxPlayers      = 16;
    d->lpCaps->dwHundredBaud     = 100000;  /* 10 Mbit/s */
    d->lpCaps->dwLatency         = 50;
    d->lpCaps->dwMaxLocalPlayers = 0xFFFF;
    d->lpCaps->dwHeaderLength    = g_header;
    d->lpCaps->dwTimeout         = 5000;
    return DP_OK;
}

static HRESULT WINAPI cb_Open(void* p)
{
    DPSP_OPENDATA* d = p;
    LOG("Open %s openFlags=0x%08lX sessionFlags=0x%08lX", d->bCreate ? "host" : "join",
        d->dwOpenFlags, d->dwSessionFlags);
    return d->bCreate ? host_start() : guest_connect(d->lpSPMessageHeader);
}

static HRESULT WINAPI cb_Close(void* p)
{
    (void)p;
    LOG("Close");
    close_all();
    return DP_OK;
}

static HRESULT WINAPI cb_Shutdown(void* p)
{
    (void)p;
    LOG("Shutdown");
    close_all();
    if (g_thread)
    {
        g_stop = 1;
        WaitForSingleObject(g_thread, 2000);
        CloseHandle(g_thread);
        g_thread = NULL;
    }
    g_isp = NULL;
    g_asked = FALSE;
    return DP_OK;
}

static HRESULT WINAPI cb_GetAddress(void* p) { (void)p; return DPERR_UNSUPPORTED; }

/* ---- init --------------------------------------------------------------- */

#define HAS(cb, field) ((cb)->dwSize >= offsetof(DPSP_SPCALLBACKS, field) + sizeof((cb)->field))

HRESULT net_init(LPSPINITDATA d)
{
    LPDPSP_SPCALLBACKS cb = d->lpCB;

    if (!g_lock_init)
    {
        InitializeCriticalSection(&g_lock);
        for (int i = 0; i < MAX_CONNS; i++)
        {
            InitializeCriticalSection(&g_conns[i].send_cs);
            g_conns[i].s = INVALID_SOCKET;
        }
        g_lock_init = TRUE;
    }
    if (!g_wsa)
    {
        WSADATA w;
        if (WSAStartup(MAKEWORD(2, 2), &w))
            return DPERR_UNAVAILABLE;
        g_wsa = TRUE;
    }
    if (g_thread)                          /* previous object not shut down */
        cb_Shutdown(NULL);

    g_isp = (ISP*)d->lpISP;
    g_port = (WORD)GetPrivateProfileIntA("dpwebsp", "Port", 47650, g_ini);
    g_hold_ms = GetPrivateProfileIntA("dpwebsp", "HoldPlayerDelete", 15000, g_ini);
    g_asked = FALSE;
    g_join[0] = 0;
    g_listmode = 0;
    found_reset();

    if (g_popup)
        MessageBoxA(NULL, "DirectPlay loaded the dpwebsp LAN provider.", "dpwebsp", MB_OK | MB_ICONINFORMATION);

    cb->dwVersion = DPSP_MAJORVERSION | 0x0002;
#define SET(field, fn) do { if (HAS(cb, field)) cb->field = fn; } while (0)
    SET(EnumSessions,          cb_EnumSessions);
    SET(Reply,                 cb_Reply);
    SET(Send,                  cb_Send);
    SET(SendToGroup,           cb_SendToGroup);
    SET(CreatePlayer,          cb_CreatePlayer);
    SET(DeletePlayer,          cb_DeletePlayer);
    SET(CreateGroup,           cb_Group);
    SET(DeleteGroup,           cb_Group);
    SET(AddPlayerToGroup,      cb_Group);
    SET(RemovePlayerFromGroup, cb_Group);
    SET(GetCaps,               cb_GetCaps);
    SET(Open,                  cb_Open);
    SET(Close,                 cb_Close);
    SET(CloseEx,               cb_Close);
    SET(Shutdown,              cb_Shutdown);
    SET(ShutdownEx,            cb_Shutdown);
    SET(GetAddress,            cb_GetAddress);
#undef SET
    d->dwSPHeaderSize = g_header < sizeof(SPHDR) ? (g_header = sizeof(SPHDR)) : g_header;
    d->dwSPVersion = DPSP_MAJORVERSION | 0x0002;
    LOG("net: LAN provider ready, port %u, HoldPlayerDelete %lu ms", g_port, g_hold_ms);
    return DP_OK;
}
