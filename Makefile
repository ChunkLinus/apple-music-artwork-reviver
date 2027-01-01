ifeq ($(origin CC),default)
CC := gcc
endif
CFLAGS  := -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -finput-charset=UTF-8 -fexec-charset=UTF-8 -Isrc -municode
LDFLAGS := -static -s -municode
LIBS    := -lws2_32 -lwinhttp -lshell32 -luser32 -lole32 -lbcrypt

BUILD   := build
CORE    := src/sqlite_shim.c src/platform_win.c src/db.c src/inflate.c src/fetcher.c src/musicdb.c src/diagnostics.c
APP     := $(BUILD)/am-artwork-reviver.exe
TESTS   := $(BUILD)/test_am_artwork_reviver.exe

ifeq ($(OS),Windows_NT)
ifndef MSYSTEM
SHELL     := cmd.exe
MKDIR_CMD  = if not exist "$(BUILD)" mkdir "$(BUILD)"
RM_CMD     = if exist "$(BUILD)" rmdir /s /q "$(BUILD)"
RUN_TESTS  = $(BUILD)\test_am_artwork_reviver.exe $(BUILD)\am-artwork-reviver.exe
else
MKDIR_CMD  = mkdir -p "$(BUILD)"
RM_CMD     = rm -rf "$(BUILD)"
RUN_TESTS  = ./$(TESTS) ./$(APP)
endif
else
MKDIR_CMD  = mkdir -p "$(BUILD)"
RM_CMD     = rm -rf "$(BUILD)"
RUN_TESTS  = ./$(TESTS) ./$(APP)
endif

.PHONY: all test clean

all: $(APP)

$(BUILD):
	$(MKDIR_CMD)

$(APP): $(CORE) src/main.c | $(BUILD)
	$(CC) $(CFLAGS) $(CORE) src/main.c -o $@ $(LDFLAGS) $(LIBS)

$(TESTS): $(CORE) tests/test_main.c | $(BUILD)
	$(CC) $(CFLAGS) $(CORE) tests/test_main.c -o $@ -static -municode $(LIBS)

test: $(APP) $(TESTS)
	$(RUN_TESTS)

clean:
	$(RM_CMD)
