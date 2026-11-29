/*
 * dpsp.h - minimal DirectPlay service provider (SP) interface definitions.
 *
 * The Windows SDK no longer ships dplay.h / dplaysp.h, so the handful of
 * types a service provider needs are declared here. Layouts follow the
 * original DirectX SDK headers (cross-checked against Wine's
 * include/wine/dplaysp.h). All structures use default (4-byte on x86)
 * packing, exactly like the originals.
 *
 * Service providers are 32-bit only: build for Win32/x86.
 */
#ifndef DPSP_H
#define DPSP_H

#include <windows.h>

typedef DWORD DPID;
typedef void  IDirectPlaySP;            /* opaque for now; vtable used later */
typedef void* LPDPADDRESS;
typedef void** LPRGLPVOID;

typedef struct { ULONG len; UCHAR* pData; } SGBUFFER, *LPSGBUFFER;

/* HRESULTs */
#define DP_OK               S_OK
#define DPERR_GENERIC       E_FAIL
#define DPERR_UNSUPPORTED   E_NOTIMPL
#define DPERR_UNAVAILABLE   MAKE_HRESULT(1, 0x877, 250)
#define DPERR_NOCONNECTION  MAKE_HRESULT(1, 0x877, 170)
#define DPERR_USERCANCEL    MAKE_HRESULT(1, 0x877, 280)
#define DPERR_CANNOTCREATESERVER MAKE_HRESULT(1, 0x877, 290)

/* SP version: top 16 bits = DirectPlay interface level, bottom 16 = SP's own */
#define DPSP_MAJORVERSION     0x00060000
#define DPSP_MAJORVERSIONMASK 0xFFFF0000
#define DPSP_MINORVERSIONMASK 0x0000FFFF

typedef struct tagDPCAPS
{
    DWORD dwSize;
    DWORD dwFlags;
    DWORD dwMaxBufferSize;
    DWORD dwMaxQueueSize;
    DWORD dwMaxPlayers;
    DWORD dwHundredBaud;
    DWORD dwLatency;
    DWORD dwMaxLocalPlayers;
    DWORD dwHeaderLength;
    DWORD dwTimeout;
} DPCAPS, *LPDPCAPS;

/* ---- callback argument blocks ---------------------------------------- */

typedef struct { DPID idPlayer; DPID idGroup; IDirectPlaySP* lpISP; } DPSP_ADDPLAYERTOGROUPDATA, DPSP_REMOVEPLAYERFROMGROUPDATA;
typedef struct { IDirectPlaySP* lpISP; } DPSP_CLOSEDATA, DPSP_SHUTDOWNDATA;
typedef struct { DPID idGroup;  DWORD dwFlags; LPVOID lpSPMessageHeader; IDirectPlaySP* lpISP; } DPSP_CREATEGROUPDATA;
typedef struct { DPID idPlayer; DWORD dwFlags; LPVOID lpSPMessageHeader; IDirectPlaySP* lpISP; } DPSP_CREATEPLAYERDATA;
typedef struct { DPID idGroup;  DWORD dwFlags; IDirectPlaySP* lpISP; } DPSP_DELETEGROUPDATA;
typedef struct { DPID idPlayer; DWORD dwFlags; IDirectPlaySP* lpISP; } DPSP_DELETEPLAYERDATA;

typedef struct
{
    LPVOID         lpMessage;
    DWORD          dwMessageSize;
    IDirectPlaySP* lpISP;
    BOOL           bReturnStatus;
} DPSP_ENUMSESSIONSDATA;

typedef struct
{
    DPID           idPlayer;
    DWORD          dwFlags;
    LPDPADDRESS    lpAddress;
    LPDWORD        lpdwAddressSize;
    IDirectPlaySP* lpISP;
} DPSP_GETADDRESSDATA;

typedef struct
{
    LPDPADDRESS    lpAddress;
    LPDWORD        lpdwAddressSize;
    IDirectPlaySP* lpISP;
} DPSP_GETADDRESSCHOICESDATA;

typedef struct
{
    DPID           idPlayer;
    LPDPCAPS       lpCaps;
    DWORD          dwFlags;
    IDirectPlaySP* lpISP;
} DPSP_GETCAPSDATA;

typedef struct
{
    BOOL           bCreate;
    LPVOID         lpSPMessageHeader;
    IDirectPlaySP* lpISP;
    BOOL           bReturnStatus;
    DWORD          dwOpenFlags;
    DWORD          dwSessionFlags;
} DPSP_OPENDATA;

typedef struct
{
    LPVOID         lpSPMessageHeader;
    LPVOID         lpMessage;
    DWORD          dwMessageSize;
    DPID           idNameServer;
    IDirectPlaySP* lpISP;
} DPSP_REPLYDATA;

