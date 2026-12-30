/*
 * doc.c - see doc.h.
 *
 * poppler is not made for two threads at once, so every call to it is made
 * under `pop`. The window takes that lock only when a form is filled in or a
 * file is opened or saved.
 *
 * MIT License.
 */
#define _GNU_SOURCE
#include "doc.h"
#include "mark.h"
#include "pdf.h"
#include "ui.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <poppler.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define BUDGET ((size_t)400 << 20)      /* bytes of pictures that are kept */

Doc doc;

static PopplerDocument *pdf;
static GBytes *bytes;
static char *secret;
static PdfDrop *mine;                   /* our marks as annotations of the file */
static int nmine;

static pthread_mutex_t pop = PTHREAD_MUTEX_INITIALIZER, que = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t more = PTHREAD_COND_INITIALIZER, rest = PTHREAD_COND_INITIALIZER;
static pthread_t thread;
static int started, busy;
static Job *wants, now;                 /* now: what the thread does */
static int nwants, capwants, nextwant;
static unsigned epoch;                  /* another document, another number */

typedef struct Come { Job j; Tile *tile; Info *info; Text *text; struct Come *next; } Come;
static Come *come;

static Tile **tiles;
static int ntiles;
static unsigned clock_;

/* ------------------------------------------------------------------ goals */

void
goal_clear(Goal *g)
{
	g_free(g->uri), g_free(g->file), g_free(g->name);
	*g = (Goal){ .page = -1 };
}

static void
goal_dest(Goal *g, PopplerDest *d)
{
	PopplerDest *named = NULL;
	if(d && d->type == POPPLER_DEST_NAMED) d = named = poppler_document_find_dest(pdf, d->named_dest);
	if(d && d->page_num >= 1 && d->page_num <= doc.n) {
		PopplerPage *p = poppler_document_get_page(pdf, d->page_num - 1);
		int xyz = d->type == POPPLER_DEST_XYZ, top = xyz || d->type == POPPLER_DEST_FITH || d->type == POPPLER_DEST_FITBH || d->type == POPPLER_DEST_FITR;
		g->page = d->page_num - 1;
		if(p) {
			PopplerRectangle c;
			double w, h;
			poppler_page_get_crop_box(p, &c);
			poppler_page_get_size(p, &w, &h);
			if(top && (!xyz || d->change_top) && fabs(w - (c.x2 - c.x1)) < 1) {
				g->y = (float)fmax(0, fmin(h, h - d->top));
				if(xyz && d->change_left) g->x = (float)fmax(0, d->left);
			}
			g_object_unref(p);
		}
	}
	if(named) poppler_dest_free(named);
}

static Goal
goal_of(PopplerAction *a)
{
	Goal g = { .page = -1, .x = -1, .y = -1 };
	if(!a) return g;
	switch(a->type) {
	case POPPLER_ACTION_GOTO_DEST: goal_dest(&g, a->goto_dest.dest); break;
	case POPPLER_ACTION_URI: g.uri = g_strdup(a->uri.uri); break;
	case POPPLER_ACTION_GOTO_REMOTE:
		g.file = g_strdup(a->goto_remote.file_name);
		if(a->goto_remote.dest) g.y = (float)a->goto_remote.dest->page_num;
		break;
	case POPPLER_ACTION_LAUNCH: g.file = g_strdup(a->launch.file_name); break;
	case POPPLER_ACTION_NAMED: g.name = g_strdup(a->named.named_dest); break;
	default: break;
	}
	return g;
}

static Box
box_of(const PopplerRectangle *r, double h)
{
	return (Box){ (float)fmin(r->x1, r->x2), (float)(h - fmax(r->y1, r->y2)), (float)fmax(r->x1, r->x2), (float)(h - fmin(r->y1, r->y2)) };
}

/* --------------------------------------------------- what the thread does */

/* Folded: compatibility letters taken apart (the fi of a font is an f and an
 * i, an Arabic letter is itself in any place), no accents, any white space
 * one blank. A hyphen that ends a line is kept as HYPHEN: the search may
 * pass over it, or take it for one. */
void
fold(const char *s, gunichar **f, int **of, int *nf)
{
	size_t cap = strlen(s) + 16;
	int n = 0, i = 0;
	gunichar *out = g_malloc(cap * sizeof *out);
	int *from = g_malloc(cap * sizeof *from);
	for(const char *p = s; *p; p = g_utf8_next_char(p), i++) {
		gunichar c = g_utf8_get_char(p), d[G_UNICHAR_MAX_DECOMPOSITION_LENGTH];
		size_t k = 1;
		if(n + G_UNICHAR_MAX_DECOMPOSITION_LENGTH + 1 > (int)cap) {
			cap *= 2;
			out = g_realloc(out, cap * sizeof *out), from = g_realloc(from, cap * sizeof *from);
		}
		if(g_unichar_isspace(c)) {
			if(n && (out[n-1] == ' ' || out[n-1] == HYPHEN)) continue;
			if((c == '\n' || c == '\r') && n && out[n-1] == '-') { out[n-1] = HYPHEN; continue; }
			out[n] = ' ', from[n++] = i;
			continue;
		}
		if(c == 0xad || c == 0x640 || c == 0x200b) continue;     /* soft hyphen, tatweel, no width */
		if(c < 0x80) d[0] = c;
		else k = g_unichar_fully_decompose(c, TRUE, d, G_N_ELEMENTS(d));
		for(size_t j = 0; j < k; j++) {
			if(g_unichar_ismark(d[j]) || (d[j] == ' ' && k > 1)) continue;
			if(d[j] == 0x2019 || d[j] == 0x2018) d[j] = '\'';
			if(d[j] == 0x201c || d[j] == 0x201d) d[j] = '"';
			if(d[j] == 0x2010 || d[j] == 0x2011 || d[j] == 0x2212) d[j] = '-';
			out[n] = d[j], from[n++] = i;
		}
	}
	*f = out, *of = from, *nf = n;
}

