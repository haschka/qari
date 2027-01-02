/*
 * show.c - the pages as slides.
 *
 * With two screens the projector has the slide, and the window has the slide,
 * the next one, the clock and what is left of the talk. The window keeps the
 * keyboard; a pen writes on the slide for everybody. With one screen the
 * slide fills it, and p shows what the speaker would see. Pages twice as wide
 * as a slide are taken for those of beamer with the notes on the right half.
 *
 * Or there is no speaker: the window itself goes to a screen and fills it with
 * the slide, and the other screens are left as they are, for a video call say.
 *
 * MIT License.
 */
#include "app.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

int showing;

static UiMon mons[16];
static int nmon, own, proj = -1;        /* the monitors of the window and of the slides */
static int cur, black, notes, view, was_full;
static int plain;                       /* no speaker, whatever screens there are */
static int away;                        /* the window was taken from its place, */
static UiMon home, place0;              /* on this monitor, and there */
static int seen = -1;                   /* what the projector has: it changes when the next is painted */
static double t0, length;               /* seconds; length 0: none */
static struct { int on; double x, y; } dot;       /* parts of the slide */
static double here[4], ahead[4], all[4], bw, bh;            /* where the slides are, in the window */
static double press_x, press_y, press_t, blink;
static int pressed_, moved;
static char clock_seen[16];

static int alone(void) { return proj < 0 && !view; }
static double part(void) { return notes ? 0.5 : 1; }

/* how a page, or its left or right half, sits in a box */
static double
place(int page, int right, const double b[4], double *x, double *y, double *w, double *h)
{
	double pw = rot & 1 ? doc.size[page].h : doc.size[page].w, ph = rot & 1 ? doc.size[page].w : doc.size[page].h, k;
	k = fmin(b[2] / (pw * part()), b[3] / ph);
	*w = pw * k * part(), *h = ph * k;
	*x = floor(b[0] + (b[2] - *w) / 2), *y = floor(b[1] + (b[3] - *h) / 2);
	if(right) *x -= floor(*w);
	return k;
}

static void
slide(cairo_t *cr, int page, int right, const double b[4], int marks)
{
	double x, y, w, h, k = place(page, right, b, &x, &y, &w, &h);
	cairo_save(cr);
	cairo_rectangle(cr, right ? x + floor(w) : x, y, w, h);
	cairo_clip(cr);
	page_draw(cr, page, k, rot, dark, x, y);
	if(marks && live && live_page == page) {
		cairo_matrix_t m;
		cairo_translate(cr, x, y);
		page_matrix(&m, page, k, rot);
		cairo_transform(cr, &m);
		mark_draw(cr, live, dark, 0);
	}
	cairo_restore(cr);
	if(marks && dot.on && !right) {
		cairo_arc(cr, x + dot.x * w, y + dot.y * h, h / 90, 0, 2 * M_PI);
		cairo_set_source_rgba(cr, 1, 0.1, 0.1, 0.35), cairo_fill(cr);
		cairo_arc(cr, x + dot.x * w, y + dot.y * h, h / 160, 0, 2 * M_PI);
		cairo_set_source_rgb(cr, 1, 0.15, 0.15), cairo_fill(cr);
	}
}

static void
project(cairo_t *cr, double w, double h)
{
	double b[4] = { 0, 0, w, h }, x, y, sw, sh;
	fill_rect(cr, 0, 0, w, h, &c_bg);
	if(black) return;
	/* the old slide stays until the new one is there as a whole */
	if(seen != cur && (seen < 0 || seen >= doc.n || page_ready(cur, place(cur, 0, b, &x, &y, &sw, &sh), rot, dark))) seen = cur;
	slide(cr, seen, 0, b, 1);
}

/* --------------------------------------------------------------- commands */

static void
refresh(void)
{
	ui_redraw();
	ui_screen_redraw();
}

static void
turn(int by)
{
	if(cur + by >= doc.n) {
		if(black) show_stop();
		else black = 1, refresh();              /* the end is black, and one more leaves */
		return;
	}
	if(black) { black = 0; if(by > 0) { refresh(); return; } }
	if(cur + by < 0) return;
	cur += by, dot.on = 0;
	go_page(cur, -1, 0);
	refresh();
}

