CC = gcc
CFLAGS = -Wall -Wextra -std=c11 -O2
LIBS = -lncurses

all: editor

editor: main.c
	$(CC) $(CFLAGS) main.c -o editor $(LIBS)

clean:
	rm -f editor

.PHONY: all clean

