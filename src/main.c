/*
 * qari - a reader for PDF, on X11
 *
 * Pages to scroll, search and present; forms to fill in; and a pen that
 * writes on them, as wide as it is pressed.
 *
 * MIT License, see LICENSE.
 */
#define _GNU_SOURCE
#include "app.h"
#include "edit.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef VERSION
#define VERSION "0.1"
#endif

enum { SELECT, PEN, MARKER, RUBBER, LINE, RECT, ELLIPSE, TEXT, NOTE, LASSO };
static const char *const tool_names[] = { "read", "pen", "marker", "rubber", "line", "rectangle", "ellipse", "text", "note", "lasso" };

static const struct { const char *name; unsigned rgb; } colours[] = {
	{ "black", 0x000000 }, { "blue", 0x1a5fb4 }, { "red", 0xc01c28 }, { "green", 0x26803c },
	{ "orange", 0xe66100 }, { "violet", 0x813d9c }, { "sky", 0x66ccff }, { "yellow", 0xf6d32d },
};
#define N_COL ((int)(sizeof colours / sizeof *colours))
#define PT (72 / 25.4)
static const float widths[] = { 0.3f * PT, 0.6f * PT, 1.0f * PT, 1.8f * PT, 3.5f * PT };
static const float sizes[] = { 8, 10, 12, 16, 24 };
#define N_WID ((int)(sizeof widths / sizeof *widths))

/* the mouse and the pen have each a tool of their own: a pen writes while
 * the mouse still reads. One chosen with a key is for both */
static int mtool = SELECT, ptool = PEN, pen_last;
static int colour = 1, marker_colour = 7, wid = 1, shape_ = RECT;
static double rub_r = 7;            /* points */
static int style_open, tools_shown = 1, fingers_draw;

int rot, dark;
Mark *live;
int live_page;

/* the view: every page has its own scale when the pages are fitted */
enum { FIT_NONE, FIT_WIDTH, FIT_PAGE };
static double cx, cy, cw, ch;       /* the canvas in the window           */
static double sx, sy, tw, th;       /* scrolled to; what there is of it   */
static double k = 1;                /* pixels in a point, when not fitted */
static int fit = FIT_WIDTH, dual, curp;
static struct { double x, y, k; int w, h; } *pg;
static double zoomed;               /* when, to wait before all is painted */
static double keep_x, keep_y;

static struct { int page; float y; } *hist;
static int nhist, hist_at;

/* what is going on */
enum { IDLE, INK, RUB, SHAPE, LASSOING, MOVE, PAN, SWIPE, PINCH, WORDS, PRESS, SIDE, BAR, FLING };
static int doing, do_id;
static Pt *pts;
static int npts, ptcap;
static Pt at0, last;                /* points of the page `inkp` */
static int inkp, rubbed;
static double px0, py0, pxn, pyn, pen_t = -10, hover[3];
static double vx, vy, fling_t;
static struct { int id; double x, y, t; } fing[2];
static int nfing;
static double pinch_d, pinch_k;

static char *sel;                   /* one flag for every mark of page selp */
static int nsel, sel_n, selp;
static double sbox[4], mvx, mvy;
static Ink clip;

static struct { int on, p0, i0, p1, i1; } ts;     /* selected letters, from where to where it was dragged */
static int clicks;
static double click_t;

/* what is typed in place */
enum { E_NONE, E_FIELD, E_TEXT, E_NOTE, E_FOREIGN };
static struct { int what, page, index; Pt at; double box[4]; } ed;   /* index: the field or mark, -1 a new one */
static Edit edit;

/* the pane at the side */
enum { S_NONE, S_TOC, S_PAGES, S_MARKS, S_FOUND };
static int side;
static double side_y[5], side_max, side_x, side_w;
static char *folded;                /* one flag for each line of the contents */

static struct stat file_st;
static double looked, warned;
static struct { int page, a, b; } show_letter = { -1, 0, 0 };
static pid_t printing;

static char *recent[40];
static struct { int page, fit; double k, y; } recent_at[40];
static int nrecent;

static void editor_end(int keep);
static void view_moved(void);

static int dirty(void) { return doc.path && (ink_changed || doc.changed); }
static int tool_of(int t) { return t == T_PEN ? ptool : t == T_ERASER ? RUBBER : mtool; }
static int tool_now(void) { return pen_last ? ptool : mtool; }
static const char *base(const char *p) { const char *s = strrchr(p, '/'); return s && s[1] ? s + 1 : p; }
static Color rgb_color(unsigned c) { return (Color){ (c >> 16 & 255) / 255.0, (c >> 8 & 255) / 255.0, (c & 255) / 255.0, 1 }; }

/* ------------------------------------------------------------------- view */

static double gap(void) { return round(2 * mm); }

static void
layout(void)
{
	double g = gap(), y = g;
	if(!doc.n) return;
	tw = 0;
	for(int i = 0; i < doc.n;) {
		int n = dual && !(dual == 2 && !i) ? 2 : 1;
		double w = 0, h = 0, r, x;
		if(i + n > doc.n) n = doc.n - i;
		for(int j = i; j < i + n; j++) {
			w += rot & 1 ? doc.size[j].h : doc.size[j].w;
			h = fmax(h, rot & 1 ? doc.size[j].w : doc.size[j].h);
		}
		/* a lone page in a view of pairs is as large as the others */
		r = (cw - 2 * g - (dual ? g : 0)) / (dual && n == 1 ? 2 * w : w);
		if(fit == FIT_PAGE) r = fmin(r, (ch - 2 * g) / h);
		if(fit == FIT_NONE) r = k;
		r = fmax(r, 0.02);
		w = (n - 1) * g, h = 0;
		for(int j = i; j < i + n; j++) {
			pg[j].k = r;
			page_px(j, r, rot, &pg[j].w, &pg[j].h);
			w += pg[j].w, h = fmax(h, pg[j].h);
		}
		x = -w / 2;
		for(int j = i; j < i + n; j++) {
			pg[j].x = x, pg[j].y = y + floor((h - pg[j].h) / 2);
			x += pg[j].w + g;
		}
		tw = fmax(tw, w);
		y += h + g;
		i += n;
	}
	th = y;
}

static void
clamp(void)
{
	double mx = fmax(0, tw / 2 + gap() - cw / 2);
	sx = fmax(-mx, fmin(sx, mx));
	sy = th <= ch ? -(ch - th) / 2 : fmax(0, fmin(sy, th - ch));
}

/* the bars at the right of the pages and of the pane: `all` pixels seen
 * through `h` of them, `at` scrolled. Drawn thin, but wide to the hand */
typedef struct { double x, y, h, all, at, t, top; } Bar;
static double bar_grab;
static int bar_hot;                 /* BAR or SIDE under the pointer */

static double bar_zone(void) { return round(3 * mm); }

static Bar
bar_of(int which)
{
	Bar b = { cx + cw, cy, ch, th, sy, 0, 0 };
	if(which == SIDE) b = (Bar){ side_x + side_w - lw, cy + touch, ch - touch, ch - touch + side_max, side_y[side], 0, 0 };
	b.t = b.all > b.h ? fmax(touch / 2, b.h * b.h / b.all) : 0;
	b.top = b.t > 0 ? b.y + (b.h - b.t) * fmax(0, b.at) / (b.all - b.h) : 0;
	return b;
}

static int                          /* BAR, SIDE or 0 */
bar_at(double x, double y)
{
	Bar b = bar_of(BAR);
	if(!doc.n) return 0;
	if(b.t > 0 && x >= b.x - bar_zone() && x <= b.x && y >= b.y && y < b.y + b.h) return BAR;
	if(!side) return 0;
	b = bar_of(SIDE);
	return b.t > 0 && x >= b.x - bar_zone() && x <= b.x + lw && y >= b.y && y < b.y + b.h ? SIDE : 0;
}

static void
bar_draw(cairo_t *cr, int which)
{
	Bar b = bar_of(which);
	int on = doing == which || bar_hot == which;
	double w = on ? bar_zone() * 0.6 : 2 * lw;
	if(b.t > 0) fill_rect(cr, b.x - w - lw, b.top, w, b.t, on ? &c_accent : &c_region);
}

/* a page in the window */
static double page_x(int p) { return cx + floor(cw / 2 + pg[p].x - sx); }
static double page_y(int p) { return cy + floor(pg[p].y - sy); }

static int
map_page(int p, cairo_matrix_t *m)
{
	cairo_matrix_t t;
	if(showing) return show_map(p, m);
	if(p < 0 || p >= doc.n) return 0;
	page_matrix(m, p, pg[p].k, rot);
	cairo_matrix_init_translate(&t, page_x(p), page_y(p));
	cairo_matrix_multiply(m, m, &t);
	return 1;
}

static Pt
to_page(int p, double x, double y, double pressure)
{
	cairo_matrix_t m;
	if(map_page(p, &m) && !cairo_matrix_invert(&m)) cairo_matrix_transform_point(&m, &x, &y);
	return (Pt){ (float)x, (float)y, (float)pressure };
}

/* a box of the page in the window */
static void
to_win(int p, double x0, double y0, double x1, double y1, double out[4])
{
	cairo_matrix_t m;
	out[0] = out[1] = out[2] = out[3] = 0;
	if(!map_page(p, &m)) return;
	cairo_matrix_transform_point(&m, &x0, &y0), cairo_matrix_transform_point(&m, &x1, &y1);
	out[0] = fmin(x0, x1), out[1] = fmin(y0, y1), out[2] = fabs(x1 - x0), out[3] = fabs(y1 - y0);
}

static int
page_at(double x, double y)
{
	int best = 0;
	double d = 1e18;
	for(int i = 0; i < doc.n; i++) {
		double ax = page_x(i), ay = page_y(i);
		double dx = fmax(0, fmax(ax - x, x - ax - pg[i].w)), dy = fmax(0, fmax(ay - y, y - ay - pg[i].h));
		if(dx * dx + dy * dy < d) d = dx * dx + dy * dy, best = i;
		if(d == 0) break;
	}
	return best;
}
static int on_page(int p, double x, double y) { return x >= page_x(p) && y >= page_y(p) && x < page_x(p) + pg[p].w && y < page_y(p) + pg[p].h; }

int page_now(void) { return curp; }

static void
view_moved(void)
{
	clamp();
	ui_redraw();
}

static void
find_page_now(void)
{
	if(doc.n) curp = page_at(cx + cw * (dual ? 0.25 : 0.5), cy + ch * 0.4);
}

static void
scroll_by(double dx, double dy)
{
	sx += dx, sy += dy;
	view_moved();
	find_page_now();
}

/* keep the point of the page that is at x y where it is while all changes */
static void
rescale(double x, double y, void (*change)(double), double arg)
{
	int p;
	Pt q;
	cairo_matrix_t m;
	double ax, ay;
	if(!doc.n) { change(arg); return; }
	p = page_at(x, y);
	q = to_page(p, x, y, 0);
	change(arg);
	layout();
	map_page(p, &m);
	ax = q.x, ay = q.y;
	cairo_matrix_transform_point(&m, &ax, &ay);
	sx += ax - x, sy += ay - y;
	view_moved();
	find_page_now();
}

static void
do_zoom(double n)
{
	k = fmax(0.05 * mm / PT, fmin(n, 40 * mm / PT));
	fit = FIT_NONE, zoomed = now_s();
}
static void zoom_at(double x, double y, double f) { if(doc.n) rescale(x, y, do_zoom, pg[page_at(x, y)].k * f); }

static void
hist_keep(void)                     /* M-, comes back to here */
{
	hist = g_realloc(hist, (hist_at + 2) * sizeof *hist);
	hist[hist_at].page = curp, hist[hist_at++].y = to_page(curp, cx + cw / 2, cy, 0).y;
	nhist = hist_at;
}

/* the bar goes to where the pointer has it */
static void
bar_pull(int which, double y)
{
	Bar b = bar_of(which);
	double to;
	if(b.t <= 0 || b.h <= b.t) return;
	to = (y - bar_grab - b.y) / (b.h - b.t) * (b.all - b.h);
	if(which == BAR) scroll_by(0, to - sy);
	else side_y[side] = fmax(0, fmin(to, side_max)), ui_redraw();
}

void
go_page(int p, float y, int remember)
{
	if(!doc.n) return;
	if(y == -2) { sx = keep_x, sy = keep_y; view_moved(); find_page_now(); return; }
	p = p < 0 ? 0 : p >= doc.n ? doc.n - 1 : p;
	if(remember) hist_keep();
	sy = pg[p].y - gap();
	if(y >= 0 && !(rot & 3)) sy = pg[p].y + y * pg[p].k - (y > 0 ? 6 * mm : gap());
	if(fit == FIT_PAGE && y < 0) sy = pg[p].y - floor((ch - pg[p].h) / 2);
	view_moved();
	curp = p;
}

static void
cmd_history(int by)
{
	int p;
	float y;
	if(by < 0 ? !hist_at : hist_at + 1 > nhist - 1) { ui_msg(&c_dim, by < 0 ? "nowhere to go back to" : "nowhere to go on to"); return; }
	if(by < 0 && hist_at == nhist) {        /* so that one can come back here */
		hist = g_realloc(hist, (nhist + 2) * sizeof *hist);
		hist[nhist].page = curp, hist[nhist++].y = to_page(curp, cx + cw / 2, cy, 0).y;
	}
	hist_at += by;
	p = hist[hist_at].page, y = hist[hist_at].y;
	go_page(p, -1, 0);
	if(!(rot & 3)) sy = pg[p].y + y * pg[p].k, view_moved(), curp = p;
}

/* letters of a page into sight; when their places are not known yet it is
 * done when they are */
void
go_letter(int p, int a, int b)
{
	Info *f = doc.info[p];
	double w[4];
	show_letter.page = -1;
	if(!f) {
		show_letter.page = p, show_letter.a = a, show_letter.b = b;
		if(p != curp) go_page(p, -1, 0);
		return;
	}
	if(a >= f->nbox) { go_page(p, -1, 0); return; }
	to_win(p, f->box[a].x0, f->box[a].y0, f->box[a].x1, f->box[a].y1, w);
	if(w[1] < cy + bar_h || w[1] + w[3] > cy + ch - 2 * bar_h) sy += w[1] - cy - ch / 3;
	if(w[0] < cx || w[0] + w[2] > cx + cw) sx += w[0] - cx - cw / 3;
	view_moved();
	curp = p;
}

int
letter_now(void)
{
	Info *f = doc.n ? doc.info[curp] : NULL;
	Pt q = f ? to_page(curp, cx + cw / 2, cy, 0) : (Pt){ 0 };
	for(int i = 0; f && !(rot & 3) && i < f->nbox; i++) if(f->box[i].y0 >= q.y) return i;
	return 0;
}

/* ------------------------------------------------------ letters and words */

/* Hebrew, Arabic and their neighbours, and the forms a font has for them */
static int is_rtl(gunichar c) { return (c >= 0x590 && c < 0x900) || (c >= 0xfb1d && c < 0xfe00) || (c >= 0xfe70 && c < 0xff00); }

static int
nearest(int p, Pt q, int caret)
{
	Info *f = doc.info[p];
	Text *t = doc.text[p];
	int best = -1;
	double d = 1e18;
	if(!f || !t) return -1;
	for(int i = 0; i < f->nbox && i < t->n; i++) {
		Box b = f->box[i];
		double dx = fmax(0, fmax(b.x0 - q.x, q.x - b.x1)), dy = fmax(0, fmax(b.y0 - q.y, q.y - b.y1)), e = dx + 6 * dy;
		if(b.x1 - b.x0 <= 0 || *t->at[i] == '\n') continue;
		if(e < d) d = e, best = i;
	}
	if(best >= 0 && caret) {
		Box b = f->box[best];
		int right = q.x > (b.x0 + b.x1) / 2;
		if(is_rtl(g_utf8_get_char(t->at[best]))) right = !right;
		best += right;
	}
	return best;
}

/* letters a to b as one box for every line */
static int
lines_of(int p, int a, int b, Pt **out)
{
	Info *f = doc.info[p];
	Text *t = doc.text[p];
	Pt *v = NULL;
	int n = 0;
	*out = NULL;
	if(!f || !t) return 0;
	for(int i = a; i < b && i < f->nbox && i < t->n; i++) {
		Box q = f->box[i];
		if(q.x1 - q.x0 <= 0 || *t->at[i] == '\n') continue;
		if(n) {
			Pt *u = &v[n-2];
			float h = fmaxf(u[1].y - u[0].y, q.y1 - q.y0), over = fminf(u[1].y, q.y1) - fmaxf(u[0].y, q.y0);
			if(over > 0.4f * fminf(u[1].y - u[0].y, q.y1 - q.y0) && q.x0 < u[1].x + 2 * h && q.x1 > u[0].x - 2 * h) {
				u[0].x = fminf(u[0].x, q.x0), u[0].y = fminf(u[0].y, q.y0), u[1].x = fmaxf(u[1].x, q.x1), u[1].y = fmaxf(u[1].y, q.y1);
				continue;
			}
		}
		v = g_realloc(v, (n + 2) * sizeof *v);
		v[n++] = (Pt){ q.x0, q.y0, 0 }, v[n++] = (Pt){ q.x1, q.y1, 0 };
	}
	*out = v;
	return n;
}

/* the selected letters of a page */
static int
picked(int p, int *a, int *b)
{
	int p0 = ts.p0, p1 = ts.p1, i0 = ts.i0, i1 = ts.i1;
	if(!ts.on || !doc.text[p]) return 0;
	if(p0 > p1 || (p0 == p1 && i0 > i1)) p0 = ts.p1, p1 = ts.p0, i0 = ts.i1, i1 = ts.i0;
	if(p < p0 || p > p1) return 0;
	*a = p == p0 ? i0 : 0, *b = p == p1 ? i1 : doc.text[p]->n;
	return *b > *a;
}

static char *
picked_text(void)
{
	GString *s = g_string_new("");
	int a, b;
	for(int p = MIN(ts.p0, ts.p1); ts.on && p <= MAX(ts.p0, ts.p1); p++)
		if(picked(p, &a, &b)) {
			if(s->len) g_string_append_c(s, '\n');
			g_string_append_len(s, doc.text[p]->at[a], doc.text[p]->at[b] - doc.text[p]->at[a]);
		}
	return g_string_free(s, FALSE);
}

static void
widen(int lines)                 /* to the word, or the line */
{
	Text *t = doc.text[ts.p0];
	int a = ts.i0, b;
	if(!t || a < 0 || a >= t->n) return;
#define IN(i) (lines ? *t->at[i] != '\n' : g_unichar_isalnum(g_utf8_get_char(t->at[i])) || g_unichar_ismark(g_utf8_get_char(t->at[i])))
	for(b = a; b < t->n && IN(b); b++) {}
	while(a > 0 && IN(a - 1)) a--;
#undef IN
	ts.p1 = ts.p0, ts.i0 = a, ts.i1 = MAX(b, a + 1), ts.on = 1;
}