static Text *
make_text(int page)
{
	PopplerPage *p = poppler_document_get_page(pdf, page);
	Text *t = g_new0(Text, 1);
	char *raw = p ? poppler_page_get_text(p) : NULL;
	int i = 0;
	t->s = raw ? g_utf8_make_valid(raw, -1) : g_strdup("");
	g_free(raw);
	t->n = (int)g_utf8_strlen(t->s, -1);
	t->at = g_malloc((t->n + 1) * sizeof *t->at);
	for(const char *q = t->s; *q; q = g_utf8_next_char(q)) t->at[i++] = q;
	t->at[t->n] = t->s + strlen(t->s);
	if(p) g_object_unref(p);
	return t;
}

static void
make_field(Field *f, PopplerFormField *q)
{
	char *s;
	f->locked = poppler_form_field_is_read_only(q);
	f->name = poppler_form_field_get_alternate_ui_name(q);
	if(!f->name || !*f->name) g_free(f->name), f->name = poppler_form_field_get_partial_name(q);
	f->g.page = -1;
	switch(poppler_form_field_get_field_type(q)) {
	case POPPLER_FORM_FIELD_TEXT:
		f->type = F_TEXT;
		f->lines = poppler_form_field_text_get_text_type(q) == POPPLER_FORM_TEXT_MULTILINE;
		f->secret = poppler_form_field_text_is_password(q);
		f->text = poppler_form_field_text_get_text(q);
		break;
	case POPPLER_FORM_FIELD_BUTTON: {
		PopplerFormButtonType t = poppler_form_field_button_get_button_type(q);
		f->type = t == POPPLER_FORM_BUTTON_CHECK ? F_CHECK : t == POPPLER_FORM_BUTTON_RADIO ? F_RADIO : F_PUSH;
		if(f->type != F_PUSH) f->on = poppler_form_field_button_get_state(q);
		else {
			PopplerAction *a = poppler_form_field_get_action(q);
			f->g = goal_of(a);
			if(a) poppler_action_free(a);
		}
		break;
	}
	case POPPLER_FORM_FIELD_CHOICE:
		f->type = F_CHOICE;
		f->many = poppler_form_field_choice_can_select_multiple(q);
		f->typed = poppler_form_field_choice_get_choice_type(q) == POPPLER_FORM_CHOICE_COMBO && poppler_form_field_choice_is_editable(q);
		f->nitems = poppler_form_field_choice_get_n_items(q);
		f->items = g_new0(char *, f->nitems + 1);
		for(int i = 0; i < f->nitems; i++) {
			s = poppler_form_field_choice_get_item(q, i);
			f->items[i] = s ? s : g_strdup("");
			if(!f->text && poppler_form_field_choice_is_item_selected(q, i)) f->text = g_strdup(f->items[i]);
		}
		if(f->typed && !f->text) f->text = poppler_form_field_choice_get_text(q);
		break;
	default: f->type = F_SIGN;
	}
}

static const char *
kind_of(PopplerAnnotType t)
{
	switch(t) {
	case POPPLER_ANNOT_TEXT: return "note";
	case POPPLER_ANNOT_FREE_TEXT: return "text";
	case POPPLER_ANNOT_LINE: return "line";
	case POPPLER_ANNOT_SQUARE: return "rectangle";
	case POPPLER_ANNOT_CIRCLE: return "ellipse";
	case POPPLER_ANNOT_POLYGON: case POPPLER_ANNOT_POLY_LINE: return "polygon";
	case POPPLER_ANNOT_HIGHLIGHT: return "highlight";
	case POPPLER_ANNOT_UNDERLINE: return "underline";
	case POPPLER_ANNOT_SQUIGGLY: return "squiggle";
	case POPPLER_ANNOT_STRIKE_OUT: return "strike";
	case POPPLER_ANNOT_STAMP: return "stamp";
	case POPPLER_ANNOT_CARET: return "caret";
	case POPPLER_ANNOT_INK: return "ink";
	case POPPLER_ANNOT_FILE_ATTACHMENT: return "attachment";
	default: return NULL;           /* links, fields, popups */
	}
}

static int is_mine(int page, int index) { for(int i = 0; i < nmine; i++) if(mine[i].page == page && mine[i].index == index) return 1; return 0; }

