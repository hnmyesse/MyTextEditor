
#include "terminal.h"
#include "editor.h"
#include "file.h"

#include <ncurses.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Custom ncurses key codes */
#define KEY_PASTE_BEGIN (KEY_MAX + 1)
#define KEY_PASTE_END   (KEY_MAX + 2)
#define KEY_CTRL_UP     (KEY_MAX + 3)
#define KEY_CTRL_DOWN   (KEY_MAX + 4)

/* =================================
   1. Terminal interface variables
   ================================= */

int rows = 0;
int cols = 0;
int running = 1;

int numbers = 1;
int tabsize = 4;
int spaces = 1;

/* =================================
   2. Terminal input
   ================================= */

static int prompt(const char *label, char *out, int size)
{
    timeout(-1);

    echo();
    curs_set(1);

    move(rows - 2, 0);
    clrtoeol();

    addnstr(label, cols - 1);
    refresh();

    int result = getnstr(out, size - 1);

    noecho();
    timeout(500);

    return result != ERR;
}

/* =================================
   3. Search and replace prompts
   ================================= */

static void findprompt(int reverse)
{
    char q[256];

    snprintf(q, sizeof q, "%s", search);

    if (!prompt(reverse ? "Find previous: " : "Find: ",
                q, sizeof q))
        return;

    if (q[0]) {
        snprintf(search, sizeof search, "%s", q);
    } else if (!search[0]) {
        message("Enter a word to search");
        return;
    }

    if (findtext(search, reverse))
        message("Match found");
    else
        message("Not found in this file");
}

static void replaceprompt(void)
{
    char a[256] = "";
    char b[256] = "";

    if (!prompt("Find: ", a, sizeof a) || !a[0])
        return;

    if (!prompt("Replace with: ", b, sizeof b))
        return;

    saveundo();

    int total = 0;

    size_t an = strlen(a);
    size_t bn = strlen(b);

    for (int y = 0; y < E.n; y++) {

        char *src = E.line[y];
        char *p = src;

        int count = 0;

        while ((p = strstr(p, a)) != NULL) {
            count++;
            p += an;
        }

        if (!count)
            continue;

        size_t outlen =
            strlen(src) - (size_t)count * an
            + (size_t)count * bn;

        char *out = malloc(outlen + 1);

        if (!out) {
            message("Memory allocation failed");
            return;
        }

        char *d = out;
        p = src;

        char *hit;

        while ((hit = strstr(p, a)) != NULL) {

            size_t z = (size_t)(hit - p);

            memcpy(d, p, z);
            d += z;

            memcpy(d, b, bn);
            d += bn;

            p = hit + an;
        }

        strcpy(d, p);

        free(E.line[y]);
        E.line[y] = out;

        total += count;
    }

    if (total) {
        changed();
        snprintf(status, sizeof status,
                 "%d replacement(s)", total);
    } else {
        message("No matches");
    }
}

/* =================================
   4. Go to line
   ================================= */

static void gotoline(void)
{
    char s[32] = "";

    if (!prompt("Go to line: ", s, sizeof s))
        return;

    char *end;
    long n = strtol(s, &end, 10);

    if (end == s || *end || n < 1 || n > E.n) {
        message("Invalid line");
        return;
    }

    E.y = (int)n - 1;
    E.x = 0;

    selecting = 0;
}

/* =================================
   5. Open and switch files
   ================================= */

static void openfile(void)
{
    if (nfiles >= MAX_FILES) {
        message("Maximum open files reached");
        return;
    }

    char name[512] = "";

    if (!prompt("Open file: ", name, sizeof name) || !name[0])
        return;

    for (int i = 0; i < nfiles; i++) {
        if (strcmp(files[i].name, name) == 0) {
            current = i;
            selecting = 0;
            message("File already open");
            return;
        }
    }

    Buffer *b = &files[nfiles];

    memset(b, 0, sizeof *b);

    if (!file_load(b, name)) {
        message("Could not open file");
        return;
    }

    current = nfiles;
    nfiles++;

    selecting = 0;

    message("File opened");
}

