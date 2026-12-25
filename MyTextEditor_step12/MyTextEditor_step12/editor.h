
#ifndef EDITOR_H
#define EDITOR_H

#include <stddef.h>
#include <time.h>

/* =========================
   1. Editor configuration
   ========================= */

#define MAX_FILES 10
#define HIST 40
#define CLIP 32768

#define CTRL(k) ((k) & 0x1f)

/* =========================
   2. Undo and redo state
   ========================= */

typedef struct {
    char **line;
    int n;
    int x;
    int y;
    int dirty;
} State;

/* =========================
   3. Main editor buffer
   ========================= */

typedef struct {
    char **line;
    int n;

    int x;
    int y;

    int rowoff;
    int coloff;

    int dirty;

    char name[512];

    State undo[HIST];
    State redo[HIST];

    int nu;
    int nr;

    time_t autosave_time;
} Buffer;

/* =========================
   4. Shared global variables
   ========================= */

extern Buffer files[MAX_FILES];

extern int nfiles;
extern int current;

/* Terminal dimensions */
extern int rows;
extern int cols;
extern int running;

/* Shared viewport */
extern int viewport_height;

/* Editor settings */
extern int numbers;
extern int tabsize;
extern int spaces;

/* Selection */
extern int selecting;
extern int ax;
extern int ay;

/* Clipboard and messages */
extern char clip[CLIP];
extern char search[256];
extern char status[512];

/* Current buffer */
#define E files[current]

/* =========================
   5. Memory management
   ========================= */

void message(const char *s);

void free_lines(char **a, int n);

void state_free(State *s);

/* =========================
   6. Buffer management
   ========================= */

int addline(Buffer *b, int at, const char *s, size_t len);

int ensure(Buffer *b);

/* =========================
   7. Undo and redo
   ========================= */

int state_copy(Buffer *b, State *s);

void stack_clear(State *s, int *n);

void push(State *s, int *n, Buffer *b);

void saveundo(void);

void restore(Buffer *b, State *s);

void undo(void);

void redo(void);

/* =========================
   8. Text editing
   ========================= */

void changed(void);

void insertchar(int c);

void newline(void);

void backspace(void);

void del(void);

void clamp(void);

/* =========================
   9. Cursor movement
   ========================= */

enum {
    MOVE_LEFT,
    MOVE_RIGHT,
    MOVE_UP,
    MOVE_DOWN,
    MOVE_HOME,
    MOVE_END,
    MOVE_PAGE_UP,
    MOVE_PAGE_DOWN
};

void move_cursor(int direction);

void wordleft(void);

void wordright(void);

/* =========================
   10. Selection and clipboard
   ========================= */

int selected(int y, int x);

void copycut(int cut);

void paste(void);
void paste_over_selection(void);

/* =========================
   11. Search
   ========================= */

int findtext(const char *q, int reverse);

#endif