static void
words_done(void)
{
	char *s = picked_text();
	if(*s) ui_copy(1, s);
	else ts.on = 0;
	g_free(s);
	ui_redraw();
}

/* ------------------------------------------------------------------ marks */

static void
unselect(void)
{
	if(nsel) ui_redraw();
	g_free(sel);
	sel = NULL, nsel = sel_n = 0, mvx = mvy = 0;
}

static void
sel_bounds(void)
{
	sbox[0] = sbox[1] = 1e9, sbox[2] = sbox[3] = -1e9;
	for(int i = 0; i < sel_n; i++) if(sel[i]) {
		const Mark *m = ink[selp].v[i];
		sbox[0] = fmin(sbox[0], m->x0), sbox[1] = fmin(sbox[1], m->y0), sbox[2] = fmax(sbox[2], m->x1), sbox[3] = fmax(sbox[3], m->y1);
	}
}

static void
select_mark(int p, int i)
{
	unselect();
	ts.on = 0;
	selp = p, sel_n = ink[p].n, sel = g_malloc0(sel_n + 1), sel[i] = 1, nsel = 1;
	sel_bounds();
	ui_redraw();
}

static int sel_one(void) { for(int i = 0; nsel == 1 && i < sel_n; i++) if(sel[i]) return i; return -1; }

static void
marked(void)                     /* something on a page is other than before */
{
	ui_redraw();
	if(showing) ui_screen_redraw();
}

static void
add_mark(int p, Mark *m)
{
	double b[4] = { m->x0, m->y0, m->x1, m->y1 };
	marks_keep(p);
	ink_add(&ink[p], m);
	tiles_marked(p, b);
	marked();
}

static int
inside(const Pt *poly, int n, Pt q)
{
	int in = 0;
	for(int i = 0, j = n - 1; i < n; j = i++)
		if((poly[i].y > q.y) != (poly[j].y > q.y) &&
		   q.x < (poly[j].x - poly[i].x) * (q.y - poly[i].y) / (poly[j].y - poly[i].y) + poly[i].x) in = !in;
	return in;
}

static void
lasso_done(void)
{
	Ink *q = &ink[inkp];
	unselect();
	selp = inkp, sel_n = q->n, sel = g_malloc0(q->n + 1);
	for(int i = 0; i < q->n; i++) {
		const Mark *m = q->v[i];
		int in = 0, n = m->n;
		if(m->kind == K_DROP) continue;
		if(m->kind == K_TEXT || m->kind == K_NOTE) n = 1, in = inside(pts, npts, (Pt){ (m->x0 + m->x1) / 2, (m->y0 + m->y1) / 2, 0 });
		else for(int j = 0; j < n; j++) in += inside(pts, npts, m->p[j]);
		if(in * 2 > n) sel[i] = 1, nsel++;
	}
	if(nsel) sel_bounds();
	else unselect();
}

/* every selected mark for another one; fn gives NULL to take it away */
static void
sel_change(Mark *(*fn)(const Mark *))
{
	Ink *q = &ink[selp];
	marks_keep(selp);
	for(int i = q->n - 1; i >= 0; i--) if(i < sel_n && sel[i]) {
		Mark *m = fn(q->v[i]);
		if(m) ink_set(q, i, m);
		else ink_remove(q, i);
	}
	marked();
}
static Mark *moved_one(const Mark *m) { return IS_WORDS(m) ? mark_like(m, m->rgb, m->width, m->text) : mark_moved(m, (float)mvx, (float)mvy); }
static Mark *gone_one(const Mark *m) { (void)m; return NULL; }
static Mark *tinted_one(const Mark *m) { return mark_like(m, colours[m->kind == K_MARKER || m->kind == K_HIGHLIGHT || m->kind == K_NOTE ? marker_colour : colour].rgb, m->width, m->text); }
static Mark *
sized_one(const Mark *m)
{
	Mark *t;
	Pt p[2];
	double w, h;
	if(IS_INK(m)) return mark_like(m, m->rgb, widths[wid] * (m->kind == K_MARKER ? 5 : 1), m->text);
	if(m->kind != K_TEXT) return mark_like(m, m->rgb, m->width, m->text);
	text_size(m->text, sizes[wid], fmax(20, doc.size[selp].w - m->p[0].x), &w, &h);
	p[0] = m->p[0], p[1] = (Pt){ (float)w, (float)h, 0 };
	t = mark_new(K_TEXT, m->rgb, sizes[wid], p, 2, m->text);
	return t;
}

/* annotations that are not ours are taken away by a mark that says so */
static void
sync_dropped(int p)
{
	Info *f = doc.info[p];
	for(int i = 0; f && i < f->nnote; i++) {
		int gone = 0;
		for(int j = 0; j < ink[p].n; j++) gone |= ink[p].v[j]->kind == K_DROP && (int)ink[p].v[j]->width == f->note[i].index;
		if(gone != (f->note[i].kind == NULL)) {
			static const char other[] = "annotation";
			doc_foreign_hide(p, f->note[i].index, gone);
			f->note[i].kind = gone ? NULL : other;
		}
	}
}

static void
cmd_copy(int cut)
{
	if(ts.on) {
		char *s = picked_text();
		ui_copy(0, s);
		ui_msg(&c_ok, "%ld letters copied", g_utf8_strlen(s, -1));
		g_free(s);
		return;
	}
	if(!nsel) { ui_msg(&c_dim, "nothing is selected"); return; }
	ink_clear(&clip);
	for(int i = 0; i < sel_n; i++) if(sel[i]) ink[selp].v[i]->ref++, ink_add(&clip, ink[selp].v[i]);
	if(!cut) { ui_msg(&c_ok, "%d marks copied", nsel); return; }
	sel_change(gone_one);
	unselect();
}

static void
cmd_delete(int arg)
{
	(void)arg;
	if(!nsel) { ui_msg(&c_dim, "no mark is selected"); return; }
	sel_change(gone_one);
	unselect();
}

static void
cmd_yank(int arg)
{
	int p = curp, n;
	double dx = 0;
	(void)arg;
	if(!clip.n) { ui_msg(&c_dim, "no mark was copied"); return; }
	unselect();
	for(int i = 0; i < ink[p].n; i++) if(ink[p].v[i] == clip.v[0]) dx = 12;
	marks_keep(p);
	n = ink[p].n;
	for(int i = 0; i < clip.n; i++) ink_add(&ink[p], mark_moved(clip.v[i], (float)dx, (float)dx));
	selp = p, sel_n = ink[p].n, sel = g_malloc0(sel_n + 1), nsel = clip.n;
	memset(sel + n, 1, clip.n);
	sel_bounds();
	marked();
}

static void
cmd_undo(int redo)
{
	int p;
	if(!doc.n) return;
	if(ed.what) editor_end(0);
	unselect();
	if((p = marks_undo(redo)) < 0) { ui_msg(&c_dim, redo ? "nothing to redo" : "nothing to undo"); return; }
	sync_dropped(p);
	if(!showing) {
		double y = page_y(p);
		if(y > cy + ch || y + pg[p].h < cy) go_page(p, -1, 0);
	}
	marked();
}

/* the selected words become a mark on each page */
static void
cmd_words(int kind)
{
	int n = 0;
	if(!ts.on) { ui_msg(&c_dim, "select some words first"); return; }
	for(int p = MIN(ts.p0, ts.p1); p <= MAX(ts.p0, ts.p1); p++) {
		int a, b, m;
		Pt *v;
		if(!picked(p, &a, &b) || !(m = lines_of(p, a, b, &v))) continue;
		add_mark(p, mark_new(kind, colours[kind == K_HIGHLIGHT ? marker_colour : colour].rgb, 1, v, m, NULL));
		g_free(v), n++;
	}
	ts.on = 0;
	if(!n) ui_msg(&c_dim, "there are no letters in it");
}

/* ------------------------------------------------------- typing on a page */

static void
editor_start(int what, int page, int index, Pt at, const char *text, int lines)
{
	if(ed.what) editor_end(1);
	unselect(), ts.on = 0, style_open = 0;
	ed.what = what, ed.page = page, ed.index = index, ed.at = at;
	edit_start(&edit, text, lines);
	ui_redraw();
}

static void
edit_mark(int p, int i)
{
	const Mark *m = ink[p].v[i];
	if(m->kind == K_TEXT) editor_start(E_TEXT, p, i, m->p[0], m->text, 1);
	else if(!IS_INK(m)) editor_start(E_NOTE, p, i, IS_WORDS(m) ? m->p[1] : m->p[0], m->text, 1);
}

static void
editor_end(int keep)
{
	int what = ed.what, p = ed.page, i = ed.index;
	char *s;
	if(!what) return;
	s = g_strdup(edit.s->str);
	ed.what = E_NONE;
	edit_stop(&edit);
	ui_redraw();
	if(!keep || what == E_FOREIGN) { g_free(s); return; }
	if(what == E_FIELD) {
		Info *f = doc.info[p];
		if(f && i < f->nfield && g_strcmp0(s, f->field[i].text ? f->field[i].text : "")) {
			g_free(f->field[i].text), f->field[i].text = g_strdup(s);
			doc_field_text(p, i, s);
		}
	} else {
		const Mark *old = i >= 0 && i < ink[p].n ? ink[p].v[i] : NULL;
		char *t = g_strchomp(s);
		if(old && !g_strcmp0(t, old->text ? old->text : "")) { g_free(s); return; }
		if(!old && !*t) { g_free(s); return; }
		if(what == E_TEXT) {
			float size = old ? old->width : sizes[wid];
			unsigned c = old ? old->rgb : colours[colour].rgb;
			if(*t) {
				Pt q[2] = { ed.at };
				double w, h;
				Mark *m;
				text_size(t, size, fmax(20, doc.size[p].w - ed.at.x), &w, &h);
				q[1] = (Pt){ (float)w, (float)h, 0 };
				m = mark_new(K_TEXT, c, size, q, 2, t);
				if(old) marks_keep(p), ink_set(&ink[p], i, m), marked();
				else add_mark(p, m);
			} else marks_keep(p), ink_remove(&ink[p], i), marked();
		} else if(old) marks_keep(p), ink_set(&ink[p], i, mark_like(old, old->rgb, old->width, t)), marked();
		else add_mark(p, mark_new(K_NOTE, colours[marker_colour].rgb, 1, &ed.at, 1, t));
	}
	g_free(s);
}

static void
cmd_remark(int arg)
{
	int i = sel_one();
	(void)arg;
	if(ts.on) {
		int p = MAX(ts.p0, ts.p1);
		cmd_words(K_HIGHLIGHT);
		if(ink[p].n) edit_mark(p, ink[p].n - 1);
	} else if(i < 0 || IS_INK(ink[selp].v[i])) ui_msg(&c_dim, "select words, a highlight, a note or a text first");
	else edit_mark(selp, i);
}

/* ------------------------------------------------------------------ forms */

static int choice_page, choice_field;

static void
complete_choice(const char *t, void (*add)(const char *, const char *))
{
	Info *f = doc.n > choice_page ? doc.info[choice_page] : NULL;
	Field *q = f && choice_field < f->nfield ? &f->field[choice_field] : NULL;
	for(int i = 0; q && i < q->nitems; i++) if(strcasestr(q->items[i], t)) add(q->items[i], q->text && !strcmp(q->text, q->items[i]) ? "as it is" : "");
}

static void
accept_choice(const char *t)
{
	Info *f = doc.n > choice_page ? doc.info[choice_page] : NULL;
	Field *q = f && choice_field < f->nfield ? &f->field[choice_field] : NULL;
	if(!q) return;
	for(int i = 0; i < q->nitems; i++) if(!strcmp(q->items[i], t)) { doc_field_choose(choice_page, choice_field, i); return; }
	if(q->typed) doc_field_text(choice_page, choice_field, t);
	else ui_msg(&c_err, "%s is not one of the choices", t);
}

static void follow(const Goal *g);

static void
use_field(int p, int i)
{
	Field *f = &doc.info[p]->field[i];
	if(f->locked) { ui_msg(&c_dim, "%s cannot be changed", f->name ? f->name : "this field"); return; }
	switch(f->type) {
	case F_TEXT:
		editor_start(E_FIELD, p, i, (Pt){ f->b.x0, f->b.y0, 0 }, f->text, f->lines);
		edit.secret = f->secret;
		if(f->name) ui_msg(&c_dim, "%s", f->name);
		break;
	case F_CHECK: case F_RADIO: doc_field_toggle(p, i); ui_redraw(); break;
	case F_CHOICE:
		choice_page = p, choice_field = i;
		ui_ask(f->name && *f->name ? f->name : "choose", "", complete_choice, accept_choice);
		break;
	case F_PUSH:
		if(f->g.page >= 0 || f->g.uri || f->g.file || f->g.name) follow(&f->g);
		else ui_msg(&c_dim, "this button runs a script, which qari does not");
		break;
	case F_SIGN: ui_msg(&c_dim, "qari does not sign"); break;
	}
}

/* from field to field, over the pages whose fields are known */
static void
cmd_field(int by)
{
	int p = curp, i = by > 0 ? -1 : 1 << 20;
	if(!doc.n) return;
	if(ed.what == E_FIELD) p = ed.page, i = ed.index;
	else if(ed.what) return;
	editor_end(1);
	for(int s = 0; s <= doc.n; s++) {
		Info *f = doc.info[p];
		if(f) for(i = by > 0 ? i + 1 : MIN(i, f->nfield) - 1; i >= 0 && i < f->nfield; i += by) {
			double w[4];
			if(f->field[i].type != F_TEXT || f->field[i].locked) continue;
			to_win(p, f->field[i].b.x0, f->field[i].b.y0, f->field[i].b.x1, f->field[i].b.y1, w);
			if(w[1] < cy + bar_h || w[1] + w[3] > cy + ch - bar_h) scroll_by(0, w[1] - cy - ch / 3);
			use_field(p, i);
			return;
		}
		p = (p + by + doc.n) % doc.n, i = by > 0 ? -1 : 1 << 20;
	}
	ui_msg(&c_dim, "no field to type into");
}

/* ------------------------------------------------------------------ links */

static void
run(char *const argv[])
{
	pid_t p = fork();
	if(p < 0) { ui_msg(&c_err, "%s: %s", argv[0], strerror(errno)); return; }
	if(!p) {
		int n = open("/dev/null", O_RDWR);
		setsid();
		if(fork()) _exit(0);
		if(n >= 0) dup2(n, 0), dup2(n, 1);
		execvp(argv[0], argv);
		fprintf(stderr, "qari: %s: %s\n", argv[0], strerror(errno));
		_exit(127);
	}
	waitpid(p, NULL, 0);
}

static int open_file(const char *path, const char *password);

static void cmd_turn(int by);

static void
follow(const Goal *g)
{
	if(g->page >= 0) { go_page(g->page, g->y, 1); return; }
	if(g->uri) {
		static const char *const ok[] = { "http://", "https://", "mailto:", "ftp://", "doi:" };
		const char *b = ui_resource("browser");
		for(size_t i = 0; i < G_N_ELEMENTS(ok); i++) if(!g_ascii_strncasecmp(g->uri, ok[i], strlen(ok[i]))) {
			char *argv[] = { (char *)(b ? b : "xdg-open"), g->uri, NULL };
			run(argv);
			ui_msg(&c_ok, "opening %s", g->uri);
			return;
		}
		ui_msg(&c_warn, "not opened: %s", g->uri);
		return;
	}
	if(g->file) {               /* another document, but never a program */
		char *d, *p;
		if(!g_str_has_suffix(g->file, ".pdf") && !g_str_has_suffix(g->file, ".PDF")) { ui_msg(&c_warn, "not opened: %s", g->file); return; }
		if(dirty()) { ui_msg(&c_warn, "save first; the link goes to %s", g->file); return; }
		d = g_path_get_dirname(doc.path);
		p = *g->file == '/' ? g_strdup(g->file) : g_build_filename(d, g->file, NULL);
		open_file(p, NULL);
		g_free(d), g_free(p);
		return;
	}
	if(!g->name) return;
	if(!strcmp(g->name, "NextPage")) cmd_turn(1);
	else if(!strcmp(g->name, "PrevPage")) cmd_turn(-1);
	else if(!strcmp(g->name, "FirstPage")) go_page(0, -1, 1);
	else if(!strcmp(g->name, "LastPage")) go_page(doc.n - 1, -1, 1);
	else if(!strcmp(g->name, "GoBack")) cmd_history(-1);
	else ui_msg(&c_dim, "%s is not known here", g->name);
}

/* ------------------------------------------------------------------ files */

static char *
state_path(void)
{
	const char *r = ui_resource("recent");
	return r ? ui_path(r) : g_build_filename(g_get_user_config_dir(), "qari", "recent", NULL);
}

static void
recent_read(void)
{
	char *p = state_path(), l[PATH_MAX + 100];
	FILE *f = fopen(p, "r");
	g_free(p);
	while(nrecent) g_free(recent[--nrecent]);
	while(f && nrecent < (int)G_N_ELEMENTS(recent) && fgets(l, sizeof l, f)) {
		int at = 0, i = nrecent;
		l[strcspn(l, "\n")] = 0;
		if(sscanf(l, "%d %d %lf %lf %n", &recent_at[i].page, &recent_at[i].fit, &recent_at[i].k, &recent_at[i].y, &at) == 4 && l[at] == '/') recent[nrecent++] = g_strdup(l + at);
	}
	if(f) fclose(f);
}

/* where the reading stopped, the last document first */
static void
recent_keep(void)
{
	char *p, *d, *t;
	FILE *f;
	int n = 1;
	if(!doc.path) return;
	recent_read();
	p = state_path(), d = g_path_get_dirname(p), t = g_strconcat(p, ".new", NULL);
	if(ui_mkdirs(d) && (f = fopen(t, "w"))) {
		fprintf(f, "%d %d %.4f %.1f %s\n", curp, fit, k / mm * PT, to_page(curp, cx + cw / 2, cy, 0).y, doc.path);
		for(int i = 0; i < nrecent && n < (int)G_N_ELEMENTS(recent); i++)
			if(strcmp(recent[i], doc.path)) fprintf(f, "%d %d %.4f %.1f %s\n", recent_at[i].page, recent_at[i].fit, recent_at[i].k, recent_at[i].y, recent[i]), n++;
		if(!fclose(f)) rename(t, p);
	}
	g_free(p), g_free(d), g_free(t);
}

