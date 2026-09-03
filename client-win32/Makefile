# yacs-win32 -- Makefile
# Cross-compile for 32-bit Windows (Windows 2000/XP and later) on Linux:
#   make            -> bin/yacs.exe
# Requires: mingw-w64-i686-gcc

CC      = i686-w64-mingw32-gcc
WINDRES = i686-w64-mingw32-windres

# 0x0501 = Windows XP; strictly no v6 comctl manifest, no webview.
# -mcrtdll=msvcrt-os: link against the classic msvcrt.dll (present since
# Windows 95 OSR2/NT4) instead of the UCRT, so the binary runs on XP.
CFLAGS  = -std=c99 -O2 -Wall -Wextra -mcrtdll=msvcrt-os \
          -D_WIN32_WINNT=0x0501 -DWINVER=0x0501 \
          -Ithird_party
LDFLAGS = -mwindows -s -static -mcrtdll=msvcrt-os
LIBS    = -lwininet -lcomctl32 -lgdi32 -luser32 -lshell32 -ladvapi32

SRC  = src/main.c src/util.c src/http.c src/yacsapi.c src/sio.c \
       src/imgview.c src/login.c src/room.c third_party/cJSON.c
OBJ  = $(SRC:.c=.o)

BIN  = bin/yacs.exe

all: $(BIN)

$(BIN): $(OBJ) | bin
	$(CC) $(LDFLAGS) -o $@ $(OBJ) $(LIBS)

src/%.o: src/%.c Makefile
	$(CC) $(CFLAGS) -c -o $@ $<

third_party/%.o: third_party/%.c
	$(CC) $(CFLAGS) -c -o $@ $<

bin:
	mkdir -p bin

clean:
	rm -f $(OBJ) $(BIN)

.PHONY: all clean
