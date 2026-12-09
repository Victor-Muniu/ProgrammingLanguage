#ifndef KODI_CODEGEN_H
#define KODI_CODEGEN_H

#include "sema.h"

/* Emits a complete, self-contained C11 translation unit (runtime included). */
char *codegen_c(const Module *m, const char *source_path);

#endif
