/*
 * ui.c - see ui.h. The frame of qalam and obscura, with a clipboard, wheels
 * that scroll by less than a line, and a second window for a projector. One window, one back buffer; a draw is clipped to what
 * has changed and only that reaches the screen, which is what lets ink
 * follow a pen.
 *
 * MIT License.
 */
#define _GNU_SOURCE
#include "ui.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <time.h>
#include <unistd.h>

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xresource.h>
#include <X11/Xutil.h>
#include <X11/extensions/XInput2.h>
#include <X11/extensions/Xrandr.h>
#include <X11/cursorfont.h>
#include <X11/keysym.h>
#include <cairo-xlib.h>
#include <pango/pangocairo.h>

#define FONT "DejaVu Sans Mono 8"

#define RGB(h) { ((h) >> 16 & 0xff) / 255.0, ((h) >> 8 & 0xff) / 255.0, ((h) & 0xff) / 255.0, 1 }
const Color
	c_bg      = RGB(0x000000), c_bg2     = RGB(0x101010), c_hdr_sel = RGB(0x0f2a38),
	c_region  = RGB(0x245a75), c_fg      = RGB(0xffffff), c_text    = RGB(0xe6e6e6),
	c_dim     = RGB(0x7a7a7a), c_grid    = RGB(0x1c1c1c), c_accent  = RGB(0x66ccff),
	c_warn    = RGB(0xffff66), c_err     = RGB(0xff6666), c_ok      = RGB(0x66ff66),
	c_magenta = RGB(0xcc66ff);

double line_h = 13, char_w = 7, pad = 3, row_h = 16, bar_h = 19, lw = 1, touch = 34, mm = 3.78;

static const UiApp *app;
static Display *dpy;
static Window win;
static Atom wm_delete, wm_protocols, net_state, net_full, net_maxv, net_maxh, net_frame, a_clip, a_utf8, a_targets, a_paste;
static XIM xim;
static XIC xic;
static XrmDatabase xrdb;
static int xi_op, focused, running, fullscreen, maximized;
static int win_w = 1200, win_h = 800;
static double dpi = 96, scale = 1;       /* C-x C-= and C-x C-- */
static int wake_fd[2] = { -1, -1 };
static double period = 0.1;             /* between two ticks */
int ui_by = -1;

static cairo_surface_t *back, *front;
static struct { Window win; int w, h, dirty; cairo_surface_t *back, *front; void (*draw)(cairo_t *, double, double); void (*press)(int); } screen;
static PangoLayout *layout;
static struct { double x0, y0, x1, y1; } dmg;

static char message[512];
static Color msg_color;
static double msg_time;

static char pending[128];      /* a prefix typed so far */
static int describing;
static int help_on;
static double help_y, help_total;

double
now_s(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* ---------------------------------------------------------------- damage */

void
ui_redraw(void)
{
	dmg.x0 = dmg.y0 = 0, dmg.x1 = win_w, dmg.y1 = win_h;
}

void
ui_redraw_rect(double x, double y, double w, double h)
{
	double x1 = ceil(x + w), y1 = ceil(y + h);
	x = fmax(0, floor(x)), y = fmax(0, floor(y));
	x1 = fmin(x1, win_w), y1 = fmin(y1, win_h);
	if(x >= x1 || y >= y1) return;
	if(dmg.x1 <= dmg.x0) { dmg.x0 = x, dmg.y0 = y, dmg.x1 = x1, dmg.y1 = y1; return; }
	dmg.x0 = fmin(dmg.x0, x), dmg.y0 = fmin(dmg.y0, y);
	dmg.x1 = fmax(dmg.x1, x1), dmg.y1 = fmax(dmg.y1, y1);
}

int
ui_visible(cairo_t *cr, double x, double y, double w, double h)
{
	double x0, y0, x1, y1;
	cairo_clip_extents(cr, &x0, &y0, &x1, &y1);
	return x < x1 && y < y1 && x + w > x0 && y + h > y0;
}

void
ui_wake(void)
{
	char c = 1;
	if(wake_fd[1] >= 0 && write(wake_fd[1], &c, 1) < 0) {} /* full: it wakes anyway */
}

/* --------------------------------------------------------------- drawing */

void set_color(cairo_t *cr, const Color *c) { cairo_set_source_rgba(cr, c->r, c->g, c->b, c->a); }

void
fill_rect(cairo_t *cr, double x, double y, double w, double h, const Color *c)
{
	set_color(cr, c);
	cairo_rectangle(cr, x, y, w, h);
	cairo_fill(cr);
}

void
outline(cairo_t *cr, double x, double y, double w, double h, double t, const Color *c)
{
	set_color(cr, c);
	cairo_set_line_width(cr, t);
	cairo_rectangle(cr, x + t / 2, y + t / 2, w - t, h - t);
	cairo_stroke(cr);
}

static void
setup_fonts(void)
{
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, 1, 1);
	cairo_t *cr = cairo_create(s);
	PangoFontDescription *fd = pango_font_description_from_string(FONT);
	PangoContext *pc;
	PangoFontMetrics *fm;
	if(layout) g_object_unref(layout);
	layout = pango_cairo_create_layout(cr);
	pc = pango_layout_get_context(layout);
	pango_cairo_context_set_resolution(pc, dpi * scale);
	pango_layout_context_changed(layout);
	pango_layout_set_font_description(layout, fd);
	pango_layout_set_single_paragraph_mode(layout, TRUE);
	fm = pango_context_get_metrics(pc, fd, NULL);
	line_h = ceil((pango_font_metrics_get_ascent(fm) + pango_font_metrics_get_descent(fm)) / (double)PANGO_SCALE);
	char_w = pango_font_metrics_get_approximate_digit_width(fm) / (double)PANGO_SCALE;
	pango_font_metrics_unref(fm);
	pango_font_description_free(fd);
	cairo_destroy(cr);
	cairo_surface_destroy(s);
	pad = round(line_h / 4);
	row_h = line_h + pad;
	bar_h = row_h + pad;
	lw = fmax(1, round(dpi / 96));
	mm = dpi / 25.4;
	touch = round(9 * mm);
}

static double
layout_text(cairo_t *cr, const char *s, double w)
{
	int pw, ph;
	pango_cairo_update_layout(cr, layout);
	pango_cairo_context_set_resolution(pango_layout_get_context(layout), dpi * scale);
	pango_layout_set_text(layout, s, -1);
	pango_layout_set_width(layout, w > 0 ? (int)(w * PANGO_SCALE) : -1);
	pango_layout_set_ellipsize(layout, w > 0 ? PANGO_ELLIPSIZE_END : PANGO_ELLIPSIZE_NONE);
	pango_layout_get_size(layout, &pw, &ph);
	return pw / (double)PANGO_SCALE;
}

double text_w(cairo_t *cr, const char *s) { return layout_text(cr, s, 0); }

/* s in a row of bar_h whose top is y, at most w wide (0: no limit) */
double
draw_text(cairo_t *cr, const char *s, double x, double y, double w, const Color *c)
{
	double r;
	if(w < 0) return 0;
	r = layout_text(cr, s, 0);
	if(w > 0 && r > w) r = layout_text(cr, s, w);
	if(!ui_visible(cr, x, y, r + 1, bar_h)) return r;
	set_color(cr, c);
	cairo_move_to(cr, x, y + floor((bar_h - line_h) / 2));
	pango_cairo_show_layout(cr, layout);
	return r;
}

void
draw_centred(cairo_t *cr, const char *s, double x, double y, double w, double h, const Color *c)
{
	double tw = fmin(text_w(cr, s), w);
	draw_text(cr, s, floor(x + (w - tw) / 2), floor(y + (h - bar_h) / 2), w, c);
}

double
chip(cairo_t *cr, const char *s, double x, double y, double h, const Color *fg, const Color *bg)
{
	double w = text_w(cr, s) + 2 * pad;
	fill_rect(cr, x, y, w, h, bg);
	draw_text(cr, s, x + pad, y + (h - bar_h) / 2, 0, fg);
	return w;
}

/* arrows out of the corners, and back into them */
static void
corners(cairo_t *cr, double tip, double arm)
{
	for(int i = 0; i < 4; i++) {
		double sx = i & 1 ? 1 : -1, sy = i & 2 ? 1 : -1;
		cairo_move_to(cr, 12 + sx * arm, 12 + sy * tip);
		cairo_line_to(cr, 12 + sx * tip, 12 + sy * tip);
		cairo_line_to(cr, 12 + sx * tip, 12 + sy * arm);
	}
}
static void ic_whole_screen(cairo_t *cr) { corners(cr, 8, 3); }
static void ic_window(cairo_t *cr) { corners(cr, 3, 8); }

/* the chip, what the window shows, " *" while unsaved, details, numbers; the
 * corners on the right are for fingers, which have no F11 */
