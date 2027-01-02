/*
 * ui.h - the frame of qalam and obscura, here around qari: one window, the palette of nebu,
 * veda, xfiles and moiety, emacs keys, a minibuffer, and a pointer that knows
 * a pen from its eraser, a finger and a mouse (XInput 2).
 *
 * This copy has more than theirs: the clipboard, smooth wheels, keys that go
 * to the program first, and a second window for a projector.
 *
 * MIT License.
 */
#ifndef UI_H
#define UI_H

#include <cairo.h>
#include <stddef.h>

typedef struct { double r, g, b, a; } Color;
extern const Color c_bg, c_bg2, c_hdr_sel, c_region, c_fg, c_text, c_dim, c_grid,
	c_accent, c_warn, c_err, c_ok, c_magenta;

/* metrics, all from the interface font at Xft.dpi */
extern double line_h, char_w, pad, row_h, bar_h, lw;
extern double touch;        /* the side of a button for a finger: 9 mm */
extern double mm;           /* pixels per millimetre                   */

/* ------------------------------------------------------ commands and keys */

typedef struct { const char *name; void (*fn)(int arg); int arg; const char *doc; } Cmd;
typedef struct { const char *seq, *cmd; } Key;

/* ---------------------------------------------------------------- pointer */

enum { P_DOWN, P_MOVE, P_UP, P_HOVER, P_WHEEL, P_CANCEL };
enum { T_MOUSE, T_PEN, T_ERASER, T_TOUCH };
typedef struct {
	int type, tool;
	int id;             /* touch sequence                                 */
	int button;         /* 1 2 3; for the wheel +1 is down, -1 is up      */
	int ctrl, shift;
	double dx, dy;      /* the wheel, in clicks and parts of them         */
	double x, y;        /* pixels, with their fraction                    */
	double pressure;    /* 0..1, 0.5 for what has none                    */
	double t;           /* seconds                                        */
} Ptr;

/* ---------------------------------------------------------------- program */

typedef struct {
	const char *name, *title, *version;
	const Cmd *cmds;            /* NULL terminated                        */
	const Key *keys;            /* NULL terminated                        */
	const char *const *hints;   /* lines for pen and fingers in the help  */
	void (*icon)(cairo_t *cr);  /* the neon window icon, see IconFn       */
	void (*draw)(cairo_t *cr, double w, double h);
	void (*pointer)(const Ptr *p);
	void (*tick)(void);         /* about ten times a second               */
	void (*wake)(void);         /* after ui_wake(), in the main thread    */
	void (*quit)(void);         /* before the window goes                 */
	int  (*may_quit)(void);     /* 0: there is something to save first    */
	int  (*key)(const char *k, const char *text);  /* before the key map; 1: taken */
	void (*drop)(const char *path, int nth);      /* a file let go over the window */
	int  (*slide)(double x, double y, double dy); /* a button pressed at x y is pulled; 1: it scrolls */
} UiApp;

int  ui_open(const UiApp *app, int whole);          /* 0 when there is no display */
void ui_headless(const UiApp *app, double dpi);     /* fonts only                 */
void ui_run(void);
void ui_quit(void);
void ui_shot(const char *png, int w, int h);        /* draw the window to a file  */
int  ui_command(const char *line);                  /* "name argument", 0 unknown */
void ui_press(const char *k);                       /* a key, by its emacs name  */
int  ui_helping(void);                              /* the help is shown         */
void ui_feed(const Ptr *p);                         /* what the X server would    */
const char *ui_resource(const char *name);          /* ~/.Xresources, or NULL     */
char *ui_resource_path(const char *env, const char *res, const char *fallback);

/* the directory of the output: the environment, else what was chosen in the
 * program the last time, else the X resource, else the fallback */
