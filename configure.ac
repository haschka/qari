AC_PREREQ([2.69])
AC_INIT([qari], [0.1], [https://github.com/haschka/qari/issues], [qari], [https://github.com/haschka/qari])
AC_CONFIG_SRCDIR([src/main.c])
AC_CONFIG_AUX_DIR([build-aux])
AM_INIT_AUTOMAKE([1.13 foreign subdir-objects -Wall dist-xz no-dist-gzip])
AM_SILENT_RULES([yes])

AC_PROG_CC
AC_PROG_CXX
PKG_PROG_PKG_CONFIG
AC_SEARCH_LIBS([sqrt], [m])
AC_SEARCH_LIBS([pthread_create], [pthread], [], [AC_MSG_ERROR([POSIX threads are required])])
PKG_CHECK_MODULES([DEPS], [x11 xi xrandr >= 1.5 cairo cairo-xlib pangocairo >= 1.44 glib-2.0 >= 2.68 poppler-glib])
dnl the inside of poppler, for one file: pdf.cc
PKG_CHECK_MODULES([POPPLER], [poppler >= 26.09])

AC_LANG_PUSH([C++])
save_CPPFLAGS=$CPPFLAGS
CPPFLAGS="$CPPFLAGS $POPPLER_CFLAGS"
AC_CHECK_HEADERS([PDFDoc.h], [], [AC_MSG_ERROR([the headers of poppler's core are needed: build it with ENABLE_UNSTABLE_API_ABI_HEADERS=ON])],
	[@%:@pragma GCC diagnostic ignored "-Wall"])
CPPFLAGS=$save_CPPFLAGS
AC_LANG_POP([C++])

AC_CONFIG_FILES([Makefile])
AC_OUTPUT