void
top_bar(cairo_t *cr, double w, const char *thing, int dirty, const char *detail, const char *right)
{
	double x, rw, cw = 2 * bar_h;
	hit(w - cw, 0, cw, bar_h * 1.4, "toggle-fullscreen", NULL);
	if(!ui_visible(cr, 0, 0, w, bar_h)) return;
	fill_rect(cr, 0, 0, w, bar_h, &c_bg);
	draw_icon(cr, fullscreen ? ic_window : ic_whole_screen, w - (cw + line_h) / 2, (bar_h - line_h) / 2, line_h, &c_dim);
	w -= cw;
	x = focused || !dpy ? chip(cr, app->name, 0, 0, bar_h - lw, &c_bg, &c_accent)
	                    : chip(cr, app->name, 0, 0, bar_h - lw, &c_fg, &c_bg);
	x += pad;
	rw = right && *right ? fmin(text_w(cr, right), w / 2) + 2 * pad : 0;
	if(rw > 0) draw_text(cr, right, w - rw + pad, 0, rw, &c_dim);
	if(thing) x += draw_text(cr, thing, x, 0, w - x - rw - 3 * pad, &c_fg);
	if(dirty) x += draw_text(cr, " *", x, 0, 0, &c_warn);
	if(detail) draw_text(cr, detail, x + 2 * pad, 0, w - x - 3 * pad - rw, &c_dim);
	fill_rect(cr, 0, bar_h - lw, w + cw, lw, focused || !dpy ? &c_accent : &c_fg);
}

void
draw_icon(cairo_t *cr, IconFn fn, double x, double y, double size, const Color *c)
{
	if(!ui_visible(cr, x, y, size, size)) return;
	cairo_save(cr);
	cairo_translate(cr, x, y);
	cairo_scale(cr, size / 24, size / 24);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	for(int pass = 0; pass < 2; pass++) {
		cairo_new_path(cr);
		fn(cr);
		cairo_set_source_rgba(cr, c->r, c->g, c->b, c->a * (pass ? 1 : 0.22));
		cairo_set_line_width(cr, pass ? 1.8 : 5);
		cairo_stroke(cr);
	}
	cairo_restore(cr);
}

/* ---------------------------------------------------------------- buttons */

typedef struct { double x, y, w, h; char cmd[40], arg[PATH_MAX]; } Hit;
static Hit hits[512], pressed;
static int nhits, press_on, press_id;

void
hit(double x, double y, double w, double h, const char *cmd, const char *arg)
{
	Hit *k = &hits[nhits];
	if(nhits == (int)(sizeof hits / sizeof *hits)) return;
	k->x = x, k->y = y, k->w = w, k->h = h;
	snprintf(k->cmd, sizeof k->cmd, "%s", cmd);
	snprintf(k->arg, sizeof k->arg, "%s", arg ? arg : "");
	nhits++;
}

int hit_is_down(double x, double y) { return press_on && pressed.x == x && pressed.y == y; }

void
button(cairo_t *cr, double x, double y, double s, IconFn fn, const Color *c, int on, const char *cmd)
{
	double in = round(s * 0.2);
	int down;
	hit(x, y, s, s, cmd, NULL);
	if(!ui_visible(cr, x, y, s, s)) return;
	down = hit_is_down(x, y);
	if(on || down) {
		fill_rect(cr, x + lw, y + lw, s - 2 * lw, s - 2 * lw, down ? &c_region : &c_hdr_sel);
		outline(cr, x + lw, y + lw, s - 2 * lw, s - 2 * lw, lw, &c_accent);
	}
	draw_icon(cr, fn, x + in, y + in, s - 2 * in, c);
}

/* later hits lie on top of earlier ones */
static const Hit *
hit_at(double x, double y)
{
	for(int i = nhits; i--;)
		if(x >= hits[i].x && y >= hits[i].y && x < hits[i].x + hits[i].w && y < hits[i].y + hits[i].h)
			return &hits[i];
	return NULL;
}

/* --------------------------------------------------------------- messages */

void
ui_msg(const Color *c, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(message, sizeof message, fmt, ap);
	va_end(ap);
	msg_color = *c;
	msg_time = now_s();
	if(!dpy) fprintf(stderr, "%s: %s\n", app->name, message);
	ui_redraw();
}

/* ------------------------------------------------------------- minibuffer */

typedef struct { char *name, *note; } Cand;
static struct {
	int on, cur, sel;           /* sel: the candidate chosen, -1 none */
	int secret;
	char label[64], buf[PATH_MAX];
	CompleteFn complete;
	AcceptFn accept;
} pr;
static Cand *cand;
static int ncand, candcap;
static char killed[PATH_MAX];

static void
cand_add(const char *name, const char *note)
{
	if(ncand == candcap) {
		Cand *n = realloc(cand, (candcap = candcap * 2 + 32) * sizeof *cand);
		if(!n) return;
		cand = n;
	}
	cand[ncand].name = strdup(name);
	cand[ncand++].note = strdup(note ? note : "");
}

static void cmd_complete(const char *text, void (*add)(const char *, const char *));

static void
prompt_refresh(void)
{
	while(ncand) free(cand[--ncand].name), free(cand[ncand].note);
	pr.sel = -1;
	if(pr.complete) pr.complete(pr.buf, cand_add);
	if(pr.complete == cmd_complete && ncand) pr.sel = 0;
	ui_redraw();
}

void
ui_ask(const char *label, const char *init, CompleteFn complete, AcceptFn accept)
{
	snprintf(pr.label, sizeof pr.label, "%s", label);
	snprintf(pr.buf, sizeof pr.buf, "%s", init ? init : "");
	pr.cur = (int)strlen(pr.buf);
	pr.complete = complete;
	pr.accept = accept;
	pr.on = 1, pr.secret = 0;
	prompt_refresh();
}

void ui_secret(void) { pr.secret = 1; }
int  ui_asking(void) { return pr.on; }

static struct { const char *label, *text, *hint; int cur; } echo;
void ui_echo(const char *label, const char *text, int cur, const char *hint) { echo.label = label, echo.text = text, echo.cur = cur, echo.hint = hint; }

static void
prompt_accept(void)
{
	char val[PATH_MAX];
	snprintf(val, sizeof val, "%s", pr.sel >= 0 && pr.sel < ncand ? cand[pr.sel].name : pr.buf);
	pr.on = 0;
	ui_redraw();
	if(pr.accept) pr.accept(val);
}

static int file_cmp(const void *a, const void *b) { return strcmp(((const Cand *)a)->name, ((const Cand *)b)->name); }

static void
list_files(const char *text, int dirs, void (*add)(const char *, const char *))
{
	char dir[PATH_MAX], full[2 * PATH_MAX];
	const char *base = strrchr(text, '/');
	DIR *d;
	struct dirent *e;
	int first = ncand;
	base = base ? base + 1 : text;
	snprintf(dir, sizeof dir, "%.*s", (int)(base - text), text);
	if(!(d = opendir(*dir ? dir : "."))) return;
	while((e = readdir(d))) {
		struct stat st;
		if(*e->d_name == '.' || strncmp(e->d_name, base, strlen(base))) continue;
		snprintf(full, sizeof full, "%s%s", dir, e->d_name);
		if(stat(full, &st) || (dirs && !S_ISDIR(st.st_mode))) continue;
		if(S_ISDIR(st.st_mode)) strncat(full, "/", sizeof full - strlen(full) - 1);
		add(full, S_ISDIR(st.st_mode) ? "directory" : "");
	}
	closedir(d);
	if(ncand > first) qsort(cand + first, ncand - first, sizeof *cand, file_cmp);
}

void ui_files(const char *text, void (*add)(const char *, const char *)) { list_files(text, 0, add); }

/* a finger goes through directories with this: those that end in / are gone
 * into, the first of the list is the one that is meant */
void
ui_dirs(const char *text, void (*add)(const char *, const char *))
{
	size_t n = strlen(text);
	if(*text == '/' && text[n-1] == '/') {
		char p[PATH_MAX];
		snprintf(p, sizeof p, "%s", text);
		while(n > 1 && p[n-1] == '/') p[--n] = 0;
		add(p, "use this directory");
		if(n > 1) *(strrchr(p, '/') + 1) = 0, add(p, "up");
	}
	list_files(text, 1, add);
}

static int u8prev(const char *s, int i) { while(i > 0 && ((unsigned char)s[--i] & 0xc0) == 0x80) {} return i; }
static int u8next(const char *s, int i) { if(s[i]) for(i++; ((unsigned char)s[i] & 0xc0) == 0x80;) i++; return i; }

static void
prompt_cut(int from, int to, int keep)
{
	if(from >= to) return;
	if(keep) snprintf(killed, sizeof killed, "%.*s", to - from, pr.buf + from);
	memmove(pr.buf + from, pr.buf + to, strlen(pr.buf + to) + 1);
	pr.cur = from;
	prompt_refresh();
}

static void
prompt_insert(const char *s)
{
	size_t n = strlen(s), l = strlen(pr.buf);
	if(l + n + 1 > sizeof pr.buf) return;
	memmove(pr.buf + pr.cur + n, pr.buf + pr.cur, l - pr.cur + 1);
	memcpy(pr.buf + pr.cur, s, n);
	pr.cur += (int)n;
	prompt_refresh();
}

static void
prompt_paste(const char *s)
{
	char b[1024];
	snprintf(b, sizeof b, "%.*s", (int)strcspn(s, "\r\n"), s);
	if(pr.on) prompt_insert(b);
}

