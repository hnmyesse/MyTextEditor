
#define _POSIX_C_SOURCE 200809L

#include "editor.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================
   Shared editor core variables
   ========================================= */

Buffer files[MAX_FILES];

int nfiles = 0;
int current = 0;

int viewport_height = 20;

int selecting = 0;
int ax = 0;
int ay = 0;

char clip[CLIP] = "";
char search[256] = "";
char status[512] = "Ready";

/* =========================================
   1. General functions
   ========================================= */

void message(const char *s)
{
    snprintf(status, sizeof status, "%s", s);
}

void free_lines(char **a, int n)
{
    if (!a)
        return;

    for (int i = 0; i < n; i++)
        free(a[i]);

    free(a);
}

void state_free(State *s)
{
    free_lines(s->line, s->n);
    memset(s, 0, sizeof *s);
}

/* =========================================
   2. Line management
   ========================================= */

int addline(Buffer *b, int at, const char *s, size_t len)
{
    if (at < 0 || at > b->n)
        return 0;

    char *v = malloc(len + 1);

    if (!v)
        return 0;

    memcpy(v, s, len);
    v[len] = '\0';

    char **q = realloc(
        b->line,
        sizeof(char *) * (size_t)(b->n + 1)
    );

    if (!q) {
        free(v);
        return 0;
    }

    b->line = q;

    memmove(
        q + at + 1,
        q + at,
        sizeof(char *) * (size_t)(b->n - at)
    );

    q[at] = v;
    b->n++;

    return 1;
}

int ensure(Buffer *b)
{
    if (b->n > 0)
        return 1;

    return addline(b, 0, "", 0);
}

/* =========================================
   3. Undo and redo
   ========================================= */

int state_copy(Buffer *b, State *s)
{
    memset(s, 0, sizeof *s);

    s->n = b->n;
    s->x = b->x;
    s->y = b->y;
    s->dirty = b->dirty;

    if (s->n == 0)
        return 1;

    s->line = calloc((size_t)s->n, sizeof(char *));

    if (!s->line)
        return 0;

    for (int i = 0; i < s->n; i++) {

        size_t len = strlen(b->line[i]);

        s->line[i] = malloc(len + 1);

        if (!s->line[i]) {
            free_lines(s->line, i);
            s->line = NULL;
            s->n = 0;
            return 0;
        }

        memcpy(s->line[i], b->line[i], len + 1);
    }

    return 1;
}

void stack_clear(State *s, int *n)
{
    for (int i = 0; i < *n; i++)
        state_free(&s[i]);

    *n = 0;
}

void push(State *s, int *n, Buffer *b)
{
    State temp;

    if (!state_copy(b, &temp)) {
        message("Cannot allocate undo history");
        return;
    }

    if (*n == HIST) {
        state_free(&s[0]);

        memmove(
            s,
            s + 1,
            sizeof(State) * (HIST - 1)
        );

        (*n)--;
    }

    s[(*n)++] = temp;
}

void saveundo(void)
{
    push(E.undo, &E.nu, &E);

    stack_clear(E.redo, &E.nr);
}

void restore(Buffer *b, State *s)
{
    free_lines(b->line, b->n);

    b->line = s->line;
    b->n = s->n;
    b->x = s->x;
    b->y = s->y;
    b->dirty = s->dirty;

    s->line = NULL;
    s->n = 0;

    ensure(b);

    if (b->y < 0)
        b->y = 0;

    if (b->y >= b->n)
        b->y = b->n - 1;

    int len = (int)strlen(b->line[b->y]);

    if (b->x < 0)
        b->x = 0;

    if (b->x > len)
        b->x = len;
}

void undo(void)
{
    if (E.nu == 0) {
        message("Nothing to undo");
        return;
    }

    push(E.redo, &E.nr, &E);

    State s = E.undo[--E.nu];

    restore(&E, &s);

    message("Undo");
}

void redo(void)
{
    if (E.nr == 0) {
        message("Nothing to redo");
        return;
    }

    push(E.undo, &E.nu, &E);

    State s = E.redo[--E.nr];

    restore(&E, &s);

    message("Redo");
}

/* UTF-8 helpers: cursor coordinates remain byte offsets, but edits move
   across complete UTF-8 code points instead of splitting multibyte text. */