static void closefile(void)
{
    if (E.dirty) {
        message("Save before closing this buffer");
        return;
    }

    if (nfiles <= 1) {
        message("Cannot close the last buffer");
        return;
    }

    free_lines(E.line, E.n);

    stack_clear(E.undo, &E.nu);
    stack_clear(E.redo, &E.nr);

    for (int i = current; i < nfiles - 1; i++)
        files[i] = files[i + 1];

    nfiles--;

    if (current >= nfiles)
        current = nfiles - 1;

    selecting = 0;

    message("Buffer closed");
}

/* =================================
   6. Syntax highlighting
   ================================= */

static int keyword(const char *word)
{
    const char *keywords[] = {
        "int", "char", "float", "double", "void",
        "if", "else", "for", "while", "do",
        "switch", "case", "break", "continue",
        "return", "struct", "typedef", "enum",
        "static", "const", "unsigned", "signed",
        "long", "short", "sizeof", "NULL",
        "include", "define", "bool", "true",
        "false", "size_t"
    };

    size_t count = sizeof keywords / sizeof keywords[0];

    for (size_t i = 0; i < count; i++) {
        if (strcmp(word, keywords[i]) == 0)
            return 1;
    }

    return 0;
}

static void drawline(int sy, const char *s, int gutter)
{
    int x = 0;
    int i = 0;

    while (s[i] && x < cols - gutter) {

        unsigned char c = (unsigned char)s[i];

        /* Comments */
        if (s[i] == '/' && s[i + 1] == '/') {

            attron(COLOR_PAIR(4));

            while (s[i] && x < cols - gutter)
                mvaddch(sy, gutter + x++, s[i++]);

            attroff(COLOR_PAIR(4));
            break;
        }

        /* Strings and characters */
        if (c == '"' || c == '\'') {

            int quote = c;

            attron(COLOR_PAIR(3));

            mvaddch(sy, gutter + x++, s[i++]);

            while (s[i] && x < cols - gutter) {

                char t = s[i];

                mvaddch(sy, gutter + x++, s[i++]);

                if (t == quote)
                    break;

                if (t == '\\' && s[i])
                    mvaddch(sy, gutter + x++, s[i++]);
            }

            attroff(COLOR_PAIR(3));
            continue;
        }

        /* Numbers */
        if (isdigit(c)) {

            attron(COLOR_PAIR(5));

            while (isalnum((unsigned char)s[i]) || s[i] == '.') {

                if (x < cols - gutter)
                    mvaddch(sy, gutter + x++, s[i]);

                i++;
            }

            attroff(COLOR_PAIR(5));
            continue;
        }

        /* Keywords and identifiers */
        if (isalpha(c) || c == '_') {

            char word[128];
            int j = 0;

            while ((isalnum((unsigned char)s[i]) || s[i] == '_')
                   && j < 127) {
                word[j++] = s[i++];
            }

            word[j] = '\0';

            if (keyword(word))
                attron(COLOR_PAIR(2));

            for (int a = 0; a < j && x < cols - gutter; a++)
                mvaddch(sy, gutter + x++, word[a]);

            if (keyword(word))
                attroff(COLOR_PAIR(2));

            continue;
        }

        mvaddch(sy, gutter + x++, s[i++]);
    }
}

/* =================================
   7. Draw editor screen
   ================================= */