static void on_press(int button) { if(button == 1 || button == 5) turn(1); else if(button == 3 || button == 4) turn(-1); }

static void
screens(void)
{
	nmon = ui_monitors(mons, 16);
	own = ui_monitor();
	if(proj >= nmon || proj == own) proj = -1;
	for(int i = 0; i < nmon && proj < 0; i++) if(i != own) proj = i;
	ui_screen(proj >= 0 ? &mons[proj] : NULL, project, on_press);
}

static void
begin(int page)
{
	double w = doc.size[page].w, h = doc.size[page].h;
	plain = away = 0;
	showing = 1, cur = page, black = view = 0, proj = -1, seen = -1, dot.on = 0, *clock_seen = 0;
	notes = !(rot & 1) && w / h > 2.4;
	t0 = now_s();
	was_full = ui_is_fullscreen();
	nmon = ui_monitors(mons, 16);
	home = mons[ui_monitor()];
	ui_where(&place0);
}

void
show_start(int page)
{
	if(!doc.n) return;
	begin(page);
	screens();
	ui_fullscreen(1);
	refresh();
}

/* also while there is a speaker, who leaves then; the clock goes on */
void
show_only(int page, const UiMon *m)
{
	if(!doc.n) return;
	if(!showing) begin(page);
	away = 1;
	plain = 1, view = 0, proj = -1, seen = -1;
	ui_screen(NULL, NULL, NULL);
	ui_move_to(m);
	ui_fullscreen(1);
	refresh();
}

void
show_go(int page)
{
	cur = page, black = dot.on = 0;
	refresh();
}

void
show_stop(void)
{
	int e = (int)(now_s() - t0);
	if(!showing) return;
	showing = 0, dot.on = 0;
	ui_screen(NULL, NULL, NULL);
	if(away && was_full) ui_move_to(&home);
	ui_fullscreen(was_full);
	if(away && !was_full) ui_place(&place0);
	ui_msg(&c_dim, "the show took %02d:%02d", e / 60, e % 60);
	go_page(cur, -1, 0);
	ui_redraw();
}

/* the file was written again while it is shown */
void
show_reset(int pages)
{
	if(cur >= pages) cur = pages - 1;
	seen = -1;
	refresh();
}

void
show_length(double minutes)
{
	length = minutes * 60;
	if(length > 0) ui_msg(&c_ok, "the talk takes %d:%02d", (int)minutes, (int)round(length) % 60);
	else ui_msg(&c_dim, "the talk takes as long as it takes");
}

static void
switch_screens(void)
{
	int o = own;
	if(plain) {
		nmon = ui_monitors(mons, 16);
		if(nmon > 1) show_only(cur, &mons[(ui_monitor() + 1) % nmon]);
		return;
	}
	if(proj < 0) { ui_msg(&c_dim, "there is one screen"); return; }
	if(nmon == 2) {
		ui_move_to(&mons[proj]);
		own = proj, proj = o;
	} else do proj = (proj + 1) % nmon; while(proj == own);
	ui_screen(&mons[proj], project, on_press);
	ui_msg(&c_ok, "%s has the slides, %s the speaker", mons[proj].name, mons[own].name);
	refresh();
}

int
show_key(const char *k)
{
	static const char *const next[] = { "<right>", "<down>", "<next>", "RET", "SPC", "C-n", "C-f", "C-v", "n", NULL };
	static const char *const prev[] = { "<left>", "<up>", "<prior>", "DEL", "C-p", "C-b", "M-v", NULL };
	static const char *const pass[] = { "M-x", "C-x", "C-c", "C-h", "C-/", "C-_", "C-z", "<f1>", "<f11>", "g", "+", "-", "", NULL };
	for(int i = 0; next[i]; i++) if(!strcmp(k, next[i])) { turn(1); return 1; }
	for(int i = 0; prev[i]; i++) if(!strcmp(k, prev[i])) { turn(-1); return 1; }
	for(int i = 0; pass[i]; i++) if(!strcmp(k, pass[i])) return 0;
	if(!strcmp(k, "ESC") || !strcmp(k, "q") || !strcmp(k, "C-g") || !strcmp(k, "<f5>")) show_stop();
	else if(!strcmp(k, "b") || !strcmp(k, ".")) black = !black;
	else if(!strcmp(k, "r")) t0 = now_s();
	else if(!strcmp(k, "h")) notes = !notes, seen = -1;
	else if(!strcmp(k, "<home>") || !strcmp(k, "M-<")) cur = 0, black = 0;
	else if(!strcmp(k, "<end>") || !strcmp(k, "M->")) cur = doc.n - 1, black = 0;
	else if(!strcmp(k, "m") || (!strcmp(k, "p") && proj >= 0)) switch_screens();
	else if(!strcmp(k, "p")) view = !view;
	refresh();
	return 1;
}