static void
opened(void)
{
	char *t;
	unselect();
	ts.on = 0, live = NULL, doing = IDLE, nfing = 0, nhist = hist_at = 0, show_letter.page = -1;
	find_open();
	g_free(pg), pg = g_malloc0(doc.n * sizeof *pg);
	g_free(folded), folded = g_malloc0(doc.ntoc + 1);
	if(doc.ntoc > 60) for(int i = 0; i + 1 < doc.ntoc; i++) folded[i] = doc.toc[i+1].depth > doc.toc[i].depth;
	stat(doc.path, &file_st);
	t = g_strdup_printf("%s - qari", base(doc.path));
	ui_title(t);
	g_free(t);
}

static char *asked;                 /* the file whose password is asked for */

static void accept_password(const char *t) { char *p = asked; asked = NULL; if(p) open_file(p, t), g_free(p); }

static int
open_file(const char *path, const char *password)
{
	char *p = realpath(path, NULL), *err = NULL;
	int r, again = p && doc.path && !strcmp(p, doc.path);
	if(!p) { ui_msg(&c_err, "%s: %s", path, strerror(errno)); return 0; }
	if(ed.what) editor_end(0);
	if(!again) recent_keep();
	r = doc_open(p, password, &err);
	if(r == 1) {
		if(password) ui_msg(&c_err, "that is not the password");
		g_free(asked), asked = g_strdup(p);
		ui_ask("password", "", NULL, accept_password), ui_secret();
	} else if(r) ui_msg(&c_err, "%s: %s", base(p), err);
	g_free(err);
	if(r) { free(p); return 0; }
	opened();
	if(!again) {
		curp = 0, sx = sy = 0, side_y[S_TOC] = side_y[S_PAGES] = side_y[S_MARKS] = side_y[S_FOUND] = 0;
		recent_read();
		layout(), clamp();
		for(int i = 0; i < nrecent; i++) if(!strcmp(recent[i], p) && recent_at[i].page < doc.n) {
			fit = CLAMP(recent_at[i].fit, 0, 2), k = fmax(0.05, recent_at[i].k) * mm / PT;
			layout();
			sy = pg[recent_at[i].page].y + recent_at[i].y * pg[recent_at[i].page].k;
			clamp();
			curp = recent_at[i].page;
		}
		if(doc.n == 1) ui_msg(&c_dim, "one page");
		else ui_msg(&c_dim, "%d pages%s", doc.n, doc.ntoc ? ", with contents: TAB" : "");
	} else {
		curp = MIN(curp, doc.n - 1);
		layout(), clamp();
		if(showing) show_reset(doc.n);
	}
	free(p);
	ui_redraw();
	return 1;
}

/* twice within some seconds is meant */
static int
sure(const char *what)
{
	if(!dirty()) return 1;
	if(now_s() - warned < 8) { warned = 0; return 1; }
	warned = now_s();
	ui_msg(&c_warn, "%s has changes that are not saved: C-x C-s saves, once more %s", base(doc.path), what);
	return 0;
}

static void (*add_all)(const char *, const char *);
static void
add_pdf(const char *name, const char *note)
{
	size_t n = strlen(name);
	if(!strcmp(note, "directory") || (n > 4 && !strcasecmp(name + n - 4, ".pdf"))) add_all(name, note);
}
static void
complete_pdf(const char *t, void (*add)(const char *, const char *))
{
	char *p = *t == '~' ? ui_path(t) : NULL, *q = p && t[strlen(t)-1] == '/' ? g_strconcat(p, "/", NULL) : NULL;
	add_all = add;
	ui_files(q ? q : p ? p : t, add_pdf);
	free(p), g_free(q);
}

static void ask_file(const char *dir);

static void
accept_file(const char *t)
{
	char *p;
	struct stat st;
	if(!*t) return;
	p = ui_path(t);
	if(!stat(p, &st) && S_ISDIR(st.st_mode)) ask_file(p);
	else if(sure("opens the other all the same")) open_file(p, NULL);
	free(p);
}

static void
ask_file(const char *dir)
{
	char *d = dir ? g_strdup(dir) : doc.path ? g_path_get_dirname(doc.path) : g_get_current_dir();
	char *p = g_strconcat(d, strcmp(d, "/") ? "/" : "", NULL);
	ui_ask("open", p, complete_pdf, accept_file);
	g_free(d), g_free(p);
}
static void cmd_open(int arg) { (void)arg; ask_file(NULL); }

static void
complete_recent(const char *t, void (*add)(const char *, const char *))
{
	char n[32];
	for(int i = 0; i < nrecent; i++) if(strcasestr(recent[i], t)) snprintf(n, sizeof n, "page %d", recent_at[i].page + 1), add(recent[i], n);
}
static void cmd_recent(int arg) { (void)arg; recent_read(); ui_ask("recent", "", complete_recent, accept_file); }

static void
accept_other(const char *t)
{
	char *p = ui_path(t), *argv[] = { "/proc/self/exe", p, NULL };
	if(*t) run(argv);
	free(p);
}
static void
cmd_other(int arg)
{
	char *d = doc.path ? g_path_get_dirname(doc.path) : g_get_current_dir(), *p = g_strconcat(d, "/", NULL);
	(void)arg;
	ui_ask("open in a new window", p, complete_pdf, accept_other);
	g_free(d), g_free(p);
}

/* from xfiles: the first is read here, the others in windows of their own */
static void
on_drop(const char *path, int nth)
{
	if(nth) accept_other(path);
	else if(sure("and the file dropped again opens it")) open_file(path, NULL);
}

static void
cmd_folder(int arg)
{
	const char *f = ui_resource("files");
	char *d = doc.path ? g_path_get_dirname(doc.path) : g_get_current_dir(), *argv[] = { (char *)(f ? f : "xfiles"), d, NULL };
	(void)arg;
	run(argv);
	g_free(d);
}

static int
save_to(const char *path)
{
	char *err = NULL, *p;
	if(ed.what) editor_end(1);
	if(!doc.path) { ui_msg(&c_dim, "nothing is open"); return 0; }
	if(!doc_save(path, ui_resource("author"), &err)) {
		ui_msg(&c_err, "%s is not written: %s", base(path), err ? err : "?");
		g_free(err);
		return 0;
	}
	ink_changed = doc.changed = 0;
	p = realpath(path, NULL);
	if(p) g_free(doc.path), doc.path = g_strdup(p), free(p);
	stat(doc.path, &file_st);
	ui_msg(&c_ok, "wrote %s", doc.path);
	return 1;
}

static void
cmd_save(int arg)
{
	(void)arg;
	if(ed.what) editor_end(1);
	if(!doc.path) { ui_msg(&c_dim, "nothing is open"); return; }
	if(!dirty()) { ui_msg(&c_dim, "there is nothing to save"); return; }
	{
		struct stat st;
		if(!stat(doc.path, &st) && (st.st_mtim.tv_sec != file_st.st_mtim.tv_sec || st.st_mtim.tv_nsec != file_st.st_mtim.tv_nsec || st.st_size != file_st.st_size) && now_s() - warned > 8) {
			warned = now_s();
			ui_msg(&c_warn, "%s was changed by another program: C-x C-s once more writes over it, C-x C-w writes a copy", base(doc.path));
			return;
		}
	}
	save_to(doc.path);
}

static char *write_name;
static void
accept_write(const char *t)
{
	char *p;
	if(!*t) return;
	p = ui_path(t);
	if(!access(p, F_OK) && strcmp(p, doc.path) && (!write_name || strcmp(write_name, p))) {
		g_free(write_name), write_name = g_strdup(p);
		ui_msg(&c_warn, "%s exists: C-x C-w and the same name once more writes over it", p);
	} else save_to(p), g_free(write_name), write_name = NULL;
	free(p);
}
static void cmd_write(int arg) { (void)arg; if(doc.path) ui_ask("write", doc.path, complete_pdf, accept_write); }

static void
cmd_revert(int arg)
{
	char *p;
	(void)arg;
	if(!doc.path || !sure("reads the file again")) return;
	p = g_strdup(doc.path);
	if(open_file(p, NULL)) ui_msg(&c_ok, "read again");
	g_free(p);
}

static void
accept_print(const char *t)
{
	char f[] = "/tmp/qari-print-XXXXXX", *err = NULL, *sh;
	int fd;
	if(!*t || !doc.path) return;
	if((fd = mkstemp(f)) < 0) { ui_msg(&c_err, "%s", strerror(errno)); return; }
	close(fd);
	if(!doc_save(f, NULL, &err)) { ui_msg(&c_err, "%s", err); g_free(err); unlink(f); return; }
	sh = g_strdup_printf("%s \"$0\"; r=$?; rm -f \"$0\"; exit $r", t);
	if(!(printing = fork())) {
		setsid();
		execl("/bin/sh", "sh", "-c", sh, f, (char *)NULL);
		_exit(127);
	}
	g_free(sh);
	ui_msg(&c_ok, "printing with %s", t);
}
static void
cmd_print(int arg)
{
	const char *c = ui_resource("print");
	(void)arg;
	if(doc.path) ui_ask("print with", c ? c : "lp", NULL, accept_print);
}

/* --------------------------------------------------------------- commands */

static void
cmd_tool(int t)
{
	if(ed.what) editor_end(1);
	style_open = 0;
	if(t != LASSO && t != SELECT) unselect();
	if(t != SELECT) ts.on = 0;
	if(t >= LINE && t <= ELLIPSE) shape_ = t;
	if(ui_by == T_PEN || ui_by == T_ERASER) ptool = t;
	else if(ui_by == T_MOUSE || ui_by == T_TOUCH) mtool = t, pen_last = 0;
	else mtool = t, ptool = t == SELECT ? PEN : t;
}
static void cmd_shape(int arg) { (void)arg; cmd_tool(shape_); }

static int
for_marker(void)
{
	int i = sel_one(), t = tool_now();
	if(i >= 0) { int q = ink[selp].v[i]->kind; return q == K_MARKER || q == K_HIGHLIGHT || q == K_NOTE; }
	return t == MARKER || t == NOTE || (t == SELECT && ts.on);
}
static void cmd_colour(int c) { if(for_marker()) marker_colour = c; else colour = c; if(nsel) sel_change(tinted_one); }
static void cmd_width(int w) { wid = w; if(nsel) sel_change(sized_one), sel_bounds(); }
static void
cmd_wider(int by)
{
	if(tool_now() == RUBBER) rub_r = fmax(1.5, fmin(rub_r * (by > 0 ? 1.4 : 1 / 1.4), 60)), ui_msg(&c_dim, "rubber %.1f mm", 2 * rub_r / PT);
	else if(wid + by >= 0 && wid + by < N_WID) cmd_width(wid + by);
}
static void cmd_style(int arg) { (void)arg; style_open = !style_open; }
static void cmd_tools(int arg) { (void)arg; tools_shown = !tools_shown; }
static void cmd_fingers(int arg) { (void)arg; fingers_draw = !fingers_draw; ui_msg(&c_dim, fingers_draw ? "fingers draw" : "fingers move the pages"); }

/* a page further; with the whole page in view that is a turn of the leaf */
static void
cmd_turn(int by)
{
	int p = curp, step = dual ? 2 : 1;
	if(!doc.n) return;
	if(dual == 2 && (p == 0 || p + by * step < 0)) step = 1;
	if(by > 0 ? p + step >= doc.n && p == doc.n - 1 : !p) { ui_msg(&c_dim, by > 0 ? "the last page" : "the first page"); return; }
	go_page(p + by * step, -1, 0);
}
static void cmd_end(int to_last) { go_page(to_last ? doc.n - 1 : 0, -1, 1); if(to_last && !showing) sy = th, view_moved(); }
static void cmd_line(int by) { scroll_by(0, by * 3 * line_h); }
static void cmd_side(int by) { scroll_by(by * 6 * line_h, 0); }

/* a screen further, and never over the end of a page that was not seen */
static void
cmd_screen(int by)
{
	if(!doc.n) return;
	if(fit == FIT_PAGE) { cmd_turn(by); return; }
	if(by > 0 ? sy >= th - ch - 1 : sy <= 0) { ui_msg(&c_dim, by > 0 ? "the end" : "the beginning"); return; }
	scroll_by(0, by * (ch - 3 * line_h));
}

static void
accept_goto(const char *t)
{
	char *e;
	long n;
	if(!*t || !doc.n) return;
	for(int i = 0; i < doc.n; i++) if(doc.label[i] && !strcasecmp(doc.label[i], t)) { go_page(i, -1, 1); goto out; }
	n = strtol(t, &e, 10);
	if(*e || n < 1 || n > doc.n) { ui_msg(&c_err, "there is no page %s among the %d", t, doc.n); return; }
	go_page((int)n - 1, -1, 1);
out:
	if(showing) show_go(curp);
}
static void cmd_goto(int arg) { (void)arg; ui_ask("page", "", NULL, accept_goto); }

static void
complete_section(const char *t, void (*add)(const char *, const char *))
{
	char n[32];
	for(int i = 0; i < doc.ntoc; i++) if(strcasestr(doc.toc[i].title, t)) {
		if(doc.toc[i].g.page >= 0) snprintf(n, sizeof n, "%d", doc.toc[i].g.page + 1); else *n = 0;
		add(doc.toc[i].title, n);
	}
}
static void
accept_section(const char *t)
{
	for(int i = 0; i < doc.ntoc; i++) if(!strcmp(doc.toc[i].title, t)) { follow(&doc.toc[i].g); return; }
	ui_msg(&c_err, "no such section");
}
static void cmd_section(int arg) { (void)arg; if(!doc.ntoc) ui_msg(&c_dim, "this document has no table of contents"); else ui_ask("section", "", complete_section, accept_section); }

static void do_fit(double f) { fit = (int)f; }
static void
cmd_fit(int f)
{
	int p = curp;
	if(f < 0) f = fit == FIT_WIDTH ? FIT_PAGE : FIT_WIDTH;
	if(f == FIT_PAGE) { do_fit(f), layout(), go_page(p, -1, 0); return; }
	rescale(cx + cw / 2, cy + ch / 3, do_fit, f);
	sx = 0, view_moved();
}
static void cmd_zoom(int by) { if(!by) rescale(cx + cw / 2, cy + ch / 3, do_zoom, mm / PT); else zoom_at(cx + cw / 2, cy + ch / 3, by > 0 ? 1.2 : 1 / 1.2); }
static void do_rot(double r) { rot = (int)r & 3; }
static void cmd_rotate(int by) { int p = curp; do_rot(rot + by); if(doc.n) layout(), go_page(p, -1, 0); }
static void
cmd_dual(int arg)
{
	static const char *const n[] = { "one page after the other", "two pages side by side", "two pages side by side, the first alone as a cover" };
	int p = curp;
	(void)arg;
	dual = (dual + 1) % 3;
	if(doc.n) layout(), go_page(p, -1, 0);
	ui_msg(&c_dim, "%s", n[dual]);
}
static void cmd_dark(int arg) { (void)arg; dark = !dark; ui_screen_redraw(); }

static void
cmd_pane(int s)
{
	if(s < 0) s = side ? S_NONE : doc.ntoc ? S_TOC : S_PAGES;
	side = side == s ? S_NONE : s;
	if(side == S_PAGES || side == S_TOC) side_y[side] = -1;       /* to where the reading is */
}

static void cmd_find(int back) { if(doc.n) { if(showing) show_stop(); keep_x = sx, keep_y = sy, find_start(back & 1, back >> 1); } }
static void cmd_match(int back) { find_next(back); }
static void cmd_found_stop(int arg) { (void)arg; find_stop(); }
static void
accept_occur(const char *t)
{
	if(!*t || !doc.n) return;
	keep_x = sx, keep_y = sy, find_for(t, 0);
	side = S_FOUND, side_y[side] = 0;
}
static void cmd_occur(int arg) { (void)arg; if(find_any()) { cmd_pane(S_FOUND); return; } ui_ask("list all", "", NULL, accept_occur); }

static void cmd_show(int arg) { (void)arg; if(!doc.n) return; if(ed.what) editor_end(1); unselect(), ts.on = 0; if(showing) show_stop(); else show_start(curp); }

/* the screens, first the one that is taken when none is named: another than that of the window */
static int
screens_for_slides(UiMon *m, int max)
{
	int n = ui_monitors(m, max), own = ui_monitor();
	if(n > 1 && !own) { UiMon t = m[0]; memmove(m, m + 1, (n - 1) * sizeof *m), m[n - 1] = t; }
	return n;
}

static void
complete_screen(const char *t, void (*add)(const char *, const char *))
{
	UiMon m[16];
	int n = screens_for_slides(m, 16);
	for(int i = 0; i < n; i++) {
		char s[64];
		snprintf(s, sizeof s, "%dx%d%s", m[i].w, m[i].h, i ? "" : ", or just RET");
		if(strcasestr(m[i].name, t)) add(m[i].name, s);
	}
}

static void
accept_screen(const char *t)
{
	UiMon m[16];
	int n = screens_for_slides(m, 16), at = *t ? -1 : 0;
	if(!doc.n || !n) return;
	for(int i = 0; i < n && at < 0; i++) if(!strcasecmp(m[i].name, t)) at = i;
	if(at < 0) { ui_msg(&c_err, "there is no screen %s", t); return; }
	if(ed.what) editor_end(1);
	unselect(), ts.on = 0;
	show_only(curp, &m[at]);
}

static void
cmd_show_on(int arg)
{
	UiMon m[16];
	(void)arg;
	if(!doc.n) return;
	if(screens_for_slides(m, 16) > 1) ui_ask("slides on", "", complete_screen, accept_screen);
	else accept_screen("");
}
static void accept_length(const char *t) { char *e; double m = g_ascii_strtod(t, &e); if(*e == ':') m += atoi(e + 1) / 60.0; show_length(m); }
static void cmd_length(int arg) { (void)arg; ui_ask("minutes of the talk", "", NULL, accept_length); }

static void
cmd_info(int arg)
{
	(void)arg;
	if(!doc.path) return;
	ui_msg(&c_accent, "%s%s%s%s%d pages, %.0f x %.0f mm, %.1f MB, %s", doc.title && *doc.title ? doc.title : base(doc.path), doc.author && *doc.author ? " - " : "",
	       doc.author ? doc.author : "", " - ", doc.n, doc.size[curp].w / PT, doc.size[curp].h / PT, doc.bytes / 1e6, doc.path);
}

static void
cmd_all(int arg)
{
	(void)arg;
	if(!doc.n || !doc.text[curp]) return;
	ts.on = 1, ts.p0 = ts.p1 = curp, ts.i0 = 0, ts.i1 = doc.text[curp]->n;
	words_done();
}

static void
cmd_quit(int arg)
{
	(void)arg;
	if(ed.what) editor_end(1);
	else if(style_open) style_open = 0;
	else if(nsel || ts.on) unselect(), ts.on = 0;
	else if(find_any()) find_stop();
	else if(tool_now() != SELECT) mtool = SELECT, ptool = PEN, pen_last = 0;
	else ui_msg(&c_dim, "quit");
}

