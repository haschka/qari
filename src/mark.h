/*
 * mark.h - what is put on a page: ink, markers, highlighted words, notes, text.
 *
 * Lengths are points, y goes down from the top left corner of the page as it
 * is shown unturned. A mark never changes, so undo keeps lists of pointers.
 *
 * MIT License.
 */
#ifndef MARK_H
#define MARK_H

#include <cairo.h>
#include <glib.h>

typedef struct { float x, y, p; } Pt;                  /* p: pressure 0..1 */

enum { K_PEN, K_MARKER, K_HIGHLIGHT, K_UNDERLINE, K_STRIKE, K_NOTE, K_TEXT,
       K_DROP, K_N };          /* K_DROP: an annotation of the file, taken away */
#define IS_INK(m) ((m)->kind <= K_MARKER)
#define IS_WORDS(m) ((m)->kind >= K_HIGHLIGHT && (m)->kind <= K_STRIKE)
extern const char *const kind_names[K_N];
#define NOTE_SIZE 18

typedef struct {
	int ref, kind;
	unsigned rgb;
	float width;                /* at full pressure; K_TEXT: the font size; K_DROP: its index */
	int n;                      /* words: two points for every box of a line  */
	float x0, y0, x1, y1;       /* what it covers, its width included         */
	char *text;                 /* note, text, or a remark; or NULL           */
	Pt p[];                     /* K_TEXT: the corner, and then w and h       */
} Mark;

typedef struct { Mark **v; int n, cap; unsigned version; } Ink;    /* of a page, in painting order */

extern Ink *ink;                                       /* one for every page */
extern int ink_pages, ink_changed;                     /* changed: not saved */

void marks_open(int pages);
void marks_close(void);

Mark *mark_new(int kind, unsigned rgb, float width, const Pt *p, int n, const char *text);
Mark *mark_moved(const Mark *m, float dx, float dy);
Mark *mark_like(const Mark *m, unsigned rgb, float width, const char *text);
void mark_unref(Mark *m);
int  mark_hit(const Mark *m, Pt q, float r);

void ink_add(Ink *k, Mark *m);                         /* takes the reference */
void ink_set(Ink *k, int i, Mark *m);
void ink_remove(Ink *k, int i);
void ink_clear(Ink *k);

void marks_keep(int page);                             /* before a change    */
void marks_forget(void);                               /* it came to nothing */
int  marks_undo(int redo);                             /* the page, or -1    */
int  marks_rub(int page, Pt a, Pt b, float r, double box[4]);

/* pages x points; from: only what the points from there on add */
void mark_draw(cairo_t *cr, const Mark *m, int dark, int from);
void ink_draw(cairo_t *cr, const Ink *k, int dark);
unsigned dark_rgb(unsigned c);                         /* light turned about, the hue kept */
void text_size(const char *s, double size, double wrap, double *w, double *h);

void mark_write(GString *o, const Mark *m);            /* as qari reads it   */
Mark *mark_read(const char **p, const char *end);
void mark_ops(GString *o, const Mark *m);              /* as a PDF paints it */

#endif
