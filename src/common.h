/* common.h - shared between the dpwebsp source files */
#ifndef DPWEBSP_COMMON_H
#define DPWEBSP_COMMON_H

#include <windows.h>
#include "dpsp.h"

extern HMODULE g_self;            /* this DLL */
extern char    g_dir[MAX_PATH];   /* folder of this DLL, with trailing '\' */
extern char    g_ini[MAX_PATH];   /* full path of dpwebsp.ini */
extern int     g_popup;
extern int     g_hexbytes;
extern DWORD   g_header;          /* dwSPHeaderSize */

void logf_(const char* fmt, ...);
void log_hex(const char* label, const void* data, DWORD size);
#define LOG(...) logf_(__VA_ARGS__)

/* net.c: the LAN provider ("lobby" mode) */
HRESULT net_init(LPSPINITDATA d);

/* dialog.c: join dialog. Returns FALSE if the player pressed Cancel.
   addr receives "" (search the local network) or "host[:port]". */
BOOL join_dialog(char* addr, int addrlen);

#endif
