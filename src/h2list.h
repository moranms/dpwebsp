/* h2list.h - a scrolling list in Heroes of Might and Magic II's own UI
   (GOG HEROES2W.EXE), shared by dpproxy and dpwebsp. */
#ifndef H2LIST_H
#define H2LIST_H

#include <windows.h>

typedef void (*H2LOGFN)(const char* fmt, ...);

/* FNV-1a 64-bit hash of n bytes at addr in the game's memory, 0 if they
   can't be read. Used to recognise the HEROES2W.EXE build before calling into
   it, without keeping a copy of its bytes. */
unsigned __int64 h2_hash(const void* addr, size_t n);

#define H2LIST_CANCELLED   (-1)
#define H2LIST_UNAVAILABLE (-2)

/* TRUE when the list can be shown now: the known HEROES2W.EXE, its UI set up,
   and we are on the game's thread. */
BOOL h2list_available(H2LOGFN log);

/* Shows items[0..n-1] (unique, at most 100 characters each) in the game's
   file list under title (at most 13 characters), starting on initial.
   Returns the chosen index, H2LIST_CANCELLED or H2LIST_UNAVAILABLE. */
int h2list_choose(const char* title, const char* const* items, int n, int initial, H2LOGFN log);

/* Shows text in the game's own message box with an OKAY button. Starting
   the text with "{Title}" and a blank line gives it a title. Returns FALSE
   if it couldn't be shown. */
BOOL h2ui_message(const char* text, H2LOGFN log);

#endif
