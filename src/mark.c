/*
 * mark.c - see mark.h. The ink is that of qalam: the points are the corners
 * of a curve, and its width follows the pressure.
 *
 * MIT License.
 */
#define _GNU_SOURCE
#include "mark.h"

#include <math.h>
#include <pango/pangocairo.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UNDO_MAX 400
#define TEXT_FONT "DejaVu Sans"

const char *const kind_names[K_N] = { "pen", "marker", "highlight", "underline", "strike", "note", "text", "drop" };

Ink *ink;
int ink_pages, ink_changed;

typedef struct { int page; Ink ink; } Step;
static Step undo[UNDO_MAX], redo[UNDO_MAX];
static int nundo, nredo;

/* ------------------------------------------------------------------ marks */

/* a pen gives between a fifth and all of its width, a marker always all */
static float
width_at(const Mark *m, float p)
{
	if(m->kind != K_PEN) return m->width;
	p = p < 0 ? 0 : p > 1 ? 1 : p;
	return m->width * (0.2f + 0.8f * powf(p, 0.8f));
}

Mark *
mark_new(int kind, unsigned rgb, float width, const Pt *p, int n, const char *text)
{
	Mark *m = g_malloc(sizeof *m + n * sizeof *p);
	float g = kind <= K_MARKER ? width / 2 : 1;
	m->ref = 1, m->kind = kind, m->rgb = rgb & 0xffffff, m->width = width, m->n = n;
	m->text = text && *text ? g_strdup(text) : NULL;
	m->x0 = m->y0 = 1e9f, m->x1 = m->y1 = -1e9f;
	if(n) memcpy(m->p, p, n * sizeof *p);
	if(kind == K_NOTE) m->x0 = p->x, m->y0 = p->y, m->x1 = p->x + NOTE_SIZE, m->y1 = p->y + NOTE_SIZE;
	else if(kind == K_TEXT) m->x0 = p->x, m->y0 = p->y, m->x1 = p->x + p[1].x, m->y1 = p->y + p[1].y;
	else for(int i = 0; i < n; i++) {
		m->x0 = fminf(m->x0, p[i].x), m->x1 = fmaxf(m->x1, p[i].x);
		m->y0 = fminf(m->y0, p[i].y), m->y1 = fmaxf(m->y1, p[i].y);
	}
	if(kind == K_DROP) m->x0 = m->y0 = m->x1 = m->y1 = 0;
	else m->x0 -= g, m->y0 -= g, m->x1 += g, m->y1 += g;
	return m;
}

Mark *
mark_moved(const Mark *m, float dx, float dy)
{
	Pt *p = g_memdup2(m->p, m->n * sizeof *p);
	Mark *t;
	for(int i = 0; i < (m->kind == K_TEXT ? 1 : m->n); i++) p[i].x += dx, p[i].y += dy;
	t = mark_new(m->kind, m->rgb, m->width, p, m->n, m->text);
	g_free(p);
	return t;
}

Mark *mark_like(const Mark *m, unsigned rgb, float width, const char *text) { return mark_new(m->kind, rgb, width, m->p, m->n, text); }

void mark_unref(Mark *m) { if(!--m->ref) g_free(m->text), g_free(m); }

static float
seg_dist(Pt q, Pt a, Pt b)
{
	float dx = b.x - a.x, dy = b.y - a.y, l = dx * dx + dy * dy;
	float t = l > 0 ? ((q.x - a.x) * dx + (q.y - a.y) * dy) / l : 0;
	t = t < 0 ? 0 : t > 1 ? 1 : t;
	return hypotf(q.x - a.x - t * dx, q.y - a.y - t * dy);
}