char *ui_dir(const char *env, const char *res, const char *fallback);
int  ui_dir_keep(const char *dir);                  /* remember a choice; 0: could not */
char *ui_path(const char *typed);                   /* ~ and relative names made whole */
int  ui_mkdirs(const char *path);                   /* 0 unless it can be written to   */
int  ui_on_tmpfs(const char *path);                 /* gone at the next reboot?   */

void ui_redraw(void);
void ui_redraw_rect(double x, double y, double w, double h);
enum { CUR_NONE, CUR_ARROW, CUR_TEXT, CUR_HAND };
void ui_cursor(int what);                           /* a pen needs no arrow       */
extern int ui_by;                                   /* T_*: who pressed the button that runs this command; -1 a key */
void ui_tick_every(double seconds);                 /* 0.1 unless something moves */
void ui_title(const char *t);

/* 0: CLIPBOARD, 1: PRIMARY. A paste may come later, through fn */
void ui_copy(int primary, const char *s);
void ui_paste(int primary, void (*fn)(const char *));

typedef struct { int x, y, w, h; char name[32]; } UiMon;
int  ui_monitors(UiMon *m, int max);
int  ui_monitor(void);                              /* which one the window is on */
void ui_screen(const UiMon *m, void (*draw)(cairo_t *cr, double w, double h), void (*press)(int button)); /* NULL closes it */
void ui_screen_redraw(void);
void ui_move_to(const UiMon *m);
void ui_settled(void);                              /* wait until the window has its place, a second at most */
void ui_where(UiMon *m);                            /* the window with its frame, for ui_place() */
void ui_place(const UiMon *m);
void ui_fullscreen(int on);
int  ui_is_fullscreen(void);
void ui_awake(void);                                /* no screen saver now        */
void ui_wake(void);                                 /* from any thread            */
int  ui_visible(cairo_t *cr, double x, double y, double w, double h);
double now_s(void);

void ui_msg(const Color *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* the minibuffer; what was typed goes to accept, which may be handed the
 * argument of ui_command() straight away. complete fills a list as you type */
typedef void (*AcceptFn)(const char *text);
typedef void (*CompleteFn)(const char *text, void (*add)(const char *name, const char *note));
void ui_ask(const char *label, const char *init, CompleteFn complete, AcceptFn accept);
void ui_secret(void);                               /* stars for what is typed    */
int  ui_asking(void);
/* a line of the program's own in the bottom bar, NULL: none; keeps the pointers */
void ui_echo(const char *label, const char *text, int cur, const char *hint);
void ui_files(const char *text, void (*add)(const char *name, const char *note));
void ui_dirs(const char *text, void (*add)(const char *name, const char *note));

/* ---------------------------------------------------------------- drawing */

void set_color(cairo_t *cr, const Color *c);
void fill_rect(cairo_t *cr, double x, double y, double w, double h, const Color *c);
void outline(cairo_t *cr, double x, double y, double w, double h, double t, const Color *c);
double text_w(cairo_t *cr, const char *s);
double draw_text(cairo_t *cr, const char *s, double x, double y, double w, const Color *c);
void draw_centred(cairo_t *cr, const char *s, double x, double y, double w, double h, const Color *c);
double chip(cairo_t *cr, const char *s, double x, double y, double h, const Color *fg, const Color *bg);
void top_bar(cairo_t *cr, double w, const char *thing, int dirty, const char *detail, const char *right);
void bottom_bar(cairo_t *cr, double y, double w, const char *state, const char *right);

/* icons live in a space of 24 x 24 and are stroked twice, halo and core */
typedef void (*IconFn)(cairo_t *cr);
void draw_icon(cairo_t *cr, IconFn fn, double x, double y, double size, const Color *c);

/* a button that runs a command, arg is handed on as its text; paints
 * nothing itself. button() paints icon and frame as well */
void hit(double x, double y, double w, double h, const char *cmd, const char *arg);
int  hit_is_down(double x, double y);
void button(cairo_t *cr, double x, double y, double s, IconFn fn, const Color *c, int on, const char *cmd);

#endif