/* what rows of the pane and of the first screen run; M-x has no use for them */
static void accept_row(const char *t) { find_to(atoi(t), strchr(t, ' ') ? atoi(strchr(t, ' ')) : 0); }
static void cmd_row(int arg) { (void)arg; ui_ask("match", "", NULL, accept_row); }
static void accept_toc(const char *t) { int i = atoi(t); if(i >= 0 && i < doc.ntoc) follow(&doc.toc[i].g); }
static void cmd_toc(int arg) { (void)arg; ui_ask("line", "", NULL, accept_toc); }
static void accept_fold(const char *t) { int i = atoi(t); if(i >= 0 && i < doc.ntoc) folded[i] = !folded[i]; }
static void cmd_fold(int arg) { (void)arg; ui_ask("line", "", NULL, accept_fold); }
static void
accept_mark(const char *t)
{
	int p = atoi(t), i = strchr(t, ' ') ? atoi(strchr(t, ' ')) : 0;
	if(p < 0 || p >= doc.n) return;
	go_page(p, i >= 0 && i < ink[p].n ? ink[p].v[i]->y0 : -1, 1);
	if(i >= 0 && i < ink[p].n) mtool = mtool == LASSO ? LASSO : SELECT, select_mark(p, i);
}
static void cmd_mark(int arg) { (void)arg; ui_ask("mark", "", NULL, accept_mark); }
static void accept_leaf(const char *t) { go_page(atoi(t), -1, 1); }
static void cmd_leaf(int arg) { (void)arg; ui_ask("page", "", NULL, accept_leaf); }
static void cmd_none(int arg) { (void)arg; }

static const Cmd cmds[] = {
	{ "find-file", cmd_open, 0, "open another document" },
	{ "find-file-other-window", cmd_other, 0, "open one in a window of its own" },
	{ "recent-files", cmd_recent, 0, "a document read before, at its page" },
	{ "show-folder", cmd_folder, 0, "the folder of the document, in xfiles" },
	{ "save-buffer", cmd_save, 0, "write the marks and the form into the file" },
	{ "write-file", cmd_write, 0, "write them into another file, and go on with that" },
	{ "revert-buffer", cmd_revert, 0, "read the file again; it happens by itself when it changes" },
	{ "print-buffer", cmd_print, 0, "hand it to lp, with the marks" },
	{ "document-info", cmd_info, 0, "title, author, size" },
	{ "isearch-forward", cmd_find, 0, "search as you type" },
	{ "isearch-backward", cmd_find, 1, "search as you type, towards the beginning" },
	{ "isearch-forward-regexp", cmd_find, 2, "search for a regular expression" },
	{ "isearch-backward-regexp", cmd_find, 3, "the same, towards the beginning" },
	{ "next-match", cmd_match, 0, "the next place where it was found" },
	{ "previous-match", cmd_match, 1, "the one before" },
	{ "occur", cmd_occur, 0, "a list of all places with the words around them" },
	{ "search-end", cmd_found_stop, 0, "forget the search" },
	{ "side-pane", cmd_pane, -1, "show or hide the pane at the side" },
	{ "contents", cmd_pane, S_TOC, "the table of contents in the pane" },
	{ "mini-pages", cmd_pane, S_PAGES, "small pages in the pane" },
	{ "list-marks", cmd_pane, S_MARKS, "all marks and annotations in the pane" },
	{ "goto-section", cmd_section, 0, "go to a section by its title" },
	{ "goto-page", cmd_goto, 0, "go to a page by its number or name" },
	{ "next-page", cmd_turn, 1, "the next page" },
	{ "previous-page", cmd_turn, -1, "the page before" },
	{ "beginning-of-buffer", cmd_end, 0, "the first page" },
	{ "end-of-buffer", cmd_end, 1, "the last page" },
	{ "scroll-up-command", cmd_screen, 1, "a screen further" },
	{ "scroll-down-command", cmd_screen, -1, "a screen back" },
	{ "next-line", cmd_line, 1, "a little further" },
	{ "previous-line", cmd_line, -1, "a little back" },
	{ "scroll-right", cmd_side, 1, "to the right" },
	{ "scroll-left", cmd_side, -1, "to the left" },
	{ "history-back", cmd_history, -1, "back to before the last jump" },
	{ "history-forward", cmd_history, 1, "and on again" },
	{ "fit-width", cmd_fit, FIT_WIDTH, "pages as wide as the window" },
	{ "fit-page", cmd_fit, FIT_PAGE, "whole pages" },
	{ "fit-toggle", cmd_fit, -1, "one or the other" },
	{ "zoom-in", cmd_zoom, 1, "closer" },
	{ "zoom-out", cmd_zoom, -1, "farther" },
	{ "zoom-actual", cmd_zoom, 0, "as large as on paper" },
	{ "rotate", cmd_rotate, 1, "a quarter turn to the right" },
	{ "rotate-left", cmd_rotate, -1, "a quarter turn to the left" },
	{ "two-pages", cmd_dual, 0, "one page, two, or two after a cover" },
	{ "paper-black", cmd_dark, 0, "black paper with the hues kept, or white again" },
	{ "present", cmd_show, 0, "the pages as slides, with a clock for the speaker" },
	{ "present-on-screen", cmd_show_on, 0, "only the slides, on a screen of your choice; the others stay free" },
	{ "set-talk-length", cmd_length, 0, "minutes, or m:s, that the speaker sees run down" },
	{ "tool-read", cmd_tool, SELECT, "select words, follow links, fill in forms, move notes" },
	{ "tool-pen", cmd_tool, PEN, "write; the line is as wide as the pen is pressed" },
	{ "tool-marker", cmd_tool, MARKER, "colour the paper under the words" },
	{ "tool-rubber", cmd_tool, RUBBER, "rub out with the tip; the other end of the pen always does" },
	{ "tool-line", cmd_tool, LINE, "drag a straight line" },
	{ "tool-rectangle", cmd_tool, RECT, "drag a rectangle" },
	{ "tool-ellipse", cmd_tool, ELLIPSE, "drag an ellipse" },
	{ "tool-shape", cmd_shape, 0, "the shape drawn last" },
	{ "tool-text", cmd_tool, TEXT, "type on the page, also where there is no field" },
	{ "tool-note", cmd_tool, NOTE, "put a note on the page" },
	{ "tool-lasso", cmd_tool, LASSO, "draw around marks to select them, drag them to move them" },
	{ "highlight", cmd_words, K_HIGHLIGHT, "highlight the selected words" },
	{ "underline", cmd_words, K_UNDERLINE, "underline the selected words" },
	{ "strike-out", cmd_words, K_STRIKE, "strike the selected words out" },
	{ "annotate", cmd_remark, 0, "write a remark to the selected words or mark" },
	{ "style", cmd_style, 0, "colour, width and shape" },
	{ "wider", cmd_wider, 1, "a wider pen or rubber, larger letters" },
	{ "narrower", cmd_wider, -1, "a narrower pen or rubber, smaller letters" },
	{ "undo", cmd_undo, 0, "take back the last mark (400 steps)" },
	{ "redo", cmd_undo, 1, "make it again" },
	{ "kill-region", cmd_copy, 1, "cut the selected marks" },
	{ "kill-ring-save", cmd_copy, 0, "copy the selected words or marks" },
	{ "yank", cmd_yank, 0, "paste marks, also onto another page" },
	{ "delete-mark", cmd_delete, 0, "take the selected marks away" },
	{ "mark-page", cmd_all, 0, "select all words of the page" },
	{ "next-field", cmd_field, 1, "the next field of the form to type into" },
	{ "previous-field", cmd_field, -1, "the field before" },
	{ "toggle-tools", cmd_tools, 0, "show or hide the buttons" },
	{ "toggle-fingers", cmd_fingers, 0, "let fingers draw, for a screen without a pen" },
	{ "keyboard-quit", cmd_quit, 0, "leave what is typed, selected or searched for, then the tool" },
	{ "toggle-fullscreen", NULL, 0, "the whole screen, or a window" },
	{ "text-scale-increase", NULL, 0, "make the interface bigger" },
	{ "text-scale-decrease", NULL, 0, "make the interface smaller" },
	{ "text-scale-reset", NULL, 0, "the interface at its own size" },
	{ "describe-key", NULL, 0, "say what the next key does" },
	{ "describe-function", NULL, 0, "say what a command does" },
	{ "help", NULL, 0, "show or hide this list" },
	{ "quit", NULL, 0, "leave; the page is remembered" },
#define C(n) { "color-" n, cmd_colour,
	C("black") 0, "ink: white on black paper" }, C("blue") 1, "ink" }, C("red") 2, "ink" }, C("green") 3, "ink" },
	C("orange") 4, "ink" }, C("violet") 5, "ink" }, C("sky") 6, "ink" }, C("yellow") 7, "ink" },
	{ "width-1", cmd_width, 0, "0.3 mm, 8 pt" }, { "width-2", cmd_width, 1, "0.6 mm, 10 pt" }, { "width-3", cmd_width, 2, "1 mm, 12 pt" },
	{ "width-4", cmd_width, 3, "1.8 mm, 16 pt" }, { "width-5", cmd_width, 4, "3.5 mm, 24 pt" },
	{ NULL, NULL, 0, NULL }
};
static const Cmd hidden[] = {
	{ "open-match", cmd_row, 0, "" }, { "open-line", cmd_toc, 0, "" }, { "fold-line", cmd_fold, 0, "" },
	{ "open-mark", cmd_mark, 0, "" }, { "open-page", cmd_leaf, 0, "" }, { "open-recent", cmd_recent, 0, "" }, { "none", cmd_none, 0, "" },
	{ NULL, NULL, 0, NULL }
};

static const Key keys[] = {
	{ "C-x C-f", "find-file" }, { "o", "find-file" }, { "C-x 5 f", "find-file-other-window" }, { "C-x C-j", "show-folder" }, { "C-x C-r", "recent-files" }, { "C-x b", "recent-files" },
	{ "C-x C-s", "save-buffer" }, { "C-x C-w", "write-file" }, { "C-x C-v", "revert-buffer" }, { "R", "revert-buffer" }, { "C-c C-l", "print-buffer" }, { "C-c i", "document-info" },
	{ "C-s", "isearch-forward" }, { "/", "isearch-forward" }, { "C-r", "isearch-backward" }, { "C-M-s", "isearch-forward-regexp" }, { "C-M-r", "isearch-backward-regexp" },
	{ "M-s n", "next-match" }, { "<f3>", "next-match" }, { "M-s p", "previous-match" }, { "<f2>", "previous-match" }, { "M-s o", "occur" }, { "M-s q", "search-end" },
	{ "TAB", "side-pane" }, { "<f9>", "side-pane" }, { "C-c o", "contents" }, { "C-c t", "mini-pages" }, { "C-x C-b", "mini-pages" }, { "C-c a", "list-marks" },
	{ "M-g s", "goto-section" }, { "M-g g", "goto-page" }, { "M-g M-g", "goto-page" }, { "g", "goto-page" },
	{ "<next>", "next-page" }, { "n", "next-page" }, { "M-n", "next-page" }, { "C-x ]", "next-page" }, { "<right>", "next-page" }, { "C-f", "next-page" },
	{ "<prior>", "previous-page" }, { "b", "previous-page" }, { "M-p", "previous-page" }, { "C-x [", "previous-page" }, { "<left>", "previous-page" }, { "C-b", "previous-page" },
	{ "M-<", "beginning-of-buffer" }, { "<home>", "beginning-of-buffer" }, { "M->", "end-of-buffer" }, { "<end>", "end-of-buffer" },
	{ "C-v", "scroll-up-command" }, { "SPC", "scroll-up-command" }, { "M-v", "scroll-down-command" }, { "DEL", "scroll-down-command" },
	{ "C-n", "next-line" }, { "<down>", "next-line" }, { "C-p", "previous-line" }, { "<up>", "previous-line" }, { "C-x >", "scroll-right" }, { "C-x <", "scroll-left" },
	{ "M-,", "history-back" }, { "C-c <left>", "history-back" }, { "C-M-,", "history-forward" }, { "C-c <right>", "history-forward" },
	{ "w", "fit-width" }, { "0", "fit-page" }, { "C-l", "fit-toggle" }, { "+", "zoom-in" }, { "=", "zoom-in" }, { "-", "zoom-out" }, { "1", "zoom-actual" },
	{ "C-c r", "rotate" }, { "C-c l", "set-talk-length" }, { "C-c L", "rotate-left" }, { "C-c d", "two-pages" }, { "C-c b", "paper-black" },
	{ "<f5>", "present" }, { "C-c C-p", "present" }, { "C-c p", "present-on-screen" },
	{ "v", "tool-read" }, { "p", "tool-pen" }, { "m", "tool-marker" }, { "e", "tool-rubber" }, { "l", "tool-line" }, { "r", "tool-rectangle" }, { "i", "tool-ellipse" },
	{ "t", "tool-text" }, { "a", "tool-note" }, { "s", "tool-lasso" }, { "c", "style" }, { "]", "wider" }, { "[", "narrower" },
	{ "h", "highlight" }, { "u", "underline" }, { "k", "strike-out" }, { "RET", "annotate" },
	{ "C-/", "undo" }, { "C-_", "undo" }, { "C-x u", "undo" }, { "C-z", "undo" }, { "M-_", "redo" }, { "C-M-_", "redo" }, { "C-c C-r", "redo" },
	{ "C-w", "kill-region" }, { "M-w", "kill-ring-save" }, { "C-y", "yank" }, { "C-d", "delete-mark" }, { "<delete>", "delete-mark" }, { "C-x h", "mark-page" },
	{ "C-c C-n", "next-field" }, { "<backtab>", "previous-field" }, { "C-c z", "toggle-tools" }, { "C-c f", "toggle-fingers" },
	{ "C-g", "keyboard-quit" }, { "ESC", "keyboard-quit" }, { "<f11>", "toggle-fullscreen" },
	{ "C-x C-=", "text-scale-increase" }, { "C-x C-+", "text-scale-increase" }, { "C-x C--", "text-scale-decrease" }, { "C-x C-0", "text-scale-reset" },
	{ "M-x", "execute-extended-command" }, { "<f1>", "help" }, { "C-h b", "help" }, { "C-h ?", "help" },
	{ "C-h k", "describe-key" }, { "C-h f", "describe-function" }, { "q", "quit" }, { "C-x C-c", "quit" },
	{ NULL, NULL }
};

static const char *const hints[] = {
	"pen: writes, the harder the wider, while the mouse reads - its other end rubs out - its side button moves the page",
	"fingers: one scrolls, two zoom - a hand that rests on the glass while the pen is near does nothing",
	"mouse: drag selects words, twice a word, three times a line - the middle button moves the page - C-wheel zooms",
	"search: lower case finds both cases, an accent or a hyphen at the end of a line does not matter; M-r makes it a regular expression",
	"slides: <f5>; b black, r clock, m the other screen, hold the button for a red dot, ESC leaves",
	"slides without the speaker's view: C-c p; the other screens stay free, for a video call say",
	NULL
};

/* a key before the map has it */
static int
on_key(const char *q, const char *text)
{
	if(ed.what) {
		if(edit_key(&edit, q, text)) return 1;
		if(!strcmp(q, "TAB") || !strcmp(q, "<backtab>")) {
			if(ed.what == E_FIELD) { cmd_field(*q == 'T' ? 1 : -1); return 1; }
			return 1;
		}
		if(!*q) return 1;
		editor_end(1);
		if(!strcmp(q, "RET") || !strcmp(q, "ESC") || !strcmp(q, "C-g")) return 1;
		return 0;
	}
	if(find_key(q, text)) return 1;
	if(showing && show_key(q)) return 1;
	if(!strcmp(q, "DEL") && nsel) { cmd_delete(0); return 1; }
	if(!*q) return 1;
	return 0;
}

/* ------------------------------------------------------------------ icons */

