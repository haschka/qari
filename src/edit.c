/*
 * edit.c - see edit.h.
 *
 * MIT License.
 */
#define _GNU_SOURCE
#include "edit.h"
#include "ui.h"

#include <math.h>
#include <string.h>

static Edit *pasting;

void
edit_start(Edit *e, const char *text, int lines)
{
	edit_stop(e);
	e->s = g_string_new(text ? text : "");
	e->cur = (int)e->s->len, e->mark = -1, e->lines = lines;
}

void
edit_stop(Edit *e)
{
	if(pasting == e) pasting = NULL;
	if(e->s) g_string_free(e->s, TRUE);
	if(e->l) g_object_unref(e->l);
	memset(e, 0, sizeof *e);
}

static int back(Edit *e, int i) { return i > 0 ? (int)(g_utf8_prev_char(e->s->str + i) - e->s->str) : 0; }
static int forth(Edit *e, int i) { return i < (int)e->s->len ? (int)(g_utf8_next_char(e->s->str + i) - e->s->str) : i; }
static int is_word(Edit *e, int i) { return g_unichar_isalnum(g_utf8_get_char(e->s->str + i)); }

static int
word(Edit *e, int i, int dir)
{
	if(dir > 0) {
		while(i < (int)e->s->len && !is_word(e, i)) i = forth(e, i);
		while(i < (int)e->s->len && is_word(e, i)) i = forth(e, i);
	} else {
		while(i > 0 && !is_word(e, back(e, i))) i = back(e, i);
		while(i > 0 && is_word(e, back(e, i))) i = back(e, i);
	}
	return i;
}

static void
cut(Edit *e, int a, int b, int keep)
{
	int t;
	if(a > b) t = a, a = b, b = t;
	e->mark = -1;
	if(a == b) return;
	if(keep) {
		char *s = g_strndup(e->s->str + a, b - a);
		ui_copy(0, s);
		g_free(s);
	}
	g_string_erase(e->s, a, b - a);
	e->cur = a;
}

static void
insert(Edit *e, const char *s)
{
	char *t = g_strdup(s);
	if(!g_utf8_validate(t, -1, NULL)) { g_free(t); return; }
	if(!e->lines) g_strdelimit(t, "\r\n\t", ' ');
	g_string_insert(e->s, e->cur, t);
	e->cur += (int)strlen(t), e->mark = -1;
	g_free(t);
}

static void paste(const char *s) { if(pasting && pasting->s) insert(pasting, s); }

/* up and down go by the lines as they are seen */
static int
line(Edit *e, int dir)
{
	int l, x, t = 0, i;
	if(!e->l) return e->cur;
	pango_layout_index_to_line_x(e->l, e->cur, FALSE, &l, &x);
	if(l + dir < 0 || l + dir >= pango_layout_get_line_count(e->l)) return e->cur;
	pango_layout_line_x_to_index(pango_layout_get_line_readonly(e->l, l + dir), x, &i, &t);
	while(t-- > 0) i = forth(e, i);
	return i;
}

