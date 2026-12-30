# Copyright 2026 Thomas Haschka
# Distributed under the terms of the MIT License

EAPI=8

# Live ebuild: builds the default branch of the GitHub repository.  The
# checkout carries no generated configure, so autotools regenerates it.
EGIT_REPO_URI="https://github.com/haschka/qari.git"

# configure.ac has no LT_INIT, so eautoreconf never runs libtoolize.
WANT_LIBTOOL=none

inherit autotools git-r3 optfeature xdg

DESCRIPTION="PDF reader with forms, annotations, pen and presenter, on X11"
HOMEPAGE="https://github.com/haschka/qari"

LICENSE="MIT"
SLOT="0"
# live ebuild, deliberately without KEYWORDS

# pdf.cc uses the core of poppler, whose interface changes between releases:
# hence the slot operator
RDEPEND="
	>=app-text/poppler-26.09:=[cairo]
	dev-libs/glib:2
	x11-libs/cairo[X]
	>=x11-libs/pango-1.44[X]
	x11-libs/libX11
	x11-libs/libXi
	x11-libs/libXrandr
"
DEPEND="${RDEPEND}"
BDEPEND="virtual/pkgconfig"

src_prepare() {
	default
	eautoreconf
}

src_install() {
	default
	dodoc LICENSE
}

pkg_postinst() {
	xdg_pkg_postinst
	elog "To open PDF files with it: xdg-mime default qari.desktop application/pdf"

	optfeature "the interface font, DejaVu Sans Mono, shared with nebu, pinsel and veda" \
		media-fonts/dejavu
	optfeature "opening links of a document" x11-misc/xdg-utils
	optfeature "showing the folder of a document, C-x C-j" x11-misc/xfiles
	optfeature "printing" net-print/cups
}
