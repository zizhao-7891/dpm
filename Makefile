# dpm - Debian Package Manager (C port)
# 支持纯 CLI 构建与带 GTK3 GUI 的构建

CC      ?= gcc
CFLAGS  ?= -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter
LDFLAGS ?=

GUI ?= 1

# 依赖库
CURL_CFLAGS := $(shell pkg-config --cflags libcurl 2>/dev/null)
CURL_LIBS   := $(shell pkg-config --libs libcurl 2>/dev/null)
SSL_LIBS    := -lcrypto
AR_CFLAGS   := $(shell pkg-config --cflags libarchive 2>/dev/null)
AR_LIBS     := $(shell pkg-config --libs libarchive 2>/dev/null)
GTK_CFLAGS  := $(shell pkg-config --cflags gtk+-3.0 2>/dev/null)
GTK_LIBS    := $(shell pkg-config --libs gtk+-3.0 2>/dev/null)

COMMON_SRC := src/util.c src/http.c src/deps.c src/packages.c src/dpkg.c \
              src/solver.c src/deb.c src/sources.c src/repo.c src/commands.c src/state.c \
              src/main.c

ifeq ($(GUI),1)
SRC := $(COMMON_SRC) src/gui.c src/ratings.c
CFLAGS += -DWITH_GUI $(GTK_CFLAGS)
LDLIBS += $(GTK_LIBS)
else
SRC := $(COMMON_SRC)
endif

CFLAGS += $(CURL_CFLAGS) $(AR_CFLAGS)
LDLIBS += $(CURL_LIBS) $(SSL_LIBS) $(AR_LIBS) -lm

TARGET := dpm
PREFIX ?= /usr/local
DESTDIR ?=

.PHONY: all clean install uninstall gui cli test

all: $(TARGET)

$(TARGET): $(SRC) src/dpm.h
	$(CC) $(CFLAGS) -o $@ $(SRC) $(LDFLAGS) $(LDLIBS)

gui:
	$(MAKE) GUI=1 all

cli:
	$(MAKE) GUI=0 all

install: $(TARGET)
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 0755 $(TARGET) $(DESTDIR)$(PREFIX)/bin/dpm

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/dpm

clean:
	rm -f $(TARGET) *.o

test: $(TARGET)
	./$(TARGET) --help
