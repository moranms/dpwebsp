# Makefile - build dpwebsp with GCC (MinGW-w64), no Visual Studio needed.
#
# On Windows: w64devkit, x86 edition (https://github.com/skeeto/w64devkit),
# whose gcc makes 32-bit Windows binaries. From its shell, in this folder:
#     make
# From Linux, with the i686 MinGW-w64 cross compiler:
#     make CROSS=i686-w64-mingw32-
#
# The output goes to bin/gcc: dpwebsp.dll, dplayx.dll + dplay.dll (dpproxy),
# dptest.exe and dpwebsp.ini. DirectPlay is 32-bit only, so the compiler
# must target 32-bit (i686) Windows.

CROSS   ?=
CC      := $(CROSS)gcc
WINDRES := $(CROSS)windres

OUT     ?= bin/gcc
OBJ     ?= obj/gcc
CFLAGS  ?= -O2 -Wall -Wno-unknown-pragmas -Wno-format-truncation
LDFLAGS ?= -s -static
DLLFLAGS = -shared -Wl,--enable-stdcall-fixup

SP_SRCS    = src/dpwebsp.c src/net.c src/dialog.c src/h2list.c
PROXY_SRCS = src/dpproxy.c src/h2list.c
HEADERS    = $(wildcard src/*.h)

.PHONY: all clean
all: $(OUT)/dpwebsp.dll $(OUT)/dplayx.dll $(OUT)/dplay.dll $(OUT)/dptest.exe $(OUT)/dpwebsp.ini

$(OUT) $(OBJ):
	mkdir -p $@

$(OBJ)/dpwebsp.res.o: dpwebsp.rc src/resource.h | $(OBJ)
	$(WINDRES) -O coff -o $@ dpwebsp.rc

$(OUT)/dpwebsp.dll: $(SP_SRCS) $(HEADERS) dpwebsp.def $(OBJ)/dpwebsp.res.o | $(OUT)
	$(CC) $(CFLAGS) $(DLLFLAGS) $(LDFLAGS) -o $@ $(SP_SRCS) $(OBJ)/dpwebsp.res.o dpwebsp.def \
		-lws2_32 -luser32 -ladvapi32

$(OUT)/dplayx.dll: $(PROXY_SRCS) $(HEADERS) dpproxy.def | $(OUT)
	$(CC) $(CFLAGS) $(DLLFLAGS) $(LDFLAGS) -o $@ $(PROXY_SRCS) dpproxy.def -luser32 -ladvapi32

$(OUT)/dplay.dll: $(OUT)/dplayx.dll
	cp $< $@

$(OUT)/dptest.exe: tools/dptest.c | $(OUT)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ tools/dptest.c -lole32

$(OUT)/dpwebsp.ini: resource/dpwebsp.ini | $(OUT)
	cp $< $@

clean:
	rm -rf $(OUT) $(OBJ)