static void draw(void)
{
    getmaxyx(stdscr, rows, cols);

    int h = rows - 5;

    if (h < 1)
        h = 1;

    /* Share visible editor height with editor core */
    viewport_height = h;

    int gutter = numbers ? 6 : 0;

    if (E.y < E.rowoff)
        E.rowoff = E.y;

    if (E.y >= E.rowoff + h)
        E.rowoff = E.y - h + 1;

    if (E.x < E.coloff)
        E.coloff = E.x;

    if (E.x >= E.coloff + cols - gutter)
        E.coloff = E.x - cols + gutter + 1;

    erase();

    for (int y = 0; y < h; y++) {

        int fy = E.rowoff + y;

        if (fy >= E.n)
            continue;

        if (numbers) {
            attron(A_DIM);
            mvprintw(y, 0, "%4d ", fy + 1);
            attroff(A_DIM);
        }

        const char *s = E.line[fy];

        if (E.coloff)
            s += E.coloff;

        drawline(y, s, gutter);

        for (int x = 0; x < cols - gutter; x++) {

            if (selected(fy, E.coloff + x)) {

                attron(A_REVERSE);

                chtype c = mvinch(y, gutter + x);

                mvaddch(y, gutter + x, c & A_CHARTEXT);

                attroff(A_REVERSE);
            }
        }
    }

    /* File information */
    attron(A_REVERSE);

    move(rows - 5, 0);
    clrtoeol();

    char st[1024];

    snprintf(st, sizeof st,
        " %s | %d/%d | Line %d/%d Col %d | %s | U%d R%d",
        E.name,
        current + 1,
        nfiles,
        E.y + 1,
        E.n,
        E.x + 1,
        E.dirty ? "Modified" : "Saved",
        E.nu,
        E.nr
    );

    addnstr(st, cols - 1);

    attroff(A_REVERSE);

    /* Status message */
    move(rows - 4, 0);
    clrtoeol();

    addnstr(status, cols - 1);

    /* Keyboard shortcuts */
    attron(A_DIM);

    move(rows - 3, 0);
    clrtoeol();

    addnstr(
        "^S Save ^Q Quit ^Z Undo ^Y Redo ^F Find ^P Prev ^R Replace",
        cols - 1
    );

    move(rows - 2, 0);
    clrtoeol();

    addnstr(
        "^G Go line ^O Open F2 Switch F3 Close ^A Home ^E End ^T Settings",
        cols - 1
    );

    move(rows - 1, 0);
    clrtoeol();

    addnstr(
        "^C Copy ^X Cut ^V Paste ^B Word-left ^D Word-right ^W Del-word F1 Help",
        cols - 1
    );

    attroff(A_DIM);

    /* Cursor position */
    int cy = E.y - E.rowoff;
    int cx = E.x - E.coloff + gutter;

    if (cy >= 0 && cy < h && cx >= 0 && cx < cols)
        move(cy, cx);

    refresh();
}

/* =================================
   8. Settings
   ================================= */

static void settings(void)
{
    char s[16];

    snprintf(s, sizeof s, "%d", tabsize);

    if (prompt("Tab width 1-8: ", s, sizeof s)) {

        int n = atoi(s);

        if (n >= 1 && n <= 8)
            tabsize = n;
        else
            message("Invalid tab width");
    }

    char a[8] = "";

    if (prompt("Line numbers y/n: ", a, sizeof a)) {

        if (a[0] == 'y' || a[0] == 'Y')
            numbers = 1;

        else if (a[0] == 'n' || a[0] == 'N')
            numbers = 0;
    }

    a[0] = '\0';

    if (prompt("Tab inserts spaces y/n: ", a, sizeof a)) {

        if (a[0] == 'y' || a[0] == 'Y')
            spaces = 1;

        else if (a[0] == 'n' || a[0] == 'N')
            spaces = 0;
    }

    message("Settings changed for this session");
}

/* =================================
   9. Help screen
   ================================= */

static void help(void)
{
    const char *h[] = {
        "MyTextEditor shortcuts",
        "^S Save  ^Q Quit  ^Z Undo  ^Y Redo",
        "^F Find  ^P Previous  ^R Replace  ^G Go to line",
        "^O Open file  F2 Switch buffer  F3 Close buffer",
        "^A Home  ^E End  ^B Previous word  ^D Next word",
        "^C Copy  ^X Cut  ^V Paste  ^W Delete previous word",
        "Ctrl+Up: Page Up  Ctrl+Down: Page Down",
        "Shift+arrows: select (terminal dependent)",
        "Mouse click moves cursor; wheel scrolls",
        "Tab inserts configured spaces or tab",
        "F1 Help  ^T Settings",
        "",
        "Press any key to return."
    };

    erase();

    for (size_t i = 0; i < sizeof h / sizeof h[0]; i++)
        mvaddnstr((int)i + 1, 2, h[i], cols - 4);

    refresh();
    getch();
}

/* =================================
   10. Mouse support
   ================================= */

static void mouse(void)
{
    MEVENT m;

    if (getmouse(&m) != OK)
        return;

    if (m.bstate & BUTTON4_PRESSED) {
        E.rowoff -= 3;

        if (E.rowoff < 0)
            E.rowoff = 0;

        return;
    }

#ifdef BUTTON5_PRESSED
    if (m.bstate & BUTTON5_PRESSED) {
        E.rowoff += 3;

        if (E.rowoff >= E.n)
            E.rowoff = E.n - 1;

        return;
    }
#endif

    if (m.bstate & BUTTON1_CLICKED) {

        int y = m.y;

        if (y >= 0 && y < rows - 5) {

            E.y = E.rowoff + y;

            int gutter = numbers ? 6 : 0;

            E.x = E.coloff + m.x - gutter;

            clamp();

            selecting = 0;
        }
    }
}