#define M(x, y) cairo_move_to(cr, x, y)
#define L(x, y) cairo_line_to(cr, x, y)
#define RCT(x, y, w, h) cairo_rectangle(cr, x, y, w, h)
static void ic_read(cairo_t *cr) { M(6, 3.5); L(6, 17.5); L(9.6, 14.3); L(12.2, 20); L(14.6, 18.9); L(12, 13.4); L(16.8, 13); cairo_close_path(cr); }
static void ic_pen(cairo_t *cr) { M(5, 19); L(6.5, 14); L(16, 4.5); L(19.5, 8); L(10, 17.5); L(5, 19); M(13.5, 7); L(17, 10.5); }
static void ic_marker(cairo_t *cr) { M(8, 13); L(15, 4.5); L(19.5, 8.5); L(11.5, 16); L(8, 13); L(6, 17); L(8, 18); L(11.5, 16); M(4, 20.3); L(20, 20.3); }
static void ic_rubber(cairo_t *cr) { M(9, 19); L(4.5, 14.5); L(14, 5); L(19.5, 10.5); L(11, 19); L(9, 19); M(9, 10); L(14.5, 15.5); M(9, 19); L(20, 19); }
static void ic_line(cairo_t *cr) { M(5, 19); L(19, 5); }
static void ic_rect(cairo_t *cr) { RCT(4.5, 6, 15, 12); }
static void ic_ell(cairo_t *cr) { cairo_save(cr); cairo_translate(cr, 12, 12); cairo_scale(cr, 8, 6); cairo_new_sub_path(cr); cairo_arc(cr, 0, 0, 1, 0, 2 * M_PI); cairo_restore(cr); }
static void ic_text(cairo_t *cr) { M(5, 8); L(5, 5); L(19, 5); L(19, 8); M(12, 5); L(12, 19); M(9, 19); L(15, 19); }
static void ic_note(cairo_t *cr) { M(4, 4.5); L(20, 4.5); L(20, 15.5); L(12, 15.5); L(8, 20); L(8, 15.5); L(4, 15.5); cairo_close_path(cr); M(8, 8.5); L(16, 8.5); M(8, 11.8); L(13, 11.8); }
static void ic_lasso(cairo_t *cr) { M(9, 15.5); cairo_curve_to(cr, 2, 13, 3, 5, 12, 5); cairo_curve_to(cr, 21, 5, 22, 14, 12, 15); cairo_curve_to(cr, 9, 15.5, 7, 17, 10, 17.5); cairo_curve_to(cr, 12, 18, 10, 20, 7.5, 20.5); }
static void ic_undo(cairo_t *cr) { M(8.5, 5); L(4.5, 9); L(8.5, 13); M(4.5, 9); L(14, 9); cairo_curve_to(cr, 21, 9, 21, 19, 14, 19); L(9, 19); }
static void ic_redo(cairo_t *cr) { M(15.5, 5); L(19.5, 9); L(15.5, 13); M(19.5, 9); L(10, 9); cairo_curve_to(cr, 3, 9, 3, 19, 10, 19); L(15, 19); }
static void ic_prev(cairo_t *cr) { M(5, 15); L(12, 8); L(19, 15); }
static void ic_next(cairo_t *cr) { M(5, 9); L(12, 16); L(19, 9); }
static void ic_copy(cairo_t *cr) { RCT(4, 4, 11, 11); M(18.5, 9); L(20, 9); L(20, 20); L(9, 20); L(9, 18.5); }
static void ic_trash(cairo_t *cr) { M(4.5, 7); L(19.5, 7); M(9, 7); L(9, 4.5); L(15, 4.5); L(15, 7); M(6.5, 7); L(7.5, 20); L(16.5, 20); L(17.5, 7); M(10.2, 11); L(10.2, 16.5); M(13.8, 11); L(13.8, 16.5); }
static void ic_paste(cairo_t *cr) { M(8, 5.5); L(5, 5.5); L(5, 20); L(19, 20); L(19, 5.5); L(16, 5.5); RCT(8.5, 3.5, 7, 4); M(12, 11); L(12, 17); M(9, 14); L(15, 14); }
static void ic_folder(cairo_t *cr) { M(3.5, 18.5); L(3.5, 5.5); L(9.5, 5.5); L(11.5, 8); L(20.5, 8); L(20.5, 18.5); L(3.5, 18.5); M(3.5, 11); L(20.5, 11); }
static void ic_save(cairo_t *cr) { M(4.5, 4.5); L(16, 4.5); L(19.5, 8); L(19.5, 19.5); L(4.5, 19.5); cairo_close_path(cr); M(8, 4.5); L(8, 9); L(15, 9); L(15, 4.5); RCT(8, 13, 8, 6.5); }
static void ic_pane(cairo_t *cr) { RCT(3.5, 5, 17, 14); M(9.5, 5); L(9.5, 19); M(5.8, 8.5); L(7.2, 8.5); M(5.8, 11.5); L(7.2, 11.5); }
static void ic_find(cairo_t *cr) { cairo_new_sub_path(cr); cairo_arc(cr, 10.5, 10.5, 6, 0, 2 * M_PI); M(15, 15); L(20, 20); }
static void ic_moon(cairo_t *cr) { cairo_new_sub_path(cr); cairo_arc(cr, 12, 12, 8, -1.2, 3.3); cairo_curve_to(cr, 9, 13.8, 15.5, 10.5, 14.9, 4.5); }
static void ic_fit(cairo_t *cr) { RCT(7, 3.5, 10, 17); M(2, 12); L(4.8, 12); M(22, 12); L(19.2, 12); M(3.6, 10.2); L(5.2, 12); L(3.6, 13.8); M(20.4, 10.2); L(18.8, 12); L(20.4, 13.8); }
static void ic_show(cairo_t *cr) { RCT(3.5, 4.5, 17, 11); M(12, 15.5); L(12, 18); M(8, 20.5); L(12, 18); L(16, 20.5); M(10.3, 7.5); L(14.3, 10); L(10.3, 12.5); cairo_close_path(cr); }
static void ic_toc(cairo_t *cr) { for(int i = 0; i < 4; i++) { double y = 5.5 + 4.4 * i, x = i % 3 ? 7.5 : 4; M(x, y); L(x + 0.1, y); M(x + 3.5, y); L(20, y); } }
static void ic_minis(cairo_t *cr) { RCT(5, 3.5, 6, 7.5); RCT(14, 3.5, 6, 7.5); RCT(5, 14, 6, 7); RCT(14, 14, 6, 7); }
static void ic_under(cairo_t *cr) { M(7, 4.5); L(7, 11); cairo_curve_to(cr, 7, 17.5, 17, 17.5, 17, 11); L(17, 4.5); M(5, 20); L(19, 20); }
static void ic_strike(cairo_t *cr) { M(17, 7); cairo_curve_to(cr, 15, 3, 7, 4, 7.5, 8); cairo_curve_to(cr, 8, 12, 17, 11.5, 16.8, 16); cairo_curve_to(cr, 16.5, 20.5, 8, 20.5, 6.8, 16.5); M(4, 12); L(20, 12); }
static void ic_cross(cairo_t *cr) { M(6, 6); L(18, 18); M(18, 6); L(6, 18); }
/* an open book, and the light one reads by */
static void
ic_qari(cairo_t *cr)
{
	M(12, 20); cairo_curve_to(cr, 9.5, 17.8, 6, 17.4, 3, 17.8); L(3, 8.4); cairo_curve_to(cr, 6, 8, 9.5, 8.4, 12, 10.6);
	cairo_curve_to(cr, 14.5, 8.4, 18, 8, 21, 8.4); L(21, 17.8); cairo_curve_to(cr, 18, 17.4, 14.5, 17.8, 12, 20); L(12, 10.6);
	M(12, 3); L(12, 6); M(7.6, 3.8); L(8.8, 5.8); M(16.4, 3.8); L(15.2, 5.8);
}

/* ------------------------------------------------------------------- draw */

static double
draw_tools(cairo_t *cr, double y, double h)
{
	static const struct { IconFn fn; const Color *c; const char *cmd; int tool; } t[] = {
		{ ic_read, &c_accent, "tool-read", SELECT }, { ic_pen, &c_accent, "tool-pen", PEN }, { ic_marker, &c_accent, "tool-marker", MARKER },
		{ ic_rubber, &c_accent, "tool-rubber", RUBBER }, { ic_rect, &c_ok, "tool-shape", LINE }, { ic_text, &c_ok, "tool-text", TEXT }, { ic_note, &c_ok, "tool-note", NOTE },
		{ ic_lasso, &c_magenta, "tool-lasso", LASSO }, { NULL, NULL, "style", -1 }, { ic_undo, &c_warn, "undo", -1 }, { ic_redo, &c_warn, "redo", -1 },
		{ ic_pane, &c_fg, "side-pane", -2 }, { ic_find, &c_fg, "isearch-forward", -3 }, { ic_fit, &c_fg, "fit-toggle", -1 }, { ic_moon, &c_fg, "paper-black", -4 },
		{ ic_show, &c_magenta, "present", -1 }, { ic_save, &c_dim, "save-buffer", -5 }, { ic_folder, &c_dim, "find-file", -1 },
	};
	int n = sizeof t / sizeof *t, rows = (int)fmax(1, floor(h / touch)), cols = (n + rows - 1) / rows, now = tool_now();
	for(int i = 0; i < n; i++) {
		double bx = (i / rows) * touch, by = y + (i % rows) * touch;
		if(t[i].fn) {
			int q = t[i].tool, on = q == now || (q == LINE && now >= LINE && now <= ELLIPSE) || (q == -2 && side) || (q == -3 && find_typing()) || (q == -4 && dark);
			IconFn fn = q == LINE ? shape_ == LINE ? ic_line : shape_ == ELLIPSE ? ic_ell : ic_rect : t[i].fn;
			button(cr, bx, by, touch, fn, q == -5 && dirty() ? &c_warn : t[i].c, on, t[i].cmd);
		} else {
			/* the ink itself, as wide as it writes */
			Color v = rgb_color(colours[for_marker() ? marker_colour : colour].rgb);
			double r = fmax(1.5, fmin(widths[wid] * (now == MARKER ? 5 : 1) / PT * mm / 2, touch * 0.22));
			hit(bx, by, touch, touch, "style", NULL);
			if(!ui_visible(cr, bx, by, touch, touch)) continue;
			if(style_open || hit_is_down(bx, by)) fill_rect(cr, bx + lw, by + lw, touch - 2 * lw, touch - 2 * lw, &c_hdr_sel);
			cairo_new_path(cr);
			cairo_arc(cr, bx + touch / 2, by + touch / 2, touch * 0.3, 0, 2 * M_PI);
			set_color(cr, &c_fg), cairo_fill_preserve(cr);
			set_color(cr, &c_magenta), cairo_set_line_width(cr, lw), cairo_stroke(cr);
			cairo_arc(cr, bx + touch / 2, by + touch / 2, r, 0, 2 * M_PI);
			set_color(cr, &v), cairo_fill(cr);
		}
	}
	fill_rect(cr, cols * touch, y, lw, h, &c_grid);
	return cols * touch + lw;
}

static void
text_button(cairo_t *cr, const char *s, double x, double y, double w, double h, int on, const char *cmd)
{
	hit(x, y, w, h, cmd, NULL);
	fill_rect(cr, x + lw, y + lw, w - 2 * lw, h - 2 * lw, on || hit_is_down(x, y) ? &c_hdr_sel : &c_bg2);
	if(on) outline(cr, x + lw, y + lw, w - 2 * lw, h - 2 * lw, lw, &c_accent);
	draw_centred(cr, s, x, y, w, h, on ? &c_accent : &c_text);
}

static void
draw_style(cairo_t *cr, double x, double y)
{
	double w = N_COL * touch, h = 4 * touch + 4 * pad, bw = w / N_WID;
	int now = tool_now(), i1 = sel_one(), letters = now == TEXT || (i1 >= 0 && ink[selp].v[i1]->kind == K_TEXT);
	hit(x, y, w + 2 * pad, h, "none", NULL);
	fill_rect(cr, x, y, w + 2 * pad, h, &c_bg);
	outline(cr, x, y, w + 2 * pad, h, lw, &c_accent);
	x += pad, y += pad;
	for(int i = 0; i < N_COL; i++) {
		char cmd[32];
		Color v = rgb_color(colours[i].rgb);
		int on = i == (for_marker() ? marker_colour : colour);
		snprintf(cmd, sizeof cmd, "color-%s", colours[i].name);
		hit(x + i * touch, y, touch, touch, cmd, NULL);
		cairo_new_path(cr);
		cairo_arc(cr, x + (i + 0.5) * touch, y + touch / 2, touch * 0.32, 0, 2 * M_PI);
		set_color(cr, &v), cairo_fill_preserve(cr);
		set_color(cr, on ? &c_accent : &c_dim), cairo_set_line_width(cr, on ? 3 * lw : lw), cairo_stroke(cr);
	}
	y += touch + pad / 2;
	for(int i = 0; i < N_WID; i++) {
		char cmd[16], s[16];
		double r = widths[i] / PT * (now == MARKER ? 5 : 1) * mm / 2;
		snprintf(cmd, sizeof cmd, "width-%d", i + 1);
		snprintf(s, sizeof s, "%.0f pt", sizes[i]);
		if(letters) { text_button(cr, s, x + i * bw, y, bw, touch, i == wid, cmd); continue; }
		hit(x + i * bw, y, bw, touch, cmd, NULL);
		if(i == wid) fill_rect(cr, x + i * bw + lw, y + lw, bw - 2 * lw, touch - 2 * lw, &c_hdr_sel), outline(cr, x + i * bw + lw, y + lw, bw - 2 * lw, touch - 2 * lw, lw, &c_accent);
		cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
		cairo_set_line_width(cr, fmax(1, fmin(2 * r, touch * 0.7)));
		set_color(cr, &c_fg);
		cairo_move_to(cr, x + (i + 0.3) * bw, y + touch * 0.5), cairo_line_to(cr, x + (i + 0.7) * bw, y + touch * 0.5);
		cairo_stroke(cr);
	}
	y += touch + pad / 2;
	text_button(cr, "line", x, y, w / 3, touch, now == LINE, "tool-line");
	text_button(cr, "rectangle", x + w / 3, y, w / 3, touch, now == RECT, "tool-rectangle");
	text_button(cr, "ellipse", x + 2 * w / 3, y, w / 3, touch, now == ELLIPSE, "tool-ellipse");
	y += touch;
	text_button(cr, "fingers draw", x, y, w / 3, touch, fingers_draw, "toggle-fingers");
	text_button(cr, "two pages", x + w / 3, y, w / 3, touch, dual, "two-pages");
	text_button(cr, "turn", x + 2 * w / 3, y, w / 3, touch, rot, "rotate");
}

/* buttons for what is selected, or found; at the top right of the pages */
static void
draw_float(cairo_t *cr)
{
	struct { IconFn fn; const Color *c; const char *cmd; } b[8];
	int n = 0;
	double x, y = cy + 2 * pad;
#define B(icon, col, run) b[n].fn = icon, b[n].c = col, b[n++].cmd = run
	if(ts.on) { B(ic_copy, &c_accent, "kill-ring-save"); B(ic_marker, &c_warn, "highlight"); B(ic_under, &c_ok, "underline"); B(ic_strike, &c_err, "strike-out"); B(ic_note, &c_accent, "annotate"); }
	else if(nsel) {
		int i = sel_one();
		if(i >= 0 && !IS_INK(ink[selp].v[i])) { B(ic_text, &c_ok, "annotate"); }
		B(ic_copy, &c_accent, "kill-ring-save"); B(ic_trash, &c_err, "delete-mark");
	} else if(find_any()) { B(ic_prev, &c_accent, "previous-match"); B(ic_next, &c_accent, "next-match"); B(ic_toc, &c_fg, "occur"); B(ic_cross, &c_dim, "search-end"); }
	else if(tool_now() == LASSO && clip.n) { B(ic_paste, &c_accent, "yank"); }
#undef B
	if(!n) return;
	x = cx + cw - n * touch - fmax(2 * pad, bar_zone() + pad);
	fill_rect(cr, x, y, n * touch, touch, &c_bg);
	outline(cr, x, y, n * touch, touch, lw, &c_grid);
	for(int i = 0; i < n; i++) button(cr, x + i * touch, y, touch, b[i].fn, b[i].c, 0, b[i].cmd);
}

/* ---------------------------------------------------------- the side pane */

/* two beside each other; a page of any shape in a cell of the same size */
#define MINIS 2
static double mini_w(void) { return floor((side_w - (MINIS + 1) * 4 * pad) / MINIS); }
static double
mini_h(void)                        /* that of the tallest, so that nothing moves while one reads */
{
	double r = 0.4;
	for(int p = 0; p < doc.n; p++) r = fmax(r, rot & 1 ? doc.size[p].w / doc.size[p].h : doc.size[p].h / doc.size[p].w);
	return floor(mini_w() * fmin(r, 1.5));
}
static double mini_row(void) { return mini_h() + bar_h + 3 * pad; }

static void
draw_minis(cairo_t *cr, double y0, double h, int planning)
{
	double mw = mini_w(), mh = mini_h(), row = mini_row();
	int first = (int)fmax(0, floor((side_y[S_PAGES] - 2 * pad) / row)) * MINIS;
	for(int p = first; p < doc.n; p++) {
		double y = 2 * pad - side_y[S_PAGES] + (p / MINIS) * row, x = side_x + 4 * pad + (p % MINIS) * (mw + 4 * pad);
		double pw = rot & 1 ? doc.size[p].h : doc.size[p].w, ph = rot & 1 ? doc.size[p].w : doc.size[p].h, mk = fmin(mw / pw, mh / ph);
		int w, hh;
		char s[48];
		if(y > h) break;
		if(planning) { want_page(p, mk, rot, dark, 0, 0, 1e6, 1e6); continue; }
		page_px(p, mk, rot, &w, &hh);
		x += floor((mw - w) / 2);
		page_draw(cr, p, mk, rot, dark, x, floor(y0 + y));
		outline(cr, x - 2 * lw, floor(y0 + y) - 2 * lw, w + 4 * lw, hh + 4 * lw, 2 * lw, p == curp ? &c_accent : &c_grid);
		x -= floor((mw - w) / 2);
		if(doc.label[p]) snprintf(s, sizeof s, "%s (%d)", doc.label[p], p + 1);
		else snprintf(s, sizeof s, "%d", p + 1);
		draw_centred(cr, s, x, y0 + y + hh + pad / 2, mw, bar_h, p == curp ? &c_accent : &c_dim);
		snprintf(s, sizeof s, "%d", p);
		hit(x, y0 + y, mw, hh + bar_h, "open-page", s);
	}
	side_max = fmax(0, 4 * pad + ((doc.n + MINIS - 1) / MINIS) * row - h);
}

/* a row of the pane; NULL when it is out of sight */
static int
row_seen(cairo_t *cr, double y, double y0, double h, double rh, int on)
{
	if(y + rh <= 0 || y >= h) return 0;
	if(on) fill_rect(cr, side_x, y0 + y, side_w - lw, rh, &c_hdr_sel);
	return 1;
}

static int
toc_now(void)                       /* the section the reading is in */
{
	int best = -1;
	double top = doc.n ? to_page(curp, cx + cw / 2, cy + ch * 0.4, 0).y : 0;
	for(int i = 0; i < doc.ntoc; i++) {
		const Goal *g = &doc.toc[i].g;
		if(g->page < 0 || g->page > curp || (g->page == curp && g->y > top)) continue;
		if(best < 0 || g->page > doc.toc[best].g.page || (g->page == doc.toc[best].g.page && g->y >= doc.toc[best].g.y)) best = i;
	}
	return best;
}

static void
draw_toc(cairo_t *cr, double y0, double h)
{
	double rh = fmax(row_h * 1.3, touch * 0.62), y = -side_y[S_TOC];
	int now = toc_now(), skip = 1 << 20, vis = -1;
	/* the one we are in may be folded away: then it is what folds it */
	for(int i = 0; i <= now; i++) {
		if(doc.toc[i].depth > skip) continue;
		skip = folded[i] ? doc.toc[i].depth : 1 << 20, vis = i;
	}
	skip = 1 << 20;
	for(int i = 0; i < doc.ntoc; i++) {
		const Entry *e = &doc.toc[i];
		int kids = i + 1 < doc.ntoc && doc.toc[i+1].depth > e->depth;
		double ind = pad + MIN(e->depth, 8) * 2 * char_w, ty, nw = 0;
		char s[32] = "", no[16];
		if(e->depth > skip) continue;
		skip = folded[i] ? e->depth : 1 << 20;
		if(!row_seen(cr, y, y0, h, rh, i == vis)) { y += rh; continue; }
		ty = y0 + y + (rh - bar_h) / 2;
		snprintf(no, sizeof no, "%d", i);
		if(e->g.page >= 0) {
			if(doc.label[e->g.page]) snprintf(s, sizeof s, "%s", doc.label[e->g.page]); else snprintf(s, sizeof s, "%d", e->g.page + 1);
			nw = text_w(cr, s) + 2 * pad;
			draw_text(cr, s, side_x + side_w - nw, ty, 0, &c_dim);
		}
		hit(side_x, y0 + y, side_w, rh, "open-line", no);
		draw_text(cr, e->title, side_x + ind + 2 * char_w, ty, side_w - ind - 3 * char_w - nw, i == vis ? &c_accent : e->depth ? &c_text : &c_fg);
		if(kids) {
			double tx = side_x + ind + char_w * 0.7, my = y0 + y + rh / 2, r = char_w * 0.45;
			hit(side_x, y0 + y, ind + 2 * char_w, rh, "fold-line", no);
			if(folded[i]) cairo_move_to(cr, tx - r / 2, my - r), cairo_line_to(cr, tx + r / 2, my), cairo_line_to(cr, tx - r / 2, my + r);
			else cairo_move_to(cr, tx - r, my - r / 2), cairo_line_to(cr, tx, my + r / 2), cairo_line_to(cr, tx + r, my - r / 2);
			set_color(cr, &c_accent), cairo_set_line_width(cr, 1.5 * lw), cairo_stroke(cr);
		}
		y += rh;
	}
	side_max = fmax(0, y + side_y[S_TOC] - h);
	if(!doc.ntoc) draw_text(cr, doc.n ? "this document has no contents" : "", side_x + 2 * pad, y0 + pad, side_w - 3 * pad, &c_dim);
}