static int utf8_previous(const char *text, int position)
{
    if (position <= 0)
        return 0;
    position--;
    while (position > 0 &&
           (((unsigned char)text[position] & 0xC0u) == 0x80u))
        position--;
    return position;
}

static int utf8_next(const char *text, int position)
{
    int length = (int)strlen(text);
    if (position >= length)
        return length;
    position++;
    while (position < length &&
           (((unsigned char)text[position] & 0xC0u) == 0x80u))
        position++;
    return position;
}

/* =========================================
   4. Editing functions
   ========================================= */

void changed(void)
{
    E.dirty = 1;
}

void insertchar(int c)
{
    char *s = E.line[E.y];

    int len = (int)strlen(s);

    char *p = realloc(s, (size_t)len + 2);

    if (!p) {
        message("Out of memory");
        return;
    }

    E.line[E.y] = p;

    memmove(
        p + E.x + 1,
        p + E.x,
        (size_t)(len - E.x + 1)
    );

    p[E.x] = (char)c;
    E.x++;

    changed();
}

void newline(void)
{
    char *s = E.line[E.y];

    int len = (int)strlen(s);
    int indent = 0;

    while (indent < E.x &&
           (s[indent] == ' ' || s[indent] == '\t')) {
        indent++;
    }

    char *tail = malloc(
        (size_t)(len - E.x) + (size_t)indent + 1
    );

    if (!tail) {
        message("Out of memory");
        return;
    }

    memcpy(tail, s + E.x, (size_t)(len - E.x));

    memset(
        tail + len - E.x,
        ' ',
        (size_t)indent
    );

    tail[len - E.x + indent] = '\0';

    if (!addline(&E, E.y + 1, tail, strlen(tail))) {
        free(tail);
        message("Cannot create new line");
        return;
    }

    free(tail);

    E.line[E.y][E.x] = '\0';

    E.y++;
    E.x = indent;

    changed();
}

void backspace(void)
{
    if (E.x > 0) {

        char *s = E.line[E.y];

        int len = (int)strlen(s);

        int previous = utf8_previous(s, E.x);
        memmove(s + previous, s + E.x, (size_t)(len - E.x + 1));
        E.x = previous;

        changed();
    }
    else if (E.y > 0) {

        int previous_len = (int)strlen(E.line[E.y - 1]);
        int current_len = (int)strlen(E.line[E.y]);

        char *p = realloc(
            E.line[E.y - 1],
            (size_t)previous_len + (size_t)current_len + 1
        );

        if (!p)
            return;

        E.line[E.y - 1] = p;

        memcpy(
            p + previous_len,
            E.line[E.y],
            (size_t)current_len + 1
        );

        free(E.line[E.y]);

        memmove(
            E.line + E.y,
            E.line + E.y + 1,
            sizeof(char *) * (size_t)(E.n - E.y - 1)
        );

        E.n--;
        E.y--;
        E.x = previous_len;

        changed();
    }
}

void del(void)
{
    int len = (int)strlen(E.line[E.y]);

    if (E.x < len) {

        int next = utf8_next(E.line[E.y], E.x);
        memmove(E.line[E.y] + E.x, E.line[E.y] + next,
                (size_t)(len - next + 1));

        changed();
    }
    else if (E.y + 1 < E.n) {

        int next_len = (int)strlen(E.line[E.y + 1]);

        char *p = realloc(
            E.line[E.y],
            (size_t)len + (size_t)next_len + 1
        );

        if (!p)
            return;

        E.line[E.y] = p;

        memcpy(
            p + len,
            E.line[E.y + 1],
            (size_t)next_len + 1
        );

        free(E.line[E.y + 1]);

        memmove(
            E.line + E.y + 1,
            E.line + E.y + 2,
            sizeof(char *) * (size_t)(E.n - E.y - 2)
        );

        E.n--;

        changed();
    }
}

void clamp(void)
{
    if (E.n <= 0)
        return;

    if (E.y < 0)
        E.y = 0;

    if (E.y >= E.n)
        E.y = E.n - 1;

    int len = (int)strlen(E.line[E.y]);

    if (E.x < 0)
        E.x = 0;

    if (E.x > len)
        E.x = len;
}

/* =========================================
   5. Cursor movement
   ========================================= */