static void
prompt_key(const char *k, const char *text)
{
	int len = (int)strlen(pr.buf);
	if(!strcmp(k, "RET")) prompt_accept();
	else if(!strcmp(k, "C-g") || !strcmp(k, "ESC")) pr.on = 0;
	else if(!strcmp(k, "TAB")) {
		size_t n = ncand ? strlen(cand[0].name) : 0;
		for(int i = 1; i < ncand; i++)
			for(size_t j = 0; j < n; j++) if(cand[i].name[j] != cand[0].name[j]) n = j;
		if(ncand && n > strlen(pr.buf) && n < sizeof pr.buf) {
			snprintf(pr.buf, sizeof pr.buf, "%.*s", (int)n, cand[0].name);
			pr.cur = (int)strlen(pr.buf);
			prompt_refresh();
		}
	}
	else if(!strcmp(k, "C-n") || !strcmp(k, "<down>")) pr.sel = pr.sel + 1 < ncand ? pr.sel + 1 : pr.sel;
	else if(!strcmp(k, "C-p") || !strcmp(k, "<up>")) pr.sel = pr.sel >= 0 ? pr.sel - 1 : -1;
	else if(!strcmp(k, "C-a") || !strcmp(k, "<home>")) pr.cur = 0;
	else if(!strcmp(k, "C-e") || !strcmp(k, "<end>")) pr.cur = len;
	else if(!strcmp(k, "C-b") || !strcmp(k, "<left>")) pr.cur = u8prev(pr.buf, pr.cur);
	else if(!strcmp(k, "C-f") || !strcmp(k, "<right>")) pr.cur = u8next(pr.buf, pr.cur);
	else if(!strcmp(k, "C-d") || !strcmp(k, "<delete>")) prompt_cut(pr.cur, u8next(pr.buf, pr.cur), 0);
	else if(!strcmp(k, "DEL")) prompt_cut(u8prev(pr.buf, pr.cur), pr.cur, 0);
	else if(!strcmp(k, "C-k")) prompt_cut(pr.cur, len, 1);
	else if(!strcmp(k, "C-u")) prompt_cut(0, pr.cur, 1);
	else if(!strcmp(k, "C-y")) { if(*killed) prompt_insert(killed); else ui_paste(0, prompt_paste); }
	else if(!strcmp(k, "M-DEL") || !strcmp(k, "C-w")) {
		int i = pr.cur;
		while(i > 0 && !isalnum((unsigned char)pr.buf[i - 1])) i--;
		while(i > 0 && isalnum((unsigned char)pr.buf[i - 1])) i--;
		prompt_cut(i, pr.cur, 1);
	}
	else if((unsigned char)*text >= 0x20 && *text != 0x7f) prompt_insert(text);
	ui_redraw();
}

/* the keys of a command, as many as fit */
static void
keys_of(const char *cmd, char *out, size_t n)
{
	*out = 0;
	for(const Key *k = app->keys; k->seq; k++)
		if(!strcmp(k->cmd, cmd) && strlen(out) + strlen(k->seq) + 5 < n)
			snprintf(out + strlen(out), n - strlen(out), "%s%s", *out ? " \302\267 " : "", k->seq);
}

/* the chip says the state, the middle the last message, the right numbers */
void
bottom_bar(cairo_t *cr, double y, double w, const char *state, const char *right)
{
	double x = pad, rw = 0;
	if(pr.on) {
		double cx, lh = touch * 0.8, y0;
		int n = (int)(y * 0.6 / lh), top;
		if(n > ncand) n = ncand;
		top = pr.sel >= n ? pr.sel - n + 1 : 0;
		y0 = y - n * lh;
		if(n) {
			fill_rect(cr, 0, y0 - lw, w, n * lh + lw, &c_bg);
			fill_rect(cr, 0, y0 - lw, w, lw, &c_grid);
		}
		for(int i = 0; i < n; i++) {
			const Cand *k = &cand[top + i];
			double ry = y0 + i * lh, ty = ry + (lh - bar_h) / 2, col = 24 * char_w, kw = 0;
			int on = top + i == pr.sel;
			if(on) fill_rect(cr, 0, ry, w, lh, &c_hdr_sel);
			if(pr.complete == cmd_complete) {
				char ks[64];
				keys_of(k->name, ks, sizeof ks);
				kw = text_w(cr, ks) + 2 * pad;
				draw_text(cr, ks, w - kw, ty, 0, &c_dim);
			}
			col = fmax(col, text_w(cr, k->name) + 4 * pad);
			if(!*k->note) col = w - pad;
			draw_text(cr, k->name, 2 * pad, ty, col - 3 * pad, on ? &c_accent : &c_fg);
			draw_text(cr, k->note, col, ty, w - col - kw - 2 * pad, &c_dim);
			hit(0, ry, w, lh, "prompt-choose", k->name);
		}
		fill_rect(cr, 0, y, w, bar_h, &c_bg);
		fill_rect(cr, 0, y, w, lw, &c_grid);
		{
			const char *hint = pr.complete ? "TAB completes   C-n C-p choose   RET runs   C-g quits" : "RET sets   C-g quits";
			rw = text_w(cr, hint) + 2 * pad;
			if(rw < w / 2) draw_text(cr, hint, w - rw, y, 0, &c_dim);
			else rw = 0;
		}
		x = chip(cr, pr.label, 0, y + lw, bar_h - lw, &c_accent, &c_hdr_sel) + pad;
		{
			char b[PATH_MAX];
			snprintf(b, sizeof b, "%s", pr.buf);
			if(pr.secret) memset(b, '*', strlen(b));
			draw_text(cr, b, x, y, w - x - pad - rw, &c_fg);
			b[pr.cur] = 0;
			cx = *b ? text_w(cr, b) : 0;
		}
		fill_rect(cr, x + cx, y + pad, lw, bar_h - 2 * pad, &c_accent);
		return;
	}
	if(*pending) {
		/* what may follow the prefix, in columns above the bar */
		size_t pn = strlen(pending);
		double cw = 34 * char_w, x1 = pad;
		int cols = (int)fmax(1, floor(w / cw)), n = 0, rows, i = 0;
		for(const Key *k = app->keys; k->seq; k++) n += !strncmp(k->seq, pending, pn) && k->seq[pn] == ' ';
		rows = (n + cols - 1) / cols;
		fill_rect(cr, 0, y - rows * row_h - lw, w, rows * row_h + lw, &c_bg);
		fill_rect(cr, 0, y - rows * row_h - lw, w, lw, &c_accent);
		for(const Key *k = app->keys; k->seq; k++) {
			double ry, kw;
			if(strncmp(k->seq, pending, pn) || k->seq[pn] != ' ') continue;
			ry = y - (rows - i % rows) * row_h - pad / 2, x1 = pad + (i / rows) * cw;
			kw = draw_text(cr, k->seq + pn + 1, x1, ry, 0, &c_accent);
			draw_text(cr, k->cmd, x1 + fmax(kw + char_w, 6 * char_w), ry, 27 * char_w, &c_text);
			i++;
		}
	}
	if(!echo.label) hit(0, y, w * 0.4, touch, "help", NULL);
	if(!ui_visible(cr, 0, y, w, bar_h)) return;
	fill_rect(cr, 0, y, w, bar_h, &c_bg);
	fill_rect(cr, 0, y, w, lw, &c_grid);
	if(state && *state) x = chip(cr, state, 0, y + lw, bar_h - lw, &c_accent, &c_hdr_sel) + pad;
	if(right && *right) {
		rw = fmin(text_w(cr, right), w / 2) + 2 * pad;
		draw_text(cr, right, w - rw + pad, y, rw, &c_dim);
	}
	if(echo.label && !*pending) {
		char b[1024];
		double cx;
		snprintf(b, sizeof b, "%.*s", echo.cur, echo.text);
		cx = *b ? text_w(cr, b) : 0;
		draw_text(cr, echo.text, x, y, w - x - rw, &c_fg);
		fill_rect(cr, x + cx, y + pad, lw, bar_h - 2 * pad, &c_accent);
		cx = x + text_w(cr, echo.text) + 3 * char_w;
		if(echo.hint) draw_text(cr, echo.hint, cx, y, w - cx - rw, &c_dim);
		return;
	}
	if(*pending || describing) {
		char b[128];
		snprintf(b, sizeof b, "%s%s%s", describing ? "describe key: " : "", pending, *pending ? "-" : "");
		draw_text(cr, b, x, y, w - x - rw, &c_accent);
	} else if(*message && now_s() - msg_time < 8)
		draw_text(cr, message, x, y, w - x - rw, &msg_color);
	else
		draw_text(cr, "F1 help   M-x any command", x, y, w - x - rw, &c_dim);
}

/* --------------------------------------------------------------- commands */

static void
cmd_complete(const char *text, void (*add)(const char *, const char *))
{
	for(int pass = 0; pass < 2; pass++)
		for(const Cmd *c = app->cmds; c->name; c++) {
			const char *at = strstr(c->name, text);
			if(at && (at == c->name) == !pass) add(c->name, c->doc);
		}
}

static void do_mx(const char *t) { if(!ui_command(t)) ui_msg(&c_err, "%s: no such command", t); }

static void
do_describe(const char *t)
{
	for(const Cmd *c = app->cmds; c->name; c++)
		if(!strcmp(c->name, t)) { ui_msg(&c_accent, "%s - %s", c->name, c->doc); return; }
	ui_msg(&c_err, "%s: no such command", t);
}

