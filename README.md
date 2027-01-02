# qari

**A reader for PDF, on X11.** It searches as you type, fills in forms, shows slides, and has a pen whose line is as
wide as it is pressed. A *qāriʾ* (قارئ) is one who reads, and reads aloud.

C, Xlib, XInput 2, cairo, pango and poppler; no desktop, no gvfs, no daemon. It shares its interface with nebu, qalam,
veda, pinsel, xfiles, obscura and moiety: white DejaVu Sans Mono 8 on black, `#66ccff` for focus, emacs keys, `M-x`, and
every length from the font and `Xft.dpi`. Buttons are 9 mm wide, for fingers.

![qari](docs/screenshot.png)

* **The pane.** `TAB` opens it: the table of contents, which folds and follows the reading; mini pages to scroll
  through; all marks; and everything a search has found, with the words around it.
  Both bars at the right can be pulled, and a list by its rows.
* **Search.** `C-s` as in emacs, over the whole document. Lower case finds both cases; accents, ligatures and words
  hyphenated at the end of a line are no obstacle. `M-r` makes it a regular expression, `M-s o` lists all places.
* **The pen.** Pressure makes the line wider, the other end rubs out, the side button moves the page. The pen writes
  while the mouse still reads. While the pen is near, a hand on the glass does nothing; otherwise one finger scrolls
  and two zoom.
* **Marks.** Pen, marker, line, rectangle, ellipse, text, notes; highlight, underline and strike out for selected
  words; a lasso to move, copy and delete. 400 steps of undo.
* **Forms.** Click a field and type, `TAB` goes to the next one.
* **Slides.** `<f5>`. With two screens the pages are on the one, and the clock, the next slide and the notes of beamer
  (`show notes on second screen=right`) on the other.
  `C-c p` shows only the slides, on a screen of your choice, and leaves the others free, for a video call say,
  in which that screen is shared. `m` takes them to the next screen, `ESC` brings the window back.
* **LaTeX.** A document that is written again is read again, at the same place.
* **Black paper.** `C-c b` turns the light about and keeps the hues.

## Run

    qari paper.pdf              # at the page where the reading stopped
    qari -p 12 paper.pdf
    qari -s "Lemma 3" paper.pdf
    qari -P talk.pdf            # begin with the slides
    qari --present-on HDMI-1 talk.pdf   # only the slides, on that screen; xrandr lists them
    qari                        # what was read before

`F1` lists all commands with their keys, `C-h k` says what a key does.

| | |
|---|---|
| `SPC` `DEL`, `C-v` `M-v` | a screen further, back |
| `n` `b`, `<next>` `<prior>` | a page further, back |
| `g`, `M-g s` | go to a page, a section |
| `M-,` | back to before the last jump |
| `w` `0` `1` `+` `-` | width, whole page, real size, zoom |
| `v` `p` `m` `e` `t` `a` `s` | read, pen, marker, rubber, text, note, lasso |
| `l` `r` `i`, `c` | line, rectangle, ellipse; colour and width |
| `h` `u` `k` `RET` | highlight, underline, strike out, remark |
| `C-/` `M-_` | undo, redo |
| `C-x C-s` `C-x C-w` | save, save as |
| `C-c d` `C-c r` `C-c b` | two pages, turn, black paper |

## With the others

**xfiles** opens PDF files with qari once it is the default (below), and files dragged from it are dropped on the
window; `C-x C-j` shows the folder of the document in it. What **obscura** scans and **qalam** exports is such a file, and is
read again when it is written again. Selected words are in the PRIMARY selection, `M-w` puts them on the clipboard.

## Files

Nothing is written before `C-x C-s`. Marks are then appended to the PDF as annotations, which other readers show; what
was in the file stays as it was. In qari they can still be changed, since each also carries its strokes with the
pressure, under the private key `/Qari`. A document with a password can be read, but is not written into.

`~/.config/qari/recent` has the last 40 documents and their pages.

## Settings

X resources, with their defaults:

    qari.fit:    width          ! or page
    qari.black:  false          ! black paper
    qari.pane:   none           ! or contents, pages
    qari.tools:  true           ! the buttons
    qari.talk:                  ! minutes of a talk
    qari.author:                ! written with the marks; empty: nobody
    qari.print:  lp             ! proposed by C-c C-l
    qari.files:  xfiles         ! what C-x C-j shows the folder with
    qari.browser: xdg-open      ! for links
    qari.recent: ~/.config/qari/recent

## Build

Needs a C and a C++23 compiler, `pkg-config` and the development files of `x11`, `xi`, `xrandr`, `cairo`,
`pangocairo`, `poppler-glib` and `poppler` >= 26.09, the last with the headers of its core.

    ./autogen.sh      # only in a git checkout
    ./configure
    make
    make check
    make install      # the default prefix is /usr/local

`gentoo/` holds a live ebuild. For PDF files to open with it: `xdg-mime default qari.desktop application/pdf`.

It does not sign, run scripts of a document, or read PostScript and DjVu.
