/*
 * selftest.h - qari --selftest: a document made here, and everything done to
 * it that a hand would do, without a display.
 */
static int failed;
static void check(int ok, int line, const char *what) { if(!ok) printf("FAILED selftest.h:%d: %s\n", line, what), failed++; }
#define CHECK(c) check(!!(c), __LINE__, #c)

static char tdir[] = "/tmp/qari-test-XXXXXX";
static char *tpath(const char *n) { static char p[4][PATH_MAX]; static int i; i = (i + 1) & 3; snprintf(p[i], sizeof p[i], "%s/%s", tdir, n); return p[i]; }

/* three pages: a form, one that lies on its side, one with a crop box that
 * does not begin at 0 */
static void
make_pdf(const char *path)
{
	static const char s1[] = "BT /F 12 Tf 72 700 Td (An exam-) Tj 0 -16 Td (ple of a well-) Tj 0 -16 Td (known Word here) Tj ET";
	static const char s2[] = "BT /F 12 Tf 72 700 Td (word on its side) Tj ET", s3[] = "BT /F 12 Tf 150 600 Td (cropped word) Tj ET";
	const char *o[] = {
		"<</Type/Catalog/Pages 2 0 R/Outlines 14 0 R/AcroForm<</Fields[10 0 R 11 0 R]/DR<</Font<</Helv 9 0 R>>>>/DA(/Helv 0 Tf 0 g)>>>>",
		"<</Type/Pages/Kids[3 0 R 4 0 R 5 0 R]/Count 3/MediaBox[0 0 595 842]/Resources<</Font<</F 9 0 R>>>>>>",
		"<</Type/Page/Parent 2 0 R/Contents 6 0 R/Annots[10 0 R 11 0 R 12 0 R 13 0 R 16 0 R]>>",
		"<</Type/Page/Parent 2 0 R/Rotate 90/Contents 7 0 R>>",
		"<</Type/Page/Parent 2 0 R/CropBox[100 50 500 750]/Contents 8 0 R>>",
		NULL, NULL, NULL,
		"<</Type/Font/Subtype/Type1/BaseFont/Helvetica/Encoding/WinAnsiEncoding>>",
		"<</Type/Annot/Subtype/Widget/FT/Tx/T(name)/Rect[72 500 272 520]/F 4/DA(/Helv 12 Tf 0 g)/P 3 0 R>>",
		"<</Type/Annot/Subtype/Widget/FT/Btn/T(ok)/Rect[72 460 90 478]/F 4/P 3 0 R/V/Off/AS/Off/AP<</N<</Yes 17 0 R/Off 18 0 R>>>>>>",
		"<</Type/Annot/Subtype/Link/Rect[72 400 172 420]/Border[0 0 0]/Dest[5 0 R/XYZ 100 600 null]>>",
		"<</Type/Annot/Subtype/Highlight/Rect[300 600 400 620]/QuadPoints[300 620 400 620 300 600 400 600]/C[1 0 0]/Contents(of others)/F 4/P 3 0 R>>",
		"<</Type/Outlines/First 15 0 R/Last 15 0 R/Count 1>>",
		"<</Title(Third)/Parent 14 0 R/Dest[5 0 R/XYZ 100 600 null]>>",
		"<</Type/Annot/Subtype/Popup/Parent 13 0 R/Rect[400 600 500 700]>>",
		"<</Type/XObject/Subtype/Form/BBox[0 0 18 18]/Length 14>>stream\n0 0 18 18 re f\nendstream",
		"<</Type/XObject/Subtype/Form/BBox[0 0 18 18]/Length 0>>stream\n\nendstream",
	};
	const char *st[] = { s1, s2, s3 };
	int n = G_N_ELEMENTS(o);
	long at[32];
	FILE *f = fopen(path, "wb");
	if(!f) { perror(path); exit(1); }
	fputs("%PDF-1.7\n", f);
	for(int i = 0; i < n; i++) {
		at[i] = ftell(f);
		fprintf(f, "%d 0 obj\n", i + 1);
		if(o[i]) fprintf(f, "%s\nendobj\n", o[i]);
		else fprintf(f, "<</Length %zu>>stream\n%s\nendstream\nendobj\n", strlen(st[i - 5]), st[i - 5]);
	}
	at[n] = ftell(f);
	fprintf(f, "xref\n0 %d\n0000000000 65535 f \n", n + 1);
	for(int i = 0; i < n; i++) fprintf(f, "%010ld 00000 n \n", at[i]);
	fprintf(f, "trailer<</Size %d/Root 1 0 R>>\nstartxref\n%ld\n%%%%EOF\n", n + 1, at[n]);
	fclose(f);
}

