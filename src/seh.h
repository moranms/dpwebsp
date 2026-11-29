/* seh.h - guard a block against crashes (access violations and the like),
   with MSVC or GCC:

       SEH_TRY
           ... code that reads the game's memory or calls into the game ...
       SEH_EXCEPT
           ... runs instead if it crashed ...
       SEH_END

   MSVC: plain __try / __except. GCC (MinGW) has no __try, so there a
   vectored exception handler jumps back to the block (h2list.c). Rules for
   both: no return, break, continue or goto out of the SEH_TRY part (the
   SEH_EXCEPT part may return), and a local changed inside SEH_TRY and used
   after a crash must be volatile. */
#ifndef SEH_H
#define SEH_H

#include <windows.h>

#ifdef _MSC_VER

#define SEH_TRY    __try {
#define SEH_EXCEPT } __except (EXCEPTION_EXECUTE_HANDLER) {
#define SEH_END    }

#else

typedef struct SEHFRAME
{
    void*            jb[5];       /* __builtin_setjmp buffer */
    void*            veh;         /* our vectored handler */
    void*            seh_list;    /* the thread's SEH chain on entry */
    struct SEHFRAME* prev;
} SEHFRAME;

void seh_enter(SEHFRAME* f);
void seh_leave(SEHFRAME* f);

#define SEH_TRY    { SEHFRAME seh_f_; seh_enter(&seh_f_); if (!__builtin_setjmp(seh_f_.jb)) {
#define SEH_EXCEPT seh_leave(&seh_f_); } else { seh_leave(&seh_f_);
#define SEH_END    } }

#endif

#endif