/* the words under a highlight, as far as they are known */
static char *
words_under(int p, const Mark *m)
{
	Info *f = doc.info[p];
	Text *t = doc.text[p];
	GString *s = g_string_new("");
	for(int i = 0; f && t && i < f->nbox && i < t->n && s->len < 200; i++) {
		Pt c = { (f->box[i].x0 + f->box[i].x1) / 2, (f->box[i].y0 + f->box[i].y1) / 2, 0 };
		if(!mark_hit(m, c, 0)) continue;
		if(*t->at[i] == '\n') g_string_append_c(s, ' ');
		else g_string_append_len(s, t->at[i], t->at[i+1] - t->at[i]);
	}
	return g_string_free(s, FALSE);
}

static void
draw_marks(cairo_t *cr, double y0, double h)
{
	double rh = fmax(row_h * 1.3, touch * 0.62), y = -side_y[S_MARKS];
	int n = 0;
	for(int p = 0; p < doc.n; p++) {
		int strokes = 0, head = 0;
		char s[64], no[32];
		Info *f = doc.info[p];
#define HEAD() do { if(!head++) { if(row_seen(cr, y, y0, h, rh, 0)) snprintf(s, sizeof s, "page %d", p + 1), draw_text(cr, s, side_x + pad, y0 + y + (rh - bar_h) / 2, 0, p == curp ? &c_accent : &c_dim); y += rh; } } while(0)
		for(int i = 0; i < ink[p].n; i++) {
			const Mark *m = ink[p].v[i];
			char *w = NULL, *line;
			Color c = rgb_color(m->rgb ? m->rgb : 0xffffff);
			if(m->kind == K_DROP) continue;
			if(IS_INK(m)) { strokes++; continue; }
			HEAD();
			n++;
			if(row_seen(cr, y, y0, h, rh, nsel && selp == p && i < sel_n && sel[i])) {
				if(!m->text) w = words_under(p, m);
				line = g_strdup(m->text ? m->text : *w ? w : kind_names[m->kind]);
				g_strdelimit(line, "\n", ' ');
				fill_rect(cr, side_x + pad + char_w, y0 + y + rh * 0.3, char_w * 0.8, rh * 0.4, &c);
				draw_text(cr, line, side_x + pad + 3 * char_w, y0 + y + (rh - bar_h) / 2, side_w - 4 * char_w - pad, &c_text);
				snprintf(no, sizeof no, "%d %d", p, i);
				hit(side_x, y0 + y, side_w, rh, "open-mark", no);
				g_free(line), g_free(w);
			}
			y += rh;
		}
		for(int i = 0; f && i < f->nnote; i++) if(f->note[i].kind) {
			HEAD();
			n++;
			if(row_seen(cr, y, y0, h, rh, 0)) {
				char *line = g_strdup_printf("%s%s%s", f->note[i].kind, f->note[i].text && *f->note[i].text ? ": " : "", f->note[i].text ? f->note[i].text : "");
				g_strdelimit(line, "\r\n", ' ');
				draw_text(cr, line, side_x + pad + 3 * char_w, y0 + y + (rh - bar_h) / 2, side_w - 4 * char_w - pad, &c_dim);
				snprintf(no, sizeof no, "%d -1", p);
				hit(side_x, y0 + y, side_w, rh, "open-mark", no);
				g_free(line);
			}
			y += rh;
		}
		if(strokes) {
			HEAD();
			n++;
			if(row_seen(cr, y, y0, h, rh, 0)) {
				snprintf(s, sizeof s, "ink, %d stroke%s", strokes, strokes == 1 ? "" : "s");
				draw_text(cr, s, side_x + pad + 3 * char_w, y0 + y + (rh - bar_h) / 2, 0, &c_dim);
				snprintf(no, sizeof no, "%d -1", p);
				hit(side_x, y0 + y, side_w, rh, "open-mark", no);
			}
			y += rh;
		}
#undef HEAD
	}
	side_max = fmax(0, y + side_y[S_MARKS] - h);
	if(!n) draw_text(cr, "nothing is marked", side_x + 2 * pad, y0 + pad, side_w - 3 * pad, &c_dim);
}

static void
draw_found(cairo_t *cr, double y0, double h)
{
	double rh = 2 * row_h + pad, y = -side_y[S_FOUND];
	int num, whole, n = find_total(&num, &whole);
	char s[64];
	if(!find_any()) { draw_text(cr, "C-s searches", side_x + 2 * pad, y0 + pad, side_w - 3 * pad, &c_dim); side_max = 0; return; }
	snprintf(s, sizeof s, "%d%s found", n, whole ? "" : "+");
	draw_text(cr, s, side_x + pad, y0 + y, 0, &c_dim);
	y += bar_h;
	for(int p = 0; p < doc.n; p++) {
		Text *t = doc.text[p];
		if(!hits[p].n) continue;
		if(!t || y + hits[p].n * rh < 0 || y > h) { y += hits[p].n * rh; continue; }
		for(int i = 0; i < hits[p].n; i++, y += rh) {
			int a = hits[p].v[i].a, b = MIN(hits[p].v[i].b, t->n), on = p == hit_page && i == hit_i, wide = (int)(side_w / char_w), from, to;
			char *l, *m, *r;
			double x = side_x + pad;
			if(!row_seen(cr, y, y0, h, rh, on)) continue;
			from = MAX(0, a - wide / 2), to = MIN(t->n, b + 2 * wide);
			l = g_strndup(t->at[from], t->at[a] - t->at[from]), m = g_strndup(t->at[a], t->at[b] - t->at[a]), r = g_strndup(t->at[b], t->at[to] - t->at[b]);
			g_strdelimit(l, "\r\n", ' '), g_strdelimit(m, "\r\n", ' '), g_strdelimit(r, "\r\n", ' ');
			snprintf(s, sizeof s, "%d", p + 1);
			draw_text(cr, s, x, y0 + y, 0, on ? &c_accent : &c_dim);
			cairo_save(cr);
			cairo_rectangle(cr, side_x, y0 + y, side_w - pad, rh);
			cairo_clip(cr);
			x += draw_text(cr, l, x, y0 + y + row_h, side_w * 0.55, &c_text);
			x += draw_text(cr, m, x, y0 + y + row_h, 0, &c_warn);
			draw_text(cr, r, x, y0 + y + row_h, fmax(1, side_x + side_w - pad - x), &c_text);
			cairo_restore(cr);
			fill_rect(cr, side_x, y0 + y + rh - lw, side_w, lw, &c_grid);
			g_free(l), g_free(m), g_free(r);
			snprintf(s, sizeof s, "%d %d", p, i);
			hit(side_x, y0 + y, side_w, rh, "open-match", s);
		}
	}
	side_max = fmax(0, y + side_y[S_FOUND] - h);
}

/* when a pane is opened it shows where the reading is */
static void
side_follow(double h)
{
	double y = 0, rh = fmax(row_h * 1.3, touch * 0.62);
	if(side == S_PAGES) y = curp / MINIS * mini_row();
	else if(side == S_TOC) {
		int now = toc_now(), skip = 1 << 20;
		for(int i = 0; i < now; i++) { if(doc.toc[i].depth > skip) continue; skip = folded[i] ? doc.toc[i].depth : 1 << 20, y += rh; }
	}
	side_y[side] = fmax(0, y - h / 3);
}

static void
draw_side(cairo_t *cr, double x, double y, double w, double h)
{
	static const struct { IconFn fn; const char *cmd; } tab[] = { { ic_toc, "contents" }, { ic_minis, "mini-pages" }, { ic_note, "list-marks" }, { ic_find, "occur" } };
	double y0 = y + touch;
	static int old_page = -1;
	side_x = x, side_w = w;
	h -= touch;
	if(side_y[side] == -1 || (side == S_PAGES && old_page != curp && doing != SIDE)) {
		double top = 0;
		if(side == S_PAGES && side_y[side] != -1) {      /* follow, but only as far as needed */
			top = curp / MINIS * mini_row();
			if(doc.n && top < side_y[side]) side_y[side] = top;
			else if(doc.n && top + mini_row() + 2 * pad > side_y[side] + h) side_y[side] = top + mini_row() + 2 * pad - h;
		} else side_follow(h);
	}
	old_page = curp;
	hit(x, y, w, touch, "none", NULL), hit(x, y0, w, h, "none", NULL);
	cairo_save(cr);
	cairo_rectangle(cr, x, y0, w, h);
	cairo_clip(cr);
	for(int pass = 0; pass < 2; pass++) {        /* again when it was scrolled too far */
		if(side == S_PAGES) draw_minis(cr, y0, h, 0);
		else if(side == S_TOC) draw_toc(cr, y0, h);
		else if(side == S_MARKS) draw_marks(cr, y0, h);
		else draw_found(cr, y0, h);
		if(side_y[side] <= side_max) break;
		side_y[side] = side_max;
		fill_rect(cr, x, y0, w, h, &c_bg);
	}
	if(side_max > 0) bar_draw(cr, SIDE), hit(x + w - lw - bar_zone(), y0, bar_zone() + lw, h, "", NULL);
	cairo_restore(cr);
	fill_rect(cr, x, y, w, touch, &c_bg);
	for(int i = 0; i < 4; i++) button(cr, x + i * touch, y, touch, tab[i].fn, side == i + 1 ? &c_accent : &c_dim, side == i + 1, side == i + 1 ? "none" : tab[i].cmd);
	button(cr, x + w - touch - lw, y, touch, ic_cross, &c_dim, 0, "side-pane");
	fill_rect(cr, x, y + touch - lw, w, lw, &c_grid);
	fill_rect(cr, x + w - lw, y, lw, h + touch, &c_grid);
}

/* -------------------------------------------------------------- the pages */

static void
box_fill(cairo_t *cr, int p, double x0, double y0, double x1, double y1, double r, double g, double b)
{
	double w[4];
	to_win(p, x0, y0, x1, y1, w);
	cairo_save(cr);
	cairo_set_operator(cr, dark ? CAIRO_OPERATOR_SCREEN : CAIRO_OPERATOR_MULTIPLY);
	if(dark) cairo_set_source_rgb(cr, r * 0.45, g * 0.45, b * 0.45);
	else cairo_set_source_rgb(cr, r, g, b);
	cairo_rectangle(cr, floor(w[0]), floor(w[1]), ceil(w[2]) + 1, ceil(w[3]) + 1);
	cairo_fill(cr);
	cairo_restore(cr);
}

static void
draw_over(cairo_t *cr, int p)       /* what lies on a page and is not of it */
{
	Info *f = doc.info[p];
	double w[4];
	int a, b;
	Pt *v;
	if(find_any() && f) for(int i = 0; i < hits[p].n; i++) {
		int on = p == hit_page && i == hit_i, n = lines_of(p, hits[p].v[i].a, hits[p].v[i].b, &v);
		for(int j = 0; j < n; j += 2) {
			box_fill(cr, p, v[j].x, v[j].y, v[j+1].x, v[j+1].y, 1, on ? 0.65 : 0.95, on ? 0.2 : 0.45);
			if(on) to_win(p, v[j].x, v[j].y, v[j+1].x, v[j+1].y, w), outline(cr, floor(w[0]) - 2 * lw, floor(w[1]) - 2 * lw, ceil(w[2]) + 4 * lw, ceil(w[3]) + 4 * lw, 2 * lw, &c_err);
		}
		g_free(v);
	}
	if(picked(p, &a, &b)) {
		int n = lines_of(p, a, b, &v);
		for(int j = 0; j < n; j += 2) box_fill(cr, p, v[j].x, v[j].y, v[j+1].x, v[j+1].y, 0.55, 0.83, 1);
		g_free(v);
	}
	for(int i = 0; f && i < f->nfield; i++) {
		const Field *q = &f->field[i];
		if(q->locked || q->type == F_PUSH || q->type == F_SIGN) continue;
		to_win(p, q->b.x0, q->b.y0, q->b.x1, q->b.y1, w);
		cairo_set_source_rgba(cr, c_accent.r, c_accent.g, c_accent.b, 0.16);
		cairo_rectangle(cr, w[0], w[1], w[2], w[3]);
		cairo_fill(cr);
	}
	if(nsel && selp == p && doing != MOVE) {
		double d[2] = { 5 * lw, 4 * lw };
		to_win(p, sbox[0], sbox[1], sbox[2], sbox[3], w);
		cairo_set_dash(cr, d, 2, 0);
		outline(cr, floor(w[0]) - 3 * lw, floor(w[1]) - 3 * lw, ceil(w[2]) + 6 * lw, ceil(w[3]) + 6 * lw, 2 * lw, &c_accent);
		cairo_set_dash(cr, NULL, 0, 0);
	}
}

static void
draw_editor(cairo_t *cr)
{
	double w[4], bw, bh, size, x, y, wd, ht, s = showing ? 1 : pg[ed.page].k;
	if(ed.what == E_FIELD) {
		Field *f = doc.info[ed.page] && ed.index < doc.info[ed.page]->nfield ? &doc.info[ed.page]->field[ed.index] : NULL;
		if(!f) return;
		to_win(ed.page, f->b.x0, f->b.y0, f->b.x1, f->b.y1, w);
		size = f->lines ? 10 * s : fmax(6 * s, fmin(w[3] * 0.72, 14 * s));
		fill_rect(cr, w[0], w[1], w[2], w[3], &c_fg);
		cairo_save(cr);
		cairo_rectangle(cr, w[0], w[1], w[2], w[3]);
		cairo_clip(cr);
		cairo_set_source_rgb(cr, 0, 0, 0);
		edit_draw(cr, &edit, "DejaVu Sans", size, w[0] + 2 * lw, f->lines ? w[1] + 2 * lw : w[1] + (w[3] - size * 1.17) / 2, w[2] - 4 * lw, &bw, &bh);
		cairo_restore(cr);
		outline(cr, w[0] - 2 * lw, w[1] - 2 * lw, w[2] + 4 * lw, w[3] + 4 * lw, 2 * lw, &c_accent);
		memcpy(ed.box, w, sizeof w);
		return;
	}
	to_win(ed.page, ed.at.x, ed.at.y, ed.at.x, ed.at.y, w);
	if(ed.what == E_TEXT) {
		const Mark *m = ed.index >= 0 && ed.index < ink[ed.page].n ? ink[ed.page].v[ed.index] : NULL;
		double tw_, th_, wrap = fmax(20, doc.size[ed.page].w - ed.at.x);
		Color c = rgb_color(m ? m->rgb : colours[colour].rgb);
		size = m ? m->width : sizes[wid];
		text_size(*edit.s->str ? edit.s->str : " ", size, wrap, &tw_, &th_);
		x = w[0], y = w[1];
		fill_rect(cr, x - pad, y - lw, fmax(tw_, 40) * s + 2 * pad, th_ * s + 2 * lw, &c_fg);
		outline(cr, x - pad, y - lw, fmax(tw_, 40) * s + 2 * pad, th_ * s + 2 * lw, lw, &c_accent);
		set_color(cr, &c);
		edit_draw(cr, &edit, "DejaVu Sans", size * s, x, y, wrap * s + 1, &bw, &bh);
		ed.box[0] = x - pad, ed.box[1] = y, ed.box[2] = fmax(tw_, 40) * s + 2 * pad, ed.box[3] = th_ * s;
		return;
	}
	/* a note, in the colours of the program */
	size = line_h * 0.86;
	wd = fmin(52 * char_w, cw - 4 * pad), ht = 12 * row_h;
	x = fmax(cx + pad, fmin(w[0] + NOTE_SIZE * s, cx + cw - wd - pad));
	y = fmax(cy + pad, fmin(w[1] + NOTE_SIZE * s, cy + ch - ht - pad));
	fill_rect(cr, x, y, wd, ht, &c_bg);
	fill_rect(cr, x, y, wd, bar_h, &c_hdr_sel);
	outline(cr, x, y, wd, ht, 2 * lw, &c_accent);
	draw_text(cr, ed.what == E_FOREIGN ? "a note of another program - ESC closes" : "note - ESC closes and keeps", x + 2 * pad, y, wd - 3 * pad, &c_accent);
	cairo_save(cr);
	cairo_rectangle(cr, x + 2 * lw, y + bar_h, wd - 4 * lw, ht - bar_h - 2 * lw);
	cairo_clip(cr);
	set_color(cr, &c_fg);
	{
		static double up;
		PangoRectangle r = { 0 };
		if(edit.l) pango_layout_get_cursor_pos(edit.l, MIN(edit.cur, (int)strlen(pango_layout_get_text(edit.l))), &r, NULL);
		up = fmax(0, (r.y + r.height) / (double)PANGO_SCALE - (ht - bar_h - 4 * pad));
		edit_draw(cr, &edit, "DejaVu Sans Mono", size, x + 2 * pad, y + bar_h + pad - up, wd - 4 * pad, &bw, &bh);
	}
	cairo_restore(cr);
	ed.box[0] = x, ed.box[1] = y, ed.box[2] = wd, ed.box[3] = ht;
}

static void
draw_start(cairo_t *cr)             /* nothing is open: what was read before */
{
	double lh = touch * 0.9, x = cx + 4 * pad, y = cy + 2 * touch, w = cw - 8 * pad;
	draw_icon(cr, ic_qari, x, cy + touch * 0.4, touch * 1.3, &c_accent);
	draw_text(cr, "qari", x + touch * 1.6, cy + touch * 0.55, 0, &c_accent);
	draw_text(cr, "C-x C-f opens a document   F1 lists all commands", x + touch * 1.6, cy + touch * 0.55 + row_h, 0, &c_dim);
	for(int i = 0; i < nrecent && y + lh < cy + ch; i++, y += lh) {
		char s[32];
		double nw;
		hit(x, y, w, lh, "open-recent", recent[i]);
		fill_rect(cr, x, y, w, lw, &c_grid);
		if(hit_is_down(x, y)) fill_rect(cr, x, y, w, lh, &c_hdr_sel);
		snprintf(s, sizeof s, "page %d", recent_at[i].page + 1);
		nw = draw_text(cr, base(recent[i]), x + pad, y + (lh - bar_h) / 2, w * 0.5, &c_fg);
		nw = fmax(nw + 3 * char_w, w * 0.4);
		draw_text(cr, recent[i], x + nw, y + (lh - bar_h) / 2, w - nw - 10 * char_w, &c_dim);
		draw_text(cr, s, x + w - 9 * char_w, y + (lh - bar_h) / 2, 0, &c_dim);
	}
}