static Info *
make_info(int page)
{
	PopplerPage *p = poppler_document_get_page(pdf, page);
	Info *f = g_new0(Info, 1);
	PopplerRectangle *r = NULL;
	guint n = 0;
	GList *l;
	double w, h;
	int i;
	if(!p) return f;
	poppler_page_get_size(p, &w, &h);
	if(poppler_page_get_text_layout(p, &r, &n) && r) {
		f->box = g_malloc(n * sizeof *f->box), f->nbox = (int)n;
		for(guint j = 0; j < n; j++) f->box[j] = (Box){ (float)r[j].x1, (float)r[j].y1, (float)r[j].x2, (float)r[j].y2 };
		g_free(r);
	}
	l = poppler_page_get_link_mapping(p);
	f->link = g_new0(Link, g_list_length(l) + 1);
	for(GList *e = l; e; e = e->next) {
		PopplerLinkMapping *m = e->data;
		Goal g = goal_of(m->action);
		if(g.page >= 0 || g.uri || g.file || g.name) f->link[f->nlink].b = box_of(&m->area, h), f->link[f->nlink++].g = g;
	}
	poppler_page_free_link_mapping(l);
	l = poppler_page_get_form_field_mapping(p);
	f->field = g_new0(Field, g_list_length(l) + 1);
	i = (int)g_list_length(l);
	for(GList *e = g_list_last(l); e; e = e->prev, f->nfield++) {     /* poppler has the last one first */
		PopplerFormFieldMapping *m = e->data;
		f->field[f->nfield].b = box_of(&m->area, h);
		f->field[f->nfield].index = --i;
		make_field(&f->field[f->nfield], m->field);
	}
	poppler_page_free_form_field_mapping(l);
	l = poppler_page_get_annot_mapping(p);
	f->note = g_new0(Foreign, g_list_length(l) + 1);
	i = 0;
	for(GList *e = l; e; e = e->next, i++) {
		PopplerAnnotMapping *m = e->data;
		const char *k = kind_of(poppler_annot_get_annot_type(m->annot));
		if(!k || is_mine(page, i)) continue;
		f->note[f->nnote++] = (Foreign){ box_of(&m->area, h), i, k, poppler_annot_get_contents(m->annot) };
	}
	poppler_page_free_annot_mapping(l);
	g_object_unref(p);
	return f;
}

/* light turned about and the hue kept: a red line stays red on black paper */
static void
turn_dark(cairo_surface_t *s)
{
	int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s), st = cairo_image_surface_get_stride(s);
	unsigned char *d = cairo_image_surface_get_data(s);
	cairo_surface_flush(s);
	for(int y = 0; y < h; y++) {
		unsigned *q = (unsigned *)(d + y * st);
		for(int x = 0; x < w; x++) q[x] = dark_rgb(q[x] & 0xffffff);
	}
	cairo_surface_mark_dirty(s);
}

static Tile *
make_tile(const Job *j)
{
	Tile *t = g_new0(Tile, 1);
	PopplerPage *p = poppler_document_get_page(pdf, j->page);
	cairo_matrix_t m;
	cairo_t *cr;
	int w, h;
	page_px(j->page, j->k, j->rot, &w, &h);
	t->page = j->page, t->rot = j->rot, t->dark = j->dark, t->tx = j->tx, t->ty = j->ty, t->k = j->k, t->gen = j->gen;
	t->w = MIN(TILE, w - j->tx * TILE), t->h = MIN(TILE, h - j->ty * TILE);
	t->base = cairo_image_surface_create(CAIRO_FORMAT_RGB24, t->w, t->h);
	cr = cairo_create(t->base);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_paint(cr);
	cairo_translate(cr, -j->tx * TILE, -j->ty * TILE);
	page_matrix(&m, j->page, j->k, j->rot);
	cairo_transform(cr, &m);
	if(p) poppler_page_render(p, cr), g_object_unref(p);
	cairo_destroy(cr);
	if(j->dark) turn_dark(t->base);
	return t;
}

static int
same(const Job *a, const Job *b)
{
	if(a->type != b->type || a->page != b->page || a->epoch != b->epoch || a->gen != b->gen) return 0;
	return a->type != J_TILE || (a->k == b->k && a->rot == b->rot && a->dark == b->dark && a->tx == b->tx && a->ty == b->ty);
}

static void *
work(void *arg)
{
	(void)arg;
	pthread_mutex_lock(&que);
	for(;;) {
		Come *c;
		while(nextwant >= nwants) {
			busy = 0;
			pthread_cond_broadcast(&rest);
			pthread_cond_wait(&more, &que);
		}
		busy = 1;
		now = wants[nextwant++];
		pthread_mutex_unlock(&que);
		c = g_new0(Come, 1);
		c->j = now;
		pthread_mutex_lock(&pop);
		if(c->j.epoch == epoch && pdf) {
			if(c->j.type == J_TILE) c->tile = make_tile(&c->j);
			else if(c->j.type == J_INFO) c->info = make_info(c->j.page), c->info->gen = c->j.gen;
			else c->text = make_text(c->j.page);
		}
		pthread_mutex_unlock(&pop);
		if(c->text) fold(c->text->s, &c->text->f, &c->text->of, &c->text->nf);
		pthread_mutex_lock(&que);
		c->next = come, come = c;
		now.type = -1;
		ui_wake();
	}
	return NULL;
}

/* ------------------------------------------------------------------ wants */

static Job *plan;
static int nplan, capplan;

void want_begin(void) { nplan = 0; }

static void
add_want(Job j)
{
	j.epoch = epoch, j.gen = doc.gen[j.page];
	for(int i = 0; i < nplan; i++) if(same(&plan[i], &j)) return;
	if(nplan == capplan) plan = g_realloc(plan, (capplan = capplan * 2 + 64) * sizeof *plan);
	plan[nplan++] = j;
}

void
want(int type, int page)
{
	if(page < 0 || page >= doc.n) return;
	if(type == J_TEXT ? !!doc.text[page] : doc.info[page] && doc.info[page]->gen == doc.gen[page]) return;
	add_want((Job){ .type = type, .page = page });
}