typedef struct
{
    DWORD          dwFlags;
    DPID           idPlayerTo;
    DPID           idPlayerFrom;
    LPVOID         lpMessage;
    DWORD          dwMessageSize;
    BOOL           bSystemMessage;
    IDirectPlaySP* lpISP;
} DPSP_SENDDATA;

typedef struct
{
    DWORD          dwFlags;
    DPID           idGroupTo;
    DPID           idPlayerFrom;
    LPVOID         lpMessage;
    DWORD          dwMessageSize;
    IDirectPlaySP* lpISP;
} DPSP_SENDTOGROUPDATA;

typedef struct
{
    IDirectPlaySP* lpISP;
    DWORD          dwFlags;
    DPID           idPlayerTo;
    DPID           idPlayerFrom;
    LPSGBUFFER     lpSendBuffers;
    DWORD          cBuffers;
    DWORD          dwMessageSize;
    DWORD          dwPriority;
    DWORD          dwTimeout;
    LPVOID         lpDPContext;
    LPDWORD        lpdwSPMsgID;
    BOOL           bSystemMessage;
} DPSP_SENDEXDATA;

typedef struct
{
    IDirectPlaySP* lpISP;
    DWORD          dwFlags;
    DPID           idGroupTo;
    DPID           idPlayerFrom;
    LPSGBUFFER     lpSendBuffers;
    DWORD          cBuffers;
    DWORD          dwMessageSize;
    DWORD          dwPriority;
    DWORD          dwTimeout;
    LPVOID         lpDPContext;
    LPDWORD        lpdwSPMsgID;
} DPSP_SENDTOGROUPEXDATA;

typedef struct
{
    IDirectPlaySP* lpISP;
    DWORD          dwFlags;
    DPID           idFrom;
    DPID           idTo;
    LPDWORD        lpdwNumMsgs;
    LPDWORD        lpdwNumBytes;
} DPSP_GETMESSAGEQUEUEDATA;

typedef struct
{
    IDirectPlaySP* lpISP;
    DWORD          dwFlags;
    LPRGLPVOID     lprglpvSPMsgID;
    DWORD          cSPMsgID;
    DWORD          dwMinPriority;
    DWORD          dwMaxPriority;
} DPSP_CANCELDATA;

/* ---- callback table --------------------------------------------------- */

typedef HRESULT (WINAPI *LPDPSP_CALLBACK)(void*);   /* every callback: one pointer arg */

typedef struct
{
    DWORD           dwSize;        /* set by DirectPlay: how much of this table it knows */
    DWORD           dwVersion;     /* set by the SP */

    LPDPSP_CALLBACK EnumSessions;          /* required */
    LPDPSP_CALLBACK Reply;                 /* required */
    LPDPSP_CALLBACK Send;                  /* required */
    LPDPSP_CALLBACK AddPlayerToGroup;
    LPDPSP_CALLBACK Close;
    LPDPSP_CALLBACK CreateGroup;
    LPDPSP_CALLBACK CreatePlayer;
    LPDPSP_CALLBACK DeleteGroup;
    LPDPSP_CALLBACK DeletePlayer;
    LPDPSP_CALLBACK GetAddress;
    LPDPSP_CALLBACK GetCaps;
    LPDPSP_CALLBACK Open;
    LPDPSP_CALLBACK RemovePlayerFromGroup;
    LPDPSP_CALLBACK SendToGroup;
    LPDPSP_CALLBACK Shutdown;
    /* DirectX 5+ */
    LPDPSP_CALLBACK CloseEx;
    LPDPSP_CALLBACK ShutdownEx;
    LPDPSP_CALLBACK GetAddressChoices;
    /* DirectX 6+ */
    LPDPSP_CALLBACK SendEx;
    LPDPSP_CALLBACK SendToGroupEx;
    LPDPSP_CALLBACK Cancel;
    LPDPSP_CALLBACK GetMessageQueue;
} DPSP_SPCALLBACKS, *LPDPSP_SPCALLBACKS;

typedef struct
{
    LPDPSP_SPCALLBACKS lpCB;
    IDirectPlaySP*     lpISP;
    LPWSTR             lpszName;
    LPGUID             lpGuid;
    DWORD              dwReserved1;
    DWORD              dwReserved2;
    DWORD              dwSPHeaderSize;   /* SP sets: bytes DirectPlay reserves in front of each message */
    LPDPADDRESS        lpAddress;
    DWORD              dwAddressSize;
    DWORD              dwSPVersion;      /* SP sets */
} SPINITDATA, *LPSPINITDATA;

#endif