static void
draw_live(cairo_t *cr)
{
	cairo_matrix_t m;
	double w[4];
	if((!live && doing != LASSOING && doing != MOVE) || !map_page(inkp, &m)) return;
	cairo_save(cr);
	if(live || doing == MOVE) {
		if(doing == MOVE) {
			to_win(inkp, sbox[0] + mvx, sbox[1] + mvy, sbox[2] + mvx, sbox[3] + mvy, w);
			outline(cr, w[0], w[1], w[2], w[3], lw, &c_accent);
		}
		cairo_transform(cr, &m);
		if(live) cairo_rectangle(cr, 0, 0, doc.size[inkp].w, doc.size[inkp].h), cairo_clip(cr), mark_draw(cr, live, dark, 0);
		else {
			cairo_translate(cr, mvx, mvy);
			for(int i = 0; i < sel_n; i++) if(sel[i] && !IS_WORDS(ink[selp].v[i])) mark_draw(cr, ink[selp].v[i], dark, 0);
		}
	} else if(npts) {
		cairo_save(cr);
		cairo_transform(cr, &m);
		cairo_move_to(cr, pts[0].x, pts[0].y);
		for(int i = 1; i < npts; i++) cairo_line_to(cr, pts[i].x, pts[i].y);
		cairo_restore(cr);
		set_color(cr, &c_accent), cairo_set_line_width(cr, 1.5 * lw), cairo_stroke(cr);
	}
	cairo_restore(cr);
}

static void
draw(cairo_t *cr, double w, double h)
{
	char right[160], state[96];
	double x = 0;
	int num, whole;
	static double was_w, was_h;
	if(showing) {
		find_echo();
		show_draw(cr, w, h);
		plan_now();
		return;
	}
	if(tools_shown) x = draw_tools(cr, bar_h, h - 2 * bar_h);
	if(side && doc.n) {
		double sw = floor(fmin(fmax(36 * char_w, 5 * touch + pad), (w - x) * 0.45));
		draw_side(cr, x, bar_h, sw, h - 2 * bar_h);
		x += sw;
	}
	cx = x, cy = bar_h, cw = fmax(10, w - x), ch = fmax(10, h - 2 * bar_h);
	if(doc.n) {
		if(cw != was_w || ch != was_h) {     /* the same words stay at the top */
			int p = curp, p0 = page_at(cx + cw / 2, cy);
			Pt q = to_page(p0, cx + cw / 2, cy, 0);
			layout();
			if(was_w && !(rot & 3) && fit != FIT_PAGE) sy = pg[p0].y + q.y * pg[p0].k;
			else if(was_w) go_page(p, -1, 0);
			clamp();
			was_w = cw, was_h = ch;
		}
		cairo_save(cr);
		cairo_rectangle(cr, cx, cy, cw, ch);
		cairo_clip(cr);
		for(int i = 0; i < doc.n; i++) {
			double ax = page_x(i), ay = page_y(i);
			if(ay > cy + ch || ay + pg[i].h < cy) continue;
			page_draw(cr, i, pg[i].k, rot, dark, ax, ay);
			if(dark) outline(cr, ax - lw, ay - lw, pg[i].w + 2 * lw, pg[i].h + 2 * lw, lw, &c_grid);
			draw_over(cr, i);
		}
		draw_live(cr);
		if(hover[2]) {
			cairo_new_path(cr);
			cairo_arc(cr, hover[0], hover[1], rub_r * pg[curp].k, 0, 2 * M_PI);
			set_color(cr, &c_err), cairo_set_line_width(cr, lw), cairo_stroke(cr);
		}
		if(ed.what) draw_editor(cr);
		else draw_float(cr);
		bar_draw(cr, BAR);
		cairo_restore(cr);
	} else draw_start(cr);
	if(style_open) draw_style(cr, cx + pad, cy + 2 * pad);

	hit(4 * bar_h, 0, w * 0.4, bar_h * 1.2, "find-file", NULL);
	*state = *right = 0;
	if(doc.n) {
		if(doc.label[curp]) snprintf(state, sizeof state, "page %s (%d/%d)", doc.label[curp], curp + 1, doc.n);
		else snprintf(state, sizeof state, "page %d/%d", curp + 1, doc.n);
		num = find_total(&num, &whole) ? num : 0;
		snprintf(right, sizeof right, "%s%.0f%%", fit == FIT_WIDTH ? "width " : fit == FIT_PAGE ? "page " : "", 100 * pg[curp].k * PT / mm);
	}
	top_bar(cr, w, doc.path ? base(doc.path) : "no document", dirty(), state, right);
	if(th > ch && doc.n) hit(w - bar_zone(), cy, bar_zone(), ch, "", NULL);     /* its upper end, too, is for the bar */
	*right = 0;
	if(find_any() && !find_typing()) { int n = find_total(&num, &whole); snprintf(right, sizeof right, "%d of %d%s found", num, n, whole ? "" : "+"); }
	else if(doc.n && tool_now() != SELECT) {
		if(tool_now() == TEXT) snprintf(right, sizeof right, "%.0f pt", sizes[wid]);
		else if(tool_now() != LASSO && tool_now() != NOTE) snprintf(right, sizeof right, "%.1f mm", tool_now() == RUBBER ? 2 * rub_r / PT : widths[wid] / PT * (tool_now() == MARKER ? 5 : 1));
	}
	find_echo();
	bottom_bar(cr, h - bar_h, w, ed.what ? "type" : nsel || ts.on ? "selected" : tool_names[tool_now()], right);
	plan_now();
}

/* what the thread has to do, the most urgent first */
void
plan_now(void)
{
	want_begin();
	if(doc.n && showing) show_plan();
	else if(doc.n && pg) {
		int calm = now_s() - zoomed > 0.15 && doing != PINCH;
		for(int i = 0; i < doc.n; i++) {
			double ay = page_y(i), ax = page_x(i);
			if(ay > cy + ch || ay + pg[i].h < cy) continue;
			if(calm) want_page(i, pg[i].k, rot, dark, cx - ax, cy - ay, cx + cw - ax, cy + ch - ay);
			want(J_TEXT, i), want(J_INFO, i);
		}
		if(show_letter.page >= 0) want(J_INFO, show_letter.page);
		if(side == S_PAGES) draw_minis(NULL, 0, ch - touch, 1);
		find_want();
		for(int d = 1; calm && d <= 2; d++)          /* the pages around */
			for(int s = 1; s >= -1; s -= 2) {
				int i = curp + s * d * (dual ? 2 : 1);
				if(i < 0 || i >= doc.n || pg[i].w > 1.5 * cw || (double)pg[i].w * pg[i].h > 24e6) continue;
				want_page(i, pg[i].k, rot, dark, 0, 0, 1e6, 1e6);
			}
		if(side == S_MARKS) for(int i = 0, n = 0; i < doc.n && n < 32; i++) if(!doc.info[i]) want(J_INFO, i), want(J_TEXT, i), n++;
	}
	want_end();
}

static void
wake(void)
{
	if(!doc_take()) return;
	if(show_letter.page >= 0 && show_letter.page < doc.n && doc.info[show_letter.page]) go_letter(show_letter.page, show_letter.a, show_letter.b);
	find_come();
	ui_redraw();
	if(showing) ui_screen_redraw();
}

/* --------------------------------------------------------------- the pen */

static void
add_pt(Pt p)
{
	if(npts == ptcap) pts = g_realloc(pts, (ptcap = ptcap * 2 + 256) * sizeof *pts);
	pts[npts++] = p;
}

static void
damage(double x0, double y0, double x1, double y1, double g)
{
	double w[4];
	to_win(inkp, x0 - g, y0 - g, x1 + g, y1 + g, w);
	ui_redraw_rect(w[0] - 2, w[1] - 2, w[2] + 4, w[3] + 4);
	if(showing) ui_screen_redraw();
}

static void
relive(int kind)                     /* the stroke as it is now */
{
	int t = kind == K_MARKER;
	if(live) mark_unref(live);
	live = npts ? mark_new(kind, colours[t ? marker_colour : colour].rgb, widths[wid] * (t ? 5 : 1), pts, npts, NULL) : NULL;
	live_page = inkp;
}

static void
shape(int tool, Pt a, Pt b)
{
	npts = 0;
	a.p = b.p = 0.6f;
	if(tool == LINE) {
		float dx = fabsf(b.x - a.x), dy = fabsf(b.y - a.y);
		if(dy < dx * 0.05f) b.y = a.y;          /* nearly level is level */
		else if(dx < dy * 0.05f) b.x = a.x;
		add_pt(a), add_pt(b);
	} else if(tool == RECT) {
		/* the corners twice, or the curve would round them */
		Pt q[5] = { a, { b.x, a.y, a.p }, b, { a.x, b.y, a.p }, a };
		add_pt(a);
		for(int i = 1; i < 5; i++) add_pt(q[i]), add_pt(q[i]);
	} else
		for(int i = 0; i <= 72; i++) {
			double t = i * M_PI / 36;
			add_pt((Pt){ (float)((a.x + b.x) / 2 + (b.x - a.x) / 2 * cos(t)), (float)((a.y + b.y) / 2 + (b.y - a.y) / 2 * sin(t)), a.p });
		}
}

static void
rub(Pt a, Pt b)
{
	double box[4];
	if(!rubbed) marks_keep(inkp), rubbed = 1;    /* taken back when nothing goes */
	if(marks_rub(inkp, a, b, (float)rub_r, box)) rubbed = 2, tiles_marked(inkp, box), damage(box[0], box[1], box[2], box[3], 1);
}

static void
ring(double x, double y, int on)
{
	double r = (doc.n ? rub_r * pg[curp].k : 0) + 4;
	if(hover[2]) ui_redraw_rect(hover[0] - r, hover[1] - r, 2 * r, 2 * r);
	hover[0] = x, hover[1] = y, hover[2] = on;
	if(on) ui_redraw_rect(x - r, y - r, 2 * r, 2 * r);
}

static int act_tool, was_changed;

/* 1: something has begun */
static int
begin(const Ptr *p, int page, int with)
{
	Pt q = to_page(page, p->x, p->y, p->pressure);
	int out = q.x < 0 || q.y < 0 || q.x > doc.size[page].w || q.y > doc.size[page].h;
	at0 = last = q, act_tool = with;
	npts = 0;
	inkp = page, was_changed = ink_changed;
	if(with == LASSO && nsel && selp == page && q.x >= sbox[0] && q.x <= sbox[2] && q.y >= sbox[1] && q.y <= sbox[3]) { doing = MOVE, mvx = mvy = 0; return 1; }
	if(out) return 0;                            /* beside the page */
	if(with == RUBBER) {
		doing = RUB, rubbed = 0;
		unselect();
		if(!showing) ring(p->x, p->y, 1);
		rub(q, q);
	} else if(with == LASSO) unselect(), doing = LASSOING, add_pt(q);
	else if(with >= LINE && with <= ELLIPSE) unselect(), doing = SHAPE;
	else {
		unselect();
		doing = INK, add_pt(q);
		relive(with == MARKER ? K_MARKER : K_PEN);
		damage(q.x, q.y, q.x, q.y, widths[wid] * 5);
	}
	return 1;
}

static void
move(const Ptr *p)
{
	Pt q = to_page(inkp, p->x, p->y, p->pressure);
	double g = widths[wid] * 5;
	switch(doing) {
	case INK: {
		cairo_matrix_t m;
		double s, x0, y0, x1, y1;
		if(!map_page(inkp, &m)) return;
		s = hypot(m.xx, m.yx);
		/* half a pixel is no news, but a harder press is */
		if(hypot(q.x - last.x, q.y - last.y) * s < 0.7 && fabs(q.p - last.p) < 0.05) return;
		add_pt(q);
		relive(act_tool == MARKER ? K_MARKER : K_PEN);
		x0 = x1 = q.x, y0 = y1 = q.y;
		for(int i = MAX(0, npts - 4); i < npts; i++) x0 = fmin(x0, pts[i].x), x1 = fmax(x1, pts[i].x), y0 = fmin(y0, pts[i].y), y1 = fmax(y1, pts[i].y);
		damage(x0, y0, x1, y1, g);
		break;
	}
	case RUB: if(!showing) ring(p->x, p->y, 1); rub(last, q); break;
	case SHAPE:
		damage(fmin(at0.x, last.x), fmin(at0.y, last.y), fmax(at0.x, last.x), fmax(at0.y, last.y), g);
		shape(act_tool, at0, q);
		relive(K_PEN);
		damage(fmin(at0.x, q.x), fmin(at0.y, q.y), fmax(at0.x, q.x), fmax(at0.y, q.y), g);
		break;
	case LASSOING: add_pt(q); ui_redraw_rect(cx, cy, cw, ch); break;
	case MOVE: mvx = q.x - at0.x, mvy = q.y - at0.y; ui_redraw_rect(cx, cy, cw, ch); break;
	}
	last = q;
}

static void
end(int cancel)
{
	int was = doing;
	doing = IDLE;
	switch(was) {
	case INK: case SHAPE:
		if(live && !cancel && !(was == SHAPE && hypot(last.x - at0.x, last.y - at0.y) < 3)) live->ref++, add_mark(inkp, live);
		if(live) mark_unref(live), live = NULL;
		marked();
		break;
	case RUB: if(rubbed == 1) marks_forget(), ink_changed = was_changed; if(rubbed == 2) marked(); break;
	case LASSOING: if(!cancel && npts > 2) lasso_done(); ui_redraw(); break;
	case MOVE: if(!cancel && (mvx || mvy)) sel_change(moved_one), sel_bounds(); mvx = mvy = 0; ui_redraw(); break;
	}
	npts = 0;
}

/* ---------------------------------------------------------------- pointer */

int
pointer_ink(const Ptr *p, int page)
{
	int pen = p->tool == T_PEN || p->tool == T_ERASER, t = pen ? tool_of(p->tool) : p->tool == T_MOUSE ? mtool : SELECT;
	if(pen) pen_t = p->t;
	if(p->type == P_DOWN && !doing && p->button == 1 && t >= PEN && t <= ELLIPSE) { do_id = p->id; return begin(p, page, t); }
	if(!doing || p->id != do_id) return pen && p->type == P_HOVER;
	if(p->type == P_MOVE) move(p);
	else if(p->type == P_UP || p->type == P_CANCEL) end(p->type == P_CANCEL);
	return 1;
}

static int
mark_at(int p, Pt q, int typed)
{
	float r = (float)(1.2 * mm / pg[p].k);
	for(int i = ink[p].n - 1; i >= 0; i--) if((!typed || !IS_INK(ink[p].v[i])) && mark_hit(ink[p].v[i], q, IS_INK(ink[p].v[i]) ? r : 0)) return i;
	return -1;
}
static int in_box(Box b, Pt q) { return q.x >= b.x0 && q.x <= b.x1 && q.y >= b.y0 && q.y <= b.y1; }
static const Link *link_at(int p, Pt q) { Info *f = doc.info[p]; for(int i = 0; f && i < f->nlink; i++) if(in_box(f->link[i].b, q)) return &f->link[i]; return NULL; }
static int field_at(int p, Pt q) { Info *f = doc.info[p]; for(int i = 0; f && i < f->nfield; i++) if(in_box(f->field[i].b, q)) return i; return -1; }
static int foreign_at(int p, Pt q) { Info *f = doc.info[p]; for(int i = f ? f->nnote - 1 : -1; i >= 0; i--) if(f->note[i].kind && in_box(f->note[i].b, q)) return i; return -1; }

/* a click, or the touch of a finger, that did not move */
static void
click(double x, double y, int finger)
{
	int p = page_at(x, y), i;
	Pt q = to_page(p, x, y, 0);
	const Link *l;
	if(!on_page(p, x, y)) { unselect(); ts.on = 0; ui_redraw(); return; }
	if((i = mark_at(p, q, finger)) >= 0) {
		int again = nsel == 1 && selp == p && i < sel_n && sel[i];
		if(ink[p].v[i]->kind == K_NOTE || (again && !IS_INK(ink[p].v[i]))) edit_mark(p, i);
		else select_mark(p, i);
		return;
	}
	unselect();
	ts.on = 0;
	ui_redraw();
	if((i = field_at(p, q)) >= 0) use_field(p, i);
	else if((l = link_at(p, q))) follow(&l->g);
	else if((i = foreign_at(p, q)) >= 0) {
		Foreign *f = &doc.info[p]->note[i];
		if(f->text && *f->text) editor_start(E_FOREIGN, p, i, (Pt){ f->b.x0, f->b.y0, 0 }, f->text, 1), edit.locked = 1;
		else ui_msg(&c_dim, "%s of another program; the rubber takes it away", f->kind);
	}
}

/* the rubber on something that is not ours */
static void
rub_foreign(int p, Pt q)
{
	int i = foreign_at(p, q);
	Pt z = { 0 };
	if(i < 0) return;
	add_mark(p, mark_new(K_DROP, 0, (float)doc.info[p]->note[i].index, &z, 1, NULL));
	sync_dropped(p);
	ui_msg(&c_warn, "taken away; C-/ brings it back");
}

static void
on_hover(const Ptr *p)
{
	static const void *said;
	int q = page_at(p->x, p->y), t = tool_of(p->tool), what = CUR_ARROW, i;
	const void *now = NULL;
	Pt z;
	if(p->x < cx || p->y < cy || p->y > cy + ch || !doc.n) { ui_cursor(CUR_ARROW); return; }
	if(p->tool == T_PEN || p->tool == T_ERASER) { ui_cursor(CUR_NONE); return; }
	if(t == RUBBER) { ui_cursor(CUR_NONE); return; }
	if(t != SELECT) { ui_cursor(t == TEXT ? CUR_TEXT : CUR_ARROW); return; }
	z = to_page(q, p->x, p->y, 0);
	if(on_page(q, p->x, p->y)) {
		Info *f = doc.info[q];
		const Link *l;
		if((i = mark_at(q, z, 1)) >= 0) {
			what = CUR_HAND, now = ink[q].v[i];
			if(said != now && ink[q].v[i]->text && ink[q].v[i]->kind != K_TEXT) ui_msg(&c_accent, "%s", ink[q].v[i]->text);
		} else if((i = field_at(q, z)) >= 0) what = f->field[i].type == F_TEXT ? CUR_TEXT : CUR_HAND;
		else if((l = link_at(q, z))) {
			what = CUR_HAND, now = l;
			if(said != now) {
				if(l->g.page >= 0) ui_msg(&c_dim, "to page %d", l->g.page + 1);
				else ui_msg(&c_dim, "%s", l->g.uri ? l->g.uri : l->g.file ? l->g.file : l->g.name);
			}
		} else if((i = foreign_at(q, z)) >= 0) {
			now = &f->note[i];
			if(said != now && f->note[i].text && *f->note[i].text) ui_msg(&c_accent, "%s", f->note[i].text);
		} else if(f && (i = nearest(q, z, 0)) >= 0 && z.x > f->box[i].x0 - 4 && z.x < f->box[i].x1 + 4 && z.y > f->box[i].y0 - 2 && z.y < f->box[i].y1 + 2) what = CUR_TEXT;
	}
	said = now;
	ui_cursor(what);
}