/* ------------------------------------------------------------------- draw */

static void
big(cairo_t *cr, const char *s, double x, double y, double f, const Color *c)
{
	cairo_save(cr);
	cairo_translate(cr, x, y);
	cairo_scale(cr, f, f);
	draw_text(cr, s, 0, 0, 0, c);
	cairo_restore(cr);
}

void
show_draw(cairo_t *cr, double w, double h)
{
	double left, rx, rw, y, f, nh, e = now_s() - t0;
	int next = cur + 1 < doc.n ? cur + 1 : cur;
	char s[96];
	bw = w, bh = h;
	if(alone()) {
		all[0] = all[1] = 0, all[2] = w, all[3] = h;
		project(cr, w, h);
		if(ui_asking()) bottom_bar(cr, h - bar_h, w, NULL, NULL);      /* nobody types blindly */
		return;
	}
	h -= bar_h;
	left = floor(w * (notes ? 0.55 : 0.62));
	/* with notes they are what the speaker reads, and the slide is on the right */
	here[0] = pad, here[1] = pad, here[2] = left - 2 * pad, here[3] = h - 2 * pad;
	rx = left + pad, rw = w - rx - pad;
	nh = floor(fmin(h * (notes ? 0.3 : 0.4), rw * 0.75));
	if(notes) {
		slide(cr, cur, 1, here, 0);
		here[0] = rx, here[1] = pad, here[2] = rw, here[3] = nh;
	}
	slide(cr, cur, 0, here, 1);
	if(black) {
		double x, yy, sw, sh;
		Color v = { 0, 0, 0, 0.7 };
		place(cur, 0, here, &x, &yy, &sw, &sh);
		fill_rect(cr, x, yy, sw, sh, &v);
		draw_centred(cr, cur == doc.n - 1 ? "black - the end, once more leaves" : "black", x, yy, sw, sh, &c_err);
	}
	y = pad + (notes ? nh + pad : 0);
	draw_text(cr, next == cur ? "this is the last" : "next", rx, y, rw, &c_dim);
	y += bar_h;
	ahead[0] = rx, ahead[1] = y, ahead[2] = rw, ahead[3] = nh;
	if(next != cur) slide(cr, next, 0, ahead, 0);
	else outline(cr, rx, y, rw, nh, lw, &c_grid);
	y += nh + 2 * pad;
	f = fmax(1, fmin(5, rw / (char_w * 7)));
	snprintf(clock_seen, sizeof clock_seen, "%02d:%02d", (int)(e / 60), (int)e % 60);
	big(cr, clock_seen, rx, y, f, &c_fg);
	y += bar_h * f;
	if(length > 0) {
		double r = length - e, a = fabs(r);
		snprintf(s, sizeof s, "%s%02d:%02d left", r < 0 ? "-" : "", (int)(a / 60), (int)a % 60);
		big(cr, s, rx, y, 2, r < 0 ? &c_err : r < 60 ? &c_warn : &c_ok);
		y += 2 * bar_h;
		fill_rect(cr, rx, y, rw, 2 * lw, &c_grid);
		fill_rect(cr, rx, y, rw * fmin(1, e / length), 2 * lw, r < 0 ? &c_err : r < 60 ? &c_warn : &c_accent);
		y += bar_h;
	}
	snprintf(s, sizeof s, "%d / %d", cur + 1, doc.n);
	big(cr, s, rx, y, 2, &c_accent);
	y += 2.5 * bar_h;
	{
		static const char *const help[] = { "SPC click  next     DEL right click  back     g  go to", "hold the button: a red dot     a pen writes",
			"b black   r clock at 0   h notes on the right half", "m the other screen   C-c l length of the talk   ESC leaves", NULL };
		for(int i = 0; help[i] && y < h - bar_h; i++, y += row_h) draw_text(cr, help[i], rx, y, rw, &c_dim);
	}
	if(proj >= 0) snprintf(s, sizeof s, "slides on %s %dx%d", mons[proj].name, mons[proj].w, mons[proj].h);
	else snprintf(s, sizeof s, "one screen, p shows the slide");
	bottom_bar(cr, h, w, "show", s);
}