static void
feed(int type, int t, double x, double y, double pr)     /* in points of the page curp */
{
	static double clock__ = 100;
	Ptr p = { .type = type, .tool = t, .id = t == T_TOUCH ? 7 : -1, .button = 1, .pressure = pr, .t = clock__ += 0.02 };
	double w[4];
	to_win(curp, x, y, x, y, w);
	p.x = w[0], p.y = w[1];
	click_t = 0;
	ui_feed(&p);
}
static void drag(int t, double x0, double y0, double x1, double y1, double pr0, double pr1)
{
	for(int i = 0; i <= 50; i++) feed(i ? P_MOVE : P_DOWN, t, x0 + (x1 - x0) * i / 50, y0 + (y1 - y0) * i / 50, pr0 + (pr1 - pr0) * i / 50);
	feed(P_UP, t, x1, y1, 0);
}
static void tap(int t, double x, double y) { feed(P_DOWN, t, x, y, 0.5), feed(P_UP, t, x, y, 0); }
static void see(void) { settle(NULL, 1000, 1500); }
static void type(const char *s) { char b[2] = ""; for(; *s; s++) *b = *s, on_key(b, b); }

/* a page as it is painted now, 1.5 pixels to a point */
static cairo_surface_t *
photo(int p)
{
	int w, h;
	cairo_surface_t *s;
	cairo_t *cr;
	want_begin(), want_page(p, 1.5, 0, 0, 0, 0, 1e6, 1e6), want_end();
	doc_settle(), doc_take();
	page_px(p, 1.5, 0, &w, &h);
	s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
	cr = cairo_create(s);
	page_draw(cr, p, 1.5, 0, 0, 0, 0);
	cairo_destroy(cr);
	cairo_surface_flush(s);
	return s;
}

/* how much of two pictures differs, and how much of a is not white */
static double
differ(cairo_surface_t *a, cairo_surface_t *b, double *inked)
{
	int w = cairo_image_surface_get_width(a), h = cairo_image_surface_get_height(a), st = cairo_image_surface_get_stride(a);
	unsigned char *x = cairo_image_surface_get_data(a), *y = b ? cairo_image_surface_get_data(b) : NULL;
	double d = 0, n = 0;
	for(int j = 0; j < h; j++) for(int i = 0; i < w * 4; i++) if(i % 4 != 3) {
		if(y) d += abs(x[j * st + i] - y[j * st + i]) / 765.0;
		n += (255 - x[j * st + i]) / 765.0;
	}
	if(inked) *inked = n;
	return d;
}

static double
dark_at(int p, double x, double y0, double y1)     /* ink on an upright line, in points */
{
	cairo_surface_t *s = photo(p);
	unsigned char *d = cairo_image_surface_get_data(s);
	int st = cairo_image_surface_get_stride(s);
	double n = 0;
	for(int y = (int)(y0 * 1.5); y < y1 * 1.5; y++) n += (255 - d[y * st + (int)(x * 1.5) * 4 + 2]) / 255.0 / 1.5;
	cairo_surface_destroy(s);
	return n;
}

/* our marks become those of a stranger: then poppler paints them */
static void
estrange(const char *from, const char *to)
{
	char *d;
	gsize n;
	if(!g_file_get_contents(from, &d, &n, NULL)) { CHECK(!"read"); return; }
	for(char *p = d; (p = memmem(p, n - (p - d), "/Qari", 5)); p++) p[4] = 'o';
	CHECK(g_file_set_contents(to, d, n, NULL));
	g_free(d);
}

static int
found_n(const char *s, int rx)
{
	int a, b;
	find_for(s, rx), see();
	return find_total(&a, &b);
}