int
mark_hit(const Mark *m, Pt q, float r)
{
	if(m->kind == K_DROP || q.x < m->x0 - r || q.x > m->x1 + r || q.y < m->y0 - r || q.y > m->y1 + r) return 0;
	if(m->kind == K_NOTE || m->kind == K_TEXT) return 1;
	if(IS_WORDS(m)) {
		for(int i = 0; i + 1 < m->n; i += 2)
			if(q.x >= m->p[i].x - r && q.x <= m->p[i+1].x + r && q.y >= m->p[i].y - r && q.y <= m->p[i+1].y + r) return 1;
		return 0;
	}
	for(int i = 0; i < m->n; i++) if(seg_dist(q, m->p[i ? i - 1 : 0], m->p[i]) < r + width_at(m, m->p[i].p) / 2) return 1;
	return 0;
}

/* ------------------------------------------------------------------ lists */

void
ink_add(Ink *k, Mark *m)
{
	if(k->n == k->cap) k->v = g_realloc(k->v, (k->cap = k->cap * 2 + 32) * sizeof *k->v);
	k->v[k->n++] = m;
	k->version++;
}

void ink_set(Ink *k, int i, Mark *m) { mark_unref(k->v[i]); k->v[i] = m; k->version++; }

void
ink_remove(Ink *k, int i)
{
	mark_unref(k->v[i]);
	memmove(k->v + i, k->v + i + 1, (--k->n - i) * sizeof *k->v);
	k->version++;
}

void
ink_clear(Ink *k)
{
	for(int i = 0; i < k->n; i++) mark_unref(k->v[i]);
	g_free(k->v);
	*k = (Ink){ .version = k->version + 1 };
}

static Ink
ink_copy(const Ink *k)
{
	Ink c = { g_malloc((k->n + 1) * sizeof *k->v), k->n, k->n + 1, k->version };
	for(int i = 0; i < k->n; i++) (c.v[i] = k->v[i])->ref++;
	return c;
}

static void drop(Step *s, int *n) { while(*n) ink_clear(&s[--*n].ink); }

void
marks_open(int pages)
{
	marks_close();
	ink = g_new0(Ink, pages + 1);
	ink_pages = pages;
}

void
marks_close(void)
{
	drop(undo, &nundo), drop(redo, &nredo);
	for(int i = 0; i < ink_pages; i++) ink_clear(&ink[i]);
	g_free(ink);
	ink = NULL, ink_pages = ink_changed = 0;
}

static void
push(Step *stack, int *n, int page, Ink k)
{
	if(*n == UNDO_MAX) {
		ink_clear(&stack[0].ink);
		memmove(stack, stack + 1, (UNDO_MAX - 1) * sizeof *stack);
		(*n)--;
	}
	stack[(*n)++] = (Step){ page, k };
}

void
marks_keep(int page)
{
	push(undo, &nundo, page, ink_copy(&ink[page]));
	drop(redo, &nredo);
	ink_changed = 1;
}

void marks_forget(void) { if(nundo) ink_clear(&undo[--nundo].ink); }

int
marks_undo(int again)
{
	Step s;
	unsigned v;
	if(again ? !nredo : !nundo) return -1;
	s = again ? redo[--nredo] : undo[--nundo];
	v = ink[s.page].version;
	push(again ? undo : redo, again ? &nundo : &nredo, s.page, ink[s.page]);
	ink[s.page] = s.ink;
	ink[s.page].version = v + 1;
	ink_changed = 1;
	return s.page;
}

/* A stroke that is touched is cut: its points are first set as densely as the
 * cut has to be clean, then the runs that stay become strokes of their own.
 * What is no stroke goes as a whole. */
