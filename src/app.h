/*
 * app.h - what the parts of qari know of each other.
 *
 * MIT License.
 */
#ifndef APP_H
#define APP_H

#include "doc.h"
#include "mark.h"
#include "ui.h"

extern int rot, dark;                  /* quarter turns; black paper */
extern Mark *live;                     /* the stroke that is being drawn */
extern int live_page;

/* main.c */
void go_page(int page, float y, int remember);         /* y: points, or -1   */
void go_letter(int page, int from, int to);            /* where that text is */
int  page_now(void);
int  letter_now(void);                                 /* the first one seen of that page */
int  pointer_ink(const Ptr *p, int page);              /* a pen, whatever is shown; 1: it was its */
void plan_now(void);

/* find.c: search as you type */
typedef struct { int a, b; } Span;                     /* letters of a page  */
typedef struct { Span *v; int n, done; } Hits;
extern Hits *hits;                                     /* one for every page, or NULL */
extern int hit_page, hit_i;                            /* the one stood at, page -1: none */
void find_open(void);                                  /* another document   */
void find_start(int back, int regexp);
int  find_key(const char *k, const char *text);        /* 1: taken           */
int  find_typing(void);
int  find_any(void);                                   /* there is something searched for */
void find_next(int back);
void find_to(int page, int i);
void find_stop(void);                                  /* and forget it      */
void find_come(void);                                  /* new text is there  */
void find_want(void);
int  find_total(int *number, int *whole);
void find_echo(void);
void find_for(const char *s, int regexp);              /* without typing     */

/* show.c: slides */
extern int showing;
void show_start(int page);
void show_only(int page, const UiMon *m);              /* no speaker: the window has the slides, on m */
void show_go(int page);
void show_stop(void);
void show_draw(cairo_t *cr, double w, double h);
void show_plan(void);
void show_pointer(const Ptr *p);
int  show_key(const char *k);
void show_tick(void);
int  show_map(int page, cairo_matrix_t *m);            /* points to window   */
void show_length(double minutes);
void show_reset(int pages);

#endif
