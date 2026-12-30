/*
 * pdf.cc - see pdf.h.
 *
 * MIT License.
 */
#include "pdf.h"

#include <cmath>
#include <cstdio>
#include <ctime>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unistd.h>
#include <vector>

#include <glib.h>

#include <Annot.h>
#include <Array.h>
#include <Dict.h>
#include <GlobalParams.h>
#include <Object.h>
#include <PDFDoc.h>
#include <Page.h>
#include <Stream.h>
#include <XRef.h>

static const char OWN[] = "Qari";

static std::unique_ptr<PDFDoc>
open_doc(const char *data, size_t n, const char *password)
{
	std::optional<GooString> pw;
	if(password && *password) pw.emplace(password);
	return std::make_unique<PDFDoc>(std::make_unique<MemStream>(data, 0, (Goffset)n, Object::null()), pw, pw);
}

/* the page as it is shown, y down, into the page as the file has it */
struct Map {
	double a, b, c, d, e, f;
	explicit Map(Page *p)
	{
		const PDFRectangle &r = p->getCropBox();
		switch(p->getRotate()) {
		case 90:  a = 0, b = 1, c = 1, d = 0, e = r.x1, f = r.y1; break;
		case 180: a = -1, b = 0, c = 0, d = 1, e = r.x2, f = r.y1; break;
		case 270: a = 0, b = -1, c = -1, d = 0, e = r.x2, f = r.y2; break;
		default:  a = 1, b = 0, c = 0, d = -1, e = r.x1, f = r.y2;
		}
	}
	double x(double vx, double vy) const { return a * vx + c * vy + e; }
	double y(double vx, double vy) const { return b * vx + d * vy + f; }
};

/* a string of a PDF: plain when it is ASCII, else UTF-16 */
static Object
text(const char *s)
{
	std::string o;
	glong len = 0;
	gunichar2 *u;
	if(g_str_is_ascii(s)) return Object(std::string(s));
	o = "\xfe\xff";
	u = g_utf8_to_utf16(s, -1, nullptr, &len, nullptr);
	for(glong i = 0; u && i < len; i++) o += (char)(u[i] >> 8), o += (char)(u[i] & 255);
	g_free(u);
	return Object(std::move(o));
}

static std::string
utf8(const std::string &s)
{
	std::string o;
	char *t = nullptr;
	if(s.size() >= 2 && (unsigned char)s[0] == 0xfe && (unsigned char)s[1] == 0xff)
		t = g_convert(s.data() + 2, (gssize)s.size() - 2, "UTF-8", "UTF-16BE", nullptr, nullptr, nullptr);
	else if(g_utf8_validate(s.data(), (gssize)s.size(), nullptr)) return s;
	else t = g_convert(s.data(), (gssize)s.size(), "UTF-8", "ISO-8859-1", nullptr, nullptr, nullptr);
	if(t) o = t;
	g_free(t);
	return o;
}

static Object
numbers(XRef *x, std::initializer_list<double> v)
{
	auto a = std::make_unique<Array>(x);
	for(double d : v) a->add(Object(std::round(d * 1000) / 1000));
	return Object(std::move(a));
}

static Object
stream(XRef *x, std::unique_ptr<Dict> d, const std::string &s)
{
	return Object(x->addStreamObject(std::move(d), std::vector<char>(s.begin(), s.end()), StreamCompression::Compress));
}