static void
read_state(void)
{
	Atom t;
	int f, on = 0, large = 0;
	unsigned long n = 0, left;
	unsigned char *d = NULL;
	if(XGetWindowProperty(dpy, win, net_state, 0, 64, False, XA_ATOM, &t, &f, &n, &left, &d) == Success && d)
		for(unsigned long i = 0; f == 32 && i < n; i++) on |= ((Atom *)d)[i] == net_full, large |= ((Atom *)d)[i] == net_maxv || ((Atom *)d)[i] == net_maxh;
	if(d) XFree(d);
	maximized = large;
	if(on != fullscreen) fullscreen = on, ui_redraw();
}

static void
ask_state(int on, Atom a, Atom b)
{
	XEvent e = { 0 };
	e.xclient.type = ClientMessage;
	e.xclient.window = win;
	e.xclient.message_type = net_state;
	e.xclient.format = 32;
	e.xclient.data.l[0] = on;
	e.xclient.data.l[1] = (long)a;
	e.xclient.data.l[2] = (long)b;
	e.xclient.data.l[3] = 1;
	XSendEvent(dpy, DefaultRootWindow(dpy), False, SubstructureNotifyMask | SubstructureRedirectMask, &e);
}

static void
set_fullscreen(int on)
{
	fullscreen = on;
	if(dpy) ask_state(on, net_full, None);
}

int
ui_command(const char *line)
{
	char name[64];
	const char *arg = strchr(line, ' ');
	int n = arg ? (int)(arg - line) : (int)strlen(line);
	snprintf(name, sizeof name, "%.*s", n, line);
	while(arg && *arg == ' ') arg++;
	if(!strcmp(name, "prompt-choose")) {
		if(!pr.on) return 1;
		snprintf(pr.buf, sizeof pr.buf, "%s", arg ? arg : "");
		pr.cur = n = (int)strlen(pr.buf);
		if(n && pr.buf[n - 1] == '/') prompt_refresh(); /* a directory: go on inside */
		else pr.sel = -1, prompt_accept();
		return 1;
	}
	if(!strcmp(name, "execute-extended-command")) ui_ask("M-x", "", cmd_complete, do_mx);
	else if(!strcmp(name, "describe-function")) ui_ask("describe", "", cmd_complete, do_describe);
	else if(!strcmp(name, "describe-key")) describing = 1;
	else if(!strcmp(name, "help")) help_on = !help_on, help_y = 0;
	else if(!strcmp(name, "toggle-fullscreen")) set_fullscreen(!fullscreen);
	else if(!strcmp(name, "text-scale-increase")) scale = fmin(3, scale * 1.1), setup_fonts();
	else if(!strcmp(name, "text-scale-decrease")) scale = fmax(0.5, scale / 1.1), setup_fonts();
	else if(!strcmp(name, "text-scale-reset")) scale = 1, setup_fonts();
	else if(!strcmp(name, "quit")) { if(!app->may_quit || app->may_quit()) ui_quit(); }
	else {
		const Cmd *c;
		for(c = app->cmds; c->name && strcmp(c->name, name); c++) {}
		if(!c->name) return 0;
		if(!c->fn) return 1;
		c->fn(c->arg);
		/* the command asked for something, and here it is */
		if(arg && *arg && pr.on) {
			snprintf(pr.buf, sizeof pr.buf, "%s", arg);
			pr.sel = -1;
			prompt_accept();
		}
	}
	ui_redraw();
	return 1;
}

void
ui_quit(void)
{
	running = 0;
}

static const char *
special_name(KeySym ks)
{
	static char fk[8];
	switch(ks) {
	case XK_Return: case XK_KP_Enter: return "RET";
	case XK_Tab: return "TAB";
	case XK_ISO_Left_Tab: return "<backtab>";
	case XK_Escape: return "ESC";
	case XK_BackSpace: return "DEL";
	case XK_space: return "SPC";
	case XK_Delete: return "<delete>";
	case XK_Left: return "<left>";
	case XK_Right: return "<right>";
	case XK_Up: return "<up>";
	case XK_Down: return "<down>";
	case XK_Prior: return "<prior>";
	case XK_Next: return "<next>";
	case XK_Home: return "<home>";
	case XK_End: return "<end>";
	}
	if(ks >= XK_F1 && ks <= XK_F12) { snprintf(fk, sizeof fk, "<f%d>", (int)(ks - XK_F1 + 1)); return fk; }
	return NULL;
}

/* one key by its emacs name; text is what it types */
static void
key(const char *k, const char *text)
{
	char seq[sizeof pending + 40];
	const Key *b;
	int prefix = 0;
	ui_by = -1;
	if(pr.on) { prompt_key(k, text); return; }
	if(!*pending && !describing && !help_on && app->key && app->key(k, text)) { ui_redraw(); return; }
	if(!strcmp(k, "C-g") || !strcmp(k, "ESC")) {
		if(*pending || describing || help_on) {
			*pending = 0, describing = help_on = 0;
			ui_redraw();
			return;
		}
	}
	/* the help is for reading: a key turns its pages or closes it, and never
	 * does something unseen to what is behind it */
	if(help_on && !*pending && !describing) {
		static const char *const down[] = { "<next>", "C-v", "SPC", "<down>", "C-n", "n" }, *const up[] = { "<prior>", "M-v", "DEL", "<up>", "C-p", "p" };
		static const char *const go_on[] = { "C-h", "C-x", "C-c", "M-x" };
		double end = fmax(0, help_total - win_h + 2 * bar_h);
		for(int i = 0; i < 6; i++) {
			double by = i < 3 ? win_h - 2 * bar_h - 2 * touch : 2 * touch;
			if(!strcmp(k, down[i])) { help_y = fmin(help_y + by, end); ui_redraw(); return; }
			if(!strcmp(k, up[i])) { help_y = fmax(0, help_y - by); ui_redraw(); return; }
		}
		if(!strcmp(k, "<home>") || !strcmp(k, "M-<")) { help_y = 0; ui_redraw(); return; }
		if(!strcmp(k, "<end>") || !strcmp(k, "M->")) { help_y = end; ui_redraw(); return; }
		help_on = 0;
		ui_redraw();
		for(size_t i = 0; i < sizeof go_on / sizeof *go_on; i++) help_on |= !strcmp(k, go_on[i]);
		if(!help_on) return;
		help_on = 0;
	}
	snprintf(seq, sizeof seq, "%s%s%s", pending, *pending ? " " : "", k);
	*pending = 0;
	for(b = app->keys; b->seq; b++) {
		size_t n = strlen(seq);
		if(!strcmp(b->seq, seq)) break;
		if(!strncmp(b->seq, seq, n) && b->seq[n] == ' ') prefix = 1;
	}
	if(!b->seq && prefix) { snprintf(pending, sizeof pending, "%.*s", (int)sizeof pending - 1, seq); ui_redraw(); return; }
	if(describing) {
		describing = 0;
		if(b->seq) ui_msg(&c_accent, "%s runs %s", seq, b->cmd);
		else ui_msg(&c_dim, "%s is undefined", seq);
		return;
	}
	if(b->seq) ui_command(b->cmd);
	else ui_msg(&c_dim, "%s is undefined", seq);
}

void ui_press(const char *k) { key(k, ""); }
int ui_helping(void) { return help_on; }

static void
on_key(XKeyEvent *e)
{
	XKeyEvent k = *e;
	char text[64] = "", junk[16], name[48];
	KeySym ks = NoSymbol;
	const char *nm;
	int ctrl = !!(e->state & ControlMask), meta = !!(e->state & (Mod1Mask | Mod4Mask)), n = 0;
	Status st;
	if(xic) n = Xutf8LookupString(xic, e, text, sizeof text - 1, &ks, &st);
	else n = XLookupString(e, text, sizeof text - 1, &ks, NULL);
	text[n > 0 && n < (int)sizeof text ? n : 0] = 0;
	k.state &= ~(ControlMask | Mod1Mask | Mod4Mask);
	XLookupString(&k, junk, sizeof junk, &ks, NULL);
	if(ks == NoSymbol || IsModifierKey(ks) || ks == XK_ISO_Level3_Shift || ks == XK_Mode_switch) {
		if(*text && pr.on) prompt_key("", text);
		else if(*text && app->key) app->key("", text);   /* composed: an accent, another script */
		return;
	}
	nm = special_name(ks);
	if(!nm && ks > 0x20 && ks < 0x7f) snprintf(junk, sizeof junk, "%c", (char)ks), nm = junk;
	if(!nm) nm = XKeysymToString(ks);
	snprintf(name, sizeof name, "%s%s%.40s", ctrl ? "C-" : "", meta ? "M-" : "", nm ? nm : "");
	key(name, ctrl || meta ? "" : text);
}

/* ------------------------------------------------------------------- help */

static void
ic_close(cairo_t *cr)
{
	cairo_move_to(cr, 6, 6), cairo_line_to(cr, 18, 18);
	cairo_move_to(cr, 18, 6), cairo_line_to(cr, 6, 18);
}