int
marks_rub(int page, Pt a, Pt b, float r, double box[4])
{
	Ink *k = &ink[page], out = { 0 };
	float x0 = fminf(a.x, b.x) - r, x1 = fmaxf(a.x, b.x) + r;
	float y0 = fminf(a.y, b.y) - r, y1 = fmaxf(a.y, b.y) + r;
	int any = 0;
	for(int i = 0; i < k->n; i++) {
		Mark *m = k->v[i];
		Pt *d = NULL;
		int n = 0, cap = 1, from = 0, cut = 0;
		if(m->kind == K_DROP || m->x1 < x0 || m->x0 > x1 || m->y1 < y0 || m->y0 > y1) { ink_add(&out, m); continue; }
		if(!IS_INK(m)) {
			cut = mark_hit(m, a, 0) || mark_hit(m, b, 0);
			if(!cut) { ink_add(&out, m); continue; }
		} else {
			for(int j = 1; j < m->n; j++) cap += 1 + (int)(hypotf(m->p[j].x - m->p[j-1].x, m->p[j].y - m->p[j-1].y) / 0.5f);
			d = g_malloc(cap * sizeof *d);
			d[n++] = m->p[0];
			for(int j = 1; j < m->n; j++) {
				Pt p = m->p[j-1], q = m->p[j];
				int s = 1 + (int)(hypotf(q.x - p.x, q.y - p.y) / 0.5f);
				for(int u = 1; u <= s && n < cap; u++) {
					float t = (float)u / s;
					d[n++] = (Pt){ p.x + (q.x - p.x) * t, p.y + (q.y - p.y) * t, p.p + (q.p - p.p) * t };
				}
			}
			for(int j = 0; j < n && !cut; j++) cut = seg_dist(d[j], a, b) < r + width_at(m, d[j].p) / 2;
			if(!cut) { ink_add(&out, m); g_free(d); continue; }
			for(int j = 0; j <= n; j++)
				if(j == n || seg_dist(d[j], a, b) < r + width_at(m, d[j].p) / 2) {
					if(j - from > 0) ink_add(&out, mark_new(m->kind, m->rgb, m->width, d + from, j - from, m->text));
					from = j + 1;
				}
			g_free(d);
		}
		if(!any) box[0] = m->x0, box[1] = m->y0, box[2] = m->x1, box[3] = m->y1;
		box[0] = fmin(box[0], m->x0), box[1] = fmin(box[1], m->y0);
		box[2] = fmax(box[2], m->x1), box[3] = fmax(box[3], m->y1);
		any = 1;
		mark_unref(m);
	}
	g_free(k->v);
	out.version = k->version + any;
	*k = out;
	return any;
}

/* --------------------------------------------------------------- painting */

/* a mark is painted on a screen, or written as the operators of a PDF: both
 * go through these */
typedef struct { cairo_t *cr; GString *o; } Out;

static void
num(GString *o, double v)
{
	char b[G_ASCII_DTOSTR_BUF_SIZE];
	g_string_append(o, g_ascii_formatd(b, sizeof b, "%.2f", v));
	g_string_append_c(o, ' ');
}

static void o_move(Out *t, double x, double y) { if(t->cr) cairo_move_to(t->cr, x, y); else num(t->o, x), num(t->o, y), g_string_append(t->o, "m "); }
static void o_line(Out *t, double x, double y) { if(t->cr) cairo_line_to(t->cr, x, y); else num(t->o, x), num(t->o, y), g_string_append(t->o, "l "); }
static void o_width(Out *t, double w) { if(t->cr) cairo_set_line_width(t->cr, w); else num(t->o, w), g_string_append(t->o, "w "); }
static void o_stroke(Out *t) { if(t->cr) cairo_stroke(t->cr); else g_string_append(t->o, "S\n"); }
static void o_fill(Out *t) { if(t->cr) cairo_fill(t->cr); else g_string_append(t->o, "f\n"); }

static void
o_colour(Out *t, unsigned c)
{
	double r = (c >> 16 & 255) / 255.0, g = (c >> 8 & 255) / 255.0, b = (c & 255) / 255.0;
	if(t->cr) { cairo_set_source_rgb(t->cr, r, g, b); return; }
	num(t->o, r), num(t->o, g), num(t->o, b), g_string_append(t->o, "RG ");
	num(t->o, r), num(t->o, g), num(t->o, b), g_string_append(t->o, "rg ");
}