int
edit_key(Edit *e, const char *k, const char *text)
{
	const char *s = e->s->str;
	int c = e->cur, len = (int)e->s->len;
#define K(a) !strcmp(k, a)
	if(K("C-f") || K("<right>")) e->cur = forth(e, c);
	else if(K("C-b") || K("<left>")) e->cur = back(e, c);
	else if(K("M-f")) e->cur = word(e, c, 1);
	else if(K("M-b")) e->cur = word(e, c, -1);
	else if(K("C-n") || K("<down>")) e->cur = line(e, 1);
	else if(K("C-p") || K("<up>")) e->cur = line(e, -1);
	else if(K("C-a") || K("<home>")) { while(c > 0 && s[c-1] != '\n') c--; e->cur = c; }
	else if(K("C-e") || K("<end>")) { while(c < len && s[c] != '\n') c++; e->cur = c; }
	else if(K("M-<")) e->cur = 0;
	else if(K("M->")) e->cur = len;
	else if(K("C-SPC") || K("C-@")) e->mark = c;
	else if(K("M-w")) {
		if(e->mark >= 0) {
			char *t = g_strndup(s + MIN(e->mark, c), ABS(e->mark - c));
			ui_copy(0, t), g_free(t), e->mark = -1;
		}
	}
	else if(e->locked) return 0;
	else if(K("C-d") || K("<delete>")) cut(e, c, e->mark >= 0 && !K("C-d") ? e->mark : forth(e, c), 0);
	else if(K("DEL")) cut(e, c, e->mark >= 0 && e->mark != c ? e->mark : back(e, c), 0);
	else if(K("M-d")) cut(e, c, word(e, c, 1), 1);
	else if(K("M-DEL")) cut(e, c, word(e, c, -1), 1);
	else if(K("C-k")) { int i = c; while(i < len && s[i] != '\n') i++; cut(e, c, i == c ? forth(e, c) : i, 1); }
	else if(K("C-w")) { if(e->mark >= 0) cut(e, c, e->mark, 1); }
	else if(K("C-y")) pasting = e, ui_paste(0, paste);
	else if((K("RET") || K("C-j")) && e->lines) insert(e, "\n");
	else if((unsigned char)*text >= 0x20 && *text != 0x7f) insert(e, text);
	else return 0;
	return 1;
#undef K
}

void
edit_click(Edit *e, double x, double y)
{
	int i, t;
	if(!e->l) return;
	pango_layout_xy_to_index(e->l, (int)((x - e->x) * PANGO_SCALE), (int)((y - e->y) * PANGO_SCALE), &i, &t);
	while(t-- > 0) i = forth(e, i);
	e->cur = i, e->mark = -1;
}

void
edit_draw(cairo_t *cr, Edit *e, const char *font, double size, double x, double y, double w, double *bw, double *bh)
{
	PangoFontDescription *fd = pango_font_description_from_string(font);
	PangoRectangle r;
	int pw, ph;
	if(e->l) g_object_unref(e->l);
	e->l = pango_cairo_create_layout(cr);
	pango_cairo_context_set_resolution(pango_layout_get_context(e->l), 72);
	pango_font_description_set_absolute_size(fd, size * PANGO_SCALE);
	pango_layout_set_font_description(e->l, fd);
	pango_font_description_free(fd);
	if(e->secret) {
		char *z = g_strnfill(e->s->len, '*');
		pango_layout_set_text(e->l, z, -1);
		g_free(z);
	} else pango_layout_set_text(e->l, e->s->str, -1);
	if(e->lines) pango_layout_set_width(e->l, (int)(w * PANGO_SCALE)), pango_layout_set_wrap(e->l, PANGO_WRAP_WORD_CHAR);
	if(e->mark >= 0 && e->mark != e->cur) {
		PangoAttrList *al = pango_attr_list_new();
		PangoAttribute *a = pango_attr_background_new(0x66 * 257, 0xcc * 257, 0xff * 257);
		a->start_index = MIN(e->mark, e->cur), a->end_index = MAX(e->mark, e->cur);
		pango_attr_list_insert(al, a);
		pango_layout_set_attributes(e->l, al);
		pango_attr_list_unref(al);
	}
	pango_layout_get_cursor_pos(e->l, e->cur, &r, NULL);
	pango_layout_get_size(e->l, &pw, &ph);
	if(!e->lines) x -= fmax(0, r.x / (double)PANGO_SCALE - w + 2);     /* the end that is typed at is seen */
	e->x = x, e->y = y;
	cairo_move_to(cr, x, y);
	pango_cairo_show_layout(cr, e->l);
	if(!e->locked) fill_rect(cr, floor(x + r.x / (double)PANGO_SCALE), y + r.y / (double)PANGO_SCALE, 2 * lw, r.height / (double)PANGO_SCALE, &c_accent);
	*bw = pw / (double)PANGO_SCALE, *bh = ph / (double)PANGO_SCALE;
}
