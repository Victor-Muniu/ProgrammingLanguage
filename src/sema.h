#ifndef KODI_SEMA_H
#define KODI_SEMA_H

#include "ast.h"

typedef struct {
    VEC(StructDecl *) structs;
    VEC(FnDecl *) fns;
    VEC(ConstDecl *) consts;
    FnDecl *main_fn;
} Module;

/* Resolves names, type-checks and constant-folds the program in place.
 * Returns the module tables used by the code generator. */
Module sema_check(Program *prog);

#endif