static PangoLayout *
text_layout(cairo_t *cr, const char *s, double size, double wrap)
{
	PangoLayout *l = pango_cairo_create_layout(cr);
	PangoFontDescription *fd = pango_font_description_from_string(TEXT_FONT);
	cairo_font_options_t *fo = cairo_font_options_create();
	cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_NONE);
	cairo_font_options_set_hint_metrics(fo, CAIRO_HINT_METRICS_OFF);
	pango_cairo_context_set_resolution(pango_layout_get_context(l), 72);
	pango_cairo_context_set_font_options(pango_layout_get_context(l), fo);
	cairo_font_options_destroy(fo);
	pango_font_description_set_absolute_size(fd, size * PANGO_SCALE);
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	pango_layout_set_text(l, s, -1);
	if(wrap > 0) pango_layout_set_width(l, (int)ceil((wrap + 0.05) * PANGO_SCALE)), pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
	return l;
}

static cairo_t *
no_surface(void)
{
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_A8, 1, 1);
	cairo_t *cr = cairo_create(s);
	cairo_surface_destroy(s);
	return cr;
}

void
text_size(const char *s, double size, double wrap, double *w, double *h)
{
	cairo_t *cr = no_surface();
	PangoLayout *l = text_layout(cr, s, size, 0);
	int pw, ph;
	pango_layout_get_size(l, &pw, &ph);
	if(wrap > 0 && pw > wrap * PANGO_SCALE) {
		g_object_unref(l);
		l = text_layout(cr, s, size, wrap);
		pango_layout_get_size(l, &pw, &ph);
	}
	*w = pw / (double)PANGO_SCALE, *h = ph / (double)PANGO_SCALE;
	g_object_unref(l);
	cairo_destroy(cr);
}

/* the letters as outlines: any script, and no font to be embedded */
static void
text_path(GString *o, const Mark *m)
{
	cairo_t *cr = no_surface();
	PangoLayout *l = text_layout(cr, m->text ? m->text : "", m->width, m->p[1].x);
	cairo_path_t *p;
	cairo_set_tolerance(cr, 0.02);
	cairo_move_to(cr, m->p[0].x, m->p[0].y);
	pango_cairo_layout_path(cr, l);
	p = cairo_copy_path(cr);
	for(int i = 0; i < p->num_data; i += p->data[i].header.length) {
		const cairo_path_data_t *d = &p->data[i];
		static const char *const op[] = { "m ", "l ", "c ", "h " };
		for(int j = 1; j < d->header.length; j++) num(o, d[j].point.x), num(o, d[j].point.y);
		g_string_append(o, op[d->header.type]);
	}
	g_string_append(o, "f\n");
	cairo_path_destroy(p);
	g_object_unref(l);
	cairo_destroy(cr);
}

unsigned
dark_rgb(unsigned c)
{
	int r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
	int d = 255 - MAX(r, MAX(g, b)) - MIN(r, MIN(g, b));
	return (unsigned)(r + d) << 16 | (g + d) << 8 | (b + d);
}

static Pt mid(Pt a, Pt b) { return (Pt){ (a.x + b.x) / 2, (a.y + b.y) / 2, (a.p + b.p) / 2 }; }