void move_cursor(int direction)
{
    if (E.n <= 0)
        return;

    int len = (int)strlen(E.line[E.y]);

    int page = viewport_height;

    if (page < 1)
        page = 1;

    switch (direction) {

        case MOVE_LEFT:
            if (E.x > 0)
                E.x = utf8_previous(E.line[E.y], E.x);
            else if (E.y > 0) {
                E.y--;
                E.x = (int)strlen(E.line[E.y]);
            }
            break;

        case MOVE_RIGHT:
            if (E.x < len)
                E.x = utf8_next(E.line[E.y], E.x);
            else if (E.y + 1 < E.n) {
                E.y++;
                E.x = 0;
            }
            break;

        case MOVE_UP:
            if (E.y > 0)
                E.y--;
            break;

        case MOVE_DOWN:
            if (E.y + 1 < E.n)
                E.y++;
            break;

        case MOVE_HOME:
            E.x = 0;
            break;

        case MOVE_END:
            E.x = (int)strlen(E.line[E.y]);
            break;

        case MOVE_PAGE_UP:
            E.y -= page;

            if (E.y < 0)
                E.y = 0;
            break;

        case MOVE_PAGE_DOWN:
            E.y += page;

            if (E.y >= E.n)
                E.y = E.n - 1;
            break;
    }

    clamp();
}

static int utf8_is_word_byte(unsigned char c)
{
    /* Treat non-ASCII UTF-8 code points as word characters. */
    return c >= 0x80u || isalnum(c) || c == '_';
}

void wordleft(void)
{
    const char *line = E.line[E.y];
    while (E.x > 0) {
        int previous = utf8_previous(line, E.x);
        unsigned char c = (unsigned char)line[previous];
        if (!isspace(c) || c >= 0x80u)
            break;
        E.x = previous;
    }
    while (E.x > 0) {
        int previous = utf8_previous(line, E.x);
        if (!utf8_is_word_byte((unsigned char)line[previous]))
            break;
        E.x = previous;
    }
}

void wordright(void)
{
    const char *line = E.line[E.y];
    int len = (int)strlen(line);
    while (E.x < len && utf8_is_word_byte((unsigned char)line[E.x]))
        E.x = utf8_next(line, E.x);
    while (E.x < len) {
        unsigned char c = (unsigned char)line[E.x];
        if (!isspace(c) || c >= 0x80u)
            break;
        E.x = utf8_next(line, E.x);
    }
}

/* =========================================
   6. Selection and clipboard
   ========================================= */

static int before(int y1, int x1, int y2, int x2)
{
    return y1 < y2 || (y1 == y2 && x1 < x2);
}

static void bounds(
    int *sy, int *sx,
    int *ey, int *ex
)
{
    if (before(ay, ax, E.y, E.x)) {
        *sy = ay;
        *sx = ax;
        *ey = E.y;
        *ex = E.x;
    }
    else {
        *sy = E.y;
        *sx = E.x;
        *ey = ay;
        *ex = ax;
    }
}

int selected(int y, int x)
{
    if (!selecting)
        return 0;

    int sy, sx, ey, ex;

    bounds(&sy, &sx, &ey, &ex);

    if (y < sy || y > ey)
        return 0;

    if (sy == ey)
        return x >= sx && x < ex;

    if (y == sy)
        return x >= sx;

    if (y == ey)
        return x < ex;

    return 1;
}

void copycut(int cut)
{
    if (!selecting) {
        message("No selection");
        return;
    }

    int sy, sx, ey, ex;

    bounds(&sy, &sx, &ey, &ex);

    size_t used = 0;

    for (int y = sy; y <= ey && used < CLIP - 1; y++) {

        int start = (y == sy) ? sx : 0;

        int end = (y == ey)
            ? ex
            : (int)strlen(E.line[y]);

        if (end > start) {

            size_t len = (size_t)(end - start);

            if (len > CLIP - 1 - used)
                len = CLIP - 1 - used;

            memcpy(clip + used, E.line[y] + start, len);

            used += len;
        }

        if (y < ey && used < CLIP - 1)
            clip[used++] = '\n';
    }

    clip[used] = '\0';

    if (cut) {

        saveundo();

        if (sy == ey) {

            memmove(
                E.line[sy] + sx,
                E.line[sy] + ex,
                strlen(E.line[sy] + ex) + 1
            );
        }
        else {

            size_t first_len = (size_t)sx;
            size_t last_len = strlen(E.line[ey] + ex);

            char *p = malloc(first_len + last_len + 1);

            if (!p) {
                message("Out of memory");
                return;
            }

            memcpy(p, E.line[sy], first_len);

            memcpy(
                p + first_len,
                E.line[ey] + ex,
                last_len + 1
            );

            free(E.line[sy]);

            E.line[sy] = p;

            for (int y = sy + 1; y <= ey; y++)
                free(E.line[y]);

            memmove(
                E.line + sy + 1,
                E.line + ey + 1,
                sizeof(char *) * (size_t)(E.n - ey - 1)
            );

            E.n -= ey - sy;
        }

        E.y = sy;
        E.x = sx;

        changed();
    }

    selecting = 0;

    message(cut ? "Cut" : "Copied");
}