static Ref
add_mark(PDFDoc *doc, Page *page, const PdfMark &m, const char *author)
{
	XRef *x = doc->getXRef();
	const std::string sub = m.subtype;
	Map t(page);
	/* a note stays upright on a page that lies on its side, and hangs from its
	 * upper left corner: it is written as if the page were not turned */
	if(sub == "Text") {
		const double ux = t.x(m.rect[0], m.rect[1]), uy = t.y(m.rect[0], m.rect[1]);
		t.a = 1, t.b = 0, t.c = 0, t.d = -1, t.e = ux - m.rect[0], t.f = uy + m.rect[1];
	}
	double x0 = t.x(m.rect[0], m.rect[1]), y0 = t.y(m.rect[0], m.rect[1]);
	double x1 = t.x(m.rect[2], m.rect[3]), y1 = t.y(m.rect[2], m.rect[3]);
	if(x0 > x1) std::swap(x0, x1);
	if(y0 > y1) std::swap(y0, y1);
	const double r = (m.rgb >> 16 & 255) / 255.0, g = (m.rgb >> 8 & 255) / 255.0, b = (m.rgb & 255) / 255.0;
	auto d = std::make_unique<Dict>(x);
	char buf[200], when[40];
	time_t now = time(nullptr);
	struct tm tm;

	gmtime_r(&now, &tm);
	strftime(when, sizeof when, "D:%Y%m%d%H%M%SZ", &tm);
	d->add("Type", Object::name("Annot"));
	d->add("Subtype", Object::name(sub));
	d->add("Rect", numbers(x, { x0, y0, x1, y1 }));
	d->add("P", Object(page->getRef()));
	d->add("F", Object(sub == "Text" ? 4 | 16 : 4));   /* printed; not turned */
	d->add("M", Object(std::string(when)));
	d->add("CreationDate", Object(std::string(when)));
	if(sub != "FreeText") d->add("C", numbers(x, { r, g, b }));
	if(m.contents) d->add("Contents", text(m.contents));
	if(author && *author) d->add("T", text(author));

	if(sub == "Ink") {
		auto all = std::make_unique<Array>(x);
		const double *p = m.path;
		for(int i = 0; i < m.nlens; i++) {
			auto one = std::make_unique<Array>(x);
			for(int j = 0; j < m.lens[i]; j++, p += 2)
				one->add(Object(std::round(t.x(p[0], p[1]) * 100) / 100)), one->add(Object(std::round(t.y(p[0], p[1]) * 100) / 100));
			all->add(Object(std::move(one)));
		}
		d->add("InkList", Object(std::move(all)));
		auto bs = std::make_unique<Dict>(x);
		bs->add("W", Object(std::round(m.width * 100) / 100));
		d->add("BS", Object(std::move(bs)));
	} else if(sub == "Text") d->add("Name", Object::name("Comment"));
	else if(sub == "FreeText") {
		char n[3][G_ASCII_DTOSTR_BUF_SIZE + 0], s[G_ASCII_DTOSTR_BUF_SIZE];
		snprintf(buf, sizeof buf, "/Helv %s Tf %s %s %s rg", g_ascii_formatd(s, sizeof s, "%.2f", m.width),
		         g_ascii_formatd(n[0], sizeof n[0], "%.3f", r), g_ascii_formatd(n[1], sizeof n[1], "%.3f", g), g_ascii_formatd(n[2], sizeof n[2], "%.3f", b));
		d->add("DA", Object(std::string(buf)));
		auto bs = std::make_unique<Dict>(x);
		bs->add("W", Object(0));
		d->add("BS", Object(std::move(bs)));
	} else {
		auto q = std::make_unique<Array>(x);
		for(int i = 0; i < m.lens[0]; i++)
			q->add(Object(t.x(m.path[2 * i], m.path[2 * i + 1]))), q->add(Object(t.y(m.path[2 * i], m.path[2 * i + 1])));
		d->add("QuadPoints", Object(std::move(q)));
	}

	/* the appearance; its first operator goes from our lengths to the page's */
	{
		auto f = std::make_unique<Dict>(x);
		std::string ops;
		char n[2][G_ASCII_DTOSTR_BUF_SIZE];
		f->add("Type", Object::name("XObject"));
		f->add("Subtype", Object::name("Form"));
		f->add("BBox", numbers(x, { x0, y0, x1, y1 }));
		if(m.blend) {
			auto gs = std::make_unique<Dict>(x), all = std::make_unique<Dict>(x), res = std::make_unique<Dict>(x);
			gs->add("Type", Object::name("ExtGState"));
			gs->add("BM", Object::name(m.blend));
			all->add("G", Object(std::move(gs)));
			res->add("ExtGState", Object(std::move(all)));
			f->add("Resources", Object(std::move(res)));
			ops = "/G gs ";
		} else f->add("Resources", Object(std::make_unique<Dict>(x)));
		snprintf(buf, sizeof buf, "%d %d %d %d %s %s cm\n", (int)t.a, (int)t.b, (int)t.c, (int)t.d,
		         g_ascii_formatd(n[0], sizeof n[0], "%.4f", t.e), g_ascii_formatd(n[1], sizeof n[1], "%.4f", t.f));
		ops += buf;
		ops += m.ops;
		auto ap = std::make_unique<Dict>(x);
		ap->add("N", stream(x, std::move(f), ops));
		d->add("AP", Object(std::move(ap)));
	}
	if(m.own) {
		auto o = std::make_unique<Dict>(x);
		o->add("R", numbers(x, { x0, y0, x1, y1 }));
		o->add("S", stream(x, std::make_unique<Dict>(x), m.own));
		d->add(OWN, Object(std::move(o)));
	}
	return x->addIndirectObject(Object(std::move(d)));
}

