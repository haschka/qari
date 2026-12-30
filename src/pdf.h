/*
 * pdf.h - annotations into a PDF and out of it again.
 *
 * poppler-glib cannot give an annotation an appearance of its own, and ink
 * that follows the pressure of a pen needs one. This is the only part that
 * uses the inside of poppler, and so the only one in C++.
 *
 * MIT License.
 */
#ifndef PDF_H
#define PDF_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* lengths are points from the top left corner of the page as it is shown */
typedef struct {
	int page;                   /* from 0                                    */
	const char *subtype;        /* Ink, Highlight, Underline, StrikeOut, Text, FreeText */
	double rect[4];             /* x0 y0 x1 y1                               */
	unsigned rgb;
	double width;               /* of the line, or of the font               */
	const char *blend;          /* a PDF blend mode, or NULL                 */
	const char *contents;       /* UTF-8, or NULL                            */
	const double *path;         /* x y of all lines of the ink, or the quads */
	const int *lens; int nlens; /* points in each line; for quads just one   */
	const char *ops;            /* what paints it                            */
	const char *own;            /* for pdf_marks(), when it is read again    */
} PdfMark;

typedef struct { int page, index; } PdfDrop;           /* an annotation of the file */

/* data and what is new, written to fd as an update: what was there stays as
 * it is. 0 is good, else a reason */
const char *pdf_write(const char *data, size_t n, const char *password, const PdfDrop *drop, int ndrop,
                      const PdfMark *m, int nm, const char *author, int fd);

/* what pdf_write() has put there and nobody has moved since */
void pdf_marks(const char *data, size_t n, const char *password,
               void (*found)(int page, int index, const char *own, size_t len, const char *contents));

#ifdef __cplusplus
}
#endif
#endif