static void
paint(Out *t, const Mark *m, unsigned rgb, int from)
{
	o_colour(t, rgb);
	if(IS_WORDS(m)) {
		for(int i = 0; i + 1 < m->n; i += 2) {
			Pt a = m->p[i], b = m->p[i+1];
			float h = b.y - a.y, w = fmaxf(0.6f, h * 0.06f), y = m->kind == K_STRIKE ? a.y + h * 0.55f : b.y - w / 2;
			if(m->kind == K_HIGHLIGHT) { o_move(t, a.x, a.y), o_line(t, b.x, a.y), o_line(t, b.x, b.y), o_line(t, a.x, b.y), o_fill(t); continue; }
			o_width(t, w), o_move(t, a.x, y), o_line(t, b.x, y), o_stroke(t);
		}
		return;
	}
	if(m->kind == K_NOTE) {              /* a sheet with lines and a corner that speaks */
		float x = m->p[0].x, y = m->p[0].y, s = NOTE_SIZE / 18.0f;
		static const signed char q[] = { 1,1, 17,1, 17,13, 9,13, 5,17, 5,13, 1,13 };
		for(int i = 0; i < 14; i += 2) (i ? o_line : o_move)(t, x + q[i] * s, y + q[i+1] * s);
		o_fill(t);
		o_colour(t, 0x000000);
		o_width(t, 1.2 * s);
		for(int i = 0; i < 3; i++) o_move(t, x + 4 * s, y + (4 + 3 * i) * s), o_line(t, x + (i == 2 ? 10 : 14) * s, y + (4 + 3 * i) * s), o_stroke(t);
		return;
	}
	if(m->kind == K_TEXT) {
		if(t->cr) {
			PangoLayout *l = text_layout(t->cr, m->text ? m->text : "", m->width, m->p[1].x);
			cairo_move_to(t->cr, m->p[0].x, m->p[0].y);
			pango_cairo_show_layout(t->cr, l);
			g_object_unref(l);
		} else text_path(t->o, m);
		return;
	}
	if(m->n == 1) {
		o_width(t, width_at(m, m->p[0].p)), o_move(t, m->p[0].x, m->p[0].y), o_line(t, m->p[0].x, m->p[0].y), o_stroke(t);
		return;
	}
	if(m->kind == K_MARKER) {
		o_width(t, m->width);
		from = from > 1 ? from - 1 : 0;
		o_move(t, m->p[from].x, m->p[from].y);
		for(int i = from + 1; i < m->n; i++) o_line(t, m->p[i].x, m->p[i].y);
		o_stroke(t);
		return;
	}
	/* a pen changes its width along the way, so it is laid down in pieces,
	 * and only the pieces that are seen */
	double c0 = -1e9, c1 = -1e9, c2 = 1e9, c3 = 1e9;
	if(t->cr) cairo_clip_extents(t->cr, &c0, &c1, &c2, &c3);
	for(int i = from > 1 ? from : 1; i < m->n; i++) {
		Pt c = m->p[i-1], b = i == m->n - 1 ? m->p[i] : mid(c, m->p[i]);
		Pt a = i == 1 ? c : mid(m->p[i-2], c);
		float len = hypotf(c.x - a.x, c.y - a.y) + hypotf(b.x - c.x, b.y - c.y);
		float wa = width_at(m, a.p), wb = width_at(m, b.p);
		float g = m->width;
		if(fminf(a.x, fminf(b.x, c.x)) - g > c2 || fmaxf(a.x, fmaxf(b.x, c.x)) + g < c0 || fminf(a.y, fminf(b.y, c.y)) - g > c3 || fmaxf(a.y, fmaxf(b.y, c.y)) + g < c1) continue;
		int even = fabsf(wa - wb) < 0.03f * m->width;
		int k = 1 + (int)fminf(24, len / fmaxf(0.8f, m->width * 0.5f));
		if(even && len > 2.5f && k < 6) k = 6;
		if(even) o_width(t, (wa + wb) / 2);
		else if(t->o) o_width(t, wa + (wb - wa) * 0.5f / k);     /* in a PDF the width comes before the path */
		o_move(t, a.x, a.y);
		for(int j = 1; j <= k; j++) {
			float s = (float)j / k, u = 1 - s;
			float x = u * u * a.x + 2 * u * s * c.x + s * s * b.x, y = u * u * a.y + 2 * u * s * c.y + s * s * b.y;
			if(!even && t->cr) o_width(t, wa + (wb - wa) * (s - 0.5f / k));
			o_line(t, x, y);
			if(!even) {
				o_stroke(t);
				if(j == k) break;
				if(t->o) o_width(t, wa + (wb - wa) * (s + 0.5f / k));
				o_move(t, x, y);
			}
		}
		if(even) o_stroke(t);
	}
}

