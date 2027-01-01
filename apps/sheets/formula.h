/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What formula.c and funcs.c share */
#ifndef FORMULA_H
#define FORMULA_H
#include "book.h"

enum { N_NUM, N_STR, N_BOOL, N_ERR, N_MISSING, N_REF, N_AREA, N_NEG, N_PLUS, N_PERCENT, N_PAREN, N_OP, N_CALL, N_NAME };
enum { ABS_R0 = 1, ABS_C0 = 2, ABS_R1 = 4, ABS_C1 = 8 };
enum { O_EQ, O_NE, O_LT, O_GT, O_LE, O_GE, O_CAT, O_ADD, O_SUB, O_MUL, O_DIV, O_POW };

struct node {
    uint8_t kind, op, abs;       /* op: O_*, or E_* of N_ERR */
    int     sheet;               /* N_REF, N_AREA: -1 the formula's own */
    int     r0, c0, r1, c1;
    double  num;
    char*   str;                 /* N_STR, N_NAME */
    int     fn;                  /* N_CALL: in g_fn */
    int     n;
    node_t* a[];
};

/* a formula at work */
typedef struct {
    book_t* b;
    int     s, row, col;         /* the cell it is in */
    int     depth;
    int     stop;                /* too deep: want is to be worked out first */
    area_t  want;
} run_t;

typedef struct {
    const char* name;
    int8_t  min, max;            /* arguments; max -1: any number */
    void  (*run)(run_t* x, const node_t* n, val_t* out);
    const char* args;
} fn_t;
extern const fn_t g_fn[];
extern const int  g_nfn;
int     fn_find(const char* name, size_t n);

void*   need(size_t n);                                              /* zeroed; the program ends if there is none */
char*   need_str(const char* s, size_t n);
val_t   v_num(double d), v_bool(int b), v_err(int e), v_str(const char* s), v_own(char* s), v_none(void);
val_t   ev(run_t* x, const node_t* n, int arrays);                   /* arrays: a range stays one, sums go over all of it */
val_t   ev1(run_t* x, const node_t* n);                              /* one value: V_EMPTY .. V_ERR */
void    one(run_t* x, val_t* v);                                     /* ... made of v */
int     to_num(run_t* x, val_t* v, double* d);                       /* 0, or an E_* */
int     to_bool(val_t* v, int* b);
char*   to_str(run_t* x, val_t* v);                                  /* malloc'd; not for V_ERR */
int     val_cmp(const val_t* a, const val_t* b);                     /* numbers < texts < FALSE < TRUE */
int     text_cmp(const char* a, const char* b);                      /* without a look at capitals */
const cell_t* cell_ready(run_t* x, int s, int row, int col);         /* worked out; NULL: empty */
void    cell_val(const cell_t* c, val_t* v);                         /* a view: not to be freed */

/* a range or an array as a table (one value: 1 x 1) */
typedef struct { run_t* x; val_t v; int rows, cols, used_rows, used_cols; } mat_t;
int     mat_open(run_t* x, const node_t* n, mat_t* m);               /* 0, or an E_* */
void    mat_at(mat_t* m, int r, int c, val_t* v);                    /* a view */
void    mat_close(mat_t* m);
/* every number in the arguments from `from` on: 0, or an E_*. A range's texts
 * are left out; what is written in the formula itself must be a number */
typedef void (*num_fn)(void* ctx, double d);
int     each_num(run_t* x, const node_t* n, int from, num_fn f, void* ctx);
#endif