/* the tiles of a page that touch a box of its pixels */
void
want_page(int page, double k, int rot, int dark, double x0, double y0, double x1, double y1)
{
	int w, h;
	if(page < 0 || page >= doc.n) return;
	page_px(page, k, rot, &w, &h);
	x0 = fmax(x0, 0), y0 = fmax(y0, 0), x1 = fmin(x1, w), y1 = fmin(y1, h);
	for(int ty = (int)(y0 / TILE); ty * TILE < y1; ty++)
		for(int tx = (int)(x0 / TILE); tx * TILE < x1; tx++) {
			Tile *t = tile_get(page, k, rot, dark, tx, ty);
			if(!t || t->gen != doc.gen[page]) add_want((Job){ .type = J_TILE, .page = page, .k = k, .rot = rot, .dark = dark, .tx = tx, .ty = ty });
		}
}

void
want_end(void)
{
	pthread_mutex_lock(&que);
	if(capwants < nplan) wants = g_realloc(wants, (capwants = nplan + 64) * sizeof *wants);
	nwants = nextwant = 0;
	for(int i = 0; i < nplan; i++) {
		int have = busy && now.type >= 0 && same(&now, &plan[i]);
		for(Come *c = come; c && !have; c = c->next) have = same(&c->j, &plan[i]);
		if(!have) wants[nwants++] = plan[i];
	}
	if(nwants && !started) started = !pthread_create(&thread, NULL, work, NULL);
	if(nwants) busy = 1, pthread_cond_signal(&more);
	pthread_mutex_unlock(&que);
}

static void
free_tile(Tile *t)
{
	if(t->pic && t->pic != t->base) cairo_surface_destroy(t->pic);
	cairo_surface_destroy(t->base);
	g_free(t);
}

static void
free_info(Info *f)
{
	if(!f) return;
	for(int i = 0; i < f->nlink; i++) goal_clear(&f->link[i].g);
	for(int i = 0; i < f->nfield; i++) goal_clear(&f->field[i].g), g_free(f->field[i].name), g_free(f->field[i].text), g_strfreev(f->field[i].items);
	for(int i = 0; i < f->nnote; i++) g_free(f->note[i].text);
	g_free(f->box), g_free(f->link), g_free(f->field), g_free(f->note), g_free(f);
}

static void
free_text(Text *t)
{
	if(t) g_free(t->s), g_free(t->at), g_free(t->f), g_free(t->of), g_free(t);
}

static size_t tile_bytes(const Tile *t) { return (size_t)t->w * t->h * 4 * (t->pic && t->pic != t->base ? 2 : 1); }

/* the ones not looked at for longest go first */
static void
evict(void)
{
	size_t sum = 0;
	for(int i = 0; i < ntiles; i++) sum += tile_bytes(tiles[i]);
	while(sum > BUDGET) {
		int old = -1;
		for(int i = 0; i < ntiles; i++) if(tiles[i]->seen + 2 < clock_ && (old < 0 || tiles[i]->seen < tiles[old]->seen)) old = i;
		if(old < 0) return;
		sum -= tile_bytes(tiles[old]);
		free_tile(tiles[old]);
		tiles[old] = tiles[--ntiles];
	}
}

int
doc_take(void)
{
	Come *c, *next;
	int n = 0;
	pthread_mutex_lock(&que);
	c = come, come = NULL;
	pthread_mutex_unlock(&que);
	clock_++;
	for(; c; c = next, n++) {
		next = c->next;
		if(c->j.epoch != epoch) {
			if(c->tile) free_tile(c->tile);
			free_info(c->info), free_text(c->text);
		} else if(c->tile) {
			Tile *t = c->tile;
			for(int i = 0; i < ntiles; i++) {        /* the one before a change */
				Tile *o = tiles[i];
				if(o->page == t->page && o->k == t->k && o->rot == t->rot && o->dark == t->dark && o->tx == t->tx && o->ty == t->ty) {
					free_tile(o), tiles[i--] = tiles[--ntiles];
				}
			}
			tiles = g_realloc(tiles, (ntiles + 1) * sizeof *tiles);
			t->seen = clock_;
			tiles[ntiles++] = t;
		} else if(c->info) {
			free_info(doc.info[c->j.page]);
			doc.info[c->j.page] = c->info;
			if(c->info->nfield) doc.has_fields = 1;
		} else if(c->text) {
			free_text(doc.text[c->j.page]);
			doc.text[c->j.page] = c->text;
		}
		g_free(c);
	}
	if(n) evict();
	return n;
}

void
doc_settle(void)
{
	pthread_mutex_lock(&que);
	while(started && (busy || nextwant < nwants)) pthread_cond_wait(&rest, &que);
	pthread_mutex_unlock(&que);
}

/* --------------------------------------------------------------- pictures */

void
page_px(int page, double k, int rot, int *w, int *h)
{
	double pw = doc.size[page].w * k, ph = doc.size[page].h * k;
	*w = (int)fmax(1, round(rot & 1 ? ph : pw)), *h = (int)fmax(1, round(rot & 1 ? pw : ph));
}

void
page_matrix(cairo_matrix_t *m, int page, double k, int rot)
{
	double w = doc.size[page].w * k, h = doc.size[page].h * k;
	switch(rot & 3) {
	case 0: cairo_matrix_init(m, k, 0, 0, k, 0, 0); break;
	case 1: cairo_matrix_init(m, 0, k, -k, 0, h, 0); break;
	case 2: cairo_matrix_init(m, -k, 0, 0, -k, w, h); break;
	case 3: cairo_matrix_init(m, 0, -k, k, 0, 0, w); break;
	}
}