const char *
pdf_write(const char *data, size_t n, const char *password, const PdfDrop *drop, int ndrop, const PdfMark *m, int nm, const char *author, int fd)
{
	GlobalParamsIniter init(nullptr);
	auto doc = open_doc(data, n, password);
	if(!doc->isOk()) return "poppler cannot read it again";
	XRef *x = doc->getXRef();
	for(int i = 0; i < doc->getNumPages(); i++) {
		std::set<int> gone;
		bool any = false;
		for(int j = 0; j < ndrop; j++) if(drop[j].page == i) gone.insert(drop[j].index);
		for(int j = 0; j < nm; j++) any |= m[j].page == i;
		if(gone.empty() && !any) continue;
		Page *page = doc->getPage(i + 1);
		if(!page) return "a page is damaged";
		auto list = std::make_unique<Array>(x);
		Object old = page->getAnnotsObject();
		/* the numbers are those of getAnnots(), which leaves out what is broken */
		std::set<int> objs;
		if(!gone.empty()) {
			const auto &an = page->getAnnots()->getAnnots();
			for(int k : gone) if(k >= 0 && k < (int)an.size() && an[k]->getHasRef()) objs.insert(an[k]->getRef().num);
		}
		if(old.isArray())
			for(int k = 0; k < old.arrayGetLength(); k++) {
				const Object &o = old.getArray()->getNF(k);
				if(o.isRef() && objs.count(o.getRef().num)) continue;
				/* the window of a note that goes, goes with it */
				if(o.isRef() && !objs.empty()) {
					Object a = o.fetch(x);
					if(a.isDict() && a.dictLookup("Subtype").isName("Popup")) {
						const Object &par = a.dictLookupNF("Parent");
						if(par.isRef() && objs.count(par.getRef().num)) continue;
					}
				}
				list->add(o.copy());
			}
		for(int j = 0; j < nm; j++) if(m[j].page == i) list->add(Object(add_mark(doc.get(), page, m[j], author)));
		/* the page as the file has it now, with the new list */
		Object po = x->fetch(page->getRef());
		if(!po.isDict()) return "a page is damaged";
		const Object &was = po.dictLookupNF("Annots");
		Object now(std::move(list));
		if(was.isRef()) x->setModifiedObject(&now, was.getRef());
		else {
			po.dictSet("Annots", std::move(now));
			x->setModifiedObject(&po, page->getRef());
		}
		for(int k : objs) {
			Ref r = Ref::INVALID();
			for(int q = 0; old.isArray() && q < old.arrayGetLength(); q++) {
				const Object &o = old.getArray()->getNF(q);
				if(o.isRef() && o.getRef().num == k) r = o.getRef();
			}
			if(r != Ref::INVALID()) x->removeIndirectObject(r);
		}
	}
	int fd2 = dup(fd);
	FILE *f = fd2 < 0 ? nullptr : fdopen(fd2, "wb");
	if(!f) return "cannot write";
	int bad;
	{
		FileOutStream out(f, 0);
		bad = doc->saveAs(&out, writeForceIncremental);
	}
	if(fflush(f) || ferror(f)) bad = -1;
	if(fclose(f)) bad = -1;
	return !bad ? nullptr : bad == errEncrypted ? "poppler does not write into an encrypted file" : "cannot write";
}

void
pdf_marks(const char *data, size_t n, const char *password, void (*found)(int, int, const char *, size_t, const char *))
{
	GlobalParamsIniter init(nullptr);
	auto doc = open_doc(data, n, password);
	if(!doc->isOk()) return;
	for(int i = 0; i < doc->getNumPages(); i++) {
		Page *page = doc->getPage(i + 1);
		if(!page) continue;
		Object list = page->getAnnotsObject();
		bool any = false;
		for(int k = 0; list.isArray() && k < list.arrayGetLength() && !any; k++) {
			Object a = list.arrayGet(k);
			any = a.isDict() && a.dictLookup(OWN).isDict();
		}
		if(!any) continue;
		int k = -1;
		for(const auto &an : page->getAnnots()->getAnnots()) {
			const Object &a = an->getAnnotObj();
			k++;
			if(!a.isDict()) continue;
			Object own = a.dictLookup(OWN), rect = a.dictLookup("Rect");
			if(!own.isDict() || !rect.isArray()) continue;
			Object r = own.dictLookup("R"), s = own.dictLookup("S");
			bool same = r.isArray() && r.arrayGetLength() == 4 && rect.arrayGetLength() == 4 && s.isStream();
			for(int j = 0; same && j < 4; j++) {
				Object u = r.arrayGet(j), v = rect.arrayGet(j);
				same = u.isNum() && v.isNum() && std::fabs(u.getNum() - v.getNum()) < 0.05;
			}
			if(!same) continue;
			std::string t, c;
			Stream *st = s.getStream();
			if(!st->rewind()) continue;
			for(int ch; (ch = st->getChar()) != EOF && t.size() < (64u << 20);) t += (char)ch;
			st->close();
			Object con = a.dictLookup("Contents");
			if(con.isString()) c = utf8(con.getString());
			found(i, k, t.c_str(), t.size(), c.c_str());
		}
	}
}