static void
draw_help(cairo_t *cr, double w, double h)
{
	double y = bar_h + touch + pad - help_y, kc = 20 * char_w, lh = touch * 0.62;
	fill_rect(cr, 0, bar_h, w, h - 2 * bar_h, &c_bg);
	cairo_save(cr);
	cairo_rectangle(cr, 0, bar_h, w, h - 2 * bar_h);
	cairo_clip(cr);
	nhits = 0;
	for(const char *const *s = app->hints; s && *s; s++, y += row_h) draw_text(cr, *s, 2 * pad, y, w - 4 * pad, &c_text);
	y += row_h / 2;
	for(const Cmd *c = app->cmds; c->name; c++, y += lh) {
		char ks[24];
		keys_of(c->name, ks, sizeof ks);
		if(y > h || y < -lh) continue;
		fill_rect(cr, 2 * pad, y - (lh - bar_h) / 2, w - 4 * pad, lw, &c_grid);
		draw_text(cr, ks, 2 * pad, y, kc, &c_accent);
		draw_text(cr, c->name, 2 * pad + kc, y, 28 * char_w, &c_text);
		draw_text(cr, c->doc, 2 * pad + kc + 29 * char_w, y, w - kc - 29 * char_w - 4 * pad, &c_dim);
		hit(0, y - (lh - bar_h) / 2, w, lh, "help-run", c->name);
	}
	help_total = y + help_y;
	/* its head stays, with the way out */
	fill_rect(cr, 0, bar_h, w, touch, &c_bg);
	draw_text(cr, "help", 2 * pad, bar_h + (touch - bar_h) / 2, 0, &c_accent);
	draw_text(cr, "ESC, q or F1 closes   SPC DEL scroll   a click runs the command   C-h k says what a key does", 2 * pad + 6 * char_w, bar_h + (touch - bar_h) / 2, w - touch - 8 * char_w - 3 * pad, &c_dim);
	hit(0, bar_h, w - touch, touch, "help", NULL);
	button(cr, w - touch - pad, bar_h, touch, ic_close, &c_accent, 0, "help");
	fill_rect(cr, 0, bar_h + touch - lw, w, lw, &c_accent);
	cairo_restore(cr);
}

/* ------------------------------------------------------------------- draw */

static void
paint(cairo_t *cr)
{
	nhits = 0;
	fill_rect(cr, 0, 0, win_w, win_h, &c_bg);
	app->draw(cr, win_w, win_h);
	if(help_on) {
		draw_help(cr, win_w, win_h);
		hit(win_w - 2 * bar_h, 0, 2 * bar_h, bar_h * 1.4, "help", NULL);
		hit(0, win_h - bar_h * 1.4, win_w, bar_h * 1.4, "help", NULL);
	}
}

static void
flush(void)
{
	double x = dmg.x0, y = dmg.y0, w = dmg.x1 - dmg.x0, h = dmg.y1 - dmg.y0;
	cairo_t *cr;
	if(w <= 0 || h <= 0) return;
	if(!back || cairo_image_surface_get_width(back) != win_w || cairo_image_surface_get_height(back) != win_h) {
		if(back) cairo_surface_destroy(back);
		back = cairo_image_surface_create(CAIRO_FORMAT_RGB24, win_w, win_h);
		cairo_xlib_surface_set_size(front, win_w, win_h);
		x = y = 0, w = win_w, h = win_h;
	}
	dmg.x0 = dmg.x1 = dmg.y0 = dmg.y1 = 0;
	cr = cairo_create(back);
	cairo_rectangle(cr, x, y, w, h);
	cairo_clip(cr);
	paint(cr);
	cairo_destroy(cr);
	cr = cairo_create(front);
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_surface(cr, back, 0, 0);
	cairo_rectangle(cr, x, y, w, h);
	cairo_fill(cr);
	cairo_destroy(cr);
	cairo_surface_flush(front);
	XFlush(dpy);
}

void
ui_shot(const char *png, int w, int h)
{
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
	cairo_t *cr = cairo_create(s);
	win_w = w, win_h = h;
	paint(cr);
	cairo_destroy(cr);
	if(cairo_surface_write_to_png(s, png)) fprintf(stderr, "%s: cannot write %s\n", app->name, png);
	cairo_surface_destroy(s);
}

/* ---------------------------------------------------------------- pointer */

typedef struct { int id, tool, axis, sx, sy; double min, max, last, ix, iy, vx, vy; } Dev;  /* sx, sy: the axes that scroll */
static Dev devs[64];
static int ndevs;

/* the pen and its eraser are devices of their own; one with a pressure axis
 * is a pen, and an eraser says so in its type or its name */
static void
query_devices(void)
{
	int n;
	XIDeviceInfo *in = XIQueryDevice(dpy, XIAllDevices, &n);
	Atom pr1 = XInternAtom(dpy, "Abs Pressure", False), ty = XInternAtom(dpy, "Wacom Tool Type", False);
	Atom er = XInternAtom(dpy, "ERASER", False);
	ndevs = 0;
	for(int i = 0; in && i < n && ndevs < 64; i++) {
		Dev *d = &devs[ndevs];
		Atom rt;
		int fmt;
		unsigned long cnt, left;
		unsigned char *data = NULL;
		if(in[i].use != XISlavePointer && in[i].use != XIFloatingSlave) continue;
		d->id = in[i].deviceid, d->tool = T_MOUSE, d->axis = d->sx = d->sy = -1, d->last = 0;
		for(int j = 0; j < in[i].num_classes; j++) {
			XIValuatorClassInfo *v = (XIValuatorClassInfo *)in[i].classes[j];
			if(v->type == XIValuatorClass && v->label == pr1) d->axis = v->number, d->min = v->min, d->max = v->max, d->tool = T_PEN;
		}
		for(int j = 0; j < in[i].num_classes; j++) {
			XIScrollClassInfo *c = (XIScrollClassInfo *)in[i].classes[j];
			if(c->type != XIScrollClass || !c->increment) continue;
			if(c->scroll_type == XIScrollTypeVertical) d->sy = c->number, d->iy = c->increment;
			else d->sx = c->number, d->ix = c->increment;
		}
		for(int j = 0; j < in[i].num_classes; j++) {     /* where they stand now */
			XIValuatorClassInfo *v = (XIValuatorClassInfo *)in[i].classes[j];
			if(v->type != XIValuatorClass) continue;
			if(v->number == d->sy) d->vy = v->value;
			if(v->number == d->sx) d->vx = v->value;
		}
		if(d->tool == T_PEN) {
			if(strcasestr(in[i].name, "eraser")) d->tool = T_ERASER;
			if(!XIGetProperty(dpy, d->id, ty, 0, 1, False, XA_ATOM, &rt, &fmt, &cnt, &left, &data) && data && cnt == 1 && fmt == 32)
				if((Atom)*(unsigned int *)data == er || *(Atom *)data == er) d->tool = T_ERASER;
			if(data) XFree(data);
		}
		ndevs++;
	}
	if(in) XIFreeDeviceInfo(in);
}

static double help_from, help_grab;
static int help_drag, slid;

void
ui_feed(const Ptr *p)
{
	const Hit *k = NULL;
	if(p->type == P_DOWN) ui_by = p->tool;
	if(p->type == P_DOWN && p->button == 1 && !press_on && (k = hit_at(p->x, p->y)) && *k->cmd) {     /* no command: it is for the program */
		pressed = *k, press_on = 1, press_id = p->id;
		help_drag = slid = 0, help_from = p->y, help_grab = help_y;
		ui_redraw();
		return;
	}
	if(press_on && p->id == press_id && (p->type == P_MOVE || p->type == P_UP || p->type == P_CANCEL)) {
		int in = p->x >= pressed.x && p->y >= pressed.y && p->x < pressed.x + pressed.w && p->y < pressed.y + pressed.h;
		if(help_on && fabs(p->y - help_from) > 2 * mm) help_drag = 1;
		if(help_drag && p->type == P_MOVE)
			help_y = fmax(0, fmin(help_grab + help_from - p->y, help_total - win_h + 2 * bar_h)), ui_redraw();
		/* a list is pulled by its rows, with a finger or the mouse */
		if(p->type == P_MOVE && !help_on && app->slide && (slid || fabs(p->y - help_from) > 2 * mm) && app->slide(pressed.x, pressed.y, help_from - p->y))
			slid = 1, help_from = p->y, ui_redraw();
		if(p->type == P_MOVE) return;
		press_on = 0;
		ui_redraw();
		if(p->type == P_UP && in && !help_drag && !slid) {
			char line[PATH_MAX + 48];
			if(!strcmp(pressed.cmd, "help-run")) { help_on = 0; snprintf(line, sizeof line, "%s", pressed.arg); }
			else snprintf(line, sizeof line, "%s%s%s", pressed.cmd, *pressed.arg ? " " : "", pressed.arg);
			ui_command(line);
		}
		help_drag = 0;
		return;
	}
	if(help_on) {
		if(p->type == P_WHEEL) help_y = fmax(0, fmin(help_y + p->dy * 3 * touch, help_total - win_h + 2 * bar_h)), ui_redraw();
		return;
	}
	if(pr.on) {
		if(p->type == P_DOWN) pr.on = 0, ui_redraw();
		return;
	}
	app->pointer(p);
}

