/* edit.h - text that is typed on the page: a field, a note, letters. MIT License. */
#ifndef EDIT_H
#define EDIT_H

#include <cairo.h>
#include <glib.h>
#include <pango/pangocairo.h>

typedef struct {
	GString *s;
	int cur, mark;              /* bytes; mark -1: no region                 */
	int lines, secret, locked;  /* lines: RET begins another                 */
	PangoLayout *l;             /* as drawn last                             */
	double x, y;
} Edit;

void edit_start(Edit *e, const char *text, int lines);
void edit_stop(Edit *e);
int  edit_key(Edit *e, const char *k, const char *text);   /* 0: not a key of the editor */
void edit_click(Edit *e, double x, double y);
/* the letters size pixels high; the box as large as it has to be, w at most */
void edit_draw(cairo_t *cr, Edit *e, const char *font, double size, double x, double y, double w, double *bw, double *bh);

#endif
