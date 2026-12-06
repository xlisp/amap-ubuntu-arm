PKGS  = gtk+-3.0 libcurl
CC    ?= cc
CFLAGS ?= -O2 -Wall -Wextra
CFLAGS += $(shell pkg-config --cflags $(PKGS)) -D_GNU_SOURCE
LDLIBS = $(shell pkg-config --libs $(PKGS)) -lm

OBJS = main.o tile.o json.o search.o

gmap: $(OBJS)
	$(CC) -o $@ $^ $(LDLIBS)

main.o:    src/main.c    src/tile.h src/search.h
tile.o:    src/tile.c    src/tile.h
json.o:    src/json.c    src/json.h
search.o:  src/search.c  src/search.h src/json.h src/tile.h
	$(CC) $(CFLAGS) -c $< -o $@

%.o: src/%.c
	$(CC) $(CFLAGS) -c $< -o $@

.PHONY: clean
clean:
	rm -f $(OBJS) gmap
