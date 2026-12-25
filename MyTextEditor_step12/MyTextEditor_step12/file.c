
#define _POSIX_C_SOURCE 200809L

#include "file.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

/* =========================================
   1. Load a file
   ========================================= */

int file_load(Buffer *b, const char *name)
{
    snprintf(b->name, sizeof b->name, "%s", name);

    FILE *f = fopen(name, "r");

    /* A missing file means a new empty file. */
    if (!f) {
        if (errno != ENOENT)
            return 0;

        if (!addline(b, 0, "", 0)) {
            free_lines(b->line, b->n);
            b->line = NULL;
            b->n = 0;
            return 0;
        }

        b->dirty = 0;
        return 1;
    }

    char *line = NULL;
    size_t cap = 0;
    ssize_t n;

    while ((n = getline(&line, &cap, f)) != -1) {

        /* Remove newline characters. */
        while (n > 0 &&
               (line[n - 1] == '\n' || line[n - 1] == '\r')) {
            n--;
        }

        if (!addline(b, b->n, line, (size_t)n)) {
            free(line);
            fclose(f);

            free_lines(b->line, b->n);
            b->line = NULL;
            b->n = 0;

            return 0;
        }
    }

    free(line);

    int bad = ferror(f);
    fclose(f);

    if (bad || !ensure(b)) {

        free_lines(b->line, b->n);
        b->line = NULL;
        b->n = 0;

        return 0;
    }

    b->dirty = 0;

    return 1;
}

/* =========================================
   2. Save a file
   ========================================= */

int file_save(Buffer *b)
{
    FILE *f = fopen(b->name, "w");

    if (!f)
        return 0;

    for (int i = 0; i < b->n; i++) {

        if (fputs(b->line[i], f) == EOF ||
            fputc('\n', f) == EOF) {

            fclose(f);
            return 0;
        }
    }

    if (fclose(f))
        return 0;

    b->dirty = 0;

    return 1;
}

/* =========================================
   3. Automatic saving
   ========================================= */

void file_autosave(Buffer *b)
{
    time_t now = time(NULL);

    if (!b->dirty || now - b->autosave_time < 30)
        return;

    char path[600];

    snprintf(path, sizeof path, "%s.autosave", b->name);

    FILE *f = fopen(path, "w");

    if (!f)
        return;

    for (int i = 0; i < b->n; i++) {
        fputs(b->line[i], f);
        fputc('\n', f);
    }

    fclose(f);

    b->autosave_time = now;
}