void
show_plan(void)
{
	double x, y, w, h, k, p[4] = { 0, 0, 0, 0 };
	int next = cur + 1 < doc.n ? cur + 1 : cur;
	if(proj >= 0) p[2] = mons[proj].w, p[3] = mons[proj].h;
	else p[2] = bw, p[3] = bh;
	if(p[2] < 1) return;
	k = place(cur, 0, p, &x, &y, &w, &h);
	want_page(cur, k, rot, dark, 0, 0, 1e6, 1e6);
	if(!alone()) {
		if(here[2] > 0) want_page(cur, place(cur, 0, here, &x, &y, &w, &h), rot, dark, 0, 0, 1e6, 1e6);
		if(notes) {
			double b[4] = { pad, pad, floor(bw * 0.55) - 2 * pad, bh - bar_h - 2 * pad };
			want_page(cur, place(cur, 1, b, &x, &y, &w, &h), rot, dark, 0, 0, 1e6, 1e6);
		}
		if(ahead[2] > 0) want_page(next, place(next, 0, ahead, &x, &y, &w, &h), rot, dark, 0, 0, 1e6, 1e6);
	}
	/* what comes next is painted before it is asked for */
	want_page(next, place(next, 0, p, &x, &y, &w, &h), rot, dark, 0, 0, 1e6, 1e6);
	if(cur) want_page(cur - 1, place(cur - 1, 0, p, &x, &y, &w, &h), rot, dark, 0, 0, 1e6, 1e6);
	if(seen != cur) ui_screen_redraw();
}

int
show_map(int page, cairo_matrix_t *m)
{
	cairo_matrix_t t;
	double x, y, w, h, k;
	if(page != cur) return 0;
	k = place(page, 0, alone() ? all : here, &x, &y, &w, &h);
	page_matrix(m, page, k, rot);
	cairo_matrix_init_translate(&t, x, y);
	cairo_matrix_multiply(m, m, &t);
	return 1;
}

void
show_pointer(const Ptr *p)
{
	double x, y, w, h;
	if(p->type == P_WHEEL) {
		static double sum;
		sum += p->dy;
		if(fabs(sum) >= 1) turn(sum > 0 ? 1 : -1), sum = 0;
		return;
	}
	if(p->tool != T_TOUCH) blink = now_s();
	if(!black && pointer_ink(p, cur)) { ui_screen_redraw(); return; }
	place(cur, 0, alone() ? all : here, &x, &y, &w, &h);
	if(p->type == P_DOWN) {
		if(p->button == 3) { turn(-1); return; }
		pressed_ = 1, moved = 0, press_x = p->x, press_y = p->y, press_t = p->t;
	} else if(p->type == P_MOVE && pressed_) {
		if(hypot(p->x - press_x, p->y - press_y) > 1.5 * mm) moved = 1;
		if(moved && p->tool == T_MOUSE) dot.on = 1, dot.x = (p->x - x) / w, dot.y = (p->y - y) / h, refresh();
	} else if(p->type == P_UP && pressed_) {
		double dx = p->x - press_x;
		pressed_ = 0;
		if(dot.on) { dot.on = 0; refresh(); return; }
		if(p->tool == T_TOUCH) {
			if(fabs(dx) > 10 * mm) turn(dx < 0 ? 1 : -1);
			else if(!moved) turn(press_x < bw / 4 ? -1 : 1);
		} else if(!moved) turn(1);
	} else if(p->type == P_CANCEL) pressed_ = 0;
}

void
show_tick(void)
{
	static double awake;
	double t = now_s(), e = t - t0;
	char s[16];
	ui_cursor(t - blink < 2 && !dot.on ? CUR_ARROW : CUR_NONE);
	if(t - awake > 50) awake = t, ui_awake();
	snprintf(s, sizeof s, "%02d:%02d", (int)(e / 60), (int)e % 60);
	if(!alone() && strcmp(s, clock_seen)) ui_redraw();
}