static void
on_xi(XIDeviceEvent *e)
{
	Ptr p = { .tool = T_MOUSE, .id = -1, .button = 1, .x = e->event_x, .y = e->event_y, .pressure = 0.5, .t = e->time / 1000.0 };
	static int held;
	Dev *d = NULL;
	if(e->event != win) {                  /* the projection: buttons only */
		if(e->evtype == XI_ButtonPress && screen.press) screen.press(e->detail);
		return;
	}
	p.ctrl = !!(e->mods.effective & ControlMask), p.shift = !!(e->mods.effective & ShiftMask);
	switch(e->evtype) {
	case XI_TouchBegin: case XI_TouchUpdate: case XI_TouchEnd:
		p.tool = T_TOUCH, p.id = e->detail;
		p.type = e->evtype == XI_TouchBegin ? P_DOWN : e->evtype == XI_TouchEnd ? P_UP : P_MOVE;
		ui_feed(&p);
		return;
	}
	for(int i = 0; i < ndevs; i++) if(devs[i].id == e->sourceid) d = &devs[i];
	if(d) p.tool = d->tool;
	if(d && e->evtype == XI_Motion && (d->sx >= 0 || d->sy >= 0)) {
		double *v = e->valuators.values;
		for(int i = 0; i < e->valuators.mask_len * 8; i++)
			if(XIMaskIsSet(e->valuators.mask, i)) {
				if(i == d->sy) p.dy = (*v - d->vy) / d->iy, d->vy = *v;
				if(i == d->sx) p.dx = (*v - d->vx) / d->ix, d->vx = *v;
				v++;
			}
		if(p.dx || p.dy) {
			p.type = P_WHEEL, p.button = p.dy < 0 ? -1 : p.dy > 0 ? 1 : 0;
			ui_feed(&p);
			return;
		}
	}
	if(d && d->axis >= 0) {
		double *v = e->valuators.values;
		for(int i = 0; i < e->valuators.mask_len * 8; i++)
			if(XIMaskIsSet(e->valuators.mask, i)) {
				if(i == d->axis) d->last = (*v - d->min) / (d->max - d->min);
				v++;
			}
		p.pressure = d->last;
	}
	if(e->evtype == XI_Motion) {
		p.type = held ? P_MOVE : P_HOVER, p.button = held;
	} else if(e->detail >= 4 && e->detail <= 7) {
		if(e->evtype != XI_ButtonPress) return;
		if(d && (e->detail < 6 ? d->sy : d->sx) >= 0 && (e->flags & XIPointerEmulated)) return; /* it came as a motion */
		p.type = P_WHEEL, p.button = e->detail == 4 || e->detail == 6 ? -1 : 1;
		if(e->detail < 6) p.dy = p.button; else p.dx = p.button;
	} else {
		if(e->detail > 3) return;
		p.button = e->detail;
		if(e->evtype == XI_ButtonPress) {
			if(held) return;
			p.type = P_DOWN, held = e->detail;
		} else {
			if(held != e->detail) return;
			p.type = P_UP, held = 0;
		}
	}
	ui_feed(&p);
}

void
ui_cursor(int what)
{
	static int now = CUR_ARROW;
	static Cursor c[4];
	if(!dpy || what == now) return;
	if(!c[what]) {
		static char z[1];
		XColor k = { 0 };
		if(what == CUR_TEXT) c[what] = XCreateFontCursor(dpy, XC_xterm);
		else if(what == CUR_HAND) c[what] = XCreateFontCursor(dpy, XC_hand2);
		else if(what == CUR_NONE) {
			Pixmap p = XCreateBitmapFromData(dpy, win, z, 1, 1);
			c[what] = XCreatePixmapCursor(dpy, p, p, &k, &k, 0, 0);
			XFreePixmap(dpy, p);
		}
	}
	if(what == CUR_ARROW) XUndefineCursor(dpy, win);
	else XDefineCursor(dpy, win, c[what]);
	now = what;
}

/* -------------------------------------------------------------- selections */

/* 0 is CLIPBOARD, 1 is PRIMARY; what is owned here is pasted from here */
static char *owned[2];
static void (*paste_fn)(const char *);
static int paste_which;

static Atom sel_atom(int primary) { return primary ? XA_PRIMARY : a_clip; }

void
ui_copy(int primary, const char *s)
{
	free(owned[primary]);
	owned[primary] = strdup(s);
	if(dpy) XSetSelectionOwner(dpy, sel_atom(primary), win, CurrentTime);
}

void
ui_paste(int primary, void (*fn)(const char *))
{
	if(owned[primary]) { fn(owned[primary]); return; }
	if(!dpy) return;
	paste_fn = fn, paste_which = primary;
	XConvertSelection(dpy, sel_atom(primary), a_utf8, a_paste, win, CurrentTime);
}

static void
on_paste(XSelectionEvent *e)
{
	Atom t;
	int f;
	unsigned long n = 0, left;
	unsigned char *d = NULL;
	void (*fn)(const char *) = paste_fn;
	if(!fn) return;
	if(e->property == None) {                 /* no clipboard: the selection */
		if(!paste_which) ui_paste(1, fn);
		return;
	}
	paste_fn = NULL;
	if(XGetWindowProperty(dpy, win, a_paste, 0, 1 << 20, True, AnyPropertyType, &t, &f, &n, &left, &d) == Success && d && f == 8 && n) fn((char *)d);
	if(d) XFree(d);
	ui_redraw();
}

static void
on_wanted(XSelectionRequestEvent *q)
{
	XSelectionEvent a = { .type = SelectionNotify, .display = dpy, .requestor = q->requestor, .selection = q->selection, .target = q->target, .property = q->property, .time = q->time };
	const char *s = owned[q->selection == XA_PRIMARY];
	if(a.property == None) a.property = q->target;
	if(!s) a.property = None;
	else if(q->target == a_targets) {
		Atom t[] = { a_targets, a_utf8, XA_STRING };
		XChangeProperty(dpy, q->requestor, a.property, XA_ATOM, 32, PropModeReplace, (unsigned char *)t, 3);
	} else if((q->target == a_utf8 || q->target == XA_STRING) && strlen(s) < (size_t)XMaxRequestSize(dpy) * 4 - 100)
		XChangeProperty(dpy, q->requestor, a.property, q->target, 8, PropModeReplace, (const unsigned char *)s, (int)strlen(s));
	else a.property = None;
	XSendEvent(dpy, q->requestor, False, 0, (XEvent *)&a);
}

/* files let go over the window: XDND, version 5, as xfiles speaks it */
static Atom dnd_enter, dnd_position, dnd_status, dnd_drop, dnd_finished, dnd_sel, dnd_copy, dnd_uris;
static Window dnd_from;

static void
dnd_say(Atom what, long a, long b, long c)
{
	XEvent r = { .xclient = { .type = ClientMessage, .display = dpy, .window = dnd_from, .message_type = what, .format = 32 } };
	r.xclient.data.l[0] = (long)win, r.xclient.data.l[1] = a, r.xclient.data.l[2] = b, r.xclient.data.l[4] = c;
	XSendEvent(dpy, dnd_from, False, NoEventMask, &r);
}

static void
dnd_message(XClientMessageEvent *e)
{
	if(e->message_type != dnd_enter && e->message_type != dnd_position && e->message_type != dnd_drop) return;
	dnd_from = (Window)e->data.l[0];
	if(e->message_type == dnd_position) dnd_say(dnd_status, 1, 0, (long)dnd_copy);
	else if(e->message_type == dnd_drop) XConvertSelection(dpy, dnd_sel, dnd_uris, dnd_sel, win, (Time)e->data.l[2]);
}

static void
dnd_take(XSelectionEvent *e)
{
	Atom t;
	int f, nth = 0;
	unsigned long n = 0, left;
	unsigned char *d = NULL;
	char *list = NULL, *save = NULL;
	if(e->property != None && XGetWindowProperty(dpy, win, dnd_sel, 0, 1 << 20, True, AnyPropertyType, &t, &f, &n, &left, &d) == Success && d && f == 8 && n) list = g_strndup((char *)d, n);
	if(d) XFree(d);
	dnd_say(dnd_finished, !!list, list ? (long)dnd_copy : 0, 0);       /* at once: reading takes a while */
	for(char *u = list ? strtok_r(list, "\r\n", &save) : NULL; u; u = strtok_r(NULL, "\r\n", &save)) {
		char *p = *u == '#' ? NULL : !strncmp(u, "file:", 5) ? g_filename_from_uri(u, NULL, NULL) : *u == '/' ? g_strdup(u) : NULL;
		if(p) app->drop(p, nth++);
		g_free(p);
	}
	g_free(list);
	ui_redraw();
}

static void
dnd_open(void)
{
	Atom v = 5;
	dnd_enter = XInternAtom(dpy, "XdndEnter", False), dnd_position = XInternAtom(dpy, "XdndPosition", False), dnd_status = XInternAtom(dpy, "XdndStatus", False);
	dnd_drop = XInternAtom(dpy, "XdndDrop", False), dnd_finished = XInternAtom(dpy, "XdndFinished", False), dnd_sel = XInternAtom(dpy, "XdndSelection", False);
	dnd_copy = XInternAtom(dpy, "XdndActionCopy", False), dnd_uris = XInternAtom(dpy, "text/uri-list", False);
	XChangeProperty(dpy, win, XInternAtom(dpy, "XdndAware", False), XA_ATOM, 32, PropModeReplace, (unsigned char *)&v, 1);
}

/* another window that is gone while we answer it is no reason to die, with
 * marks that are not saved */
static int
x_error(Display *d, XErrorEvent *e)
{
	char s[128];
	XGetErrorText(d, e->error_code, s, sizeof s);
	fprintf(stderr, "%s: X: %s (request %d)\n", app ? app->name : "", s, e->request_code);
	return 0;
}

/* ------------------------------------------------------- the other screens */

