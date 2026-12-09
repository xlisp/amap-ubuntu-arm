PKGS  = gtk+-3.0 gio-2.0 pangocairo libcurl sqlite3
CC    ?= gcc
CFLAGS ?= -O2 -Wall -Wextra -std=c11
CFLAGS += $(shell pkg-config --cflags $(PKGS)) -D_GNU_SOURCE
LDLIBS = $(shell pkg-config --libs $(PKGS)) -lm -lpthread

OBJS = main.o tile.o json.o search.o coord.o gps.o tts.o

.PHONY: all clean test

all: gmap

gmap: $(OBJS)
	$(CC) -o $@ $^ $(LDLIBS)

main.o:   src/main.c   src/tile.h src/search.h src/coord.h src/gps.h src/tts.h
tile.o:   src/tile.c   src/tile.h
json.o:   src/json.c   src/json.h
search.o: src/search.c src/search.h src/json.h src/tile.h src/coord.h
coord.o:  src/coord.c  src/coord.h
gps.o:    src/gps.c    src/gps.h src/coord.h
tts.o:    src/tts.c    src/tts.h

%.o: src/%.c
	$(CC) $(CFLAGS) -c $< -o $@

test: tests/test-net
	./tests/test-net

tests/test-net: tests/test-net.c src/json.c src/coord.c src/search.c src/tile.c
	$(CC) $(CFLAGS) -Isrc -o $@ $^ $(LDLIBS)

clean:
	rm -f $(OBJS) gmap tests/test-net
