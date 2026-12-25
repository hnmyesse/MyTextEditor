#include "editor.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    static const char accented[] = "é";
    static const char cjk[] = "界";

    nfiles = 1;
    current = 0;
    assert(ensure(&E));

    /* Backspace removes a complete two-byte UTF-8 character. */
    insertchar((unsigned char)accented[0]);
    insertchar((unsigned char)accented[1]);
    assert(strcmp(E.line[0], accented) == 0);
    backspace();
    assert(strcmp(E.line[0], "") == 0);
    assert(E.x == 0);

    /* Delete removes a complete three-byte UTF-8 character. */
    insertchar((unsigned char)cjk[0]);
    insertchar((unsigned char)cjk[1]);
    insertchar((unsigned char)cjk[2]);
    E.x = 0;
    del();
    assert(strcmp(E.line[0], "") == 0);

    /* Left movement skips an entire UTF-8 code point. */
    insertchar((unsigned char)accented[0]);
    insertchar((unsigned char)accented[1]);
    move_cursor(MOVE_LEFT);
    assert(E.x == 0);

    free_lines(E.line, E.n);
    E.line = NULL;
    E.n = 0;
    stack_clear(E.undo, &E.nu);
    stack_clear(E.redo, &E.nr);

    puts("UTF-8 editing tests: PASS");
    return 0;
}
