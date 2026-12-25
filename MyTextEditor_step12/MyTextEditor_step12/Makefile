
CC = gcc
CFLAGS = -Wall -Wextra -std=c11 -O2

TARGET = editor

SOURCES = main.c editor.c file.c terminal.c
OBJECTS = $(SOURCES:.c=.o)

LDLIBS = -lncurses

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CC) $(CFLAGS) -o $(TARGET) $(OBJECTS) $(LDLIBS)

main.o: main.c terminal.h
editor.o: editor.c editor.h
file.o: file.c file.h editor.h
terminal.o: terminal.c terminal.h editor.h file.h

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJECTS) $(TARGET) $(GUI_TARGET) test_utf8

.PHONY: all clean


GTK_CFLAGS = $(shell pkg-config --cflags gtk4)
GTK_LIBS = $(shell pkg-config --libs gtk4)
GUI_TARGET = gui_editor
GUI_SOURCES = gui_test.c gui.c editor.c file.c gui_globals.c

gui: $(GUI_SOURCES)
	$(CC) -Wall -Wextra -std=c11 $(GTK_CFLAGS) $(GUI_SOURCES) -o $(GUI_TARGET) $(GTK_LIBS)

.PHONY: gui


test_utf8: tests/test_utf8.c editor.c editor.h gui_globals.c
	$(CC) $(CFLAGS) -I. tests/test_utf8.c editor.c gui_globals.c -o $@

test-utf8: test_utf8
	./test_utf8

.PHONY: test-utf8