/* =================================
   11. Cleanup
   ================================= */

static void cleanup(void)
{
    for (int i = 0; i < nfiles; i++) {

        free_lines(files[i].line, files[i].n);

        stack_clear(files[i].undo, &files[i].nu);
        stack_clear(files[i].redo, &files[i].nr);
    }
}

/* =================================
   12. System clipboard paste
   ================================= */

static void bracketed_paste(void)
{
    /* Save one snapshot for the complete system paste */
    saveundo();

    int previous_was_cr = 0;

    while (1) {
        int ch = getch();

        if (ch == ERR)
            continue;

        if (ch == KEY_PASTE_END)
            break;

        if (ch == '\r') {
            newline();
            previous_was_cr = 1;
        } else if (ch == '\n') {
            if (!previous_was_cr)
                newline();
            previous_was_cr = 0;
        } else {
            previous_was_cr = 0;

            if (ch == '\t' || (ch >= 32 && ch <= 255))
                insertchar(ch);
        }
    }

    selecting = 0;
    message("System clipboard pasted");
}

/* =================================
   13. Start terminal editor
   ================================= */

int terminal_run(int argc, char **argv)
{
    if (argc > MAX_FILES + 1) {
        fprintf(stderr, "Maximum %d files\n", MAX_FILES);
        return 1;
    }

    /* Open files passed as command-line arguments */
    if (argc > 1) {

        for (int i = 1; i < argc; i++) {

            if (!file_load(&files[nfiles], argv[i])) {

                fprintf(stderr, "Cannot open %s\n", argv[i]);

                cleanup();

                return 1;
            }

            nfiles++;
        }

    } else {

        snprintf(files[0].name, sizeof files[0].name,
                 "untitled.txt");

        if (!addline(&files[0], 0, "", 0))
            return 1;

        nfiles = 1;
    }

    /* Initialize ncurses */
    initscr();

    raw();
    noecho();

    keypad(stdscr, TRUE);

    /*
     * Register terminal escape sequences.
     */
    define_key("\033[200~", KEY_PASTE_BEGIN);
    define_key("\033[201~", KEY_PASTE_END);

    define_key("\033[1;5A", KEY_CTRL_UP);
    define_key("\033[1;5B", KEY_CTRL_DOWN);

    /* Enable bracketed paste */
    putp("\033[?2004h");
    fflush(stdout);

    curs_set(1);
    timeout(500);

    mousemask(ALL_MOUSE_EVENTS, NULL);

    /* Initialize syntax highlighting colors */
    if (has_colors()) {

        start_color();
        use_default_colors();

        init_pair(2, COLOR_CYAN, -1);
        init_pair(3, COLOR_GREEN, -1);
        init_pair(4, COLOR_BLUE, -1);
        init_pair(5, COLOR_MAGENTA, -1);
    }

    running = 1;

    /* =================================
       Main editor loop
       ================================= */

    while (running) {

        draw();

        int k = getch();

        file_autosave(&E);

        if (k == ERR)
            continue;

        if (k == KEY_PASTE_BEGIN) {
            bracketed_paste();
            continue;
        }

        if (k == KEY_MOUSE) {
            mouse();
            continue;
        }

        if (k == KEY_RESIZE) {
            clear();
            continue;
        }

        /* Help */
        if (k == KEY_F(1)) {
            help();
            continue;
        }

        /* Switch buffer */
        if (k == KEY_F(2)) {

            current = (current + 1) % nfiles;

            selecting = 0;

            continue;
        }

        /* Close buffer */
        if (k == KEY_F(3)) {
            closefile();
            continue;
        }

        /* Shift + arrows: selection */
        if (k == KEY_SLEFT || k == KEY_SRIGHT ||
            k == KEY_SR || k == KEY_SF) {

            if (!selecting) {
                selecting = 1;
                ax = E.x;
                ay = E.y;
            }

            if (k == KEY_SLEFT)
                move_cursor(MOVE_LEFT);

            else if (k == KEY_SRIGHT)
                move_cursor(MOVE_RIGHT);

            else if (k == KEY_SR)
                move_cursor(MOVE_DOWN);

            else
                move_cursor(MOVE_UP);

            continue;
        }

        /* Normal cursor movement and page navigation */
        if (k == KEY_LEFT || k == KEY_RIGHT ||
            k == KEY_UP || k == KEY_DOWN ||
            k == KEY_HOME || k == KEY_END ||
            k == KEY_PPAGE || k == KEY_NPAGE ||
            k == KEY_CTRL_UP || k == KEY_CTRL_DOWN) {

            selecting = 0;

            if (k == KEY_LEFT)
                move_cursor(MOVE_LEFT);

            else if (k == KEY_RIGHT)
                move_cursor(MOVE_RIGHT);

            else if (k == KEY_UP)
                move_cursor(MOVE_UP);

            else if (k == KEY_DOWN)
                move_cursor(MOVE_DOWN);

            else if (k == KEY_HOME)
                move_cursor(MOVE_HOME);

            else if (k == KEY_END)
                move_cursor(MOVE_END);

            else if (k == KEY_PPAGE || k == KEY_CTRL_UP)
                move_cursor(MOVE_PAGE_UP);

            else if (k == KEY_NPAGE || k == KEY_CTRL_DOWN)
                move_cursor(MOVE_PAGE_DOWN);

            continue;
        }

        /* Keyboard shortcuts */
        switch (k) {

            case CTRL('S'):
                if (file_save(&E))
                    message("Saved");
                else
                    message("Save failed");
                break;

            case CTRL('Q'):
                if (E.dirty) {

                    message("Unsaved changes: ^S to save, ^Q again to force quit");

                    draw();

                    if (getch() == CTRL('Q'))
                        running = 0;

                } else {
                    running = 0;
                }
                break;

            case CTRL('Z'):
                undo();
                selecting = 0;
                break;

            case CTRL('Y'):
                redo();
                selecting = 0;
                break;

            case CTRL('A'):
                E.x = 0;
                selecting = 0;
                break;

            case CTRL('E'):
                E.x = (int)strlen(E.line[E.y]);
                selecting = 0;
                break;

            case CTRL('F'):
                findprompt(0);
                selecting = 0;
                break;

            case CTRL('P'):
                findprompt(1);
                selecting = 0;
                break;

            case CTRL('N'):
                if (search[0]) {

                    E.x += (int)strlen(search);
                    clamp();

                    if (findtext(search, 0))
                        message("Match found");
                    else
                        message("No match");

                } else {
                    message("Use ^F to start a search");
                }

                selecting = 0;
                break;

            case CTRL('R'):
                replaceprompt();
                selecting = 0;
                break;

            case CTRL('G'):
                gotoline();
                break;

            case CTRL('O'):
                openfile();
                break;

            case CTRL('C'):
                copycut(0);
                break;

            case CTRL('X'):
                if (selecting)
                    copycut(1);
                break;

            case CTRL('V'):
                paste();
                selecting = 0;
                break;

            case CTRL('B'):
                wordleft();
                break;

            case CTRL('D'):
                wordright();
                break;

            case CTRL('W'): {
                int old = E.x;

                saveundo();

                wordleft();

                if (old > E.x) {

                    memmove(
                        E.line[E.y] + E.x,
                        E.line[E.y] + old,
                        strlen(E.line[E.y] + old) + 1
                    );

                    changed();
                }

                break;
            }

            case CTRL('T'):
                settings();
                break;

            case KEY_BACKSPACE:
            case 127:
            case 8:

                if (selecting) {
                    copycut(1);
                } else {
                    saveundo();
                    backspace();
                }

                break;

            case KEY_DC:
                saveundo();
                del();
                break;

            case '\n':
            case '\r':
            case KEY_ENTER:
                saveundo();
                newline();
                selecting = 0;
                break;

            case '\t':
                saveundo();

                if (spaces) {
                    for (int i = 0; i < tabsize; i++)
                        insertchar(' ');
                } else {
                    insertchar('\t');
                }

                selecting = 0;
                break;

            default:

                if (k >= 32 && k <= 126) {
                    if (selecting)
                        copycut(1);
                    else
                        saveundo();

                    insertchar(k);
                    selecting = 0;
                }

                break;
        }

        clamp();
    }

    /* Disable bracketed paste before restoring terminal */
    putp("\033[?2004l");
    fflush(stdout);
    endwin();

    cleanup();

    return 0;
}

