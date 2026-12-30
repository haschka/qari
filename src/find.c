/*
 * find.c - incremental search, as in emacs.
 *
 * The text of the pages is fetched by the thread, from the page looked at
 * onwards, and kept. A page is searched when its text is there; the first
 * match after the place where the search began is gone to.
 *
 * MIT License.
 */
#define _GNU_SOURCE
#include "app.h"

#include <stdio.h>
#include <string.h>

Hits *hits;
int hit_page = -1, hit_i;

static GString *q;                      /* what is searched for */
static char *before;                    /* the last time        */
static int on, regexp, back_, cased, wrapped, failing;
static gunichar *qf;
static int nqf;
static GRegex *re;
static char *re_err;

static struct { int on, page, at, back; } seek;     /* looking for the next from there */
static struct { int page, at; float y; } origin;

static void
drop_hits(void)
{
	for(int i = 0; hits && i < doc.n; i++) g_free(hits[i].v);
	g_free(hits);
	hits = NULL, hit_page = -1;
}

void find_open(void) { drop_hits(); on = 0, seek.on = 0; if(q) g_string_truncate(q, 0); }
int  find_typing(void) { return on; }
int  find_any(void) { return hits != NULL; }

/* ----------------------------------------------------------------- a page */

static int
eq(gunichar a, gunichar b)
{
	if(a == b) return 1;
	if(cased) return 0;
	return a < 0x80 && b < 0x80 ? g_ascii_tolower((char)a) == (char)b : g_unichar_tolower(a) == b;
}

/* the end of a match that begins at i, or 0. A hyphen at the end of a line
 * may be there or not: exam-ple is example, and well-known is itself */
static int
match(const Text *t, int i)
{
	int j = 0;
	for(; j < nqf; i++) {
		if(i >= t->nf) return 0;
		if(t->f[i] == HYPHEN) {
			if(!j) return 0;
			if(qf[j] == '-') j++;
			continue;
		}
		if(!eq(t->f[i], qf[j])) return 0;
		j++;
	}
	return i;
}

static void
add_hit(Hits *h, int a, int b)
{
	if(b <= a) return;
	if(!(h->n & (h->n - 1))) h->v = g_realloc(h->v, (h->n ? h->n * 2 : 1) * sizeof *h->v);
	h->v[h->n++] = (Span){ a, b };
}

static void
search_page(int page)
{
	const Text *t = doc.text[page];
	Hits *h = &hits[page];
	h->done = 1;
	if(re) {
		GMatchInfo *m;
		g_regex_match(re, t->s, 0, &m);
		while(g_match_info_matches(m)) {
			int a, b;
			g_match_info_fetch_pos(m, 0, &a, &b);
			add_hit(h, (int)g_utf8_pointer_to_offset(t->s, t->s + a), (int)g_utf8_pointer_to_offset(t->s, t->s + b));
			if(!g_match_info_next(m, NULL)) break;
		}
		g_match_info_free(m);
		return;
	}
	if(!nqf) return;
	for(int i = 0; i < t->nf; i++) {
		int e = eq(t->f[i], qf[0]) ? match(t, i) : 0;
		if(e) add_hit(h, t->of[i], t->of[e - 1] + 1), i = e - 1;
	}
}

/* ------------------------------------------------------------- the search */

static void
look(void)
{
	int step = seek.back ? -1 : 1;
	if(!seek.on || !hits) return;
	for(int s = 0; s <= doc.n; s++) {
		int p = ((seek.page + s * step) % doc.n + doc.n) % doc.n, best = -1;
		if(!hits[p].done) {
			if(!doc.text[p]) return;             /* it comes */
			search_page(p);
		}
		for(int i = 0; i < hits[p].n; i++) {
			int a = hits[p].v[i].a;
			if(!s && (step > 0 ? a < seek.at : a > seek.at)) continue;
			best = i;
			if(step > 0) break;
		}
		if(best < 0) continue;
		seek.on = failing = 0;
		wrapped = s && (step > 0 ? p <= seek.page : p >= seek.page);
		hit_page = p, hit_i = best;
		go_letter(p, hits[p].v[best].a, hits[p].v[best].b);
		return;
	}
	seek.on = 0, failing = 1, hit_page = -1;
}

static void
restart(void)
{
	char *n;
	drop_hits();
	g_free(qf), qf = NULL, nqf = 0;
	if(re) g_regex_unref(re), re = NULL;
	g_free(re_err), re_err = NULL;
	failing = wrapped = 0;
	if(!q->len || !doc.n) { seek.on = 0; return; }
	/* lower case finds both, as in emacs */
	n = g_utf8_strdown(q->str, -1);
	cased = strcmp(n, q->str) != 0;
	g_free(n);
	if(regexp) {
		GError *e = NULL;
		re = g_regex_new(q->str, G_REGEX_OPTIMIZE | G_REGEX_MULTILINE | (cased ? 0 : G_REGEX_CASELESS), 0, &e);
		if(!re) { re_err = g_strdup(e->message), g_error_free(e), failing = 1; return; }
	} else {
		int *of;
		fold(q->str, &qf, &of, &nqf);
		g_free(of);
	}
	hits = g_new0(Hits, doc.n);
	seek.on = 1, seek.page = origin.page, seek.at = origin.at, seek.back = back_;
	find_come();
}