static int
selftest(void)
{
	char *a, cmd[PATH_MAX + 32];
	double thin, thick, n;
	setvbuf(stdout, NULL, _IONBF, 0);
	if(!mkdtemp(tdir)) { perror("mkdtemp"); return 1; }
	setenv("XDG_CONFIG_HOME", tdir, 1);
	memcpy(all, cmds, sizeof cmds), memcpy(all + G_N_ELEMENTS(cmds) - 1, hidden, sizeof hidden), me.cmds = all;
	ui_headless(&me, 96);
	if(!getenv("QARI_LOUD") && !freopen("/dev/null", "w", stderr)) return 1;
	a = tpath("a.pdf"), a = g_strdup(a);
	make_pdf(a);
	see();
	CHECK(open_file(a, NULL) && doc.n == 3);
	see();
	CHECK(doc.size[1].w == 842 && doc.size[1].h == 595 && doc.size[2].w == 400 && doc.size[2].h == 700);
	CHECK(doc.ntoc == 1 && doc.toc[0].g.page == 2 && fabs(doc.toc[0].g.y - 150) < 1);

	/* the search: over the end of a line, either case, and as it is written */
	CHECK(found_n("example", 0) == 1 && hit_page == 0);
	CHECK(found_n("well-known", 0) == 1 && found_n("wellknown", 0) == 1);
	CHECK(found_n("word", 0) == 3 && found_n("Word", 0) == 1);
	CHECK(found_n("wo?rd", 1) == 3 && found_n("(", 1) == 0);
	find_for("word", 0), see();
	find_next(0), see(); CHECK(hit_page == 1);
	find_next(0), see(); CHECK(hit_page == 2);
	find_next(0), see(); CHECK(hit_page == 0);
	find_next(1), see(); CHECK(hit_page == 2);
	find_stop();
	go_page(1, -1, 0);
	cmd_find(0);
	type("exa"), see(); CHECK(hit_page == 0 && find_typing());
	on_key("C-g", ""); CHECK(curp == 1 && !find_any());

	/* the pen: harder is wider; its other end cuts, and undo heals */
	go_page(0, -1, 0), see();
	drag(T_PEN, 100, 550, 400, 550, 0.1, 1);
	CHECK(ink[0].n == 1 && ink[0].v[0]->kind == K_PEN && mtool == SELECT && dirty());
	thin = dark_at(0, 110, 540, 560), thick = dark_at(0, 390, 540, 560);
	CHECK(thin > 0.2 && thick > 2 * thin);
	see();
	feed(P_DOWN, T_ERASER, 250, 530, 0.5), feed(P_MOVE, T_ERASER, 250, 570, 0.5), feed(P_UP, T_ERASER, 250, 570, 0);
	CHECK(ink[0].n == 2 && dark_at(0, 250, 540, 560) < 0.02);
	ui_command("undo"); CHECK(ink[0].n == 1 && dark_at(0, 250, 540, 560) > 0.3);
	ui_command("redo"); CHECK(ink[0].n == 2);
	tap(T_ERASER, 500, 700); CHECK(ink[0].n == 2);
	ui_command("undo"); CHECK(ink[0].n == 1);

	/* words: select, highlight, remark */
	feed(P_DOWN, T_MOUSE, 73, 138, 0.5), feed(P_MOVE, T_MOUSE, 90, 138, 0.5), feed(P_MOVE, T_MOUSE, 200, 170, 0.5), feed(P_UP, T_MOUSE, 200, 170, 0);
	CHECK(ts.on);
	{ char *s = picked_text(); CHECK(!strcmp(s, "An exam-\nple of a well-\nknown Word here")); g_free(s); }
	ui_command("highlight");
	CHECK(ink[0].n == 2 && ink[0].v[1]->kind == K_HIGHLIGHT && ink[0].v[1]->n == 6);
	tap(T_MOUSE, 80, 140); CHECK(nsel == 1);
	ui_command("annotate"); CHECK(ed.what == E_NOTE);
	type("mind this"), on_key("ESC", "");
	CHECK(!g_strcmp0(ink[0].v[1]->text, "mind this"));

	/* a text and a note, on every page, and a marker */
	for(int p = 0; p < 3; p++) {
		go_page(p, -1, 0), see();
		ui_by = -1, ui_command("tool-text");
		tap(T_MOUSE, 120, 300), type("gamma"), on_key("RET", ""), type("Qq"), on_key("C-g", "");
		CHECK(ink[p].v[ink[p].n-1]->kind == K_TEXT && !strcmp(ink[p].v[ink[p].n-1]->text, "gamma\nQq"));
		ui_by = -1, ui_command("tool-note");
		tap(T_MOUSE, 300, 300), type("nota"), on_key("ESC", "");
		ui_by = -1, ui_command("tool-marker");
		drag(T_MOUSE, 100, 250, 300, 260, 0.5, 0.5);
		ui_by = -1, ui_command("tool-ellipse");
		drag(T_MOUSE, 200, 350, 300, 400, 0.5, 0.5);
		ui_by = -1, ui_command("tool-read");
		drag(T_PEN, 50, 420, 350, 450, 1, 0.1);
	}

	/* the form */
	go_page(0, -1, 0), see();
	tap(T_MOUSE, 100, 332); CHECK(ed.what == E_FIELD);
	type("Haschka"), on_key("RET", "");
	tap(T_MOUSE, 80, 373), see();
	CHECK(doc.changed && doc.info[0]->field[1].on && !strcmp(doc.info[0]->field[0].text, "Haschka"));
	tap(T_MOUSE, 100, 432); CHECK(curp == 2);
	ui_command("history-back"); CHECK(curp == 0);

	/* the highlight of somebody else goes, comes back, and goes */
	see();
	CHECK(doc.info[0]->nnote == 1);
	ui_by = -1, ui_command("tool-rubber"), tap(T_MOUSE, 350, 232);
	CHECK(ink[0].v[ink[0].n-1]->kind == K_DROP);
	n = dark_at(0, 390, 225, 240); CHECK(n < 0.1);
	ui_command("undo"), see(); CHECK(dark_at(0, 390, 225, 240) < 0.1); /* red has no less red */
	ui_command("redo"), see();
	ui_by = -1, ui_command("tool-read");

	/* written, read again, and the same */
	{
		cairo_surface_t *was[3], *now;
		int count[3];
		double inked, d;
		for(int p = 0; p < 3; p++) was[p] = photo(p), count[p] = ink[p].n;
		ui_command("save-buffer");
		CHECK(!dirty());
		CHECK(open_file(a, NULL));
		see();
		CHECK(ink[0].n == count[0] - 1 && ink[1].n == count[1] && ink[2].n == count[2] && !dirty());
		CHECK(doc.info[0]->nnote == 0 && doc.info[0]->field[1].on && !g_strcmp0(doc.info[0]->field[0].text, "Haschka"));
		for(int p = 0; p < 3; p++) now = photo(p), d = differ(was[p], now, &inked), CHECK(d < inked * 0.01), cairo_surface_destroy(now);
		/* as others see it; strokes in a row are one annotation */
		estrange(a, tpath("b.pdf"));
		CHECK(open_file(tpath("b.pdf"), NULL));
		see();
		for(int p = 0; p < 3; p++) {
			go_page(p, -1, 0), see();
			CHECK(!ink[p].n && doc.info[p] && doc.info[p]->nnote >= 4);
			now = photo(p), d = differ(was[p], now, &inked);
			if(d > inked * 0.12) printf("page %d: %.0f of %.0f differs\n", p + 1, d, inked), failed++;
			cairo_surface_destroy(now), cairo_surface_destroy(was[p]);
		}
	}
	/* saved twice is not twice there; taken away is gone */
	CHECK(open_file(a, NULL)), see();
	{
		int c = ink[1].n;
		go_page(1, -1, 0), see(), drag(T_PEN, 60, 60, 90, 90, 1, 1), ui_command("save-buffer");
		drag(T_PEN, 90, 60, 60, 90, 1, 1), ui_command("save-buffer");
		CHECK(open_file(a, NULL) && ink[1].n == c + 2);
		see();
		while(ink[1].n) marks_keep(1), ink_remove(&ink[1], 0);
		ui_command("save-buffer");
		CHECK(open_file(a, NULL) && !ink[1].n && ink[0].n && ink[2].n);
	}
	/* what is torn is read as far as it goes, and never further */
	{
		static const char *const bad[] = { "pen 0 1 99999999 0\n1 2 3\n", "pen 0 1 2 0\n1 2 3 4", "note 0 1 1 9999\n1 2 3\nab", "text 0 1 1 0\n1 2 3\n", "drop 0 1 1 0\n1 1 1\n", "", "pen", "pen 0 nan 1 0\n1 1 1" };
		for(size_t i = 0; i < G_N_ELEMENTS(bad); i++) { const char *p = bad[i]; CHECK(!mark_read(&p, p + strlen(p))); }
	}
	/* the help: read, and left by any of these; nothing happens behind it */
	{
		static const char *const out[] = { "<f1>", "ESC", "q", "C-g", "RET", "e" };
		for(size_t i = 0; i < G_N_ELEMENTS(out); i++) {
			ui_press("<f1>"); CHECK(ui_helping());
			ui_press("SPC"), ui_press("<up>"); CHECK(ui_helping());
			see();
			ui_press(out[i]); CHECK(!ui_helping() && mtool == SELECT);
		}
	}
	/* the bars: pulled down and up, beside the pages and in the pane */
	{
		Ptr p = { .type = P_DOWN, .tool = T_MOUSE, .id = -1, .button = 1 };
		Bar b;
		int was = ink_changed;
		side = S_PAGES, go_page(0, -1, 0), see(), ui_shot("/dev/null", 1000, 300);
		for(int which = BAR; ; which = SIDE) {
			double *at = which == BAR ? &sy : &side_y[S_PAGES], end = which == BAR ? th - ch : side_max;
			b = bar_of(which);
			CHECK(end > 0 && b.t > 0);
			p.type = P_DOWN, p.x = b.x - 3, p.y = b.top + 2, ui_feed(&p); CHECK(doing == which);
			p.type = P_MOVE, p.y = b.y + b.h + 50, ui_feed(&p); CHECK(fabs(*at - end) < 1);
			p.y = b.y - 50, ui_feed(&p); CHECK(fabs(*at) < 1);
			p.y = b.y + (b.h - b.t) / 2 + 2, ui_feed(&p); CHECK(*at > end * 0.2 && *at < end * 0.8);
			p.type = P_UP, ui_feed(&p); CHECK(doing == IDLE);
			if(which == SIDE) break;
		}
		side_y[S_PAGES] = 0, ui_shot("/dev/null", 1000, 300);
		{       /* the pane by its rows; that is no click */
			int c = curp;
			p.type = P_DOWN, p.tool = T_TOUCH, p.id = 7, p.x = side_x + side_w / 3, p.y = cy + ch - 20, ui_feed(&p);
			for(int i = 0; i < 10; i++) p.type = P_MOVE, p.y -= 10, ui_feed(&p);
			p.type = P_UP, ui_feed(&p);
			CHECK(side_y[S_PAGES] > 50 && curp == c);
		}
		CHECK(ink_changed == was);
		side = S_NONE, see();
	}
	/* the panes, the slides, every turn */
	for(int i = S_TOC; i <= S_FOUND; i++) side = i, see();
	side = S_NONE;
	for(int i = 0; i < 4; i++) {
		cmd_rotate(1), see();
		go_page(1, -1, 0), see();
		{ int c = ink[1].n; drag(T_PEN, 200, 200, 240, 220, 1, 1); CHECK(ink[1].n == c + 1 && fabsf(ink[1].v[c]->p[0].x - 200) < 1 && fabsf(ink[1].v[c]->p[0].y - 200) < 1); }
	}
	cmd_dual(0), see(), cmd_dual(0), see(), cmd_dual(0), cmd_fit(FIT_PAGE), see(), cmd_fit(FIT_WIDTH);
	go_page(0, -1, 0), cmd_show(0), see();
	CHECK(showing), on_key("SPC", ""), see(), CHECK(curp == 1);
	{ int c = ink[1].n; drag(T_PEN, 300, 300, 340, 320, 1, 1); CHECK(ink[1].n == c + 1 && curp == 1); }
	on_key("p", ""), see(), on_key("RET", ""), see(), CHECK(curp == 2), on_key("ESC", ""), CHECK(!showing);
	/* only the slides; a page that is gone to does not end them */
	go_page(0, -1, 0), ui_command("present-on-screen"), see(), CHECK(showing && !ui_asking());
	on_key("SPC", ""), see(), CHECK(curp == 1), on_key("m", ""), see(), CHECK(showing);
	on_key("<left>", ""), see(), CHECK(curp == 0), on_key("<right>", ""), see(), CHECK(curp == 1);
	ui_command("goto-page 1"), see(), CHECK(showing && curp == 0), on_key("SPC", ""), see(), CHECK(curp == 1);
	on_key("ESC", ""), CHECK(!showing);
	accept_screen("nowhere"), CHECK(!showing);
	ui_command("toggle-tools"), see(), ui_command("paper-black"), see();

	for(const Key *q = keys; q->seq; q++) {     /* every key has its command, and only one */
		const Cmd *c;
		for(c = all; c->name && strcmp(c->name, q->cmd); c++) {}
		CHECK(c->name || !strcmp(q->cmd, "execute-extended-command"));
		for(const Key *o = q + 1; o->seq; o++) if(!strcmp(o->seq, q->seq)) printf("FAILED: %s is bound twice\n", q->seq), failed++;
	}
	doc_close();
	g_free(a);
	snprintf(cmd, sizeof cmd, "rm -r '%s'", tdir);
	if(!getenv("QARI_KEEP") && system(cmd)) {}
	printf(failed ? "%d checks failed\n" : "all checks passed\n", failed);
	return failed != 0;
}