void
mark_draw(cairo_t *cr, const Mark *m, int dark, int from)
{
	Out t = { cr, NULL };
	unsigned c = m->rgb;
	if(m->kind == K_DROP) return;
	cairo_save(cr);
	cairo_set_line_cap(cr, IS_WORDS(m) ? CAIRO_LINE_CAP_BUTT : CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	/* a marker colours the paper and leaves what is written readable; twice
	 * over the same place is no darker */
	if(m->kind == K_MARKER || m->kind == K_HIGHLIGHT) {
		cairo_set_operator(cr, dark ? CAIRO_OPERATOR_LIGHTEN : CAIRO_OPERATOR_DARKEN);
		if(dark) c = (c >> 16 & 255) * 2 / 5 << 16 | (c >> 8 & 255) * 2 / 5 << 8 | (c & 255) * 2 / 5;
	} else if(dark && m->kind != K_NOTE) c = dark_rgb(c);
	paint(&t, m, c, from);
	cairo_restore(cr);
}

/* what colours the paper lies under the ink, whenever it was drawn */
void
ink_draw(cairo_t *cr, const Ink *k, int dark)
{
	double x0, y0, x1, y1;
	cairo_clip_extents(cr, &x0, &y0, &x1, &y1);
	for(int pass = 0; pass < 2; pass++)
		for(int i = 0; i < k->n; i++) {
			const Mark *m = k->v[i];
			if((m->kind == K_MARKER || m->kind == K_HIGHLIGHT) == pass) continue;
			if(m->x1 < x0 || m->x0 > x1 || m->y1 < y0 || m->y0 > y1) continue;
			mark_draw(cr, m, dark, 0);
		}
}

/* ---------------------------------------------------------------- written */

void
mark_ops(GString *o, const Mark *m)
{
	Out t = { NULL, o };
	g_string_append(o, IS_WORDS(m) ? "0 J 1 j " : "1 J 1 j ");
	paint(&t, m, m->rgb, 0);
}

/* kind colour width points bytes, the points in 1/100 pt and 1/1000 of the
 * pressure, and then the bytes of the text */
void
mark_write(GString *o, const Mark *m)
{
	char b[G_ASCII_DTOSTR_BUF_SIZE];
	g_string_append_printf(o, "%s %06x %s %d %zu\n", kind_names[m->kind], m->rgb, g_ascii_formatd(b, sizeof b, "%.3f", m->width), m->n, m->text ? strlen(m->text) : 0);
	for(int i = 0; i < m->n; i++)
		g_string_append_printf(o, "%ld %ld %ld%c", lroundf(m->p[i].x * 100), lroundf(m->p[i].y * 100), lroundf(m->p[i].p * 1000), i % 8 == 7 || i == m->n - 1 ? '\n' : ' ');
	if(m->text) g_string_append(o, m->text), g_string_append_c(o, '\n');
}

/* the file may come from anywhere: nothing in it is believed. The buffer
 * ends with a zero byte at end */
Mark *
mark_read(const char **s, const char *end)
{
	char kind[16], *e;
	const char *p = *s;
	unsigned c;
	double w;
	int n, used = 0, k;
	size_t len;
	Pt *q;
	Mark *m = NULL;
	char num_[32];
	if(p >= end || sscanf(p, "%15s %x %31s %d %zu%n", kind, &c, num_, &n, &len, &used) != 5) return NULL;
	w = g_ascii_strtod(num_, NULL);
	for(k = 0; k < K_DROP && strcmp(kind, kind_names[k]); k++) {}
	p += used;
	if(k == K_DROP || n < 1 || n > (end - p) / 6 + 1 || !(w >= 0 && w < 1000)) return NULL;
	if((k >= K_HIGHLIGHT && k != K_NOTE && n < 2)) return NULL;
	q = g_malloc(n * sizeof *q);
	for(int i = 0; i < n; i++) {
		long v[3];
		for(int j = 0; j < 3; j++) {
			v[j] = strtol(p, &e, 10);
			if(e == p || e > end || labs(v[j]) > 100000000) goto out;
			p = e;
		}
		q[i] = (Pt){ v[0] / 100.0f, v[1] / 100.0f, v[2] / 1000.0f };
	}
	if(*p == '\n') p++;
	if(len > (size_t)(end - p)) goto out;
	{
		char *t = len ? g_strndup(p, len) : NULL;
		if(!t || g_utf8_validate(t, -1, NULL)) m = mark_new(k, c, (float)w, q, n, t);
		g_free(t);
	}
	p += len + (len > 0);
	*s = p;
out:
	g_free(q);
	return m;
}
