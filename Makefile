CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra -std=gnu11 -Isrc
PKGS     = libpipewire-0.3 libevdev
CFLAGS  += $(shell pkg-config --cflags $(PKGS))
LDLIBS  += $(shell pkg-config --libs $(PKGS)) -lm -lpthread

PREFIX  ?= /usr/local
BIN      = typepad
SRC      = src/config.c src/synth.c src/engine.c src/keys.c src/main.c
OBJ      = $(SRC:.c=.o)

all: $(BIN)

$(BIN): $(OBJ)
	$(CC) $(CFLAGS) -o $@ $(OBJ) $(LDLIBS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

tests/offline: tests/offline.c src/config.c src/synth.c src/engine.c
	$(CC) $(CFLAGS) -o $@ tests/offline.c src/config.c src/synth.c src/engine.c -lm

check: tests/offline
	./tests/offline

install: $(BIN)
	install -Dm755 $(BIN) $(DESTDIR)$(PREFIX)/bin/$(BIN)

clean:
	rm -f $(OBJ) $(BIN) tests/offline

.PHONY: all check install clean