static void
side_scroll(double by)
{
	side_y[side] = fmax(0, fmin(side_y[side] + by, side_max));
	ui_redraw();
}

static int
on_slide(double x, double y, double dy)
{
	if(showing || !side || !doc.n || x < side_x || x >= side_x + side_w || y == cy || side_max <= 0) return 0;     /* at cy: the tabs */
	side_scroll(dy);
	return 1;
}

static void
fingers(const Ptr *p)
{
	int i;
	for(i = 0; i < nfing && fing[i].id != p->id; i++) {}
	if(p->type == P_DOWN) {
		if(nfing == 2 || (doing >= INK && doing <= MOVE)) return;
		if(p->t - pen_t < 0.7 && p->t >= pen_t - 0.1) return;      /* the hand that holds the pen */
		if(doing == FLING) ui_tick_every(0.1);
		fing[nfing].id = p->id, fing[nfing].x = p->x, fing[nfing].y = p->y, fing[nfing].t = p->t, nfing++;
		if(nfing == 1) doing = SWIPE, px0 = p->x, py0 = p->y, pxn = 0, vx = vy = 0;
		else {
			doing = PINCH;
			pinch_d = fmax(20, hypot(fing[0].x - fing[1].x, fing[0].y - fing[1].y));
			pinch_k = pg[page_at((fing[0].x + fing[1].x) / 2, (fing[0].y + fing[1].y) / 2)].k;
		}
		return;
	}
	if(i == nfing) return;
	if(p->type == P_MOVE) {
		double dx = p->x - fing[i].x, dy = p->y - fing[i].y, dt = p->t - fing[i].t;
		if(doing == SWIPE) {
			if(hypot(p->x - px0, p->y - py0) > 2 * mm) pxn = 1;       /* it moves */
			if(pxn) {
				scroll_by(-dx, -dy);
				if(dt > 0) vx = 0.6 * vx - 0.4 * dx / dt, vy = 0.6 * vy - 0.4 * dy / dt;
			} else return;
		}
		if(doing == PINCH && nfing == 2) {
			double ox = (fing[0].x + fing[1].x) / 2, oy = (fing[0].y + fing[1].y) / 2, mx, my, d;
			fing[i].x = p->x, fing[i].y = p->y;
			mx = (fing[0].x + fing[1].x) / 2, my = (fing[0].y + fing[1].y) / 2;
			d = hypot(fing[0].x - fing[1].x, fing[0].y - fing[1].y);
			rescale(ox, oy, do_zoom, pinch_k * d / pinch_d);
			scroll_by(ox - mx, oy - my);
		}
		fing[i].x = p->x, fing[i].y = p->y, fing[i].t = p->t;
		return;
	}
	{
		int tap = doing == SWIPE && !pxn && p->type == P_UP, fly = doing == SWIPE && pxn && p->t - fing[i].t < 0.08 && hypot(vx, vy) > 60 * mm;
		memmove(&fing[i], &fing[i+1], (nfing - i - 1) * sizeof *fing), nfing--;
		if(doing == PINCH) doing = PAN;                          /* until the other goes too */
		if(!nfing) doing = IDLE;
		if(tap) click(p->x, p->y, 1);
		else if(fly) doing = FLING, fling_t = now_s(), ui_tick_every(0.012);
	}
}

static void
pointer(const Ptr *p)
{
	int pen = p->tool == T_PEN || p->tool == T_ERASER, t = tool_of(p->tool), q;
	double t1 = now_s();
	Pt z;
	if(showing) { show_pointer(p); return; }
	if(pen) {
		pen_t = p->t;
		if(doing == SWIPE || doing == PINCH || doing == PAN || doing == FLING) nfing = 0, doing = IDLE, ui_tick_every(0.1); /* it was a palm */
	}
	if(p->type == P_DOWN && p->tool != T_TOUCH) {
		if(pen_last != pen) pen_last = pen, ui_redraw();
	}
	if(style_open && p->type == P_DOWN) { style_open = 0; ui_redraw(); return; }
	if(ed.what && p->type == P_DOWN) {
		if(p->x >= ed.box[0] && p->y >= ed.box[1] && p->x < ed.box[0] + ed.box[2] && p->y < ed.box[1] + ed.box[3]) { edit_click(&edit, p->x, p->y); ui_redraw(); return; }
		editor_end(1);
		if(t == TEXT || t == NOTE) return;
	}
	if(p->type == P_DOWN && !doing && (q = bar_at(p->x, p->y)) && (q == SIDE || (p->tool != T_TOUCH && !(pen && ptool != SELECT)))) {
		Bar b = bar_of(q);
		doing = q, do_id = p->id;
		if(q == BAR) hist_keep();
		/* beside it, it comes under the pointer */
		bar_grab = p->y >= b.top && p->y < b.top + b.t ? p->y - b.top : b.t / 2;
		bar_pull(q, p->y);
		return;
	}
	if(doing == BAR || doing == SIDE) {
		if(p->id != do_id) return;
		if(p->type == P_MOVE) bar_pull(doing, p->y);
		else if(p->type == P_UP || p->type == P_CANCEL) doing = IDLE, ui_redraw();
		return;
	}
	if(p->type == P_HOVER && p->tool == T_MOUSE) {
		if((q = bar_at(p->x, p->y)) != bar_hot) bar_hot = q, ui_redraw();
		if(q) { if(hover[2]) ring(p->x, p->y, 0); ui_cursor(CUR_ARROW); return; }
	}
	if(p->type == P_WHEEL && side && doc.n && p->x >= side_x && p->x < side_x + side_w) { side_scroll(p->dy * 3 * touch); return; }
	if(!doc.n) return;
	if(p->tool == T_TOUCH && (!fingers_draw || t == SELECT)) { fingers(p); return; }
	if(doing == FLING && p->type != P_HOVER) doing = IDLE, ui_tick_every(0.1);
	switch(p->type) {
	case P_WHEEL:
		if(p->ctrl) zoom_at(p->x, p->y, pow(1.15, -p->dy));
		else if(p->shift) scroll_by((p->dx + p->dy) * 12 * mm, 0);
		else if(fit == FIT_PAGE && fabs(p->dy) == 1) cmd_turn(p->dy > 0 ? 1 : -1);
		else scroll_by(p->dx * 12 * mm, p->dy * 12 * mm);
		break;
	case P_DOWN:
		if(doing || p->x < cx || p->y < cy || p->x > cx + cw || p->y > cy + ch) return;
		do_id = p->id;
		px0 = pxn = p->x, py0 = pyn = p->y;
		if(p->button != 1) { doing = PAN; return; }
		q = page_at(p->x, p->y);
		z = to_page(q, p->x, p->y, p->pressure);
		if(t == TEXT || t == NOTE) {
			int i = mark_at(q, z, 1);
			if(!on_page(q, p->x, p->y)) return;
			if(i >= 0 && ink[q].v[i]->kind == (t == TEXT ? K_TEXT : K_NOTE)) edit_mark(q, i);
			else {
				if(t == TEXT) z.y -= sizes[wid] * 0.6f;
				editor_start(t == TEXT ? E_TEXT : E_NOTE, q, -1, z, "", 1);
			}
			return;
		}
		if(t != SELECT) { ts.on = 0; begin(p, q, t); return; }
		clicks = t1 - click_t < 0.35 ? clicks % 3 + 1 : 1, click_t = t1;
		{
			int i = mark_at(q, z, 1);
			if(i >= 0 && !IS_WORDS(ink[q].v[i])) {        /* it may be dragged */
				if(clicks == 2) { edit_mark(q, i); return; }
				doing = PRESS;
				return;
			}
		}
		if(clicks == 1 && (field_at(q, z) >= 0 || link_at(q, z) || foreign_at(q, z) >= 0)) { doing = PRESS; return; }
		doing = WORDS;
		if(!p->shift || !ts.on) ts.p0 = q, ts.i0 = nearest(q, z, clicks == 1), ts.on = 0;
		if(ts.i0 < 0) { ts.i0 = 0; if(!doc.text[q]) doing = PRESS; }
		if(clicks > 1) widen(clicks == 3), words_done();
		else if(p->shift && ts.on) ts.p1 = q, ts.i1 = MAX(0, nearest(q, z, 1));
		ui_redraw();
		break;
	case P_MOVE:
		if(p->id != do_id) return;
		if(doing == PAN) scroll_by(pxn - p->x, pyn - p->y), pxn = p->x, pyn = p->y;
		else if(doing == PRESS) {
			int i;
			if(hypot(p->x - px0, p->y - py0) < 1.5 * mm) return;
			q = page_at(px0, py0), z = to_page(q, px0, py0, 0);
			if((i = mark_at(q, z, 1)) >= 0) select_mark(q, i), doing = MOVE, inkp = q, at0 = z, mvx = mvy = 0, move(p);
			else if(nearest(q, z, 1) >= 0) doing = WORDS, ts.p0 = q, ts.i0 = nearest(q, z, 1);
		} else if(doing == WORDS) {
			pxn = p->x, pyn = p->y;
			if(clicks > 1 || hypot(p->x - px0, p->y - py0) < 0.6 * mm) return;
			q = page_at(p->x, p->y);
			ts.p1 = q, ts.i1 = MAX(0, nearest(q, to_page(q, p->x, p->y, 0), 1)), ts.on = 1;
			ui_redraw();
		} else if(doing) move(p);
		break;
	case P_UP: case P_CANCEL:
		if(p->id != do_id) return;
		if(doing == PAN) doing = IDLE;
		else if(doing == PRESS) { doing = IDLE; if(p->type == P_UP) click(p->x, p->y, 0); }
		else if(doing == WORDS) {
			doing = IDLE;
			if(ts.on) words_done();
			else click(p->x, p->y, 0);
		} else if(doing) {
			int nothing = doing == RUB && rubbed == 1;
			end(p->type == P_CANCEL);
			if(nothing) rub_foreign(inkp, at0);
		}
		if(p->tool != T_ERASER && t != RUBBER) ring(p->x, p->y, 0);
		break;
	case P_HOVER:
		if(t == RUBBER) ring(p->x, p->y, p->x > cx && p->y > cy);
		else if(hover[2]) ring(p->x, p->y, 0);
		on_hover(p);
		break;
	}
}

static void
tick(void)
{
	static double tried;
	double t = now_s();
	if(doing == FLING) {
		double dt = fmin(0.05, t - fling_t), was = sy, wasx = sx, f = exp(-3.2 * dt);
		fling_t = t;
		scroll_by(vx * dt, vy * dt);
		vx *= f, vy *= f;
		if(hypot(vx, vy) < 8 * mm || (sy == was && sx == wasx)) doing = IDLE, ui_tick_every(0.1);
		return;
	}
	if(showing) show_tick();
	/* a selection goes on when the pointer is over the edge */
	if(doing == WORDS && clicks == 1 && ts.on && (pyn < cy + 2 * mm || pyn > cy + ch - 2 * mm)) scroll_by(0, pyn < cy + 2 * mm ? -8 * mm : 8 * mm);
	if(zoomed && t - zoomed > 0.15) zoomed = 0, ui_redraw();
	if(hover[2] && !doing && pen_last && t - pen_t > 2) ring(0, 0, 0);
	if(printing > 0) {
		int st;
		if(waitpid(printing, &st, WNOHANG) == printing) {
			printing = 0;
			if(!WIFEXITED(st) || WEXITSTATUS(st)) ui_msg(&c_err, "printing failed");
		}
	}
	/* LaTeX has written it again: wait until it is done, then read it */
	if(doc.path && t - looked > 0.5) {
		struct stat st;
		static off_t size;
		static struct timespec at;
		looked = t;
		if(!stat(doc.path, &st) && st.st_size > 0 && (st.st_mtim.tv_sec != file_st.st_mtim.tv_sec || st.st_mtim.tv_nsec != file_st.st_mtim.tv_nsec || st.st_size != file_st.st_size)) {
			if(st.st_size != size || at.tv_sec != st.st_mtim.tv_sec || at.tv_nsec != st.st_mtim.tv_nsec) size = st.st_size, at = st.st_mtim;
			else if(dirty() || ed.what || doing) { if(t - tried > 30) tried = t, ui_msg(&c_warn, "the file has changed; C-x C-v reads it, and what is not saved is lost"); }
			else {
				char *p = g_strdup(doc.path);
				struct stat keep = st;
				if(open_file(p, NULL)) ui_msg(&c_ok, "the file has changed and is read again");
				else file_st = keep;
				g_free(p);
			}
		}
	}
}

static int may_quit(void) { if(ed.what) editor_end(1); return sure("leaves all the same"); }

static void
finish(void)
{
	if(showing) show_stop();
	recent_keep();
}

static Cmd all[G_N_ELEMENTS(cmds) + G_N_ELEMENTS(hidden)];
static UiApp me = { .name = "qari", .title = "qari", .version = VERSION, .cmds = cmds, .keys = keys, .hints = hints, .icon = ic_qari, .draw = draw, .pointer = pointer,
	.tick = tick, .wake = wake, .quit = finish, .may_quit = may_quit, .key = on_key, .drop = on_drop, .slide = on_slide };

static void
settings(void)
{
	const char *s;
	if((s = ui_resource("fit"))) fit = !strcmp(s, "page") ? FIT_PAGE : FIT_WIDTH;
	if((s = ui_resource("black"))) dark = !strcasecmp(s, "true");
	if((s = ui_resource("tools"))) tools_shown = strcasecmp(s, "false") != 0;
	if((s = ui_resource("pane"))) side = !strcmp(s, "contents") ? S_TOC : !strcmp(s, "pages") ? S_PAGES : S_NONE;
	if((s = ui_resource("talk")) && g_ascii_strtod(s, NULL) > 0) accept_length(s);
}

/* without a window: draw until nothing more comes */
static void
settle(const char *png, int w, int h)
{
	for(int i = 0; i < 100; i++) {
		ui_shot("/dev/null", w, h);
		doc_settle();
		if(!doc_take()) break;
		if(show_letter.page >= 0 && doc.info[show_letter.page]) go_letter(show_letter.page, show_letter.a, show_letter.b);
		find_come();
	}
	if(png) ui_shot(png, w, h);
}

#include "selftest.h"

static void
usage(FILE *f)
{
	fputs("usage: qari [options] [file.pdf]\n"
	      "  -p, --page N        begin at a page, by its number or name\n"
	      "  -s, --search WORDS  begin where they are found\n"
	      "  -P, --present       begin with the slides\n"
	      "      --present-on SCREEN  only the slides, on that screen, as xrandr names it\n"
	      "  -f, --fullscreen    begin on the whole screen\n"
	      "  -e, --eval COMMAND  run a command as M-x does; may be repeated\n"
	      "  -b, --batch         no window: run the commands and leave\n"
	      "      --shot FILE     a picture of the window; implies --batch\n"
	      "      --size WxH, --dpi N  for the picture\n"
	      "      --selftest, --version, --help\n", f);
}

int
main(int argc, char **argv)
{
	static const struct option lo[] = {
		{ "page", 1, 0, 'p' }, { "search", 1, 0, 's' }, { "present", 0, 0, 'P' }, { "fullscreen", 0, 0, 'f' }, { "eval", 1, 0, 'e' }, { "batch", 0, 0, 'b' },
		{ "shot", 1, 0, 1 }, { "size", 1, 0, 2 }, { "dpi", 1, 0, 3 }, { "selftest", 0, 0, 4 }, { "present-on", 1, 0, 5 }, { "version", 0, 0, 'V' }, { "help", 0, 0, 'h' }, { 0 }
	};
	const char *page = NULL, *words = NULL, *shot = NULL, *slides = NULL, *ev[64];
	int c, nev = 0, present = 0, whole = 0, batch = 0, w = 1920, h = 1200, bad = 0;
	double res = 192;
	while((c = getopt_long(argc, argv, "p:s:Pfe:bVh", lo, NULL)) != -1) switch(c) {
		case 'p': page = optarg; break;
		case 's': words = optarg; break;
		case 'P': present = 1; break;
		case 'f': whole = 1; break;
		case 'e': if(nev < 64) ev[nev++] = optarg; break;
		case 'b': batch = 1; break;
		case 1: shot = optarg, batch = 1; break;
		case 2: if(sscanf(optarg, "%dx%d", &w, &h) != 2 || w < 100 || h < 100 || w > 20000 || h > 20000) { usage(stderr); return 2; } break;
		case 3: res = atof(optarg); if(res < 30 || res > 1200) { usage(stderr); return 2; } break;
		case 4: return selftest();
		case 5: slides = optarg; break;
		case 'V': puts("qari " VERSION); return 0;
		case 'h': usage(stdout); return 0;
		default: usage(stderr); return 2;
	}
	memcpy(all, cmds, sizeof cmds);
	memcpy(all + G_N_ELEMENTS(cmds) - 1, hidden, sizeof hidden);
	me.cmds = all;
	if(batch) ui_headless(&me, res);
	else if(!ui_open(&me, whole)) { fprintf(stderr, "qari: no X display\n"); return 1; }
	else settings();
	recent_read();
	if(argc > optind && !open_file(argv[optind], NULL) && batch) bad = 1;
	if(argc > optind + 1) for(int i = optind + 1; i < argc; i++) { char *a[] = { "/proc/self/exe", argv[i], NULL }; if(!batch) run(a); }
	if(batch) settle(NULL, w, h);
	if(page) accept_goto(page);
	if(words) keep_x = sx, keep_y = sy, find_for(words, 0);
	if(slides || present) ui_settled();     /* which screen it is on is known only then */
	if(slides) accept_screen(slides);
	else if(present) cmd_show(0);
	for(int i = 0; i < nev; i++) {
		if(!ui_command(ev[i])) fprintf(stderr, "qari: %s: no such command\n", ev[i]), bad = 1;
		if(batch) settle(NULL, w, h);
	}
	if(batch) {
		if(shot) settle(shot, w, h);
		return bad;
	}
	ui_run();
	return 0;
}