void paste(void)
{
    if (!clip[0]) {
        message("Clipboard empty");
        return;
    }

    saveundo();

    for (size_t i = 0; clip[i]; i++) {

        if (clip[i] == '\n')
            newline();
        else
            insertchar((unsigned char)clip[i]);
    }
}

/* Paste clipboard text over the current selection as one undo operation. */
void paste_over_selection(void)
{
    if (!clip[0]) {
        message("Clipboard empty");
        return;
    }

    if (!selecting) {
        paste();
        return;
    }

    int sy, sx, ey, ex;
    bounds(&sy, &sx, &ey, &ex);
    saveundo();

    if (sy == ey) {
        memmove(E.line[sy] + sx, E.line[sy] + ex,
                strlen(E.line[sy] + ex) + 1);
    } else {
        size_t first_len = (size_t)sx;
        size_t last_len = strlen(E.line[ey] + ex);
        char *joined = malloc(first_len + last_len + 1);
        if (!joined) {
            message("Out of memory");
            return;
        }
        memcpy(joined, E.line[sy], first_len);
        memcpy(joined + first_len, E.line[ey] + ex, last_len + 1);
        free(E.line[sy]);
        E.line[sy] = joined;
        for (int y = sy + 1; y <= ey; y++)
            free(E.line[y]);
        memmove(E.line + sy + 1, E.line + ey + 1,
                sizeof(char *) * (size_t)(E.n - ey - 1));
        E.n -= ey - sy;
    }

    E.y = sy;
    E.x = sx;
    selecting = 0;

    for (size_t i = 0; clip[i]; i++) {
        if (clip[i] == '\n')
            newline();
        else
            insertchar((unsigned char)clip[i]);
    }
}

/* =========================================
   7. Search
   ========================================= */

int findtext(const char *q, int reverse)
{
    if (!q || !q[0])
        return 0;

    if (!reverse) {

        char *p = strstr(E.line[E.y] + E.x, q);

        if (p) {
            E.x = (int)(p - E.line[E.y]);
            return 1;
        }

        for (int y = E.y + 1; y < E.n; y++) {

            p = strstr(E.line[y], q);

            if (p) {
                E.y = y;
                E.x = (int)(p - E.line[y]);
                return 1;
            }
        }

        for (int y = 0; y < E.y; y++) {

            p = strstr(E.line[y], q);

            if (p) {
                E.y = y;
                E.x = (int)(p - E.line[y]);
                return 1;
            }
        }

        p = strstr(E.line[E.y], q);

        if (p && (int)(p - E.line[E.y]) < E.x) {
            E.x = (int)(p - E.line[E.y]);
            return 1;
        }
    }
    else {

        for (int y = E.y; y >= 0; y--) {

            char *line = E.line[y];

            int limit = (y == E.y)
                ? E.x
                : (int)strlen(line);

            char *p = NULL;
            char *scan = line;

            while ((scan = strstr(scan, q)) != NULL &&
                   (int)(scan - line) < limit) {

                p = scan;
                scan++;
            }

            if (p) {
                E.y = y;
                E.x = (int)(p - line);
                return 1;
            }
        }

        for (int y = E.n - 1; y > E.y; y--) {

            char *line = E.line[y];

            char *p = NULL;
            char *scan = line;

            while ((scan = strstr(scan, q)) != NULL) {
                p = scan;
                scan++;
            }

            if (p) {
                E.y = y;
                E.x = (int)(p - line);
                return 1;
            }
        }
    }

    return 0;
}