void
find_come(void)
{
	if(!hits) return;
	look();
	for(int i = 0; i < doc.n; i++) if(!hits[i].done && doc.text[i]) search_page(i);
}

/* some at a time, the way the search goes */
void
find_want(void)
{
	int from = seek.on ? seek.page : hit_page >= 0 ? hit_page : page_now(), n = 0;
	if(!hits) return;
	for(int s = 0; s < doc.n && n < 32; s++) {
		int p = ((from + (back_ ? -s : s)) % doc.n + doc.n) % doc.n;
		if(!doc.text[p]) want(J_TEXT, p), n++;
	}
}

void
find_next(int back)
{
	if(!hits) { if(before) g_string_assign(q, before), origin.page = page_now(), origin.at = letter_now(), back_ = back, restart(); return; }
	if(hit_page >= 0) {
		int a = hits[hit_page].v[hit_i].a;
		seek.page = hit_page, seek.at = back ? a - 1 : a + 1;
	} else seek.page = page_now(), seek.at = letter_now();
	seek.back = back_ = back, seek.on = 1;
	look();
}

void
find_to(int page, int i)
{
	if(!hits || page >= doc.n || i >= hits[page].n) return;
	hit_page = page, hit_i = i, seek.on = 0;
	go_letter(page, hits[page].v[i].a, hits[page].v[i].b);
}

void
find_stop(void)
{
	drop_hits();
	on = seek.on = failing = 0;
	ui_redraw();
}

int
find_total(int *number, int *whole)
{
	int n = 0;
	*number = 0, *whole = 1;
	for(int i = 0; hits && i < doc.n; i++) {
		if(i == hit_page) *number = n + hit_i + 1;
		n += hits[i].n;
		if(!hits[i].done) *whole = 0;
	}
	return n;
}

/* ----------------------------------------------------------------- typing */

void
find_start(int back, int rx)
{
	if(!doc.n) return;
	if(!q) q = g_string_new("");
	if(hits) find_stop();
	g_string_truncate(q, 0);
	on = 1, regexp = rx, back_ = back;
	origin.page = page_now(), origin.at = letter_now();
	ui_redraw();
}

void
find_for(const char *s, int rx)
{
	find_start(0, rx);
	if(!q) return;
	g_string_assign(q, s);
	on = 0;
	g_free(before), before = g_strdup(s);
	restart();
}

static void
end(void)
{
	on = 0;
	if(q->len) g_free(before), before = g_strdup(q->str);
	if(!q->len) find_stop();
}

static void
typed(const char *s)
{
	if(!on || !g_utf8_validate(s, -1, NULL)) return;
	g_string_append_len(q, s, (gssize)strcspn(s, "\r\n"));
	restart();
	ui_redraw();
}

int
find_key(const char *k, const char *text)
{
	if(!on) return 0;
	if(!strcmp(k, "C-s") || !strcmp(k, "C-r")) {
		int back = k[2] == 'r';
		if(!q->len) { back_ = back; if(before) typed(before); }
		else find_next(back);
	} else if(!strcmp(k, "C-g") || !strcmp(k, "ESC")) {
		find_stop();
		go_page(origin.page, -2, 0);
	} else if(!strcmp(k, "RET")) end();
	else if(!strcmp(k, "DEL")) {
		if(q->len) g_string_truncate(q, g_utf8_prev_char(q->str + q->len) - q->str), restart();
	} else if(!strcmp(k, "C-u")) g_string_truncate(q, 0), restart();
	else if(!strcmp(k, "M-r")) regexp = !regexp, restart();
	else if(!strcmp(k, "C-y")) ui_paste(0, typed);
	else if((unsigned char)*text >= 0x20 && *text != 0x7f) typed(text);
	else if(*k) { end(); return 0; }           /* it does what it always does */
	return 1;
}

void
find_echo(void)
{
	static char label[64], hint[256];
	int i, whole, n;
	if(!on) { ui_echo(NULL, NULL, 0, NULL); return; }
	n = find_total(&i, &whole);
	snprintf(label, sizeof label, "%s%si-search%s", failing && q->len ? "failing " : wrapped ? "wrapped " : "", regexp ? "regexp " : "", back_ ? " backward" : "");
	if(re_err) snprintf(hint, sizeof hint, "%s", re_err);
	else if(!q->len) snprintf(hint, sizeof hint, "%s%s", before ? "C-s for " : "", before ? before : "");
	else snprintf(hint, sizeof hint, "%d of %d%s   C-s next   C-r previous   RET stays   C-g goes back", i, n, whole ? "" : "+");
	ui_echo(label, q->str, (int)q->len, hint);
}
