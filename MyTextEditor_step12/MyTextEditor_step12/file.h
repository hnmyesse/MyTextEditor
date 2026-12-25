
#ifndef FILE_H
#define FILE_H

#include "editor.h"

int file_load(Buffer *b, const char *name);
int file_save(Buffer *b);
void file_autosave(Buffer *b);

#endif