int
ui_monitors(UiMon *m, int max)
{
	int n = 0, k = 0;
	XRRMonitorInfo *mi;
	if(!dpy) { snprintf(m->name, sizeof m->name, "screen"), m->x = m->y = 0, m->w = win_w, m->h = win_h; return 1; }
	mi = XRRGetMonitors(dpy, DefaultRootWindow(dpy), True, &n);
	for(int i = 0; mi && i < n && k < max; i++) {
		char *nm = XGetAtomName(dpy, mi[i].name);
		snprintf(m[k].name, sizeof m[k].name, "%s", nm ? nm : "?");
		if(nm) XFree(nm);
		m[k].x = mi[i].x, m[k].y = mi[i].y, m[k].w = mi[i].width, m[k].h = mi[i].height;
		k++;
	}
	if(mi) XRRFreeMonitors(mi);
	return k;
}

int
ui_monitor(void)                     /* the one with the middle of the window */
{
	UiMon m[16];
	int n = ui_monitors(m, 16), x = 0, y = 0;
	Window c;
	if(dpy) XTranslateCoordinates(dpy, win, DefaultRootWindow(dpy), win_w / 2, win_h / 2, &x, &y, &c);
	for(int i = 0; i < n; i++) if(x >= m[i].x && y >= m[i].y && x < m[i].x + m[i].w && y < m[i].y + m[i].h) return i;
	return 0;
}

/* no window manager comes between: it covers its monitor and never has the
 * keyboard, which stays with the window */
void
ui_screen(const UiMon *m, void (*draw)(cairo_t *, double, double), void (*press)(int))
{
	unsigned char b[XIMaskLen(XI_LASTEVENT)] = { 0 };
	XIEventMask em = { XIAllMasterDevices, sizeof b, b };
	XSetWindowAttributes a = { .override_redirect = True, .event_mask = ExposureMask };
	if(screen.back) cairo_surface_destroy(screen.back), cairo_surface_destroy(screen.front);
	if(screen.win) XDestroyWindow(dpy, screen.win);
	memset(&screen, 0, sizeof screen);
	if(!m || !dpy) { if(dpy) XFlush(dpy); return; }
	screen.w = m->w, screen.h = m->h, screen.draw = draw, screen.press = press, screen.dirty = 1;
	screen.win = XCreateWindow(dpy, DefaultRootWindow(dpy), m->x, m->y, m->w, m->h, 0, CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect | CWEventMask, &a);
	XISetMask(b, XI_ButtonPress);
	XISelectEvents(dpy, screen.win, &em, 1);
	screen.back = cairo_image_surface_create(CAIRO_FORMAT_RGB24, m->w, m->h);
	screen.front = cairo_xlib_surface_create(dpy, screen.win, DefaultVisual(dpy, DefaultScreen(dpy)), m->w, m->h);
	XMapRaised(dpy, screen.win);
}

void ui_screen_redraw(void) { screen.dirty = 1; }

static void
screen_flush(void)
{
	cairo_t *cr;
	if(!screen.win || !screen.dirty) return;
	screen.dirty = 0;
	cr = cairo_create(screen.back);
	screen.draw(cr, screen.w, screen.h);
	cairo_destroy(cr);
	cr = cairo_create(screen.front);
	cairo_set_source_surface(cr, screen.back, 0, 0);
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_surface_flush(screen.front);
	XFlush(dpy);
}

void ui_awake(void) { if(dpy) XResetScreenSaver(dpy); }
void ui_fullscreen(int on) { set_fullscreen(on); }
int  ui_is_fullscreen(void) { return fullscreen; }

void
ui_move_to(const UiMon *m)
{
	int was = fullscreen;
	if(!dpy) return;
	if(was) set_fullscreen(0), XSync(dpy, False);
	else if(maximized) ask_state(0, net_maxv, net_maxh);    /* many do not move what is */
	XMoveResizeWindow(dpy, win, m->x + m->w / 10, m->y + m->h / 10, m->w * 4 / 5, m->h * 4 / 5);
	XSync(dpy, False);
	if(was) set_fullscreen(1);
}

void
ui_settled(void)
{
	XEvent e;
	if(!dpy) return;
	XFlush(dpy);
	for(int i = 0; i < 100 && !XCheckTypedWindowEvent(dpy, win, MapNotify, &e); i++) poll(NULL, 0, 10);
}

void
ui_where(UiMon *m)
{
	Atom t;
	int f;
	unsigned long n = 0, left;
	unsigned char *d = NULL;
	Window c;
	memset(m, 0, sizeof *m);
	m->w = win_w, m->h = win_h;
	if(!dpy) return;
	XTranslateCoordinates(dpy, win, DefaultRootWindow(dpy), 0, 0, &m->x, &m->y, &c);
	/* a window is put somewhere by the corner of its frame: left, right, top, bottom */
	if(XGetWindowProperty(dpy, win, net_frame, 0, 4, False, XA_CARDINAL, &t, &f, &n, &left, &d) == Success && d && f == 32 && n == 4)
		m->x -= (int)((long *)d)[0], m->y -= (int)((long *)d)[2];
	if(d) XFree(d);
}

void
ui_place(const UiMon *m)
{
	if(!dpy) return;
	ask_state(0, net_maxv, net_maxh);       /* fvwm leaves it so after the whole screen */
	XMoveResizeWindow(dpy, win, m->x, m->y, m->w, m->h);
}

void
ui_title(const char *t)
{
	if(!dpy) return;
	XStoreName(dpy, win, t);
	XChangeProperty(dpy, win, XInternAtom(dpy, "_NET_WM_NAME", False), a_utf8, 8, PropModeReplace, (const unsigned char *)t, (int)strlen(t));
}

void ui_tick_every(double s) { period = s; }

/* ----------------------------------------------------------------- window */

const char *
ui_resource(const char *name)
{
	char full[128], *type;
	XrmValue v;
	snprintf(full, sizeof full, "%s.%s", app->name, name);
	if(xrdb && XrmGetResource(xrdb, full, full, &type, &v) && v.addr && *v.addr) return v.addr;
	return NULL;
}

char *
ui_resource_path(const char *env, const char *res, const char *fallback)
{
	const char *s = getenv(env), *home = getenv("HOME");
	char *out = NULL;
	if(!s || !*s) s = ui_resource(res);
	if(!s) s = fallback;
	if(asprintf(&out, "%s%s", *s == '~' && home ? home : "", *s == '~' && home ? s + 1 : s) < 0) exit(1);
	return out;
}

char *
ui_path(const char *s)
{
	const char *home = getenv("HOME");
	char cwd[PATH_MAX] = "", *out;
	size_t n;
	int r;
	if(*s == '~' && (!s[1] || s[1] == '/') && home) r = asprintf(&out, "%s%s", home, s + 1);
	else if(*s != '/' && getcwd(cwd, sizeof cwd)) r = asprintf(&out, "%s/%s", cwd, s);
	else r = asprintf(&out, "%s", s);
	if(r < 0) exit(1);
	for(n = strlen(out); n > 1 && out[n-1] == '/';) out[--n] = 0;
	return out;
}

int
ui_mkdirs(const char *path)
{
	char p[PATH_MAX];
	struct stat st;
	if(strlen(path) >= sizeof p) { errno = ENAMETOOLONG; return 0; }
	strcpy(p, path);
	for(char *q = p + 1; *p && *q; q++)
		if(*q == '/') { *q = 0; if(mkdir(p, 0777) && errno != EEXIST && errno != EROFS && errno != EACCES) return 0; *q = '/'; }
	if(mkdir(p, 0777) && errno != EEXIST && errno != EROFS) return 0;
	if(stat(p, &st)) return 0;
	if(!S_ISDIR(st.st_mode)) { errno = ENOTDIR; return 0; }
	return !access(p, W_OK | X_OK);
}

static int
state_file(char *out, size_t n, int make)
{
	const char *c = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	if(c && *c == '/') snprintf(out, n, "%s/%s", c, app->name);
	else if(home && *home) snprintf(out, n, "%s/.config/%s", home, app->name);
	else return 0;
	if(make && !ui_mkdirs(out)) return 0;
	strncat(out, "/directory", n - strlen(out) - 1);
	return 1;
}

char *
ui_dir(const char *env, const char *res, const char *fallback)
{
	const char *e = getenv(env);
	char p[PATH_MAX], l[PATH_MAX] = "";
	FILE *f;
	if(e && *e) return ui_path(e);
	if(state_file(p, sizeof p, 0) && (f = fopen(p, "r"))) {
		if(!fgets(l, sizeof l, f)) *l = 0;
		fclose(f);
		l[strcspn(l, "\n")] = 0;
		if(*l == '/') return ui_path(l);
	}
	e = ui_resource(res);
	return ui_path(e ? e : fallback);
}

int
ui_dir_keep(const char *dir)
{
	char p[PATH_MAX], t[PATH_MAX + 8];
	FILE *f;
	int ok;
	if(!state_file(p, sizeof p, 1)) return 0;
	snprintf(t, sizeof t, "%s.new", p);
	if(!(f = fopen(t, "w"))) return 0;
	ok = fprintf(f, "%s\n", dir) > 0;
	return !fclose(f) && ok && !rename(t, p);
}

int
ui_on_tmpfs(const char *path)
{
	struct statfs fs;
	return !statfs(path, &fs) && fs.f_type == 0x01021994;
}

