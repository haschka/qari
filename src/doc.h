/*
 * doc.h - the document: poppler, and a thread that asks it.
 *
 * Whatever is slow is a job. The window says what it wants to see, the most
 * urgent first, and takes what has come when the thread wakes it; it never
 * waits for a page. Boxes are points, y goes down from the top of the page.
 *
 * MIT License.
 */
#ifndef DOC_H
#define DOC_H

#include <cairo.h>
#include <glib.h>

typedef struct { float x0, y0, x1, y1; } Box;

/* where a link, a button or a line of the outline goes */
typedef struct {
	int page;                   /* -1: not to a page of this document        */
	float x, y;                 /* there; negative: just the page            */
	char *uri, *file, *name;    /* name: NextPage and the like               */
} Goal;

typedef struct { Box b; Goal g; } Link;

enum { F_TEXT, F_CHECK, F_RADIO, F_CHOICE, F_PUSH, F_SIGN };
typedef struct {
	Box b;
	int index, type;            /* index: as poppler counts them             */
	int locked, lines, secret, on, many, typed;
	char *name, *text;
	char **items; int nitems;
	Goal g;
} Field;

typedef struct { Box b; int index; const char *kind; char *text; } Foreign;    /* an annotation not of qari */

typedef struct {
	unsigned gen;
	Box *box; int nbox;         /* one for every letter of the text          */
	Link *link; int nlink;
	Field *field; int nfield;
	Foreign *note; int nnote;
} Info;

typedef struct {
	char *s;                    /* UTF-8                                     */
	const char **at;            /* where letter i begins in s; n + 1 of them */
	int n;
	gunichar *f; int *of; int nf; /* folded for the search, and from which letter */
} Text;
#define HYPHEN 0x1              /* in f: a hyphen at the end of a line       */

typedef struct { int depth; char *title; Goal g; } Entry;

typedef struct {
	char *path;                 /* NULL: nothing is open                     */
	int n;
	struct { float w, h; } *size;
	char **label;               /* a page's name, or NULL when it is its number */
	Entry *toc; int ntoc;
	Info **info;                /* NULL until it was asked for               */
	Text **text;
	unsigned *gen;              /* counts the changes of the forms on a page */
	int changed;                /* a form was filled in                      */
	int has_fields;             /* seen on some page so far                  */
	char *title, *author;
	size_t bytes;
} Doc;
extern Doc doc;

/* 0 is good, 1 asks for a password, else *err says why */
int  doc_open(const char *path, const char *password, char **err);
void doc_close(void);
int  doc_save(const char *path, const char *author, char **err);   /* 1 is good */

void doc_field_text(int page, int n, const char *s);   /* n: in info->field  */
void doc_field_toggle(int page, int n);                /* a box, or a radio button */
void doc_field_choose(int page, int n, int item);
void doc_foreign_hide(int page, int index, int hide);
void goal_clear(Goal *g);
void fold(const char *s, gunichar **f, int **of, int *nf);

/* --------------------------------------------------------------- pictures */

#define TILE 2304
typedef struct Tile {
	int page, rot, dark, tx, ty, w, h;
	double k;                   /* pixels in a point                         */
	unsigned gen, seen, inked;
	cairo_surface_t *base, *pic; /* the page, and with the marks on it       */
} Tile;

enum { J_TILE, J_INFO, J_TEXT };
typedef struct { int type, page, rot, dark, tx, ty; double k; unsigned gen, epoch; } Job;

void page_px(int page, double k, int rot, int *w, int *h);
void page_matrix(cairo_matrix_t *m, int page, double k, int rot); /* points to pixels */
Tile *tile_get(int page, double k, int rot, int dark, int tx, int ty);  /* or NULL */
void tile_draw(cairo_t *cr, Tile *t, double x, double y);              /* x y: of the page */
void tile_ink(Tile *t);                                /* the marks as they are now */
/* the best there is of a page, blurred or not; 1 when it is all there and sharp */
int  page_draw(cairo_t *cr, int page, double k, int rot, int dark, double x, double y);
int  page_ready(int page, double k, int rot, int dark);
void tiles_marked(int page, const double box[4]);      /* paint the marks there again */

void want_begin(void);
void want_page(int page, double k, int rot, int dark, double x0, double y0, double x1, double y1);
void want(int type, int page);
void want_end(void);
int  doc_take(void);                                   /* what has come; how much */
void doc_settle(void);                                 /* wait for it; no window */

#endif