Tile *
tile_get(int page, double k, int rot, int dark, int tx, int ty)
{
	for(int i = 0; i < ntiles; i++) {
		Tile *t = tiles[i];
		if(t->page == page && t->k == k && t->rot == rot && t->dark == dark && t->tx == tx && t->ty == ty) { t->seen = clock_; return t; }
	}
	return NULL;
}

static void
ink_into(Tile *t, const double *box)
{
	cairo_t *cr = cairo_create(t->pic);
	cairo_matrix_t m;
	page_matrix(&m, t->page, t->k, t->rot);
	cairo_translate(cr, -t->tx * TILE, -t->ty * TILE);
	cairo_transform(cr, &m);
	if(box) {
		/* whole pixels, or the edge of what is painted again would show */
		double g = 2 / t->k, x0, y0, x1, y1;
		cairo_rectangle(cr, box[0] - g, box[1] - g, box[2] - box[0] + 2 * g, box[3] - box[1] + 2 * g);
		cairo_save(cr);
		cairo_identity_matrix(cr);
		cairo_path_extents(cr, &x0, &y0, &x1, &y1);
		cairo_new_path(cr);
		cairo_rectangle(cr, floor(x0), floor(y0), ceil(x1) - floor(x0), ceil(y1) - floor(y0));
		cairo_clip(cr);
		cairo_restore(cr);
		cairo_rectangle(cr, box[0] - g, box[1] - g, box[2] - box[0] + 2 * g, box[3] - box[1] + 2 * g);
		cairo_new_path(cr);
	}
	cairo_save(cr);
	cairo_identity_matrix(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_surface(cr, t->base, 0, 0);
	cairo_paint(cr);
	cairo_restore(cr);
	ink_draw(cr, &ink[t->page], t->dark);
	cairo_destroy(cr);
}

void
tile_ink(Tile *t)
{
	const Ink *k = &ink[t->page];
	int any = 0;
	if(t->pic && t->inked == k->version) return;
	for(int i = 0; i < k->n && !any; i++) any = k->v[i]->kind != K_DROP;
	t->inked = k->version;
	if(!any) {
		if(t->pic && t->pic != t->base) cairo_surface_destroy(t->pic);
		t->pic = t->base;
		return;
	}
	if(!t->pic || t->pic == t->base) t->pic = cairo_image_surface_create(CAIRO_FORMAT_RGB24, t->w, t->h);
	ink_into(t, NULL);
}

void
tiles_marked(int page, const double box[4])
{
	for(int i = 0; i < ntiles; i++) {
		Tile *t = tiles[i];
		if(t->page != page || !t->pic) continue;
		if(t->pic == t->base) t->pic = NULL, tile_ink(t);
		else ink_into(t, box), t->inked = ink[page].version;
	}
}

void
tile_draw(cairo_t *cr, Tile *t, double x, double y)
{
	x += t->tx * TILE, y += t->ty * TILE;
	if(!ui_visible(cr, x, y, t->w, t->h)) return;
	tile_ink(t);
	cairo_set_source_surface(cr, t->pic, x, y);
	cairo_rectangle(cr, x, y, t->w, t->h);
	cairo_fill(cr);
}

int
page_ready(int page, double k, int rot, int dark)
{
	int w, h;
	page_px(page, k, rot, &w, &h);
	for(int ty = 0; ty * TILE < h; ty++)
		for(int tx = 0; tx * TILE < w; tx++) if(!tile_get(page, k, rot, dark, tx, ty)) return 0;
	return 1;
}

int
page_draw(cairo_t *cr, int page, double k, int rot, int dark, double x, double y)
{
	int w, h, whole = 1;
	double c0, c1, c2, c3;
	page_px(page, k, rot, &w, &h);
	if(!ui_visible(cr, x, y, w, h)) return 1;
	cairo_clip_extents(cr, &c0, &c1, &c2, &c3);
	for(int ty = 0; ty * TILE < h; ty++)
		for(int tx = 0; tx * TILE < w; tx++) {
			double ax = x + tx * TILE, ay = y + ty * TILE;
			if(ax < c2 && ay < c3 && ax + TILE > c0 && ay + TILE > c1) whole &= tile_get(page, k, rot, dark, tx, ty) != NULL;
		}
	if(!whole) {
		set_color(cr, dark ? &c_bg2 : &c_fg);
		cairo_rectangle(cr, x, y, w, h);
		cairo_fill(cr);
		/* pictures of another size will do until then, the small ones first */
		for(double last = 0;;) {
			double best = 1e9;
			for(int i = 0; i < ntiles; i++) {
				Tile *t = tiles[i];
				if(t->page == page && t->rot == rot && t->dark == dark && t->k != k && t->k > last && t->k < best) best = t->k;
			}
			if(best == 1e9) break;
			last = best;
			for(int i = 0; i < ntiles; i++) {
				Tile *t = tiles[i];
				if(t->page != page || t->rot != rot || t->dark != dark || t->k != best) continue;
				cairo_save(cr);
				cairo_rectangle(cr, x, y, w, h);
				cairo_clip(cr);
				cairo_translate(cr, x, y);
				cairo_scale(cr, k / t->k, k / t->k);
				tile_ink(t);
				cairo_set_source_surface(cr, t->pic, t->tx * TILE, t->ty * TILE);
				cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
				cairo_rectangle(cr, t->tx * TILE, t->ty * TILE, t->w, t->h);
				cairo_fill(cr);
				cairo_restore(cr);
			}
		}
	}
	for(int ty = 0; ty * TILE < h; ty++)
		for(int tx = 0; tx * TILE < w; tx++) {
			Tile *t = tile_get(page, k, rot, dark, tx, ty);
			if(t) tile_draw(cr, t, x, y);
		}
	return whole;
}

/* ------------------------------------------------------------------- open */

static void
found(int page, int index, const char *own, size_t len, const char *contents)
{
	const char *p = own, *end = own + len;
	Mark *m;
	int any = 0;
	if(page >= doc.n) return;
	while((m = mark_read(&p, end))) {
		/* a remark may have been changed by another program */
		if((m->kind == K_NOTE || IS_WORDS(m)) && g_strcmp0(contents, m->text ? m->text : "")) {
			Mark *n = mark_like(m, m->rgb, m->width, contents);
			mark_unref(m), m = n;
		}
		ink_add(&ink[page], m), any = 1;
	}
	if(!any) return;
	mine = g_realloc(mine, (nmine + 1) * sizeof *mine);
	mine[nmine++] = (PdfDrop){ page, index };
}

/* with pop held */
static void
set_hidden(int page, int index, int hide)
{
	PopplerPage *p = poppler_document_get_page(pdf, page);
	GList *l = p ? poppler_page_get_annot_mapping(p) : NULL;
	PopplerAnnotMapping *m = g_list_nth_data(l, index);
	if(m) {
		PopplerAnnotFlag f = poppler_annot_get_flags(m->annot);
		poppler_annot_set_flags(m->annot, hide ? f | POPPLER_ANNOT_FLAG_HIDDEN : f & ~POPPLER_ANNOT_FLAG_HIDDEN);
	}
	poppler_page_free_annot_mapping(l);
	if(p) g_object_unref(p);
}

static void
walk(PopplerIndexIter *it, int depth)
{
	if(!it || depth > 32) return;
	do {
		PopplerAction *a = poppler_index_iter_get_action(it);
		PopplerIndexIter *c = poppler_index_iter_get_child(it);
		if(a) {
			doc.toc = g_realloc(doc.toc, (doc.ntoc + 1) * sizeof *doc.toc);
			doc.toc[doc.ntoc++] = (Entry){ depth, g_strdup(a->any.title ? a->any.title : ""), goal_of(a) };
			poppler_action_free(a);
		}
		if(c) walk(c, depth + 1), poppler_index_iter_free(c);
	} while(poppler_index_iter_next(it));
}

int
doc_open(const char *path, const char *password, char **err)
{
	GError *e = NULL;
	char *data;
	gsize len;
	GBytes *b;
	PopplerDocument *d;
	PopplerIndexIter *it;
	int r = 2;
	if(!g_file_get_contents(path, &data, &len, &e)) goto bad;
	b = g_bytes_new_take(data, len);
	pthread_mutex_lock(&pop);
	d = poppler_document_new_from_bytes(b, password, &e);
	if(d && poppler_document_get_n_pages(d) < 1) g_object_unref(d), d = NULL, g_set_error(&e, POPPLER_ERROR, POPPLER_ERROR_DAMAGED, "it has no pages");
	pthread_mutex_unlock(&pop);
	if(!d) {
		if(g_error_matches(e, POPPLER_ERROR, POPPLER_ERROR_ENCRYPTED)) r = 1;
		g_bytes_unref(b);
		goto bad;
	}
	{
		char *p = g_strdup(path), *w = g_strdup(password);     /* may be the ones that go now */
		doc_close();
		doc.path = p, secret = w;
	}
	pthread_mutex_lock(&pop);
	epoch++;
	pdf = d, bytes = b;
	doc.bytes = len;
	doc.n = poppler_document_get_n_pages(d);
	doc.size = g_malloc0(doc.n * sizeof *doc.size);
	doc.label = g_new0(char *, doc.n + 1);
	doc.info = g_new0(Info *, doc.n), doc.text = g_new0(Text *, doc.n), doc.gen = g_new0(unsigned, doc.n);
	for(int i = 0; i < doc.n; i++) {
		PopplerPage *p = poppler_document_get_page(d, i);
		double w = 612, h = 792;
		char no[16], *l;
		if(p) {
			poppler_page_get_size(p, &w, &h);
			l = poppler_page_get_label(p);
			snprintf(no, sizeof no, "%d", i + 1);
			if(l && *l && strcmp(l, no)) doc.label[i] = l;
			else g_free(l);
			g_object_unref(p);
		}
		doc.size[i].w = (float)fmax(1, w), doc.size[i].h = (float)fmax(1, h);
	}
	doc.title = poppler_document_get_title(d), doc.author = poppler_document_get_author(d);
	if((it = poppler_index_iter_new(d))) walk(it, 0), poppler_index_iter_free(it);
	marks_open(doc.n);
	if(memmem(data, len, "/Qari", 5)) pdf_marks(data, len, secret, found);
	for(int i = 0; i < nmine; i++) set_hidden(mine[i].page, mine[i].index, 1);
	ink_changed = 0;
	pthread_mutex_unlock(&pop);
	return 0;
bad:
	*err = g_strdup(e ? e->message : "it cannot be read");
	g_clear_error(&e);
	return r;
}

void
doc_close(void)
{
	pthread_mutex_lock(&que);
	nwants = nextwant = 0;
	pthread_mutex_unlock(&que);
	pthread_mutex_lock(&pop);
	epoch++;
	for(int i = 0; i < doc.n; i++) free_info(doc.info[i]), free_text(doc.text[i]);
	for(int i = 0; i < doc.ntoc; i++) g_free(doc.toc[i].title), goal_clear(&doc.toc[i].g);
	for(int i = 0; i < doc.n; i++) g_free(doc.label[i]);
	g_free(doc.path), g_free(doc.size), g_free(doc.label), g_free(doc.toc), g_free(doc.info), g_free(doc.text), g_free(doc.gen), g_free(doc.title), g_free(doc.author);
	memset(&doc, 0, sizeof doc);
	while(ntiles) free_tile(tiles[--ntiles]);
	marks_close();
	g_free(mine), mine = NULL, nmine = 0;
	g_free(secret), secret = NULL;
	if(pdf) g_object_unref(pdf), pdf = NULL;
	if(bytes) g_bytes_unref(bytes), bytes = NULL;
	pthread_mutex_unlock(&pop);
}

/* ------------------------------------------------------------------ forms */

static void
fields_changed(void)
{
	/* the same field may be on many pages, and poppler paints it on all */
	for(int i = 0; i < doc.n; i++) if(!doc.info[i] || doc.info[i]->nfield) doc.gen[i]++;
	doc.changed = 1;
}

static void
with_field(int page, int index, void (*fn)(PopplerFormField *, const void *), const void *arg)
{
	PopplerPage *p;
	GList *l;
	PopplerFormFieldMapping *m;
	pthread_mutex_lock(&pop);
	p = poppler_document_get_page(pdf, page);
	l = p ? poppler_page_get_form_field_mapping(p) : NULL;
	if((m = g_list_nth_data(l, index)) && !poppler_form_field_is_read_only(m->field)) fn(m->field, arg), fields_changed();
	poppler_page_free_form_field_mapping(l);
	if(p) g_object_unref(p);
	pthread_mutex_unlock(&pop);
}

static void set_text(PopplerFormField *f, const void *s) { poppler_form_field_text_set_text(f, s); }
static void set_typed(PopplerFormField *f, const void *s) { poppler_form_field_choice_set_text(f, s); }
static void
toggle(PopplerFormField *f, const void *s)
{
	(void)s;
	if(poppler_form_field_button_get_button_type(f) == POPPLER_FORM_BUTTON_RADIO) poppler_form_field_button_set_state(f, TRUE);
	else poppler_form_field_button_set_state(f, !poppler_form_field_button_get_state(f));
}
static void
choose(PopplerFormField *f, const void *s)
{
	int i = *(const int *)s;
	if(poppler_form_field_choice_can_select_multiple(f)) poppler_form_field_choice_toggle_item(f, i);
	else poppler_form_field_choice_unselect_all(f), poppler_form_field_choice_select_item(f, i);
}

/* n: the number among the fields of info, which knows what it is for poppler */
static Field *field(int page, int n) { Info *f = doc.info[page]; return f && n >= 0 && n < f->nfield ? &f->field[n] : NULL; }

void
doc_field_text(int page, int n, const char *s)
{
	Field *f = field(page, n);
	if(f) with_field(page, f->index, f->type == F_CHOICE ? set_typed : set_text, s);
}
void doc_field_toggle(int page, int n) { Field *f = field(page, n); if(f) with_field(page, f->index, toggle, NULL); }
void doc_field_choose(int page, int n, int item) { Field *f = field(page, n); if(f) with_field(page, f->index, choose, &item); }

void
doc_foreign_hide(int page, int index, int hide)
{
	pthread_mutex_lock(&pop);
	set_hidden(page, index, hide);
	doc.gen[page]++;
	pthread_mutex_unlock(&pop);
}

/* ------------------------------------------------------------------- save */

typedef struct { PdfMark m; GString *ops, *own; GArray *path, *lens; char *text; } Put;

/* strokes of one pen that follow each other are one annotation */
static GPtrArray *
gather(void)
{
	GPtrArray *all = g_ptr_array_new();
	for(int pass = 0; pass < 2; pass++)
	for(int page = 0; page < ink_pages; page++) {
		Put *p = NULL;
		const Mark *last = NULL;
		for(int i = 0; i < ink[page].n; i++) {
			const Mark *m = ink[page].v[i];
			static const char *const sub[] = { "Ink", "Ink", "Highlight", "Underline", "StrikeOut", "Text", "FreeText" };
			int under = m->kind == K_MARKER || m->kind == K_HIGHLIGHT, len = 0;
			if(m->kind == K_DROP || under == pass) continue;       /* what colours the paper goes first */
			if(!p || !IS_INK(m) || last->kind != m->kind || last->rgb != m->rgb || last->width != m->width) {
				p = g_new0(Put, 1);
				p->ops = g_string_new(""), p->own = g_string_new("");
				p->path = g_array_new(FALSE, FALSE, sizeof(double)), p->lens = g_array_new(FALSE, FALSE, sizeof(int));
				p->m = (PdfMark){ .page = page, .subtype = sub[m->kind], .rgb = m->rgb, .width = m->width, .blend = under ? "Darken" : NULL,
				                  .rect = { m->x0, m->y0, m->x1, m->y1 }, .contents = m->text };
				if(!m->text && !IS_INK(m)) p->m.contents = "";
				g_ptr_array_add(all, p);
			}
			last = m;
			p->m.rect[0] = fmin(p->m.rect[0], m->x0), p->m.rect[1] = fmin(p->m.rect[1], m->y0);
			p->m.rect[2] = fmax(p->m.rect[2], m->x1), p->m.rect[3] = fmax(p->m.rect[3], m->y1);
			mark_ops(p->ops, m), mark_write(p->own, m);
			if(IS_INK(m)) {
				for(int j = 0; j < m->n; j++, len++) { double q[2] = { m->p[j].x, m->p[j].y }; g_array_append_vals(p->path, q, 2); }
				g_array_append_val(p->lens, len);
			} else if(IS_WORDS(m)) {
				for(int j = 0; j + 1 < m->n; j += 2, len += 4) {
					double a = m->p[j].x, b = m->p[j].y, c = m->p[j+1].x, d = m->p[j+1].y, q[8] = { a, b, c, b, a, d, c, d };
					g_array_append_vals(p->path, q, 8);
				}
				g_array_append_val(p->lens, len);
			}
		}
	}
	return all;
}

static GBytes *
with_forms(void)
{
	int fd = memfd_create("qari", MFD_CLOEXEC);
	char uri[64];
	GBytes *b = NULL;
	struct stat st;
	char *d;
	if(fd < 0) return NULL;
	/* by its name: poppler_document_save_to_fd() of 26.09 does not flush */
	snprintf(uri, sizeof uri, "file:///proc/self/fd/%d", fd);
	GError *e = NULL;
	if(poppler_document_save(pdf, uri, &e) && !fstat(fd, &st) && st.st_size > 0) {
		off_t at = 0;
		ssize_t r = 1;
		d = g_malloc(st.st_size);
		while(at < st.st_size && (r = pread(fd, d + at, st.st_size - at, at)) > 0) at += r;
		if(at == st.st_size) b = g_bytes_new_take(d, st.st_size);
		else g_free(d);
	}
	if(e) fprintf(stderr, "qari: %s\n", e->message), g_error_free(e);
	close(fd);
	return b;
}

int
doc_save(const char *path, const char *author, char **err)
{
	char real[PATH_MAX], *tmp, *dir;
	GPtrArray *put;
	GArray *drop;
	PdfMark *m;
	GBytes *b;
	const char *bad = NULL;
	struct stat st;
	mode_t mode;
	int fd;
	if(!doc.path) { *err = g_strdup("nothing is open"); return 0; }
	if(!realpath(path, real)) snprintf(real, sizeof real, "%s", path);     /* a link stays one */
	if(!stat(real, &st)) mode = st.st_mode & 0777;
	else { mode_t u = umask(0); umask(u); mode = 0666 & ~u; }
	dir = g_path_get_dirname(real);
	tmp = g_strdup_printf("%s/.qari-XXXXXX", dir);
	g_free(dir);
	if(!stat(real, &st) && access(real, W_OK)) { *err = g_strdup(g_strerror(errno)); g_free(tmp); return 0; }
	if((fd = mkstemp(tmp)) < 0) { *err = g_strdup(g_strerror(errno)); g_free(tmp); return 0; }

	pthread_mutex_lock(&pop);
	put = gather();
	drop = g_array_new(FALSE, FALSE, sizeof(PdfDrop));
	if(nmine) g_array_append_vals(drop, mine, nmine);
	for(int i = 0; i < ink_pages; i++)
		for(int j = 0; j < ink[i].n; j++)
			if(ink[i].v[j]->kind == K_DROP) { PdfDrop d = { i, (int)ink[i].v[j]->width }; g_array_append_val(drop, d); }
	m = g_new0(PdfMark, put->len + 1);
	for(guint i = 0; i < put->len; i++) {
		Put *p = put->pdata[i];
		p->m.ops = p->ops->str, p->m.own = p->own->str;
		p->m.path = (double *)p->path->data, p->m.lens = (int *)p->lens->data, p->m.nlens = (int)p->lens->len;
		m[i] = p->m;
	}
	b = doc.changed ? with_forms() : g_bytes_ref(bytes);
	if(!b) bad = "poppler cannot write the form";
	else {
		gsize n;
		const char *d = g_bytes_get_data(b, &n);
		if(put->len || (drop->len && (ink_changed || doc.changed)))
			bad = pdf_write(d, n, secret, (PdfDrop *)drop->data, (int)drop->len, m, (int)put->len, author, fd);
		else                                      /* nothing is new: the same bytes */
			for(gsize at = 0; at < n && !bad;) {
				ssize_t w = write(fd, d + at, n - at);
				if(w <= 0) bad = g_strerror(errno);
				else at += w;
			}
		g_bytes_unref(b);
	}
	pthread_mutex_unlock(&pop);
	for(guint i = 0; i < put->len; i++) {
		Put *p = put->pdata[i];
		g_string_free(p->ops, TRUE), g_string_free(p->own, TRUE), g_array_free(p->path, TRUE), g_array_free(p->lens, TRUE), g_free(p);
	}
	g_ptr_array_free(put, TRUE), g_array_free(drop, TRUE), g_free(m);
	/* beside the old file, and then in its place */
	if(!bad && (fchmod(fd, mode) || fsync(fd))) bad = g_strerror(errno);
	if(close(fd) && !bad) bad = g_strerror(errno);
	if(!bad && rename(tmp, real)) bad = g_strerror(errno);
	if(bad) unlink(tmp), *err = g_strdup(bad);
	g_free(tmp);
	if(bad) return 0;
	return 1;
}