void
ui_headless(const UiApp *a, double d)
{
	app = a;
	dpi = d;
	setlocale(LC_ALL, "");
	setlocale(LC_NUMERIC, "C");
	setup_fonts();
}

static void window_icon(void);

int
ui_open(const UiApp *a, int whole)
{
	int ev, er, maj = 2, min = 2, scr;
	unsigned char m[XIMaskLen(XI_LASTEVENT)] = { 0 }, m2[XIMaskLen(XI_LASTEVENT)] = { 0 };
	XIEventMask em = { XIAllMasterDevices, sizeof m, m }, em2 = { XIAllDevices, sizeof m2, m2 };
	XClassHint ch = { (char *)a->name, (char *)a->name };
	XWMHints wh = { .flags = InputHint | StateHint, .input = True, .initial_state = NormalState };
	char *rms, *type;
	XrmValue v;
	XSizeHints *sh;

	app = a;
	setlocale(LC_ALL, "");
	setlocale(LC_NUMERIC, "C");
	XInitThreads();
	if(!(dpy = XOpenDisplay(NULL))) return 0;
	scr = DefaultScreen(dpy);
	XrmInitialize();
	if((rms = XResourceManagerString(dpy))) xrdb = XrmGetStringDatabase(rms);
	if(xrdb && XrmGetResource(xrdb, "Xft.dpi", "Xft.Dpi", &type, &v) && v.addr && atof(v.addr) > 0) dpi = atof(v.addr);
	setup_fonts();
	if(!XQueryExtension(dpy, "XInputExtension", &xi_op, &ev, &er) || XIQueryVersion(dpy, &maj, &min) != Success) {
		fprintf(stderr, "%s: the X server has no XInput 2.2\n", app->name);
		return 0;
	}
	/* a window in any case: it is what is left when the whole screen is left */
	win_w = DisplayWidth(dpy, scr) * 4 / 5, win_h = DisplayHeight(dpy, scr) * 4 / 5;
	win = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, win_w, win_h, 0, 0, 0);
	XSelectInput(dpy, win, PropertyChangeMask | ExposureMask | StructureNotifyMask | KeyPressMask | FocusChangeMask);
	XISetMask(m, XI_ButtonPress), XISetMask(m, XI_ButtonRelease), XISetMask(m, XI_Motion);
	XISetMask(m, XI_TouchBegin), XISetMask(m, XI_TouchUpdate), XISetMask(m, XI_TouchEnd), XISetMask(m, XI_Enter);
	XISelectEvents(dpy, win, &em, 1);
	XISetMask(m2, XI_HierarchyChanged);
	XISelectEvents(dpy, DefaultRootWindow(dpy), &em2, 1);
	query_devices();
	XStoreName(dpy, win, a->title);
	XSetClassHint(dpy, win, &ch);
	XSetWMHints(dpy, win, &wh);
	wm_protocols = XInternAtom(dpy, "WM_PROTOCOLS", False);
	wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
	net_state = XInternAtom(dpy, "_NET_WM_STATE", False);
	net_full = XInternAtom(dpy, "_NET_WM_STATE_FULLSCREEN", False);
	net_maxv = XInternAtom(dpy, "_NET_WM_STATE_MAXIMIZED_VERT", False), net_maxh = XInternAtom(dpy, "_NET_WM_STATE_MAXIMIZED_HORZ", False);
	net_frame = XInternAtom(dpy, "_NET_FRAME_EXTENTS", False);
	a_clip = XInternAtom(dpy, "CLIPBOARD", False), a_utf8 = XInternAtom(dpy, "UTF8_STRING", False);
	a_targets = XInternAtom(dpy, "TARGETS", False), a_paste = XInternAtom(dpy, "QARI_PASTE", False);
	XSetWMProtocols(dpy, win, &wm_delete, 1);
	XSetErrorHandler(x_error);
	if(app->drop) dnd_open();
	if(whole)
		XChangeProperty(dpy, win, net_state, XA_ATOM, 32, PropModeReplace, (unsigned char *)&net_full, 1);
	fullscreen = whole;
	if((sh = XAllocSizeHints())) {
		sh->flags = PMinSize;
		sh->min_width = (int)fmin(win_w, 8 * touch), sh->min_height = (int)fmin(win_h, 6 * touch);
		XSetWMNormalHints(dpy, win, sh);
		XFree(sh);
	}
	XSetLocaleModifiers("");
	if((xim = XOpenIM(dpy, NULL, NULL, NULL)))
		xic = XCreateIC(xim, XNInputStyle, XIMPreeditNothing | XIMStatusNothing, XNClientWindow, win, XNFocusWindow, win, NULL);
	front = cairo_xlib_surface_create(dpy, win, DefaultVisual(dpy, scr), win_w, win_h);
	if(pipe2(wake_fd, O_NONBLOCK | O_CLOEXEC)) return 0;
	window_icon();
	XMapRaised(dpy, win);
	running = 1;
	ui_redraw();
	return 1;
}

/* the icon of the program, neon on nothing, for the window manager */
static void
window_icon(void)
{
	enum { S = 128 };
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, S, S);
	cairo_t *cr = cairo_create(s);
	unsigned long *d = malloc((S * S + 2) * sizeof *d);
	if(d && app->icon) {
		draw_icon(cr, app->icon, 0, 0, S, &c_accent);
		cairo_surface_flush(s);
		d[0] = d[1] = S;
		for(int y = 0; y < S; y++) {
			unsigned *row = (unsigned *)(cairo_image_surface_get_data(s) + y * cairo_image_surface_get_stride(s));
			for(int x = 0; x < S; x++) {
				unsigned p = row[x], a = p >> 24;   /* cairo premultiplies, the hint does not */
				unsigned r = a ? (p >> 16 & 255) * 255 / a : 0, g = a ? (p >> 8 & 255) * 255 / a : 0, b = a ? (p & 255) * 255 / a : 0;
				d[2 + y * S + x] = (unsigned long)a << 24 | r << 16 | g << 8 | b;
			}
		}
		XChangeProperty(dpy, win, XInternAtom(dpy, "_NET_WM_ICON", False), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)d, S * S + 2);
	}
	free(d);
	cairo_destroy(cr);
	cairo_surface_destroy(s);
}

static void
handle(XEvent *e)
{
	if(XFilterEvent(e, None)) return;
	switch(e->type) {
	case SelectionRequest: on_wanted(&e->xselectionrequest); break;
	case SelectionNotify: if(e->xselection.selection == dnd_sel && app->drop) dnd_take(&e->xselection); else on_paste(&e->xselection); break;
	case SelectionClear: { int i = e->xselectionclear.selection == XA_PRIMARY; free(owned[i]), owned[i] = NULL; break; }
	case Expose:
		if(e->xexpose.window != win) { screen.dirty = 1; break; }
		ui_redraw_rect(e->xexpose.x, e->xexpose.y, e->xexpose.width, e->xexpose.height);
		break;
	case ConfigureNotify:
		if(e->xconfigure.width != win_w || e->xconfigure.height != win_h) {
			win_w = e->xconfigure.width, win_h = e->xconfigure.height;
			ui_redraw();
		}
		break;
	case PropertyNotify:              /* the window manager may do it, too */
		if(e->xproperty.atom == net_state) read_state();
		break;
	case FocusIn: focused = 1; if(xic) XSetICFocus(xic); ui_redraw(); break;
	case FocusOut: focused = 0; if(xic) XUnsetICFocus(xic); ui_redraw(); break;
	case KeyPress: on_key(&e->xkey); break;
	case ClientMessage:
		if(e->xclient.message_type == wm_protocols && (Atom)e->xclient.data.l[0] == wm_delete) ui_command("quit");
		else if(app->drop) dnd_message(&e->xclient);
		break;
	case GenericEvent:
		if(e->xcookie.extension == xi_op && XGetEventData(dpy, &e->xcookie)) {
			if(e->xcookie.evtype == XI_HierarchyChanged) query_devices();
			else if(e->xcookie.evtype == XI_Enter) query_devices(); /* they scrolled elsewhere */
			else on_xi(e->xcookie.data);
			XFreeEventData(dpy, &e->xcookie);
		}
	}
}

void
ui_run(void)
{
	double next = now_s() + period;
	while(running) {
		struct pollfd pf[2] = { { ConnectionNumber(dpy), POLLIN, 0 }, { wake_fd[0], POLLIN, 0 } };
		while(running && XPending(dpy)) {
			XEvent e;
			XNextEvent(dpy, &e);
			handle(&e);
		}
		if(now_s() >= next) {
			static int shown;
			int fresh = *message && now_s() - msg_time < 8;
			next = now_s() + period;
			if(app->tick) app->tick();
			if(shown && !fresh) ui_redraw();
			shown = fresh;
		}
		if(!running) break;
		flush();
		screen_flush();
		if(next > now_s() + period) next = now_s() + period;
		if(XPending(dpy)) continue;
		if(poll(pf, 2, (int)fmax(0, ceil((next - now_s()) * 1000))) > 0 && pf[1].revents) {
			char b[64];
			while(read(wake_fd[0], b, sizeof b) > 0) {}
			if(app->wake) app->wake();
		}
	}
	if(app->quit) app->quit();
	if(xic) XDestroyIC(xic);
	if(xim) XCloseIM(xim);
	cairo_surface_destroy(front);
	XDestroyWindow(dpy, win);
	XCloseDisplay(dpy);
}
