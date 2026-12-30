bin_PROGRAMS = qari
qari_SOURCES = src/ui.h src/ui.c src/mark.h src/mark.c src/pdf.h src/pdf.cc src/doc.h src/doc.c \
	src/edit.h src/edit.c src/app.h src/find.c src/show.c src/selftest.h src/main.c
qari_CPPFLAGS = -DVERSION='"$(PACKAGE_VERSION)"'
qari_CFLAGS = -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation $(DEPS_CFLAGS)
qari_CXXFLAGS = -std=c++23 -Wall -Wextra $(POPPLER_CFLAGS) $(DEPS_CFLAGS)
qari_LDADD = $(DEPS_LIBS) $(POPPLER_LIBS)

dist_man_MANS = qari.1
dist_doc_DATA = README.md
desktopdir = $(datadir)/applications
dist_desktop_DATA = qari.desktop
icondir = $(datadir)/icons/hicolor/scalable/apps
dist_icon_DATA = qari.svg

# no display, no pen needed
TESTS = tests/run.sh
AM_TESTS_ENVIRONMENT = PROGRAM='$(abs_builddir)/qari$(EXEEXT)'; export PROGRAM;
EXTRA_DIST = autogen.sh LICENSE tests/run.sh docs/screenshot.png
