/*
 * tui.c
 *
 * The terminal user interface of ffemu, built on curses: the OLED display,
 * the state of the emulated device, the key help and the firmware's console
 * log. It runs in a thread of its own and is the only code that calls
 * curses.
 *
 * This is free and unencumbered software released into the public domain.
 * See the file COPYING for more details, or visit <http://unlicense.org>.
 */

#include <ctype.h>
#include <curses.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <sys/ioctl.h>
#include <sys/stat.h>

#include "host.h"

static pthread_t thread;
static volatile int started, stop_request, stopped;

/* What leaving curses sends to the terminal, for a signal handler, which
 * cannot call curses. */
static char fatal_seq[128];
static size_t fatal_len;

static void prepare_fatal_seq(void)
{
    static const char * const caps[] = { "sgr0", "cnorm", "rmkx", "rmcup" };
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(caps); i++) {
        const char *s = tigetstr(caps[i]);
        size_t n;
        if ((s == NULL) || (s == (char *)-1))
            continue;
        n = strlen(s);
        if (fatal_len + n <= sizeof(fatal_seq)) {
            memcpy(&fatal_seq[fatal_len], s, n);
            fatal_len += n;
        }
    }
}

void tui_stop_fatal(void)
{
    if (started && !stopped && (fatal_len != 0))
        (void)!write(STDOUT_FILENO, fatal_seq, fatal_len);
}

/* The colors of Turbo Vision, as in the Borland Pascal 7 IDE: windows of
 * yellow text on blue, a menu bar and a status line of black on light gray
 * with red hotkeys, white on red for alarm. The OLED itself is cyan on
 * black, and the space beside it keeps the terminal's own background. */
enum {
    CP_text = 1,  /* light gray on blue: labels, log, frames */
    CP_value,     /* yellow on blue: values */
    CP_display,   /* the color of the settings on black: the OLED pixels */
    CP_dframe,    /* light gray on black: the frame around the OLED */
    CP_path,      /* light cyan on blue */
    CP_bar,       /* black on light gray: menu bar and status line */
    CP_hotkey,    /* dark red on light gray: hotkeys in the status line */
    CP_warn,      /* bright white on bright magenta: an error */
    CP_good,      /* bright green on blue */
    CP_ctl_off,   /* bright red on blue: a control at rest */
    CP_ctl_latch, /* dark red on light gray: a latchable button */
    CP_ctl_on,    /* dark red on bright yellow: a control or key in use */
    CP_crop,      /* bright green on blue: a line is cut short */
    CP_note,      /* magenta on black, bright: an error in a frame */
    CP_focus,     /* bright white on blue: the frame of the focused window */
    CP_dialog,    /* black on light gray: a dialog */
    CP_dlg_frame, /* bright white on light gray: the dialog's frame */
    CP_button,    /* black on green: a dialog button */
    CP_button_on, /* bright white on green: the highlighted button */
    CP_shadow,    /* dark gray on black: what a dialog's shadow falls on */
    CP_dark,      /* dark gray on blue: something at rest, use DARK_GRAY */
    CP_ghost,     /* dark gray on black: the LED display's unlit segments */
    CP_off,       /* light gray on dark gray: a window with nothing to show */
    CP_scroll,    /* blue on cyan: a scroll bar */
    CP_raw,       /* bright magenta on blue: flash bytes FF.CFG cannot say */
    CP_bar_crop,  /* green on light gray: Flash mem note; bright: line cut */
    CP_dlg_hot,   /* dark red on light gray: a hotkey in a dialog */
    CP_cluster,   /* black on cyan: radio buttons and check boxes */
    CP_cluster_hi, /* bright white on cyan: the one of them in focus */
    CP_cluster_hot, /* dark red on cyan: a hotkey among them */
    CP_cluster_off, /* light gray on dark gray: them, disabled */
    CP_cluster_dfl, /* dark gray on cyan: the mark of a factory default */
    CP_dlg_off,   /* dark gray on light gray: a disabled control's label */
    CP_dlg_help,  /* blue on light gray: the help of the control in focus */
    CP_input,     /* bright white on blue: an input line */
    CP_button_def, /* bright cyan on green: the default button */
    CP_button_hot, /* yellow on green, bright: a button's hotkey */
    CP_button_off, /* dark gray on green: a disabled button */
    CP_signal,    /* black on dark yellow: an active signal of the host */
    CP_key,       /* red on blue: key names, bright, or dark where dimmed */
    CP_lcd,       /* black on the color of the settings: the LCD, lit */
    CP_lcd_dark,  /* black on dark gray, or blue on black: the LCD unlit */
    CP_lcd_stub,  /* bright magenta on the LCD: a character it lacks */
    CP_lcd_dot,   /* the LCD's unlit dots, faint, on its panel */
    CP_lcd_inkdot, /* the LCD's unlit dots on its ink */
    CP_osd,       /* green on black, bright: FF OSD's text */
    CP_cluster_raw, /* magenta on cyan: a raw value among radio buttons */
    CP_nr
};

/* Each pair has a twin with the bright version of its ink, which BRIGHT()
 * takes where the terminal has 16 colors: not all terminals show bold text
 * in bright colors, and some show it in a heavier font instead. */
#define CP_BRIGHT 64
#define BRIGHT(cp) ((COLORS >= 16) ? COLOR_PAIR((cp) + CP_BRIGHT) \
                    : COLOR_PAIR(cp) | A_BOLD)

/* Dark gray: bright black where the terminal has 16 colors, else black
 * made bright by bold, which most terminals do. */
#define DARK_GRAY (COLOR_PAIR(CP_dark) | ((COLORS >= 16) ? 0 : A_BOLD))

/* Controls, Status and Flash mem are side by side, of equal height; Status
 * is never narrower than its board name needs. */
#define STATUS_MIN_W 42
#define PANE_ROWS 13

/* FF OSD shows three rows at most, its field of the count being two bits
 * wide; the OSD pane as text shows them in a frame. */
#define OSD_ROWS_SHOWN 3
#define OSD_TEXT_H (OSD_ROWS_SHOWN + 2)

/* The key that switches the OSD pane between text and braille. */
#define OSD_KEY '`'

/* The letters that select the rendering styles, in their order. */
#define STYLE_KEYS "qwe"

/* The keys that set the display color, as the Controls window shows them. */
#define COLOR_KEYS "1..7"

/* The key that opens the dialog to choose the display fitted. */
#define DISPLAY_KEY '0'

/* The key that opens the dialog to edit the configuration in flash. */
#define FLASH_KEY '9'

/* The key that opens the dialog to choose what the device is connected to:
 * the file system of a USB drive made from a directory, and FF OSD. */
#define EXTERNALS_KEY '8'

/* The dialog on screen, if any, its highlighted button (0 is the first),
 * and the display that the display dialog has selected. */
static enum {
    DLG_none, DLG_quit, DLG_display, DLG_rows, DLG_flash, DLG_emul,
    DLG_order, DLG_externals, DLG_message, DLG_fdfile, DLG_unpack, DLG_write,
    DLG_fdhelp, DLG_nr
} dialog;
/* The message box over a dialog: what it says, and the dialog it returns
 * to when closed. */
static char msg_title[32], msg_text[256];
static int msg_return;
static int dialog_button;
static int dialog_display;
/* The Display type dialog's character ROM and its focus: the displays, the
 * ROMs, which only an LCD uses, the MCUs, the button that saves FF.CFG, OK and
 * Cancel. */
static int dialog_lcd_rom, dialog_mcu, dialog_focus;
enum {
    DF_display, DF_rom, DF_mcu, DF_save, DF_ok, DF_cancel, DF_nr
};
/* The Display type dialog's labels, by the control each names, `~` around
 * the letter that moves the focus to it. */
static const char * const df_label[DF_nr] = {
    [DF_display] = "~D~isplay",
    [DF_rom] = "LCD character ~R~OM",
    [DF_mcu] = "Display driver of ~M~CU",
};
/* The Externals dialog's file system, 1 for FAT16, its short names' code
 * page and filename-writing rules, whether FF OSD is fitted, and the places
 * of its focus. */
static int dialog_usb_fat, dialog_usb_sfn, dialog_usb_by;
static bool dialog_usb_lfn, dialog_osd;
enum { EF_fat, EF_sfn, EF_names, EF_osd, EF_drive, EF_ok, EF_cancel, EF_nr };
/* The Externals dialog's labels, by the control each names, `~` around the
 * letter that moves the focus to it. */
static const char * const ef_label[EF_nr] = {
    [EF_fat] = "File ~s~ystem of a USB drive made from a directory",
    [EF_sfn] = "Code page of USB drive short ~n~ames",
    [EF_names] = "~R~ules for the short/long filenames on a USB drive",
    [EF_osd] = "FF ~O~SD: the display's text over the host's video",
};
/* What the drive button wrote, its path between MSG_USER marks, on the
 * dialog's last row. */
static char ef_note[1200];
static void draw_dialog(void);
static void draw_display_dialog(void);
static void draw_fdfile_dialog(void);
static void draw_unpack_dialog(void);
static void draw_write_dialog(void);
static void draw_flash_dialog(void);
static void draw_fdhelp(void);
static int hotkey_of(const char *s);
static void put_marked(int y, int x, int w, attr_t attr, attr_t hot,
                       const char *s);
/* What the last Save of FF.CFG did, on the bottom line of the dialog it came
 * from until the next key. */
static char fd_note[4200];
/* The dialog that a Save of FF.CFG came from, which the question before it
 * and a message after it go back to. */
static int write_return = DLG_flash;

#define FRAME_MS 20
#define SPEAKER_SHOWN_NS 120000000u
#define USB_ACCESS_SHOWN_NS 120000000u

/* Right edge of the window being drawn, where a cut line is marked. */
static int pane_right = -1;

/* Everything in ASCII, for terminals and fonts that lack the rest: when the
 * display is drawn in ASCII. */
static bool plain(void)
{
    return config.style == STYLE_ascii;
}

/* The ASCII stand-in for @c. */
static wchar_t ascii_of(wchar_t c)
{
    if (c < 0x7f)
        return c;
    switch (c) {
    case 0x2500:
        return L'-';
    case 0x2502: case 0x2551:
        return L'|';
    case 0x2550: /* the active frame's top and bottom */
        return L'=';
    case 0x250c: case 0x2510: case 0x2514: case 0x2518:
    case 0x2554: case 0x2557: case 0x255a: case 0x255d:
        return L'+';
    case 0x2800:
        return L' ';
    case 0x2592:
        return L':';
    case 0x2588: /* the scroll bar's thumb */
        return L'#';
    case 0x2022:
        return L'*';
    }
    if ((c > 0x2800) && (c <= 0x28ff))
        return L'#'; /* Braille, where the window is too small for ASCII */
    if ((c >= 0x2580) && (c <= 0x259f))
        return L'*';
    return L'?';
}

/*
 * The dialog check: while a script has the dialogs drawn one by one, which
 * part of a dialog wrote each cell, so that a part drawn over another one,
 * or over the dialog's frame, is found.
 */
#define PROBE_ROWS 128
#define PROBE_COLS 512
static bool probing;
/* The part drawing now, 0 for the dialog's box, and each part's name. */
static unsigned int probe_now;
static const char *probe_name[512];
static unsigned short probe_owner[PROBE_ROWS][PROBE_COLS];
/* The box of the dialog drawing now, and its title. */
static int probe_y, probe_x, probe_w, probe_h;
static const char *probe_title;
/* What was found, each pair of parts once, and how many dialogs were
 * drawn. */
static char probe_key[64][120], probe_found[64][200];
static unsigned int probe_nr_found, probe_nr_drawn;

static void probe_find(const char *what, int y, int x)
{
    char key[120];
    unsigned int i;

    snprintf(key, sizeof(key), "%s: %s %s", probe_title,
             probe_name[probe_now], what);
    for (i = 0; i < probe_nr_found; i++)
        if (!strcmp(probe_key[i], key))
            return;
    if (probe_nr_found == ARRAY_SIZE(probe_found))
        return;
    snprintf(probe_key[probe_nr_found], sizeof(probe_key[0]), "%s", key);
    snprintf(probe_found[probe_nr_found++], sizeof(probe_found[0]),
             "%s, first at row %d, column %d", key, y - probe_y, x - probe_x);
}

/* Starts part @name of the dialog drawing: the cells it writes are its. */
static void probe_part(const char *name)
{
    if (probing && (probe_now + 1 < ARRAY_SIZE(probe_name)))
        probe_name[++probe_now] = name;
}

/* The @n cells from (@y,@x) on, written by the part drawing now. */
static void probe_cells(int y, int x, int n)
{
    char what[64];
    int i;

    if (!probing || (y < 0) || (y >= PROBE_ROWS))
        return;
    for (i = 0; (i < n) && (x + i < PROBE_COLS); i++) {
        unsigned short *o = &probe_owner[y][x + i];
        if (probe_now == 0) {
            *o = 0;
            continue;
        }
        if ((y <= probe_y) || (y >= probe_y + probe_h - 1)
            || (x + i <= probe_x) || (x + i >= probe_x + probe_w - 1)) {
            probe_find("over the frame", y, x + i);
        } else if ((*o != 0) && (*o != probe_now)) {
            snprintf(what, sizeof(what), "over %s", probe_name[*o]);
            probe_find(what, y, x + i);
        }
        *o = probe_now;
    }
}

static void put_wide(int y, int x, attr_t attr, const wchar_t *ws, int n)
{
    wchar_t ascii[512];
    int i;

    if ((y < 0) || (y >= LINES) || (x < 0) || (x >= COLS))
        return;
    if (n > COLS - x)
        n = COLS - x;
    if (plain()) {
        if (n > (int)ARRAY_SIZE(ascii) - 1)
            n = ARRAY_SIZE(ascii) - 1;
        for (i = 0; (i < n) && (ws[i] != L'\0'); i++)
            ascii[i] = ascii_of(ws[i]);
        ascii[i] = L'\0';
        ws = ascii;
        n = i;
    }
    probe_cells(y, x, wcsnlen(ws, n));
    attron(attr);
    mvaddnwstr(y, x, ws, n);
    attroff(attr);
}

/* Writes character @wc at (@y,@x) as it is, also in the ASCII rendering,
 * whose stand-ins are for the user interface's own characters. */
static void put_char(int y, int x, attr_t attr, wchar_t wc)
{
    if ((y < 0) || (y >= LINES) || (x < 0) || (x >= COLS))
        return;
    probe_cells(y, x, 1);
    attron(attr);
    mvaddnwstr(y, x, &wc, 1);
    attroff(attr);
}

/* Notes that text is cut at (@y,@x), for the dialog check. */
static void probe_cut(int y, int x)
{
    if (probing && (probe_now != 0))
        probe_find("cut at its width", y, x);
}

/* Takes what is drawn next as part of the frame of the box being checked,
 * as a scroll bar or a tab's handle is. */
static void probe_frame(void)
{
    if (probing)
        probe_now = 0;
}

/* Writes at most @w columns of @s at (@y,@x), clipped to the screen, and
 * marks the line as cut if it did not fit. */
static void put(int y, int x, int w, attr_t attr, const char *fmt, ...)
{
    static const wchar_t cut[] = L">";
    char s[512];
    wchar_t ws[512];
    va_list ap;
    size_t n;

    if ((y < 0) || (y >= LINES) || (x < 0) || (x >= COLS))
        return;
    if (w > COLS - x)
        w = COLS - x;
    if (w <= 0)
        return;

    va_start(ap, fmt);
    vsnprintf(s, sizeof(s), fmt, ap);
    va_end(ap);

    n = mbstowcs(ws, s, ARRAY_SIZE(ws) - 1);
    if (n == (size_t)-1)
        return;
    ws[n] = L'\0';

    /* Text with no color of its own is window text. */
    if (PAIR_NUMBER(attr) == 0)
        attr |= COLOR_PAIR(CP_text);
    put_wide(y, x, attr, ws, w);
    if (n > (size_t)w)
        probe_cut(y, x + w);

    if ((n > (size_t)w) && (pane_right >= 0))
        put_wide(y, pane_right, BRIGHT(CP_crop), cut, 1);
}

/* Message @text at (@y,@x) in @attr and @w columns, its user's string
 * between MSG_USER marks shortened at its left with "..." if the whole is
 * too long; true if it is too long all the same, and cut at its end. */
static bool put_message(int y, int x, int w, attr_t attr, const char *text)
{
    static char user[4200];
    static wchar_t ws[4200];
    const char *a = strchr(text, MSG_USER);
    const char *b = a ? strchr(a + 1, MSG_USER) : NULL;
    int head, tail, room;
    size_t n;

    if (b == NULL) {
        put(y, x, w, attr, "%s", text);
        return (int)strlen(text) > w;
    }
    head = a - text;
    tail = strlen(b + 1);
    snprintf(user, sizeof(user), "%.*s", (int)(b - a - 1), a + 1);
    n = mbstowcs(ws, user, ARRAY_SIZE(ws) - 1);
    room = w - head - tail;
    if ((n != (size_t)-1) && ((int)n > room) && (room > 3)) {
        put(y, x, head, attr, "%.*s", head, text);
        put(y, x + head, 3, attr, "...");
        put_wide(y, x + head + 3, attr, ws + n - (room - 3), room - 3);
        put(y, x + head + room, tail, attr, "%s", b + 1);
        return false;
    }
    put(y, x, w, attr, "%.*s%s%s", head, text, user, b + 1);
    return head + ((n == (size_t)-1) ? (int)strlen(user) : (int)n) + tail
        > w;
}

/* A window of @w by @h cells, with a title centered in its top edge, its
 * inside filled with blanks of @interior and its edges drawn in @attr. The
 * window with the keyboard focus has a double-line frame, as in Turbo
 * Vision. */
static void frame(int y, int x, int w, int h, const char *title,
                  attr_t interior, attr_t attr)
{
    /* Corners and edges: top left, top right, bottom left, bottom right,
     * horizontal, vertical. */
    static const wchar_t single[6] = {
        0x250c, 0x2510, 0x2514, 0x2518, 0x2500, 0x2502 };
    static const wchar_t dual[6] = {
        0x2554, 0x2557, 0x255a, 0x255d, 0x2550, 0x2551 };
    /* The focused window's frame, in its bright twin or not. */
    const wchar_t *box = (PAIR_NUMBER(attr) % CP_BRIGHT == CP_focus)
        ? dual : single;
    wchar_t line[512];
    int i, tw = strlen(title) + 2;

    if ((w < 2) || (h < 2))
        return;
    if (w > (int)ARRAY_SIZE(line))
        w = ARRAY_SIZE(line);

    for (i = 1; i < w-1; i++)
        line[i] = box[4];
    line[0] = box[0];
    line[w-1] = box[1];
    put_wide(y, x, attr, line, w);
    line[0] = box[2];
    line[w-1] = box[3];
    put_wide(y + h-1, x, attr, line, w);
    for (i = 1; i < w-1; i++)
        line[i] = L' ';
    for (i = 1; i < h-1; i++) {
        put_wide(y + i, x + 1, interior, line + 1, w - 2);
        put_wide(y + i, x, attr, box + 5, 1);
        put_wide(y + i, x + w-1, attr, box + 5, 1);
    }

    pane_right = -1;
    if (tw > w - 4)
        tw = w - 4;
    put(y, x + (w - tw) / 2, tw, attr, " %s ", title);
    pane_right = x + w - 1;
}

/* @path as a shell shows it: under the home directory as ~/... */
static const char *tilde(const char *path, char *buf, size_t size)
{
    const char *home = getenv("HOME");
    size_t n = (home != NULL) ? strlen(home) : 0;

    while ((n > 1) && (home[n-1] == '/'))
        n--;
    if ((n == 0) || strncmp(path, home, n)
        || ((path[n] != '/') && (path[n] != '\0')))
        return path;
    snprintf(buf, size, "~%s", path + n);
    return buf;
}

/* The keys of the actions, and their names as the screen shows them. */
static const int key_code[KEY_ACT_nr] = {
    [KEY_ACT_select] = '\n',
    [KEY_ACT_left] = KEY_LEFT,
    [KEY_ACT_right] = KEY_RIGHT,
    [KEY_ACT_cw] = KEY_DOWN,
    [KEY_ACT_ccw] = KEY_UP,
    [KEY_ACT_remove] = KEY_DC,
    [KEY_ACT_insert] = KEY_IC,
    [KEY_ACT_reset] = KEY_HOME,
    [KEY_ACT_quit] = 27,
    [KEY_ACT_latch] = ' ',
    [KEY_ACT_relaunch] = -1 /* Ctrl+Home, known once curses runs */
};
static const char * const key_label[KEY_ACT_nr] = {
    [KEY_ACT_select] = "Enter",
    [KEY_ACT_left] = "<",
    [KEY_ACT_right] = ">",
    [KEY_ACT_cw] = "v",
    [KEY_ACT_ccw] = "^",
    [KEY_ACT_remove] = "Del",
    [KEY_ACT_insert] = "Ins",
    [KEY_ACT_reset] = "Home",
    [KEY_ACT_quit] = "Esc",
    [KEY_ACT_latch] = "Space",
    [KEY_ACT_relaunch] = "Ctrl+Home"
};

/*
 * The display.
 */

/* Size in character cells of @w by @h pixels in rendering style @style. */
static void cells(int style, unsigned int w, unsigned int h, int *cw,
                  int *ch)
{
    switch (style) {
    case STYLE_braille:
        *cw = w / 2;
        *ch = h / 4;
        break;
    case STYLE_ascii:
        *cw = w;
        *ch = h;
        break;
    default:
        *cw = w;
        *ch = h / 2;
        break;
    }
}

/* The display fitted, DISP_*: config.display is the one chosen, which
 * differs from it between the choice of another and the restart. */
static int fitted_display;

/* The font of the LED display's digits for @style. */
static unsigned int led_font_of(int style)
{
    return (style == STYLE_braille) ? LED_FONT_braille
        : (style == STYLE_ascii) ? LED_FONT_ascii : LED_FONT_half;
}

/* Size in character cells of the display fitted, in @style. */
static void display_cells(int style, int *cw, int *ch)
{
    unsigned int w, h;

    if (DISP_IS_LED(fitted_display)) {
        led_size(DISP_DIGITS(fitted_display), led_font_of(style), &w, &h);
    } else if (DISP_IS_LCD(fitted_display) && (style == STYLE_ascii)) {
        /* Plain text, with a column of the panel at each side. */
        *cw = DISP_LCD_COLS(fitted_display) + 2;
        *ch = DISP_LCD_ROWS(fitted_display);
        return;
    } else if (DISP_IS_LCD(fitted_display)) {
        hd44780_size(DISP_LCD_COLS(fitted_display),
                     DISP_LCD_ROWS(fitted_display), &w, &h);
    } else {
        w = OLED_W;
        h = DISP_HEIGHT(fitted_display);
    }
    cells(style, w, h, cw, ch);
}

/* The preferred style, unless its display does not fit the terminal: then
 * the narrowest one, which for the LED display and the LCD is ASCII, the
 * LCD's pixels in braille first if they fit. */
static int style_in_use(void)
{
    int cw, ch;

    display_cells(config.style, &cw, &ch);
    if (cw + 2 <= COLS)
        return config.style;
    if (DISP_IS_LCD(fitted_display)) {
        display_cells(STYLE_braille, &cw, &ch);
        if (cw + 2 <= COLS)
            return STYLE_braille;
    }
    return DISP_IS_OLED(fitted_display) ? STYLE_braille : STYLE_ascii;
}

/* The bits of cell (@x,@y) of @w-wide pixels @px in @style: the dots of a
 * braille character, the halves of a block, or the one pixel. */
static unsigned int cell_bits(int style, const uint8_t *px, unsigned int w,
                              int x, int y)
{
    /* Dots are numbered down the left column, then the right, except for
     * the bottom pair, which was added later. */
    static const uint8_t dot[4][2] = {
        { 0x01, 0x08 }, { 0x02, 0x10 }, { 0x04, 0x20 }, { 0x40, 0x80 } };
    unsigned int i, j, bits = 0;

    switch (style) {
    case STYLE_braille:
        for (i = 0; i < 4; i++)
            for (j = 0; j < 2; j++)
                if (px[(4*y + i) * w + 2*x + j])
                    bits |= dot[i][j];
        break;
    case STYLE_ascii:
        bits = px[y * w + x];
        break;
    default:
        bits = px[2*y * w + x] | (px[(2*y + 1) * w + x] << 1);
        break;
    }
    return bits;
}

/* Draws @w by @h pixels at (@y0,@x0) in @style: @lit in @attr, and where
 * a cell has nothing lit, @all, the unlit segments of the LED display, in
 * dark gray on the same black. */
static void draw_pixels(int y0, int x0, int style, const uint8_t *lit,
                        const uint8_t *all, unsigned int w, unsigned int h,
                        attr_t attr)
{
    static const wchar_t half[4] = { L' ', 0x2580, 0x2584, 0x2588 };
    attr_t ghost_attr = COLOR_PAIR(CP_ghost) | ((COLORS >= 16) ? 0 : A_BOLD);
    wchar_t line[512];
    bool ghost[ARRAY_SIZE(line)];
    int cw, ch, x, y, run;

    if (!has_colors())
        all = NULL;
    cells(style, w, h, &cw, &ch);
    if (cw > (int)ARRAY_SIZE(line))
        cw = ARRAY_SIZE(line);
    for (y = 0; y < ch; y++) {
        for (x = 0; x < cw; x++) {
            unsigned int bits = cell_bits(style, lit, w, x, y);
            ghost[x] = !bits && (all != NULL)
                && ((bits = cell_bits(style, all, w, x, y)) != 0);
            line[x] = (style == STYLE_braille) ? 0x2800 + bits
                : (style == STYLE_ascii) ? (bits ? (wchar_t)ascii_pixel : L' ')
                : half[bits];
        }
        /* In runs of one attribute. */
        for (x = 0; x < cw; x = run) {
            for (run = x + 1; (run < cw) && (ghost[run] == ghost[x]); run++)
                continue;
            put_wide(y0 + y, x0 + x, ghost[x] ? ghost_attr : attr, line + x,
                     run - x);
        }
    }
}

static const char mismatch_note[] = " - display type mismatch";

/* The width of the display's frame: around @cw cells of pixels, or wider
 * when @title needs it. */
static int frame_width(int cw, const char *title)
{
    /* A space on each side of the title, two frame columns at each end. */
    int tw = strlen(title) + 6;

    return (cw + 2 > tw) ? cw + 2 : tw;
}

/* The frame of the display at (@y0,@x0), @fw wide, @ch cells of pixels
 * tall, with @title; the end of the title in bright magenta if @mismatch,
 * the firmware being set up for another display than the one fitted. */
static void display_frame(int y0, int x0, int fw, int ch, const char *title,
                          bool mismatch, attr_t attr)
{
    int tw = strlen(title) + 2;

    frame(y0, x0, fw, ch + 2, title, attr, COLOR_PAIR(CP_dframe));
    if (mismatch && (tw <= fw - 4))
        put(y0, x0 + (fw - tw) / 2 + 1 + strlen(title)
            - strlen(mismatch_note), strlen(mismatch_note), BRIGHT(CP_note),
            "%s", mismatch_note);
}

/* The rendering style and its key, for the bottom left corner of the
 * display's frame; or that the window is too small, @too_small or when
 * @style is not the one chosen, on the lowest line left above the status
 * line if the bottom is cut off, over the pixels. */
static void display_hint(int y0, int x0, int ch, int style, bool too_small)
{
    static const char * const style_label[STYLE_nr + 1] = {
        [STYLE_braille] = "Braille",
        [STYLE_half] = "Half blocks",
        [STYLE_ascii] = "ASCII"
    };
    char hint[64];
    int hint_y;

    if (too_small)
        snprintf(hint, sizeof(hint), " Window too small ");
    else
        snprintf(hint, sizeof(hint), " %c: %s ",
                 toupper(STYLE_KEYS[config.style - 1]),
                 (style == config.style) ? style_label[style]
                 : "Window too small");
    too_small = too_small || (style != config.style);
    hint_y = y0 + ch + 1;
    if ((hint_y > LINES - 2) && (LINES - 2 > y0))
        hint_y = LINES - 2;
    put(hint_y, x0 + 2, strlen(hint),
        too_small ? BRIGHT(CP_note) : COLOR_PAIR(CP_dframe), "%s", hint);
}

/* The OLED's title into @title, noting a mismatch, the firmware driving
 * another display than the one fitted; whether it does. */
static bool oled_title(const struct oled_view *v, char *title, size_t size)
{
    bool mismatch = v->present && (v->driven != v->height);

    snprintf(title, size, "OLED 128x%u on %s%s%s", v->height, v->chip,
             v->on ? "" : " - off", mismatch ? mismatch_note : "");
    return mismatch;
}

/* The LED display's title into @title, noting a mismatch, display-type in
 * flash keeping the firmware from looking for it; whether it does. */
static bool led_title(const struct led_view *v, char *title, size_t size)
{
    uint8_t cfg[256];
    bool mismatch;

    emu_flash_get(cfg);
    mismatch = !emu_flash_display_auto(cfg);
    snprintf(title, size, "LED %u digits on %s%s%s", v->nr_digits,
             (v->nr_digits == 3) ? "TM1651" : "74HC164",
             v->on ? "" : " - off", mismatch ? mismatch_note : "");
    return mismatch;
}

/* Whether the LCD has white characters, on a blue panel, dark or bright, as
 * those are made. */
#define LCD_WHITE_INK() ((config.display_color & 7) == COLOR_BLUE)

/* The LCD's title into @title, noting a mismatch, display-type in flash
 * having the firmware drive another display; whether it does. */
static bool lcd_title(const struct lcd_view *v, char *title, size_t size)
{
    uint8_t cfg[256];
    bool mismatch;

    emu_flash_get(cfg);
    mismatch = !emu_flash_lcd_fits(cfg, v->cols, v->rows);
    const char *rom = lcd_rom_name[v->rom];

    snprintf(title, size, "LCD %ux%u on HD44780, ROM %s%s%s%s", v->cols,
             v->rows, rom, v->on ? "" : " - off",
             v->backlight ? "" : " - backlight off",
             mismatch ? mismatch_note : "");
    return mismatch;
}

/* Draws the OLED at (@y0,@x0) in a frame @fw wide, in @style; @too_small
 * if it does not fit the window even so. */
static void draw_display(int y0, int x0, int fw, int style, bool too_small,
                         const struct oled_view *v, const uint8_t *px,
                         const char *title, bool mismatch)
{
    attr_t attr = (config.display_color & 8) ? BRIGHT(CP_display)
        : COLOR_PAIR(CP_display);
    int cw, ch;

    cells(style, OLED_W, v->height, &cw, &ch);
    display_frame(y0, x0, fw, ch, title, mismatch, attr);
    draw_pixels(y0 + 1, x0 + 1, style, px, NULL, OLED_W, v->height, attr);
    display_hint(y0, x0, ch, style, too_small);
}

/* Draws the LED display at (@y0,@x0) in a frame @fw wide, in @style, its
 * segments as pixels, the unlit ones faint. */
static void draw_led(int y0, int x0, int fw, int style, bool too_small,
                     const struct led_view *v, const char *title,
                     bool mismatch)
{
    const uint8_t *lit, *all;
    attr_t attr = (config.display_color & 8) ? BRIGHT(CP_display)
        : COLOR_PAIR(CP_display);
    unsigned int w, h;
    int cw, ch;

    led_pixels(v, led_font_of(style), &lit, &all, &w, &h);
    cells(style, w, h, &cw, &ch);
    display_frame(y0, x0, fw, ch, title, mismatch, attr);
    draw_pixels(y0 + 1, x0 + 1, style, lit, all, w, h, attr);
    display_hint(y0, x0, ch, style, too_small);
}

/* The lit LCD in half blocks with 16 colors, @px over @dots: the dots that
 * are not lit show faintly, as on a real panel. A terminal may show a color
 * as ink and as paper in different shades, so the unlit dots are always ink
 * and the panel always paper; a lit dot is paper beside an unlit one. */
static void draw_lcd_half(int y0, int x0, const uint8_t *px,
                          const uint8_t *dots, unsigned int w, unsigned int h)
{
    /* In order of their claim to be the ink of a cell. */
    enum { PANEL, INK, DOT };
    unsigned int x, y;

    for (y = 0; y < h; y += 2) {
        for (x = 0; x < w; x++) {
            unsigned int i = y * w + x, j = i + w;
            int top = px[i] ? INK : dots[i] ? DOT : PANEL;
            int bottom = (y + 1 >= h) ? PANEL
                : px[j] ? INK : dots[j] ? DOT : PANEL;
            int fg = (top > bottom) ? top : bottom;
            int bg = (top > bottom) ? bottom : top;
            attr_t attr = (fg != DOT) ? COLOR_PAIR(CP_lcd)
                : (bg == INK) ? COLOR_PAIR(CP_lcd_inkdot)
                : COLOR_PAIR(CP_lcd_dot);
            wchar_t wc = (top == bottom) ? ((top == PANEL) ? L' ' : 0x2588)
                : (top == fg) ? 0x2580 : 0x2584;
            put_char(y0 + y / 2, x0 + x, attr, wc);
        }
    }
}

/* Draws the LCD at (@y0,@x0) in a frame @fw wide, in @style, centered: its
 * characters dark on the lit panel, as pixels, or in ASCII as text, each
 * code as the Unicode character that its ROM's glyph stands for, and as a
 * magenta white square, the usual mark of a missing character, when there
 * is none or it is wider than a cell. */
static void draw_lcd(int y0, int x0, int fw, int style, bool too_small,
                     const struct lcd_view *v, const char *title,
                     bool mismatch)
{
    attr_t attr = (config.display_color & 8) ? BRIGHT(CP_display)
        : COLOR_PAIR(CP_display);
    attr_t panel = !has_colors() ? A_REVERSE
        : !v->backlight ? COLOR_PAIR(CP_lcd_dark)
        : COLOR_PAIR(CP_lcd)
        | ((LCD_WHITE_INK() && (COLORS < 16)) ? A_BOLD : 0);
    attr_t stub = has_colors() ? COLOR_PAIR(CP_lcd_stub) : A_REVERSE | A_BOLD;
    const uint8_t *px, *dots;
    unsigned int w, h;
    int cw, ch, x, r, c;

    display_cells(style, &cw, &ch);
    display_frame(y0, x0, fw, ch, title, mismatch, attr);
    x = x0 + 1 + (fw - 2 - cw) / 2;
    if (style == STYLE_ascii) {
        for (r = 0; r < ch; r++) {
            put(y0 + 1 + r, x, cw, panel, "%*s", cw, "");
            for (c = 0; v->on && (c < (int)v->cols); c++) {
                wchar_t wc = hd44780_char(v, v->text[r][c]);
                if ((wc != 0) && (wcwidth(wc) == 1))
                    put_char(y0 + 1 + r, x + 1 + c, panel, wc);
                else
                    put_char(y0 + 1 + r, x + 1 + c, stub, LCD_MISSING);
            }
        }
    } else {
        hd44780_pixels(v, &px, &dots, &w, &h);
        if ((style == STYLE_half) && (COLORS >= 16) && v->backlight)
            draw_lcd_half(y0 + 1, x, px, dots, w, h);
        else
            draw_pixels(y0 + 1, x, style, px, NULL, w, h, panel);
    }
    display_hint(y0, x0, ch, style, too_small);
}

/*
 * The OSD pane.
 */

/* The columns of FF OSD's frames of @v, the firmware sending no fewer than
 * 16, which stand for them before it sends any. */
static unsigned int osd_columns(const struct osd_view *v)
{
    return (v->cols < 16) ? 16 : v->cols;
}

/* Whether the OSD pane shows FF OSD's pixels of @v: when braille is chosen,
 * the rest is not drawn in ASCII, and the window is wide enough for them,
 * four cells a character. */
static bool osd_braille(const struct osd_view *v)
{
    return config.osd_braille && !plain()
        && (osd_columns(v) * 4 + 2 <= (unsigned)COLS);
}

/* The character that text shows for FF OSD's code @c: FF OSD has glyphs
 * for 0x20 to 0x7F, the last a checkerboard, which ASCII has no character
 * for, and draws any other code as a space. */
static wchar_t osd_char(uint8_t c)
{
    if (c == 0x7f)
        return plain() ? L'?' : 0x2592;
    return ((c < 0x20) || (c > 0x7f)) ? L' ' : c;
}

/* The rows of braille that FF OSD's frame of @v takes: at least those of
 * its three rows of text, so that the pane changes size only for double
 * ones. */
static int osd_braille_rows(const struct osd_view *v)
{
    unsigned int h = osd_height(v);

    if (h < OSD_ROWS_SHOWN * 10 + 2)
        h = OSD_ROWS_SHOWN * 10 + 2;
    return (h + 3) / 4;
}

/* Draws FF OSD at (@y,@x), its frame @h rows tall and as wide as its
 * columns need: its text in light green on black, or in @braille its
 * pixels; with the key that switches them in the frame's bottom left
 * corner, or that the window is too small for the braille chosen. */
static void draw_osd(int y, int x, int h, bool braille,
                     const struct osd_view *v)
{
    static uint8_t px[OSD_W * OSD_MAX_H];
    attr_t attr = BRIGHT(CP_osd);
    wchar_t line[OSD_MAX_COLS];
    bool narrow = config.osd_braille && !braille && !plain();
    char title[48], hint[32];
    unsigned int r, c, n = osd_columns(v);
    int w = (braille ? 4 * n : n) + 2;

    /* Within the 12 cells that the title of 16 columns has. */
    if (v->on)
        snprintf(title, sizeof(title), "FF OSD %ux%u", v->cols, v->rows);
    else
        snprintf(title, sizeof(title), "FF OSD off");
    frame(y, x, w, h, title, attr, COLOR_PAIR(CP_dframe));
    if (braille && v->on) {
        osd_pixels(v, px, 8 * n, 4 * (h - 2));
        draw_pixels(y + 1, x + 1, STYLE_braille, px, NULL, 8 * n,
                    4 * (h - 2), attr);
    } else if (v->on) {
        for (r = 0; (r < OSD_ROWS_SHOWN) && ((int)r < h - 2); r++) {
            for (c = 0; c < n; c++)
                line[c] = ((r < v->rows) && (c < v->cols))
                    ? osd_char(v->text[r][c]) : L' ';
            put_wide(y + 1 + r, x + 1, attr, line, n);
        }
    }
    snprintf(hint, sizeof(hint), " %c: %s ", OSD_KEY,
             !narrow ? (braille ? "Braille" : "Text")
             : (w >= 25) ? "Window too small" : "Too small");
    put(y + h - 1, x + 2, strlen(hint),
        narrow ? BRIGHT(CP_note) : COLOR_PAIR(CP_dframe), "%s", hint);
}

/*
 * The status window.
 */

/* One "label value" line. */
static void field(int *y, int x, int w, const char *label, attr_t attr,
                  const char *fmt, ...)
{
    char s[512];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(s, sizeof(s), fmt, ap);
    va_end(ap);

    put(*y, x, w, 0, "%s", label);
    put(*y, x + 10, w - 10, attr ? attr : BRIGHT(CP_value),
        "%s", s);
    (*y)++;
}

/* @path at (@y,@x) in bright cyan, or its end in @w columns if it is too
 * long, with a green '<' in the frame to the left of @x, as a Turbo Vision
 * input line has. */
static void left_path(int y, int x, int w, const char *path)
{
    static const wchar_t cut[] = L"<";
    wchar_t ws[600];
    size_t n = mbstowcs(ws, path, ARRAY_SIZE(ws) - 1);

    if ((n == (size_t)-1) || (w < 1))
        return;
    ws[n] = L'\0';
    if ((int)n <= w) {
        put_wide(y, x, BRIGHT(CP_path), ws, n);
        return;
    }
    put_wide(y, x - 1, BRIGHT(CP_crop), cut, 1);
    put_wide(y, x, BRIGHT(CP_path), ws + n - w, w);
}

/* The columns that @path takes. */
static int path_cols(const char *path)
{
    size_t n = mbstowcs(NULL, path, 0);

    return (n == (size_t)-1) ? (int)strlen(path) : (int)n;
}

/* @path at (@y,@x) in @attr, or "..." and its end in @w columns if it is
 * too long: where no frame is at hand for a mark. */
static void dots_path(int y, int x, int w, attr_t attr, const char *path)
{
    wchar_t ws[600];
    size_t n = mbstowcs(ws, path, ARRAY_SIZE(ws) - 1);

    if ((n == (size_t)-1) || (w < 1))
        return;
    if ((int)n <= w) {
        put_wide(y, x, attr, ws, n);
        return;
    }
    put(y, x, w, attr, "...");
    if (w > 3)
        put_wide(y, x + 3, attr, ws + n - (w - 3), w - 3);
}

/* A piece of a line at (@y,@x) in @attr, which ends at column @end at the
 * latest; the column after it. */
static int piece(int y, int x, int end, attr_t attr, const char *fmt, ...)
{
    char s[256];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(s, sizeof(s), fmt, ap);
    va_end(ap);

    put(y, x, end - x, attr, "%s", s);
    return x + strlen(s);
}

/* IMAGE_A.CFG, in which the firmware keeps the image selected, as the
 * firmware sees it now: its name, then its text with the line ends shown
 * as \r and \n, or "empty"; all in dark gray if "absent", and the name
 * alone while the drive is out. Read again when the drive has been
 * written. */
static void draw_image_a(int y, int x, int w, const struct usb_info *usb)
{
    static char text[300];
    static unsigned long reads_seen = ~0ul, writes_seen;
    static unsigned int gen_seen;
    static bool have;
    const char *p;
    int c, n;

    if (!usb->inserted) {
        have = false;
        reads_seen = ~0ul;
        piece(y, x, x + w, DARK_GRAY, "IMAGE_A.CFG");
        return;
    }
    if ((reads_seen == ~0ul) || (usb->nr_writes != writes_seen)
        || (usb->ff_cfg_gen != gen_seen)) {
        have = usb_read_text("IMAGE_A CFG", text, sizeof(text));
        reads_seen = usb->nr_reads;
        writes_seen = usb->nr_writes;
        gen_seen = usb->ff_cfg_gen;
    }

    if (!have) {
        piece(y, x, x + w, DARK_GRAY, "IMAGE_A.CFG absent");
        return;
    }
    c = piece(y, x, x + w, BRIGHT(CP_path), "IMAGE_A.CFG ");
    if (strspn(text, " \t\r\n") == strlen(text)) {
        piece(y, c, x + w, DARK_GRAY, "empty");
        return;
    }
    for (p = text; *p != '\0'; p += n) {
        n = strcspn(p, "\r\n");
        if (n != 0) {
            c = piece(y, c, x + w, BRIGHT(CP_value), "%.*s", n, p);
            continue;
        }
        c = piece(y, c, x + w, BRIGHT(CP_raw), (*p == '\r') ? "\\r" : "\\n");
        n = 1;
    }
    /* Cut short: the mark, which the pieces beyond the edge do not draw. */
    if ((c > x + w) && (pane_right >= 0))
        put_wide(y, pane_right, BRIGHT(CP_crop), L">", 1);
}

/* FLASH.DMP as the firmware sees it now: one that the firmware wrote, kept
 * in ffemu's store of its writes alone, over the medium's own or not; the
 * medium's own; or none, all in dark gray, and the name alone while the
 * drive is out. Looked for again when the drive has been written. */
static void draw_flash_dmp(int y, int x, int w, const struct usb_info *usb)
{
    static unsigned long writes_seen = ~0ul;
    static unsigned int gen_seen;
    static bool written, medium;
    int c;

    if (!usb->inserted) {
        writes_seen = ~0ul;
        piece(y, x, x + w, DARK_GRAY, "FLASH.DMP");
        return;
    }
    if ((usb->nr_writes != writes_seen) || (usb->ff_cfg_gen != gen_seen)) {
        written = usb_written_file("FLASH   DMP");
        medium = usb_medium_has("FLASH   DMP");
        writes_seen = usb->nr_writes;
        gen_seen = usb->ff_cfg_gen;
    }
    if (!written && !medium) {
        piece(y, x, x + w, DARK_GRAY, "FLASH.DMP absent");
        return;
    }
    c = piece(y, x, x + w, BRIGHT(CP_path), "FLASH.DMP ");
    piece(y, c, x + w, BRIGHT(CP_good), "%s", !written ? "exists on drive"
          : medium ? "virtual from fw, masks drive's" : "virtual from fw");
}

static void draw_status(int y, int x, int w)
{
    struct usb_info usb;
    char path[600];
    unsigned int cyl, side;
    const char *image;
    attr_t gray = COLOR_PAIR(CP_text), green = BRIGHT(CP_good);
    int sel, c;

    frame(y, x, w, PANE_ROWS + 2, "Status", COLOR_PAIR(CP_text),
          COLOR_PAIR(CP_text));
    y++;
    x++;
    w -= 2;

    field(&y, x, w, "Firmware", 0, "FlashFloppy %s, %s", emu_fw_version(),
          emu_fw_target());
    {
        /* The target in bright green. */
        int n = 10 + strlen("FlashFloppy , ") + strlen(emu_fw_version());
        put(y - 1, x + n, w - n, BRIGHT(CP_good), "%s", emu_fw_target());
    }
    field(&y, x, w, "Board", 0, "%s", emu_board_name());
    y++;

    /* The drive as the firmware sees it: values and states in green, words
     * and punctuation in gray, as for the USB drive below. */
    emu_fdd_status(&cyl, &side, &sel, &image);
    put(y, x, w, 0, "FDD");
    c = piece(y, x + 10, x + w, gray, "Cyl ");
    c = piece(y, c, x + w, green, "%u", cyl);
    if (!FFEMU_APPLE2) {
        c = piece(y, c, x + w, gray, ", side ");
        c = piece(y, c, x + w, green, "%u", side);
    }
    c = piece(y, c, x + w, gray, ", ");
    piece(y++, c, x + w, green, "%s%s", sel ? "" : "not ",
          FFEMU_APPLE2 ? "enabled" : "selected");
    field(&y, x, w, "Floppy", image ? BRIGHT(CP_path) : DARK_GRAY, "%s",
          image ? image : "None");
    y++;

    usb_get_info(&usb);
    if (usb.inserted) {
        char size[32];
        put(y, x, w, 0, "USB drive");
        c = x + 10;
        if (usb.kind == USB_dir) {
            c = piece(y, c, x + w, green, "%u", usb.nr_files);
            c = piece(y, c, x + w, gray, " file%s, ",
                      (usb.nr_files == 1) ? "" : "s");
            c = piece(y, c, x + w, green, "%u", usb.nr_dirs);
            c = piece(y, c, x + w, gray, " dir%s",
                      (usb.nr_dirs == 1) ? "" : "s");
            if (usb.nr_skipped || usb.nr_case_dups || usb.nr_root_full
                || usb.nr_drive_full) {
                c = piece(y, c, x + w, gray, ", ");
                c = piece(y, c, x + w, green, "some left out");
            }
        } else {
            c = piece(y, c, x + w, green, "%s",
                      size_text(usb.image_bytes, size, sizeof(size)));
            c = piece(y, c, x + w, gray, " %s",
                      (usb.kind == USB_image) ? "image" : "disk");
        }
        /* The FF.CFG that the firmware reads follows, as a path. */
        if (usb.ff_cfg[0] && (c + 3 < x + w)) {
            c = piece(y, c, x + w, gray, ", ");
            piece(y, c, x + w, BRIGHT(CP_path), "%s", usb.ff_cfg);
        }
        y++;
    } else {
        field(&y, x, w, "USB drive", DARK_GRAY, "Ejected");
    }
    left_path(y++, x, w, tilde(usb_path_name, path, sizeof(path)));
    draw_image_a(y++, x, w, &usb);
    draw_flash_dmp(y++, x, w, &usb);
    /* Why the drive could not be inserted, if it could not, in place of the
     * gap below. */
    if (!usb.inserted && usb.error[0])
        field(&y, x, w, "", BRIGHT(CP_warn), "%s", usb.error);
    else
        y++;

    put(y++, x, w, 0, "Settings and flash mem:%s",
        config.loaded ? "" : " none");
    if (config.loaded)
        left_path(y, x, w, tilde(config.path, path, sizeof(path)));
}

/* Green arrows in the top and bottom frame of a window at (@y,@x) of @h,
 * over its first column of text, where lines are out of view above or
 * below. */
static void scroll_marks(int y, int x, int h, bool dim, bool above,
                         bool below)
{
    attr_t attr = dim ? COLOR_PAIR(CP_crop) : BRIGHT(CP_crop);

    if (above)
        put(y, x + 1, 1, attr, "^");
    if (below)
        put(y + h - 1, x + 1, 1, attr, "v");
}

/* A Turbo Vision scroll bar in the right frame of a window at (@y,@x) of @w
 * by @h, which shows its lines from @top on, of @nr_lines; in dark gray if
 * @dim. */
static void scroll_bar(int y, int x, int w, int h, bool dim, int top,
                       int nr_lines)
{
    /* Not the triangles of the DOS character set: many fonts draw them
     * twice as wide. */
    static const wchar_t up[] = { L'^' }, down[] = { L'v' };
    static const wchar_t track[] = { 0x2592 }, thumb[] = { 0x2588 };
    attr_t attr = dim ? DARK_GRAY : COLOR_PAIR(CP_scroll);
    int len = h - 4, max_top = nr_lines - (h - 2), i;

    if (len < 1)
        return;
    put_wide(y + 1, x + w - 1, attr, up, 1);
    for (i = 0; i < len; i++)
        put_wide(y + 2 + i, x + w - 1, attr, track, 1);
    put_wide(y + 2 + ((max_top > 0) ? (top * (len - 1) + max_top / 2)
                      / max_top : 0), x + w - 1, attr, thumb, 1);
    put_wide(y + h - 2, x + w - 1, attr, down, 1);
}

/* The codes that curses gives Ctrl+PgUp, Ctrl+PgDn, Ctrl+Home, Alt+PgUp
 * and Alt+PgDn. */
static int key_ctrl_pgup = -1, key_ctrl_pgdn = -1, key_ctrl_home = -1;
static int key_alt_pgup = -1, key_alt_pgdn = -1;

/* The code of the key that terminfo names @cap, or that sends @seq if it has
 * no such name; @code if curses knows neither, which it then learns. */
static int ctrl_key(const char *cap, const char *seq, int code)
{
    const char *s = tigetstr(cap);
    int k;

    if ((s == NULL) || (s == (char *)-1))
        s = seq;
    k = key_defined(s);
    if (k > 0)
        return k;
    define_key(s, code);
    return code;
}

/* The first line that the Flash mem window shows: PgUp and PgDn move it. */
static int flash_top;

/* The keys that page a window at (@x) of @w, at the right end of its bottom
 * frame @y: PgUp/PgDn, after modifier @mod and a '+' unless it is NULL.
 * Returns the columns taken, or 0 if they do not fit. */
/* The paging keys of the Flash mem window, and of the FF.CFG window, which
 * takes them with Ctrl, pressed a moment ago, until these times. */
static uint64_t flash_up_lit, flash_down_lit, ff_cfg_up_lit, ff_cfg_down_lit;

static int page_keys(int y, int x, int w, bool dim, uint64_t up_lit,
                     uint64_t down_lit, const char *mod)
{
    int m = mod ? strlen(mod) : 0, n = 11 + (mod ? m + 1 : 0);
    int sx = x + w - 2 - n;
    uint64_t now = emu_time_ns();
    bool up = now < up_lit, down = now < down_lit;
    attr_t key = dim ? COLOR_PAIR(CP_key) : BRIGHT(CP_key);
    attr_t on = COLOR_PAIR(CP_ctl_on);
    attr_t text = dim ? DARK_GRAY : COLOR_PAIR(CP_text);

    if (sx <= x + 2)
        return 0;
    pane_right = -1;
    put(y, sx, 1, text, " ");
    if (mod != NULL) {
        put(y, sx + 1, m, (up || down) ? on : key, "%s", mod);
        put(y, sx + 1 + m, 1, text, "+");
        sx += m + 1;
    }
    put(y, sx + 1, 4, up ? on : key, "PgUp");
    put(y, sx + 5, 1, text, "/");
    put(y, sx + 6, 4, down ? on : key, "PgDn");
    put(y, sx + 10, 1, text, " ");
    return n;
}

/* The configuration in flash, option by option as FF.CFG names them: those
 * at their defaults in gray, and in magenta what FF.CFG cannot say. */
static void draw_flash(int y, int x, int w)
{
    uint8_t cfg[256];
    char value[64];
    unsigned int len = emu_flash_load(cfg, sizeof(cfg)), flags;
    int row, c, nr_lines = emu_flash_nr_options();
    const char *name;
    attr_t attr;

    if (w < 12)
        return;
    if (len == 0) {
        frame(y, x, w, PANE_ROWS + 2, "Flash mem - empty", COLOR_PAIR(CP_off),
              COLOR_PAIR(CP_off));
        return;
    }
    frame(y, x, w, PANE_ROWS + 2, "Flash mem", COLOR_PAIR(CP_text),
          COLOR_PAIR(CP_text));
    if (len != emu_flash_cfg_size()) {
        put(y + 1, x + 1, w - 2, BRIGHT(CP_raw),
            "%u bytes, not a configuration", len);
        return;
    }

    if (flash_top > nr_lines - PANE_ROWS)
        flash_top = nr_lines - PANE_ROWS;
    if (flash_top < 0)
        flash_top = 0;

    /* The scroll bar first: the '>' of a line cut short goes over it. */
    if (nr_lines > PANE_ROWS)
        scroll_bar(y, x, w, PANE_ROWS + 2, false, flash_top, nr_lines);
    for (row = 0; (row < PANE_ROWS) && (flash_top + row < nr_lines); row++) {
        name = emu_flash_option(flash_top + row, cfg, value, sizeof(value),
                                &flags);
        if (flags & EMU_OPT_hex_only)
            snprintf(value, sizeof(value), "(only in the hex)");
        if (!(flags & (EMU_OPT_changed | EMU_OPT_raw | EMU_OPT_hex_only))) {
            put(y + 1 + row, x + 1, w - 2, COLOR_PAIR(CP_text), "%s = %s",
                name, value);
            continue;
        }
        attr = (flags & (EMU_OPT_raw | EMU_OPT_hex_only))
            ? BRIGHT(CP_raw) : BRIGHT(CP_path);
        c = piece(y + 1 + row, x + 1, x + w - 1, BRIGHT(CP_value), "%s",
                  name);
        c = piece(y + 1 + row, c, x + w - 1, COLOR_PAIR(CP_path), " = ");
        piece(y + 1 + row, c, x + w - 1, attr, "%s", value);
    }
    if (nr_lines <= PANE_ROWS)
        return;

    scroll_marks(y, x, PANE_ROWS + 2, false, flash_top > 0,
                 flash_top + PANE_ROWS < nr_lines);

    /* The keys that page, in the bottom right corner. */
    page_keys(y + PANE_ROWS + 1, x, w, false, flash_up_lit, flash_down_lit,
              NULL);
}

/*
 * The controls window.
 */

/* TRUE for a while after each pulse to the speaker. */
static bool beeper_active(void)
{
    static unsigned int seen;
    static uint64_t at;
    unsigned int pulses = emu_out_speaker;
    uint64_t now = emu_time_ns();

    if (pulses != seen) {
        seen = pulses;
        at = now;
    }
    return at && (now - at < SPEAKER_SHOWN_NS);
}

/* The front panel as a picture: the left and right buttons, the encoder
 * with its push button and its two turning directions, and the beeper.
 * What is in use lights up. */
/* The USB port seen from the front, with its state below: light gray while
 * a drive is in, yellow for a moment when the firmware reads or writes it. */
static void usb_port(int y, int x, int w)
{
    static const wchar_t top[] = { 0x250c, 0x2500, 0x2500 };
    static const wchar_t end[] = { 0x2500, 0x2500, 0x2510 };
    static const wchar_t side[] = { 0x2502 }, bottom[] = {
        0x2514, 0x2500, 0x2500, 0x2500, 0x2500, 0x2500, 0x2500, 0x2500,
        0x2518 };
    static const wchar_t tongue[] = {
        0x2580, 0x2580, 0x2580, 0x2580, 0x2580, 0x2580, 0x2580 };
    static unsigned long nr_access;
    static uint64_t access_at;
    struct usb_info usb;
    attr_t attr;
    uint64_t now = emu_time_ns();

    if (w < 9)
        return;
    usb_get_info(&usb);
    if (usb.nr_reads + usb.nr_writes != nr_access) {
        nr_access = usb.nr_reads + usb.nr_writes;
        access_at = now;
    }
    if (!usb.inserted)
        attr = DARK_GRAY;
    else if (access_at && (now - access_at < USB_ACCESS_SHOWN_NS))
        attr = COLOR_PAIR(CP_value);
    else
        attr = COLOR_PAIR(CP_text);

    put_wide(y, x, attr, top, 3);
    put(y, x + 3, 3, COLOR_PAIR(CP_text), "USB");
    put_wide(y, x + 6, attr, end, 3);
    put_wide(y + 1, x, attr, side, 1);
    put_wide(y + 1, x + 1, attr, tongue, 7);
    put_wide(y + 1, x + 8, attr, side, 1);
    put_wide(y + 2, x, attr, bottom, 9);
    if (usb.inserted)
        put(y + 3, x, w, BRIGHT(CP_good), "Inserted");
    else
        put(y + 3, x, w, DARK_GRAY, "Ejected");
}

static void picture(int y, int x, int w)
{
    unsigned int b = emu_in_buttons, r = ui_rotary_flash();
    bool beep = beeper_active();
    attr_t lit = BRIGHT(CP_value);
#define CTL(active) COLOR_PAIR((active) ? CP_ctl_on : CP_ctl_off)
    /* A button at rest in latch mode, which its key would hold down. */
#define BTN(active) (((active) || !ui_latched()) ? CTL(active) \
                     : COLOR_PAIR(CP_ctl_latch))

    /* The buttons and the knob in parentheses, round as on the Gotek; the
     * arrows right of the knob's middle, as its rim moves there: up when
     * turned anticlockwise, down when clockwise. */
    put(y, x + 17, w - 17, CTL(r & UI_ROTARY_ccw), "^");
    put(y + 1, x + 2, w - 2, 0, "( )");
    put(y + 1, x + 3, w - 3, BTN(b & EMU_B_LEFT), "<");
    put(y + 1, x + 8, w - 8, 0, "( )");
    put(y + 1, x + 9, w - 9, BTN(b & EMU_B_RIGHT), ">");
    put(y + 1, x + 14, w - 14, 0, "(");
    put(y + 1, x + 15, w - 15, BTN(b & EMU_B_SELECT), "Ent");
    put(y + 1, x + 18, w - 18, 0, ")");
    put(y + 2, x + 17, w - 17, CTL(r & UI_ROTARY_cw), "v");
#undef BTN
#undef CTL

    /* The beeper: inner parentheses that light up, outer ones that appear. */
    put(y + 1, x + 23, w - 23, lit, beep ? "(" : " ");
    put(y + 1, x + 24, w - 24, beep ? lit : DARK_GRAY, "()");
    put(y + 1, x + 26, w - 26, lit, beep ? ")" : " ");
    put(y + 2, x + 22, w - 22, 0, "Beeper");
}

/* The keys of the device that the picture does not show, and the one that
 * resets ffemu along with it; the other keys of ffemu are on the status
 * line. */
static const struct {
    int act;
    const char *what;
} device_keys[] = {
    { KEY_ACT_latch, "Latch buttons (long/combined press)" },
    { KEY_ACT_insert, "Insert USB drive, re-reading files" },
    { KEY_ACT_remove, "Eject USB drive" },
    { KEY_ACT_reset, "Power-cycle device" },
    { KEY_ACT_relaunch, "Reset ffemu and device" }
};

/* Columns from the USB port's left edge to the end of the beeper. */
#define PICTURE_W 38

/* The width of the Controls window, frame included. */
static int keys_width(void)
{
    unsigned int i, w = 1 + PICTURE_W;

    for (i = 0; i < ARRAY_SIZE(device_keys); i++) {
        unsigned int n = strlen(key_label[device_keys[i].act]) + 1
            + strlen(device_keys[i].what);
        if (n > w)
            w = n;
    }
    return w + 2;
}

/* The keys pressed a moment ago, lit as the latch key is while its mode
 * lasts: those listed in the Controls window, and those of its FDD rows. */
static uint64_t key_lit_until[KEY_ACT_nr], fdd_lit_until[FDD_ACT_nr];

static uint64_t lit_end(void)
{
    return emu_time_ns() + (uint64_t)config.hold_ms * 1000000u;
}

static attr_t key_attr(bool lit)
{
    return lit ? COLOR_PAIR(CP_ctl_on) : BRIGHT(CP_key);
}

/* The signals of the host computer on the floppy interface, each lit while
 * active as on the schematics, whatever its voltage, with the keys that
 * change them below, at (@y,@x) in @w columns. */
static void fdd_panel(int y, int x, int w)
{
#define SIGNAL(on) (COLOR_PAIR((on) ? CP_signal : CP_off))
#define KEY(act) key_attr(now < fdd_lit_until[act])
    unsigned int in = emu_in_fdd;
    uint64_t now = emu_time_ns();
    int i, c;

    put(y, x, w, 0, "FDD:");
    /* The kind of controller on the other side of the cable. */
    put(y + 1, x, w, BRIGHT(CP_good), "%s",
        FFEMU_APPLE2 ? "Apple2" : "Shugart");

    if (FFEMU_APPLE2) {
        static const char * const name[6] = {
            " DE", "WRQ", "PH0", "PH1", "PH2", "PH3" };
        static const unsigned int bit[6] = {
            EMU_FDD_SEL, EMU_FDD_WRITE, EMU_FDD_PH0, EMU_FDD_PH0 << 1,
            EMU_FDD_PH0 << 2, EMU_FDD_PH0 << 3 };
        for (i = 0; i < 6; i++) {
            c = 8 + 5 * i;
            put(y, x + c, w - c, SIGNAL(in & bit[i]), "%s", name[i]);
        }
        put(y + 1, x + 9, w - 9, KEY(FDD_ACT_sel), "[");
        put(y + 1, x + 14, w - 14, KEY(FDD_ACT_write), ";");
        put(y + 1, x + 19, w - 19, KEY(FDD_ACT_phase_out), "-");
        put(y + 1, x + 20, w - 20, 0, "/");
        put(y + 1, x + 21, w - 21, KEY(FDD_ACT_phase_in), "+");
        put(y + 1, x + 23, w - 23, 0, "Step");
        put(y + 1, x + 31, w - 31, KEY(FDD_ACT_release), "\\");
        put(y + 1, x + 33, w - 33, 0, "Release");
    } else {
        static const char * const name[6] = {
            " DS", " MO", "WRG", "DIR", "STP", "SID" };
        static const char * const keys[6] = {
            "[", "]", ";", "-", "+", "\\" };
        static const int acts[6] = {
            FDD_ACT_sel, FDD_ACT_motor, FDD_ACT_write, FDD_ACT_dir,
            FDD_ACT_step, FDD_ACT_side };
        bool on[6] = {
            in & EMU_FDD_SEL, in & EMU_FDD_MOTOR, in & EMU_FDD_WRITE,
            in & EMU_FDD_DIR, ui_fdd_stepping(), in & EMU_FDD_SIDE };
        for (i = 0; i < 6; i++) {
            c = 9 + 5 * i;
            put(y, x + c, w - c, SIGNAL(on[i]), "%s", name[i]);
            put(y + 1, x + c + 1, w - c - 1, KEY(acts[i]), "%s", keys[i]);
        }
    }
#undef KEY
#undef SIGNAL
}

static void draw_keys(int y, int x, int w)
{
    unsigned int i;

    frame(y, x, w, PANE_ROWS + 2, "Controls", COLOR_PAIR(CP_text),
          BRIGHT(CP_focus));
    y++;
    x++;
    w -= 2;

    /* A drawing, not text: one space from the frame. */
    usb_port(y, x + 1, w - 1);
    picture(y, x + 11, w - 11);
    fdd_panel(y + 5, x, w);
    y += 8;

    /* The latch key lights up while its mode lasts. The `+` between the
     * keys of a combination is not a key itself. */
    for (i = 0; i < ARRAY_SIZE(device_keys); i++) {
        int act = device_keys[i].act, n = strlen(key_label[act]) + 1, j;
        const char *k = key_label[act];
        bool lit = ((act == KEY_ACT_latch) && ui_latched())
            || (emu_time_ns() < key_lit_until[act]);
        for (j = 0; k[j] != '\0'; j++)
            put(y, x + j, w - j, (k[j] == '+') ? 0 : key_attr(lit), "%c",
                k[j]);
        put(y++, x + n, w - n, 0, "%s", device_keys[i].what);
    }
}

/*
 * The Console window: the firmware's console output, and ffemu's own lines.
 */

/* File @name in the bottom left corner of a frame at (@y,@x) of @w, in
 * @attr, as a path from the home directory, its start cut off if that is too
 * long. */
static void path_label(int y, int x, int w, attr_t attr, const char *name)
{
    char path[600];
    const char *s;
    bool cut;
    size_t n;

    if ((name == NULL) || (w < 12))
        return;
    s = tilde(name, path, sizeof(path));
    n = strlen(s);
    cut = ((int)n + 2 > w - 4);
    if (cut)
        s += n - (w - 4 - 5);

    pane_right = -1;
    put(y, x + 2, strlen(s) + (cut ? 5 : 2), attr, " %s%s ",
        cut ? "..." : "", s);
    pane_right = x + w - 1;
}

/* Bright, or dark if @dim: the ink of a line of a file. */
#define INK(cp) (dim ? COLOR_PAIR(cp) : BRIGHT(cp))

/* The mark of a line of a window cut short at its right edge, as put()
 * makes it: bright, or dark if @dim. */
static void cut_mark(int y, bool dim)
{
    if (pane_right >= 0)
        put_wide(y, pane_right, INK(CP_crop), L">", 1);
}

/* Piece @s of @n bytes of a line at (@y,@x) of @w columns, from column @col
 * on, in color pair @cp, bright, or dark if @dim, as are its marks: a tab
 * as a space, and a byte that is not printable ASCII as a '?' in magenta.
 * The column after it, or -1 if the line is cut short there, which the
 * caller marks. */
static int put_run(int y, int x, int w, bool dim, int cp, const char *s,
                   size_t n, int col)
{
    attr_t attr = INK(cp);
    char run[512];
    size_t i, k = 0;

    /* Runs of printable characters, between the question marks. */
    for (i = 0; (i < n) && (col + (int)k < w); i++) {
        unsigned char c = (s[i] == '\t') ? ' ' : s[i];
        if ((c >= ' ') && (c <= '~')) {
            if (k < sizeof(run) - 1)
                run[k++] = c;
            continue;
        }
        run[k] = '\0';
        put(y, x + col, w - col, attr, "%s", run);
        col += k;
        k = 0;
        put(y, x + col, 1, INK(CP_raw), "?");
        col++;
    }
    run[k] = '\0';
    put(y, x + col, w - col, attr, "%s", run);
    return (i == n) ? col + (int)k : -1;
}

/* Line @s of @n bytes at (@y,@x) in @w columns, in color pair @cp, bright,
 * or dark if @dim, as are its marks, as put_run() draws it; a carriage
 * return at its end, of a CRLF, dropped. */
static void put_line(int y, int x, int w, bool dim, int cp, const char *s,
                     size_t n)
{
    if ((n != 0) && (s[n-1] == '\r'))
        n--;
    if (put_run(y, x, w, dim, cp, s, n, 0) < 0)
        cut_mark(y, dim);
}

/* Whether @c may be in an option's or a section's name: the characters that
 * the firmware's parser of FF.CFG and IMG.CFG takes. */
static bool cfg_name_char(char c)
{
    return isalnum((unsigned char)c) || (strchr(",-._:", c) != NULL)
        || (c == '[') || (c == ']');
}

/* Line @s of @n bytes of FF.CFG or IMG.CFG at (@y,@x) in @w columns, as
 * put_line() draws it, colored by what it is: a comment in light gray; a
 * setting, "name = value" or "[section]", its name in bright yellow, the
 * blanks and the '=' after it in cyan, its value in bright cyan; all in
 * dark gray if @dim, the window being dimmed, which only then dims the
 * mark of a line cut short too. */
static void put_cfg_line(int y, int x, int w, bool dim, const char *s,
                         size_t n)
{
    size_t i, j, k;
    int col;

    if ((n != 0) && (s[n-1] == '\r'))
        n--;
    for (i = 0; (i < n) && ((s[i] == ' ') || (s[i] == '\t')); i++)
        continue;
    for (j = i; (j < n) && cfg_name_char(s[j]); j++)
        continue;
    if (dim || (i == j) || (i == n) || (s[i] == '#')) {
        if (put_run(y, x, w, dim || (i == n) || (s[i] == '#'), CP_text, s, n,
                    0) < 0)
            cut_mark(y, dim);
        return;
    }
    for (k = j; (k < n) && ((s[k] == ' ') || (s[k] == '\t')); k++)
        continue;
    if ((k < n) && (s[k] == '='))
        for (k++; (k < n) && ((s[k] == ' ') || (s[k] == '\t')); k++)
            continue;
    col = put_run(y, x, w, true, CP_text, s, i, 0);
    if (col >= 0)
        col = put_run(y, x, w, false, CP_value, s + i, j - i, col);
    if (col >= 0)
        col = put_run(y, x, w, true, CP_path, s + j, k - j, col);
    if (col >= 0)
        col = put_run(y, x, w, false, CP_path, s + k, n - k, col);
    if (col < 0)
        cut_mark(y, dim);
}

static void draw_log(int y, int x, int w, int h)
{
    static char tail[8192];
    unsigned int head = log_head, len, i, nr_lines = 0;
    int rows = h - 2, row;
    bool truncated;
    char *p, *line;

    if ((rows < 1) || (w < 8))
        return;
    frame(y, x, w, h, "Console", COLOR_PAIR(CP_text),
          COLOR_PAIR(CP_text));
    path_label(y + h - 1, x, w, COLOR_PAIR(CP_text), log_file_name);

    len = (head < sizeof(tail) - 1) ? head : sizeof(tail) - 1;
    truncated = len < head; /* older output than the tail holds */
    for (i = 0; i < len; i++)
        tail[i] = log_ring[(head - len + i) % LOG_SIZE];
    tail[len] = '\0';

    /* Drop the unfinished last line's newline, then find the first of the
     * last @rows lines. */
    if ((len != 0) && (tail[len-1] == '\n'))
        tail[--len] = '\0';
    for (p = tail + len; p > tail; p--) {
        if ((p[-1] == '\n') && (++nr_lines == (unsigned int)rows))
            break;
    }
    scroll_marks(y, x, h, false, (p > tail) || truncated, false);

    for (row = 0, line = p; (row < rows) && (line != NULL); row++) {
        char *end = strchr(line, '\n');
        if (end != NULL)
            *end++ = '\0';
        /* The emulator's own lines, and the mark of a firmware reset, in
         * green, the firmware's in yellow. */
        bool own = !strncmp(line, HOST_LOG_PREFIX, strlen(HOST_LOG_PREFIX))
            || !strcmp(line, LOG_FW_RESET);
        put_line(y + 1 + row, x + 1, w - 2, false, own ? CP_good : CP_value,
                 line, strlen(line));
        line = end;
    }
}

/*
 * The screen.
 */

/* One "key description" item of the status line; returns the next free
 * column. */
static int hotkey(int x, const char *key, const char *what)
{
    int i;

    /* Slashes and dots between the keys, and a + that joins two of them,
     * are not keys themselves. */
    for (i = 0; key[i] != '\0'; i++) {
        bool sep = strchr("/.", key[i])
            || ((key[i] == '+') && (i > 0) && (key[i + 1] != '\0'));
        put(LINES - 1, x + 1 + i, 1, COLOR_PAIR(sep ? CP_bar : CP_hotkey),
            "%c", key[i]);
    }
    x += strlen(key) + 2;
    put(LINES - 1, x, COLS, COLOR_PAIR(CP_bar), "%s", what);
    return x + strlen(what) + 1;
}

/* A quarter turn of the menu bar's spinner every half second of the host's
 * time, so that the screen changes even while nothing else on it does. */
#define SPIN_STEP_NS 500000000u
static unsigned int spin_step;

/* The host's monotonic clock. */
static uint64_t clock_ns(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000ull + t.tv_nsec;
}

/* The menu bar at the top, and the status line with its hotkeys at the
 * bottom. */
static void draw_bars(void)
{
    static const char *name = FFEMU_NAME;
    static const char *what = " - flashfloppy fw on a PC";
    static const char spin[] = "-\\|/";
    /* "KIBER-MUZEJ, MUROM" in Cyrillic capitals, or in English where
     * everything is ASCII. */
    static const wchar_t cyrillic[] = L"\u041a\u0418\u0411\u0415\u0420-"
        L"\u041c\u0423\u0417\u0415\u0419, \u041c\u0423\u0420\u041e\u041c";
    wchar_t museum[32];
    char ver[48];
    int name_w, what_w = strlen(what);
    int museum_w;

    /* The museum's dash is the spinner. */
    wcscpy(museum, plain() ? L"CYBER-MUSEUM, MUROM" : cyrillic);
    *wcschr(museum, L'-') = spin[spin_step % 4];
    museum_w = wcslen(museum);

    /* ffemu carries the version of the firmware it is built with. */
    snprintf(ver, sizeof(ver), " %s", emu_fw_version());
    name_w = strlen(name) + strlen(ver);
    pane_right = -1;

    /* Whole parts only: the description goes first, then the museum. */
    put(0, 0, COLS, COLOR_PAIR(CP_bar), "%*s", COLS, "");
    put(0, 1, COLS - 2, BRIGHT(CP_bar), "%s", name);
    put(0, 1 + strlen(name), COLS - 2 - strlen(name), COLOR_PAIR(CP_bar),
        "%s", ver);
    if (1 + name_w + what_w + 2 + museum_w + 1 <= COLS)
        put(0, 1 + name_w, what_w, COLOR_PAIR(CP_bar), "%s", what);
    if (1 + name_w + 2 + museum_w + 1 <= COLS)
        put_wide(0, COLS - 1 - museum_w, COLOR_PAIR(CP_bar), museum,
                 museum_w);
}

static bool order_warning_only(void);

/* Whether dialog @d takes Y and N for its Yes and No buttons. */
static bool takes_yes_no(int d)
{
    return (d == DLG_quit) || (d == DLG_rows) || (d == DLG_emul)
        || ((d == DLG_order) && !order_warning_only()) || (d == DLG_fdfile);
}

/* The bottom line: the keys of the dialog open, or else of ffemu. */
static void draw_key_bar(void)
{
    char keys[16];
    struct osd_view ov;
    int x = 0, i;

    pane_right = -1;
    put(LINES - 1, 0, COLS, COLOR_PAIR(CP_bar), "%*s", COLS, "");
    /* In a dialog, the keys that it takes: a box of text only closes. */
    if ((dialog == DLG_message) || (dialog == DLG_fdhelp)
        || ((dialog == DLG_order) && order_warning_only())) {
        x = hotkey(x, "Enter/Esc", "Close");
        if (dialog == DLG_fdhelp)
            x = hotkey(x, "^/v/PgUp/PgDn", "Scroll");
        return;
    }
    if (dialog != DLG_none) {
        /* Up and Down choose in the clusters, and Space switches the check
         * boxes, of the dialogs that have them; the others are a row of
         * buttons. */
        bool clusters = (dialog == DLG_flash) || (dialog == DLG_display)
            || (dialog == DLG_externals);
        x = hotkey(x, "Enter", "OK");
        x = hotkey(x, "Esc", "Cancel");
        x = hotkey(x, clusters ? "Tab/Shift+Tab/^/v/</>" : "Tab/Shift+Tab/</>",
                   "Navigate");
        if (clusters)
            x = hotkey(x, "Space", "Switch");
        if (takes_yes_no(dialog))
            x = hotkey(x, "Y/N", "Yes/No");
        if (dialog == DLG_flash)
            x = hotkey(x, "F1", "Help");
        if (x - 1 > COLS)
            put(LINES - 1, COLS - 1, 1, BRIGHT(CP_bar_crop), ">");
        return;
    }
    /* The keys of ffemu itself; the device's are in the Controls window. */
    x = hotkey(x, key_label[KEY_ACT_quit], "Exit");
    for (i = 0; i < STYLE_nr; i++) {
        keys[2*i] = toupper(STYLE_KEYS[i]);
        keys[2*i + 1] = '/';
    }
    keys[2*STYLE_nr - 1] = '\0';
    x = hotkey(x, keys, "Render");
    osd_get_view(&ov);
    if (ov.present) {
        snprintf(keys, sizeof(keys), "%c", OSD_KEY);
        x = hotkey(x, keys, "OSD");
    }
    x = hotkey(x, "Ctrl+L", "Refresh");
    /* Shift is a key too; the brackets say that it is optional. */
    put(LINES - 1, x + 1, COLS, COLOR_PAIR(CP_bar), "[");
    put(LINES - 1, x + 2, COLS, COLOR_PAIR(CP_hotkey), "Shift");
    put(LINES - 1, x + 7, COLS, COLOR_PAIR(CP_bar), "+]");
    x = hotkey(x + 8, COLOR_KEYS, "Color");
    snprintf(keys, sizeof(keys), "%c", EXTERNALS_KEY);
    x = hotkey(x, keys, "Externals");
    snprintf(keys, sizeof(keys), "%c", FLASH_KEY);
    x = hotkey(x, keys, "Flash");
    snprintf(keys, sizeof(keys), "%c", DISPLAY_KEY);
    x = hotkey(x, keys, "Display");
    /* Cut short by a narrow window: a mark in the last column. */
    if (x - 1 > COLS)
        put(LINES - 1, COLS - 1, 1, BRIGHT(CP_bar_crop), ">");
}

/* The first line that the FF.CFG window shows, and how many it shows:
 * Ctrl+PgUp and Ctrl+PgDn move it. */
static int ff_cfg_top, ff_cfg_rows = 1;

/* FF.CFG as last read from the host, read again when it changes, or when
 * @gen does, as on every eject. */
static struct {
    char path[700];
    time_t mtime;
    off_t size;
    unsigned int gen;
    char text[16384];
} ff_cfg_file;

static const char *ff_cfg_text(const char *path, unsigned int gen)
{
    struct stat st;
    FILE *f;
    size_t n = 0;

    if (stat(path, &st) != 0)
        return NULL;
    if (!strcmp(path, ff_cfg_file.path) && (st.st_mtime == ff_cfg_file.mtime)
        && (st.st_size == ff_cfg_file.size) && (gen == ff_cfg_file.gen))
        return ff_cfg_file.text;

    f = fopen(path, "rb");
    if (f == NULL)
        return NULL;
    n = fread(ff_cfg_file.text, 1, sizeof(ff_cfg_file.text) - 1, f);
    fclose(f);
    ff_cfg_file.text[n] = '\0';
    if (strcmp(path, ff_cfg_file.path))
        ff_cfg_top = 0;
    snprintf(ff_cfg_file.path, sizeof(ff_cfg_file.path), "%s", path);
    ff_cfg_file.mtime = st.st_mtime;
    ff_cfg_file.size = st.st_size;
    ff_cfg_file.gen = gen;
    return ff_cfg_file.text;
}

/* The FF.CFG that the firmware reads, beside the display: named by its path
 * on the drive, with its path on the host in the corner. While the drive is
 * out, in light gray: as it is on the host now, or as last read from an
 * image. */
static void draw_ff_cfg(int y, int x, int w, int h)
{
    struct usb_info usb;
    char path[700];
    const char *text = NULL, *p;
    int row, rows = h - 2, nr_lines = 0, keys = 0;
    attr_t gray;

    if ((w < 16) || (h < 3))
        return;

    usb_get_info(&usb);
    if (usb.ff_cfg[0] && (usb.kind != USB_dir)) {
        text = usb_ff_cfg_text();
    } else if (usb.ff_cfg[0]) {
        snprintf(path, sizeof(path), "%s/%s", usb_path, usb.ff_cfg);
        text = ff_cfg_text(path, usb.ff_cfg_gen);
    }
    if (text == NULL) {
        frame(y, x, w, h, "FF.CFG - absent", COLOR_PAIR(CP_off),
              COLOR_PAIR(CP_off));
        return;
    }

    gray = usb.inserted ? COLOR_PAIR(CP_text) : DARK_GRAY;
    frame(y, x, w, h, usb.ff_cfg, COLOR_PAIR(CP_text), gray);
    /* In an image or on a disk, the corner names that. */
    if (usb.kind == USB_dir)
        snprintf(path, sizeof(path), "%s/%s", usb_path_name, usb.ff_cfg);
    else
        snprintf(path, sizeof(path), "%s", usb_path_name);

    for (p = text; *p != '\0'; p += strcspn(p, "\n"), p += (*p == '\n'))
        nr_lines++;
    ff_cfg_rows = rows;
    if (ff_cfg_top > nr_lines - rows)
        ff_cfg_top = nr_lines - rows;
    if (ff_cfg_top < 0)
        ff_cfg_top = 0;

    /* The scroll bar first: the '>' of a line cut short goes over it. */
    if (nr_lines > rows)
        scroll_bar(y, x, w, h, !usb.inserted, ff_cfg_top, nr_lines);
    for (row = 0, p = text; row < ff_cfg_top; row++)
        p += strcspn(p, "\n") + 1;
    for (row = 0; (row < rows) && (*p != '\0'); row++) {
        put_cfg_line(y + 1 + row, x + 1, w - 2, !usb.inserted, p,
                     strcspn(p, "\n"));
        p += strcspn(p, "\n");
        if (*p == '\n')
            p++;
    }

    /* The arrows that say there is more take the end of the bottom frame. */
    if (nr_lines > rows)
        keys = page_keys(y + h - 1, x, w, !usb.inserted, ff_cfg_up_lit,
                         ff_cfg_down_lit, "Ctrl");
    path_label(y + h - 1, x, keys ? w - keys - 1 : w, gray, path);
    scroll_marks(y, x, h, !usb.inserted, ff_cfg_top > 0,
                 ff_cfg_top + rows < nr_lines);
}

/* The first line that the IMG.CFG window shows, and how many it shows:
 * Alt+PgUp and Alt+PgDn move it, pressed a moment ago until these times. */
static int imgcfg_top, imgcfg_rows = 1;
static uint64_t imgcfg_up_lit, imgcfg_down_lit;

/* The section of IMG.CFG that the firmware applies to the image mounted,
 * @v, at (@y,@x) of @w by @h: its lines colored as FF.CFG's, named by its
 * header, or that no section applies. */
static void draw_imgcfg(int y, int x, int w, int h,
                        const struct imgcfg_view *v)
{
    char title[96];
    const char *p;
    int row, rows = h - 2, nr_lines = v->nr_lines;

    if ((w < 16) || (h < 3))
        return;
    if (v->state != IMGCFG_section) {
        frame(y, x, w, h, "IMG.CFG - no section applies", COLOR_PAIR(CP_off),
              COLOR_PAIR(CP_off));
        return;
    }
    if (v->header[0] == '\0')
        snprintf(title, sizeof(title), "IMG.CFG default section");
    else
        snprintf(title, sizeof(title), "IMG.CFG %s", v->header);
    frame(y, x, w, h, title, COLOR_PAIR(CP_text), COLOR_PAIR(CP_text));

    imgcfg_rows = rows;
    if (imgcfg_top > nr_lines - rows)
        imgcfg_top = nr_lines - rows;
    if (imgcfg_top < 0)
        imgcfg_top = 0;

    /* The scroll bar first: the '>' of a line cut short goes over it. */
    if (nr_lines > rows)
        scroll_bar(y, x, w, h, false, imgcfg_top, nr_lines);
    for (row = 0, p = v->text; row < imgcfg_top; row++)
        p += strcspn(p, "\n") + 1;
    for (row = 0; (row < rows) && (*p != '\0'); row++) {
        put_cfg_line(y + 1 + row, x + 1, w - 2, false, p, strcspn(p, "\n"));
        p += strcspn(p, "\n");
        if (*p == '\n')
            p++;
    }
    if (nr_lines > rows)
        page_keys(y + h - 1, x, w, false, imgcfg_up_lit, imgcfg_down_lit,
                  "Alt");
    scroll_marks(y, x, h, false, imgcfg_top > 0,
                 imgcfg_top + rows < nr_lines);
}

/* How the last update of the screen ended: 0 or the error of a write. */
static int write_errno;

static void redraw(void)
{
    static uint8_t px[OLED_W * OLED_MAX_H];
    struct oled_view v;
    struct led_view lv;
    struct lcd_view cv;
    struct osd_view ov;
    bool led = DISP_IS_LED(fitted_display), lcd = DISP_IS_LCD(fitted_display);
    struct imgcfg_view iv;
    bool too_small, mismatch, osd_text, osd_px, imgcfg;
    int style, cw, ch, fw, dh, y, kw, sw, band, ix, bottom = LINES - 1;
    char title[96];

    if (led) {
        led_get_view(&lv);
        mismatch = led_title(&lv, title, sizeof(title));
    } else if (lcd) {
        hd44780_get_view(&cv);
        mismatch = lcd_title(&cv, title, sizeof(title));
    } else {
        oled_get_view(&v, px);
        mismatch = oled_title(&v, title, sizeof(title));
    }
    style = style_in_use();
    display_cells(style, &cw, &ch);
    fw = frame_width(cw, title);
    dh = ch + 2;
    too_small = (fw > COLS) || (1 + dh > bottom);

    erase();

    if (led)
        draw_led(1, 0, fw, style, too_small, &lv, title, mismatch);
    else if (lcd)
        draw_lcd(1, 0, fw, style, too_small, &cv, title, mismatch);
    else
        draw_display(1, 0, fw, style, too_small, &v, px, title, mismatch);
    draw_ff_cfg(1, fw, COLS - fw, (1 + dh > bottom) ? bottom - 1 : dh);
    draw_bars();

    /* Controls as wide as they need, then Status and Flash mem sharing the
     * rest, below the display; FF OSD's text below Controls, or its pixels
     * below the three; the log below them at full width, showing its newest
     * lines. */
    y = 1 + dh;
    osd_get_view(&ov);
    osd_px = ov.present && osd_braille(&ov);
    osd_text = ov.present && !osd_px;
    kw = keys_width();
    if (osd_text && (kw < (int)osd_columns(&ov) + 2))
        kw = osd_columns(&ov) + 2;
    if (kw > COLS)
        kw = COLS;
    sw = (COLS - kw) / 2;
    if (sw < STATUS_MIN_W)
        sw = (COLS - kw < STATUS_MIN_W) ? COLS - kw : STATUS_MIN_W;
    /* IMG.CFG's section in FF OSD's band, to its right, or in its place
     * when there is no FF OSD: the band is FF OSD's text rows or its
     * braille rows. */
    imgcfg_get_view(&iv);
    imgcfg = (iv.state != IMGCFG_none);
    band = osd_px ? osd_braille_rows(&ov) + 2
        : (osd_text || imgcfg) ? OSD_TEXT_H : 0;
    draw_keys(y, 0, kw);
    draw_status(y, kw, sw);
    draw_flash(y, kw + sw, COLS - kw - sw);
    y += PANE_ROWS + 2;
    if (osd_text) {
        draw_osd(y, 0, OSD_TEXT_H, false, &ov);
        ix = osd_columns(&ov) + 2;
        if (imgcfg)
            draw_imgcfg(y, ix, COLS - ix, band, &iv);
    } else if (osd_px) {
        draw_osd(y, 0, band, true, &ov);
        ix = 4 * osd_columns(&ov) + 2;
        if (imgcfg)
            draw_imgcfg(y, ix, COLS - ix, band, &iv);
    } else if (imgcfg) {
        draw_imgcfg(y, 0, COLS, band, &iv);
    }
    y += band;
    draw_log(y, 0, COLS, bottom - y);

    draw_dialog();
    /* Last, over a dialog or its shadow reaching it in a short window. */
    draw_key_bar();
    /* Curses ignores a failed write, which leaves its errno set. */
    errno = 0;
    refresh();
    write_errno = errno;
}

/*
 * The quit dialog.
 */

/* Dims what the shadow of a dialog at (@y,@x) of @w by @h falls on: one row
 * below it and two columns to its right, as in Turbo Vision. */
static void shadow(int y, int x, int w, int h)
{
    int sy, sx;

    for (sy = y + 1; sy <= y + h; sy++) {
        for (sx = x + 2; sx <= x + w + 1; sx++) {
            cchar_t c;
            wchar_t wc[CCHARW_MAX];
            attr_t a;
            short pair;
            bool inside = (sy < y + h) && (sx < x + w);
            if (inside || (sy >= LINES) || (sx >= COLS))
                continue;
            if ((mvin_wch(sy, sx, &c) == ERR)
                || (getcchar(&c, wc, &a, &pair, NULL) == ERR))
                continue;
            setcchar(&c, wc, (COLORS >= 16) ? 0 : A_BOLD,
                     CP_shadow + ((COLORS >= 16) ? CP_BRIGHT : 0), NULL);
            mvadd_wch(sy, sx, &c);
        }
    }
}

/* A Turbo Vision button: its face, and a black shadow on the dialog's gray:
 * the lower half of the cell to the right, the upper half of the cells
 * below, offset by one. */
static void button(int y, int x, attr_t attr, const char *text)
{
    static const wchar_t right[] = { 0x2584, 0 };
    wchar_t below[64];
    int i, n = strlen(text);

    probe_part(text);
    if (n > (int)ARRAY_SIZE(below))
        n = ARRAY_SIZE(below);
    put(y, x, n, attr, "%s", text);
    if (plain())
        return; /* half blocks, which ASCII has nothing for */
    put_wide(y, x + n, COLOR_PAIR(CP_dialog), right, 1);
    for (i = 0; i < n; i++)
        below[i] = 0x2580;
    put_wide(y + 1, x + 1, COLOR_PAIR(CP_dialog), below, n);
}

/* A box of @w by @h at (@y,@x), @inside, with a double-line frame in
 * @frame_attr with @title in it, from column @title_x on, or in the middle
 * if that is negative. */
static void colored_box_at(int y, int x, int w, int h, const char *title,
                           int title_x, attr_t inside, attr_t frame_attr)
{
    static const wchar_t dual[6] = {
        0x2554, 0x2557, 0x255a, 0x255d, 0x2550, 0x2551 };
    int i;
    wchar_t line[256];

    if (w > (int)ARRAY_SIZE(line))
        w = ARRAY_SIZE(line);
    if (probing) {
        probe_y = y;
        probe_x = x;
        probe_w = w;
        probe_h = h;
        probe_title = title;
        probe_now = 0;
    }
    pane_right = -1;
    shadow(y, x, w, h);
    for (i = 0; i < h; i++)
        put(y + i, x, w, inside, "%*s", w, "");

    for (i = 1; i < w-1; i++)
        line[i] = dual[4];
    line[0] = dual[0];
    line[w-1] = dual[1];
    put_wide(y, x, frame_attr, line, w);
    line[0] = dual[2];
    line[w-1] = dual[3];
    put_wide(y + h-1, x, frame_attr, line, w);
    for (i = 1; i < h-1; i++) {
        put_wide(y + i, x, frame_attr, dual + 5, 1);
        put_wide(y + i, x + w-1, frame_attr, dual + 5, 1);
    }
    put(y, (title_x >= 0) ? title_x : x + (w - strlen(title) - 2) / 2, w,
        frame_attr, " %s ", title);
    probe_part("text");
}

/* A box of @w by @h in the middle of the screen, @inside, with a double-line
 * frame in @frame_attr with @title in it; returns its top left corner in
 * @py, @px. */
static void colored_box(int w, int h, const char *title, attr_t inside,
                        attr_t frame_attr, int *py, int *px)
{
    if (w > 256)
        w = 256;
    *py = (LINES - h) / 2;
    *px = (COLS - w) / 2;
    colored_box_at(*py, *px, w, h, title, -1, inside, frame_attr);
}

/* A gray Turbo Vision dialog of @w by @h in the middle of the screen, with
 * a white double-line frame with @title in it; returns its top left corner
 * in @py, @px. */
static void dialog_box(int w, int h, const char *title, int *py, int *px)
{
    colored_box(w, h, title, COLOR_PAIR(CP_dialog), BRIGHT(CP_dlg_frame), py,
                px);
}

/* A message box in red with @msg, in the middle of the screen. */
static void message_box(const char *title, const char *msg)
{
    int w = strlen(msg) + 8, y, x;

    colored_box(w, 5, title, COLOR_PAIR(CP_warn), BRIGHT(CP_warn), &y, &x);
    put(y + 2, x + 4, w - 5, BRIGHT(CP_warn), "%s", msg);
}

/* Opens the red message box with @title and @text, a sentence, over dialog
 * @back, to which Enter or Esc returns. */
static void show_message(int back, const char *title, const char *text)
{
    size_t n = strlen(text);

    snprintf(msg_title, sizeof(msg_title), "%s", title);
    snprintf(msg_text, sizeof(msg_text), "%s%s", text,
             (n && (text[n - 1] == '.')) ? "" : ".");
    msg_return = back;
    dialog = DLG_message;
}

/* The message box, as the one of a dialog that does not fit: the text
 * wrapped at blanks to fit the window. */
/* Wraps @p at blanks into lines of at most @max characters: up to @nr_max
 * of them, their starts in @lines and lengths in @len; returns how many. */
static int wrap_text(const char *p, int max, const char **lines, int *len,
                     int nr_max)
{
    int nr = 0;

    while ((*p != '\0') && (nr < nr_max)) {
        int n = strlen(p), cut;
        if (n > max) {
            for (cut = max; (cut > 0) && (p[cut] != ' '); cut--)
                ;
            n = (cut > 0) ? cut : max;
        }
        lines[nr] = p;
        len[nr++] = n;
        p += n;
        while (*p == ' ')
            p++;
    }
    return nr;
}

static void draw_message_box(void)
{
    const char *lines[8];
    int len[8], nr, width = 0, i, y, x, w, max;

    max = (COLS - 12 < 70) ? COLS - 12 : 70;
    if (max < 16)
        max = 16;
    nr = wrap_text(msg_text, max, lines, len, ARRAY_SIZE(lines));
    for (i = 0; i < nr; i++)
        if (len[i] > width)
            width = len[i];
    w = width + 8;
    colored_box(w, nr + 4, msg_title, COLOR_PAIR(CP_warn), BRIGHT(CP_warn),
                &y, &x);
    for (i = 0; i < nr; i++)
        put(y + 2 + i, x + 4, len[i], BRIGHT(CP_warn), "%.*s", len[i],
            lines[i]);
}

/* The face of a button: its text bright white when it has the focus, else
 * light cyan if it is the default one, which Enter presses, else black. */
static attr_t button_face(bool focused, bool dflt)
{
    return focused ? BRIGHT(CP_button_on)
        : dflt ? BRIGHT(CP_button_def) : COLOR_PAIR(CP_button);
}

/* The face of button @nr of a dialog of buttons alone. */
static attr_t button_attr(int nr)
{
    return button_face(dialog_button == nr, false);
}

static void draw_quit_dialog(void)
{
    static const char *text = "Exit ffemu?";
    int w = 32, y, x;

    dialog_box(w, 7, "Confirm", &y, &x);
    put(y + 2, x + (w - strlen(text)) / 2, w, COLOR_PAIR(CP_dialog), "%s",
        text);
    button(y + 4, x + 6, button_attr(0), "  Yes  ");
    button(y + 4, x + w - 6 - 6, button_attr(1), "  No  ");
}

/* The radio button of a Turbo Vision cluster: a lit bullet when on. */
static const wchar_t radio_on[] = { '(', 0x2022, ')' };

/* A row of a cluster of radio buttons, @w wide at (@y,@x): the button, @on
 * or not, and @text, highlighted as the row the cursor is on if @current. */
static void radio_row(int y, int x, int w, bool on, bool current,
                      const char *text)
{
    attr_t item = current ? BRIGHT(CP_cluster_hi) : COLOR_PAIR(CP_cluster);

    probe_part(text);
    put(y, x, w, COLOR_PAIR(CP_cluster), "%*s", w, "");
    if (on)
        put_wide(y, x + 1, item, radio_on, 3);
    else
        put(y, x + 1, 3, item, "( )");
    put(y, x + 5, w - 6, item, "%s", text);
}

/* A check box row of a cluster, as the Flash mem dialog draws one: @on or
 * not, highlighted if @current. */
static void check_row(int y, int x, int w, bool on, bool current,
                      const char *text)
{
    attr_t item = current ? BRIGHT(CP_cluster_hi) : COLOR_PAIR(CP_cluster);

    probe_part(text);
    put(y, x, w, COLOR_PAIR(CP_cluster), "%*s", w, "");
    put(y, x + 1, 3, item, "[%c]", on ? 'X' : ' ');
    put(y, x + 5, w - 6, item, "%s", text);
}

/* The displays to choose from, as radio buttons, the character ROM of an
 * LCD, which only changes how it is drawn and can be set whatever display is
 * chosen, and the MCU whose display driver the firmware runs, each under its
 * label; what choosing does; and on the last row, the help of the control in
 * focus. */
static void draw_display_dialog(void)
{
    int w = 80, h = DISP_nr + LCD_ROM_nr + MCU_nr + 15, y, x, i;
    int mcu_y = DISP_nr + LCD_ROM_nr + 7;

    dialog_box(w, h, "Display type", &y, &x);
    probe_part(df_label[DF_display]);
    put_marked(y + 2, x + 3, w - 6, COLOR_PAIR(CP_dialog),
               COLOR_PAIR(CP_dlg_hot), df_label[DF_display]);
    for (i = 0; i < DISP_nr; i++)
        radio_row(y + 3 + i, x + 3, w - 6, i == dialog_display,
                  (dialog_focus == DF_display) && (i == dialog_display),
                  display_label[i]);
    probe_part(df_label[DF_rom]);
    put_marked(y + DISP_nr + 4, x + 3, w - 6, COLOR_PAIR(CP_dialog),
               COLOR_PAIR(CP_dlg_hot), df_label[DF_rom]);
    for (i = 0; i < LCD_ROM_nr; i++)
        radio_row(y + DISP_nr + 5 + i, x + 3, w - 6, i == dialog_lcd_rom,
                  (dialog_focus == DF_rom) && (i == dialog_lcd_rom),
                  lcd_rom_label[i]);
    probe_part(df_label[DF_mcu]);
    put_marked(y + mcu_y, x + 3, w - 6, COLOR_PAIR(CP_dialog),
               COLOR_PAIR(CP_dlg_hot), df_label[DF_mcu]);
    for (i = 0; i < MCU_nr; i++)
        radio_row(y + mcu_y + 1 + i, x + 3, w - 6, i == dialog_mcu,
                  (dialog_focus == DF_mcu) && (i == dialog_mcu),
                  mcu_label[i]);
    probe_part("notes");
    put(y + mcu_y + MCU_nr + 2, x + 3, w - 4, COLOR_PAIR(CP_dialog),
        "%s", "Changing the display or MCU restarts the device.");
    /* OK is the default while the focus is on no button. Both are at the
     * bottom right, as in Turbo Pascal's dialogs, Cancel's shadow at the
     * clusters' right edge, two columns between OK's shadow and Cancel; the
     * Save button at the left. */
    button(y + h - 4, x + 3,
           button_face(dialog_focus == DF_save, false),
           " Save recommended FF.CFG ");
    button(y + h - 4, x + w - 23,
           button_face(dialog_focus == DF_ok, dialog_focus < DF_save),
           "  OK  ");
    button(y + h - 4, x + w - 14,
           button_face(dialog_focus == DF_cancel, false), "  Cancel  ");
    probe_part("help row");
    /* What the last Save did, its path shortened to fit, as in the Flash
     * mem dialog. */
    if (fd_note[0]) {
        if (put_message(y + h - 2, x + 2, w - 3, COLOR_PAIR(CP_bar_crop),
                        fd_note))
            put(y + h - 2, x + w - 1, 1, BRIGHT(CP_bar_crop), ">");
    } else if (dialog_focus == DF_save)
        put(y + h - 2, x + 2, w - 3, COLOR_PAIR(CP_dlg_help), "%s",
            "Save options recommended for the display to FF.CFG");
    else if (dialog_focus == DF_rom)
        put(y + h - 2, x + 2, w - 3, COLOR_PAIR(CP_dlg_help), "%s",
            lcd_rom_help[dialog_lcd_rom]);
    else if (dialog_focus == DF_mcu)
        put(y + h - 2, x + 2, w - 3, COLOR_PAIR(CP_dlg_help), "%s",
            mcu_help[dialog_mcu]);
}

/* The caption of the Externals dialog's drive button, by the drive's kind,
 * and whether it is enabled, while a drive is in. */
static const char *drive_caption(bool *enabled)
{
    struct usb_info info;

    usb_get_info(&info);
    if (enabled != NULL)
        *enabled = info.inserted;
    return (info.kind == USB_image) ? "Unpack drive ~i~mage to folder"
        : "Save drive to ~i~mage file";
}

/* What the device is connected to: the file system of a USB drive made from
 * a directory, its short names' code page and its filename-writing rules;
 * and FF OSD, as a check box. Below them the drive button, which saves the
 * drive as an image or unpacks an image drive, into ffemu's state folder. */
static void draw_externals_dialog(void)
{
    static const char * const fat_label[2] = {
        "FAT32", "FAT16: up to 2 GB, a root folder of 512 entries"
    };
    static const char * const sfn_label[USB_SFN_nr] = {
        [USB_SFN_866] = "866: Russian, as DOS and Windows have it",
        [USB_SFN_437] = "437: US and Western European",
        [USB_SFN_850] = "850: Western European",
        [USB_SFN_852] = "852: Central European",
        [USB_SFN_mik] = "MIK: Bulgarian DOS",
        [USB_SFN_utf8] =
            "UTF-8: as Windows at OEM code page 65001 (UTF-8) writes"
    };
    static const char * const by_label[USB_BY_nr] = {
        [USB_BY_windows] = "Windows", [USB_BY_linux] = "Linux (vfat)"
    };
    int w = 68, h = 7, y, x, i, row;
    char caption[40];
    const char *c;
    bool enabled;

    /* The frame, its empty first row, the buttons and the row of what the
     * drive button wrote, then each cluster's label, options and empty row,
     * and the notes below them all. */
    h += 1 + 2 + 1 + 1;
    h += 1 + USB_SFN_nr + 1;
    h += 1 + USB_BY_nr + 1 + 1;
    h += 1 + 1 + 1 + 1;
    dialog_box(w, h, "Externals", &y, &x);
    row = y + 2;
    probe_part(ef_label[EF_fat]);
    put_marked(row++, x + 3, w - 6, COLOR_PAIR(CP_dialog),
               COLOR_PAIR(CP_dlg_hot), ef_label[EF_fat]);
    for (i = 0; i < 2; i++)
        radio_row(row++, x + 3, w - 6, i == dialog_usb_fat,
                  (dialog_focus == EF_fat) && (i == dialog_usb_fat),
                  fat_label[i]);
    row++;
    probe_part(ef_label[EF_sfn]);
    put_marked(row++, x + 3, w - 6, COLOR_PAIR(CP_dialog),
               COLOR_PAIR(CP_dlg_hot), ef_label[EF_sfn]);
    for (i = 0; i < USB_SFN_nr; i++)
        radio_row(row++, x + 3, w - 6, i == dialog_usb_sfn,
                  (dialog_focus == EF_sfn) && (i == dialog_usb_sfn),
                  sfn_label[i]);
    row++;
    probe_part(ef_label[EF_names]);
    put_marked(row++, x + 3, w - 6, COLOR_PAIR(CP_dialog),
               COLOR_PAIR(CP_dlg_hot), ef_label[EF_names]);
    for (i = 0; i < USB_BY_nr; i++)
        radio_row(row++, x + 3, w - 6, i == dialog_usb_by,
                  (dialog_focus == EF_names) && (i == dialog_usb_by),
                  by_label[i]);
    check_row(row++, x + 3, w - 6, !dialog_usb_lfn,
              dialog_focus == EF_names,
              "Do not write long filenames (as MS-DOS)");
    row++;
    probe_part(ef_label[EF_osd]);
    put_marked(row++, x + 3, w - 6, COLOR_PAIR(CP_dialog),
               COLOR_PAIR(CP_dlg_hot), ef_label[EF_osd]);
    check_row(row++, x + 3, w - 6, dialog_osd, dialog_focus == EF_osd,
              "Fitted, on the I2C bus beside an OLED or an LCD");
    row++;
    probe_part("notes");
    put(row++, x + 3, w - 4, COLOR_PAIR(CP_dialog), "%s",
        "Changing the drive's settings inserts such a drive again.");
    put(row++, x + 3, w - 4, COLOR_PAIR(CP_dialog), "%s",
        "Fitting or removing FF OSD restarts the device.");
    /* OK is the default while the focus is on no button. Both are at the
     * bottom right, as in Turbo Pascal's dialogs, Cancel's shadow at the
     * clusters' right edge, two columns between OK's shadow and Cancel. */
    button(y + h - 4, x + w - 23,
           button_face(dialog_focus == EF_ok, dialog_focus < EF_ok), "  OK  ");
    button(y + h - 4, x + w - 14,
           button_face(dialog_focus == EF_cancel, false), "  Cancel  ");
    probe_part("help row");
    /* The drive button at the left, its hotkey letter as the labels'. */
    c = drive_caption(&enabled);
    caption[0] = caption[1] = ' ';
    for (i = 2; (*c != '\0') && (i < (int)sizeof(caption) - 3); c++)
        if (*c != '~')
            caption[i++] = *c;
    caption[i++] = ' ';
    caption[i++] = ' ';
    caption[i] = '\0';
    button(y + h - 4, x + 3, !enabled ? COLOR_PAIR(CP_button_off)
           : button_face(dialog_focus == EF_drive, false), caption);
    if (enabled)
        put_marked(y + h - 4, x + 5, w - 8,
                   button_face(dialog_focus == EF_drive, false),
                   BRIGHT(CP_button_hot), drive_caption(NULL));
    probe_part("note row");
    if (ef_note[0] != '\0'
        && put_message(y + h - 2, x + 2, w - 3, COLOR_PAIR(CP_bar_crop),
                       ef_note))
        put(y + h - 2, x + w - 1, 1, BRIGHT(CP_bar_crop), ">");
}

/* The drive button pressed: the drive saved as an image file, or an image
 * drive unpacked as a folder, in the folder saved/ of ffemu's state. */
static void drive_button(void)
{
    struct usb_info info;
    char path[700], err[800], buf[1024];
    bool unpack, ok;

    usb_get_info(&info);
    if (!info.inserted)
        return;
    unpack = info.kind == USB_image;
    if (!usb_saved_path(unpack ? "" : ".img", path, sizeof(path))) {
        show_message(DLG_externals, unpack ? "Unpack" : "Save",
                     "ffemu has no state folder to write to");
        return;
    }
    ok = unpack ? usb_unpack(path, err, sizeof(err))
        : usb_save(path, err, sizeof(err));
    if (!ok) {
        show_message(DLG_externals, unpack ? "Unpack" : "Save", err);
        return;
    }
    snprintf(ef_note, sizeof(ef_note), "%s %c%s%c",
             unpack ? "Unpacked to" : "Saved to", MSG_USER,
             user_path(path, buf, sizeof(buf)), MSG_USER);
    host_log("%s", ef_note);
}

/* The configuration in flash when the display changed, which may not suit
 * the new one: the rows dialog offers to fix it. */
static uint8_t rows_cfg[256];
/* Whether the display has changed, which needs a power cycle anyway. */
static bool rows_restart;
/* What FF.CFG on the drive says about display-type, which overrides flash
 * on every boot: nothing, or another value, in a file that can be changed,
 * a directory's or a mounted disk's, or not, an image's. */
static enum { ROWS_FILE_none, ROWS_FILE_writable, ROWS_FILE_image } rows_file;
static char rows_file_value[64];

/* The value of option @name in @cfg, into @buf. */
static void option_value(const void *cfg, const char *name, char *buf,
                         size_t size)
{
    unsigned int i, flags;

    for (i = 0; i < emu_flash_nr_options(); i++)
        if (!strcmp(emu_flash_option(i, cfg, buf, size, &flags), name))
            return;
    buf[0] = '\0';
}

/* Whether display-type in @cfg suits display @d: an LED display is found
 * only when the firmware looks for a display by itself, and an LCD found so
 * is driven as a 16x2. */
static bool display_type_fits(const void *cfg, int d)
{
    return DISP_IS_LED(d) ? emu_flash_display_auto(cfg)
        : DISP_IS_LCD(d) ? emu_flash_lcd_fits(cfg, DISP_LCD_COLS(d),
                                              DISP_LCD_ROWS(d))
        : emu_flash_display_fits(cfg, DISP_HEIGHT(d));
}

/* Sets display-type in @cfg to suit the display fitted. */
static void fit_display_type(void *cfg)
{
    int d = config.display;

    if (DISP_IS_LED(d))
        emu_flash_set_display_auto(cfg);
    else if (DISP_IS_LCD(d))
        emu_flash_set_lcd(cfg, DISP_LCD_COLS(d), DISP_LCD_ROWS(d));
    else
        emu_flash_set_oled_rows(cfg, DISP_HEIGHT(d));
}

/* Sets display-type for the display fitted into a copy of @rows_cfg, giving
 * its value before in @now and after in @then. */
static void rows_values(char *now, char *then, size_t size)
{
    uint8_t cfg[256];

    memcpy(cfg, rows_cfg, sizeof(cfg));
    option_value(cfg, "display-type", now, size);
    fit_display_type(cfg);
    option_value(cfg, "display-type", then, size);
}

/* Whether FF.CFG on the drive sets option @name otherwise than @cfg has it,
 * and so would override it on the next boot; its value there into @file. */
static bool ff_cfg_overrides(const uint8_t *cfg, const char *name,
                             char *file, size_t size)
{
    uint8_t copy[256];

    if (!ff_cfg_file_option(name, file, size))
        return false;
    memcpy(copy, cfg, emu_flash_cfg_size());
    /* A value that the option does not take counts too: the firmware sets
     * the option to whatever its code makes of it. */
    return (emu_flash_set_option(copy, name, file) != EMU_SET_ok)
        || memcmp(copy, cfg, emu_flash_cfg_size());
}

/* Looks at display-type in FF.CFG on the drive, for the rows dialog: set
 * there to other than the change, it would undo it on the next boot. */
static void rows_check_file(void)
{
    struct usb_info usb;
    uint8_t cfg[256];

    rows_file = ROWS_FILE_none;
    memcpy(cfg, rows_cfg, sizeof(cfg));
    fit_display_type(cfg);
    if (!ff_cfg_overrides(cfg, "display-type", rows_file_value,
                          sizeof(rows_file_value)))
        return;
    usb_get_info(&usb);
    rows_file = (usb.kind == USB_image) ? ROWS_FILE_image : ROWS_FILE_writable;
}

static void draw_rows_dialog(void)
{
    char now[64], then[64], line1[96], line2[96], line3[160];
    int w, y, x, h = 8;

    rows_values(now, then, sizeof(now));
    snprintf(line1, sizeof(line1), "Flash mem has display-type = %s.", now);
    snprintf(line2, sizeof(line2), "Change it to %s?", then);
    line3[0] = '\0';
    if (rows_file == ROWS_FILE_writable)
        snprintf(line3, sizeof(line3), "FF.CFG on the drive sets %s too: it "
                 "is changed as well.", rows_file_value);
    else if (rows_file == ROWS_FILE_image)
        snprintf(line3, sizeof(line3), "FF.CFG in the drive's image sets %s "
                 "and will override this on boot.", rows_file_value);
    w = ((strlen(line1) > strlen(line2)) ? strlen(line1) : strlen(line2)) + 8;
    if ((int)strlen(line3) + 8 > w)
        w = strlen(line3) + 8;
    if (w < 32)
        w = 32;
    if (line3[0] != '\0')
        h++;

    dialog_box(w, h, "Display type", &y, &x);
    put(y + 2, x + 4, w - 5, COLOR_PAIR(CP_dialog), "%s", line1);
    put(y + 3, x + 4, w - 5, COLOR_PAIR(CP_dialog), "%s", line2);
    if (line3[0] != '\0')
        put(y + 4, x + 4, w - 5, COLOR_PAIR(CP_dialog), "%s", line3);
    button(y + h - 3, x + w / 2 - 12, button_attr(0), "  Yes  ");
    button(y + h - 3, x + w / 2 + 4, button_attr(1), "  No  ");
}

/* The display that display-type in flash asks for, once the Flash mem
 * dialog has changed it to one that the display fitted does not suit: the
 * emul dialog offers to fit it instead. */
static int emul_display;

static void draw_emul_dialog(void)
{
    uint8_t cfg[256];
    char now[64], line1[96], line2[96];
    int w, y, x;

    emu_flash_get(cfg);
    option_value(cfg, "display-type", now, sizeof(now));
    snprintf(line1, sizeof(line1), "Flash mem now has display-type = %s.",
             now);
    snprintf(line2, sizeof(line2), "Fit %s instead of %s?",
             display_label[emul_display], display_label[config.display]);
    w = ((strlen(line1) > strlen(line2)) ? strlen(line1) : strlen(line2)) + 8;
    if (w < 32)
        w = 32;

    dialog_box(w, 8, "Display type", &y, &x);
    put(y + 2, x + 4, w - 5, COLOR_PAIR(CP_dialog), "%s", line1);
    put(y + 3, x + 4, w - 5, COLOR_PAIR(CP_dialog), "%s", line2);
    button(y + 5, x + w / 2 - 12, button_attr(0), "  Yes  ");
    button(y + 5, x + w / 2 + 4, button_attr(1), "  No  ");
}

/* The configuration in flash before the power cycle that brings in the
 * display fitted, whose display-order does not fill that display: too many
 * rows offer a reset to default, too few only a warning. As
 * emu_flash_order_fits() gives them, the rows that it takes and those that the
 * display has, and the display's kind; and what FF.CFG on the drive says about
 * display-order, as for the rows dialog. */
static uint8_t order_cfg[256];
static unsigned int order_taken, order_room, order_w;
static unsigned int order_height, order_font_w, order_font_h;
static bool order_oled;
static int order_file;
static char order_file_value[64];

static bool order_warning_only(void)
{
    return order_oled && (order_taken < order_room);
}

/* display-order's default for an OLED if @oled, else for an LCD, of 4 rows
 * if @tall, else of 2. */
static const char *default_order(bool oled, bool tall)
{
    return !tall ? "N,S" : oled ? "D,Nd,S" : "D,N,S,I";
}

static void draw_order_dialog(void)
{
    char value[64], line[4][160];
    int w = 32, y, x, h, i, nr;

    option_value(order_cfg, "display-order", value, sizeof(value));
    if (order_oled) {
        nr = 2;
        snprintf(line[0], sizeof(line[0]),
                 "Warning: display-order = %s occupies %u rows,", value,
                 order_taken);
        snprintf(line[1], sizeof(line[1]),
                 "while the 128x%u display and the chosen font %ux%u provide "
                 "%u rows.", order_height, order_font_w, order_font_h,
                 order_room);
    } else {
        nr = 2;
        snprintf(line[0], sizeof(line[0]), "Flash mem has display-order = %s.",
                 value);
        if (order_taken > order_room)
            snprintf(line[1], sizeof(line[1]), "A %u-row LCD shows only the "
                     "first %u of the %u rows this gives.", order_room,
                     order_room, order_taken);
        else
            snprintf(line[1], sizeof(line[1]), "A %u-row LCD leaves %u of its "
                     "rows blank with this.", order_room,
                     order_room - order_taken);
    }
    if (!order_warning_only())
        snprintf(line[nr++], sizeof(line[0]), "Reset it to default (%s here)?",
                 default_order(order_oled, order_room == 4));
    if (!order_warning_only() && (order_file == ROWS_FILE_writable))
        snprintf(line[nr++], sizeof(line[0]), "FF.CFG on the drive sets %s "
                 "too: it is changed as well.", order_file_value);
    else if (!order_warning_only() && (order_file == ROWS_FILE_image))
        snprintf(line[nr++], sizeof(line[0]), "FF.CFG in the drive's image "
                 "sets %s and will override this on boot.", order_file_value);
    for (i = 0; i < nr; i++)
        if ((int)strlen(line[i]) + 8 > w)
            w = strlen(line[i]) + 8;
    order_w = w;
    h = nr + 5;

    dialog_box(w, h, "Display order", &y, &x);
    for (i = 0; i < nr; i++)
        put(y + 2 + i, x + 4, w - 5, COLOR_PAIR(CP_dialog), "%s", line[i]);
    if (order_warning_only()) {
        button(y + h - 3, x + w / 2 - 3, button_attr(0), "  OK  ");
    } else {
        button(y + h - 3, x + w / 2 - 12, button_attr(0), "  Yes  ");
        button(y + h - 3, x + w / 2 + 4, button_attr(1), "  No  ");
    }
}

static void draw_dialog(void)
{
    switch (dialog) {
    case DLG_none:
    case DLG_nr:
        break;
    case DLG_quit:
        draw_quit_dialog();
        break;
    case DLG_display:
        draw_display_dialog();
        break;
    case DLG_rows:
        draw_rows_dialog();
        break;
    case DLG_flash:
        draw_flash_dialog();
        break;
    case DLG_emul:
        draw_emul_dialog();
        break;
    case DLG_order:
        draw_order_dialog();
        break;
    case DLG_externals:
        draw_externals_dialog();
        break;
    case DLG_fdfile:
        draw_fdfile_dialog();
        break;
    case DLG_unpack:
        draw_flash_dialog();
        draw_unpack_dialog();
        break;
    case DLG_write:
        if (write_return == DLG_display)
            draw_display_dialog();
        else
            draw_flash_dialog();
        draw_write_dialog();
        break;
    case DLG_fdhelp:
        draw_flash_dialog();
        draw_fdhelp();
        break;
    case DLG_message:
        /* Over the dialog it came from. */
        if (msg_return == DLG_flash)
            draw_flash_dialog();
        else if (msg_return == DLG_display)
            draw_display_dialog();
        draw_message_box();
        break;
    }
}

/* What a key did in a dialog. */
enum {
    DK_none, DK_taken, DK_quit, DK_display, DK_rows_yes, DK_rows_no,
    DK_emul_yes, DK_emul_no, DK_order_yes, DK_order_no, DK_externals,
    DK_drive, DK_fdfile_yes, DK_fdfile_no,
    DK_unpack, DK_write, DK_recommend
};

/* The Display type dialog's keys: Tab and Shift+Tab move the focus over
 * every control, and so does the letter a label marks to its control; Up
 * and Down choose in the cluster in focus, Space toggles the check box,
 * Left and Right go between the buttons; Enter takes the choice, unless
 * Cancel is in focus, or saves FF.CFG, leaving the dialog open. */
static int display_dialog_key(int key)
{
    int step = 0, d = (key == KEY_DOWN) ? 1 : -1, i;

    fd_note[0] = '\0';
    switch (key) {
    case '\t':
        step = 1;
        break;
    case KEY_BTAB:
        step = -1;
        break;
    case KEY_LEFT: case KEY_RIGHT:
        if (dialog_focus >= DF_save)
            dialog_focus = DF_save + (dialog_focus - DF_save
                                      + ((key == KEY_RIGHT) ? 1 : 2)) % 3;
        break;
    case KEY_UP: case KEY_DOWN:
        if ((dialog_focus == DF_display) && (dialog_display + d >= 0)
            && (dialog_display + d < DISP_nr))
            dialog_display += d;
        else if ((dialog_focus == DF_rom) && (dialog_lcd_rom + d >= 0)
                 && (dialog_lcd_rom + d < LCD_ROM_nr))
            dialog_lcd_rom += d;
        else if ((dialog_focus == DF_mcu) && (dialog_mcu + d >= 0)
                 && (dialog_mcu + d < MCU_nr))
            dialog_mcu += d;
        break;
    case 27:
        dialog = DLG_none;
        return DK_taken;
    case '\n':
        if (dialog_focus == DF_save)
            return DK_recommend;
        dialog = DLG_none;
        return (dialog_focus == DF_cancel) ? DK_taken : DK_display;
    default:
        for (i = 0; i < DF_nr; i++)
            if ((key > 0) && (key < 0x80)
                && (hotkey_of(df_label[i]) == tolower(key)))
                dialog_focus = i;
        break;
    }
    if (step != 0)
        dialog_focus = (dialog_focus + DF_nr + step) % DF_nr;
    dialog_button = (dialog_focus == DF_cancel);
    return DK_taken;
}

/* The Externals dialog's keys, as the Display type dialog's, and the letter
 * a label marks, which moves the focus to its control. */
static int externals_dialog_key(int key)
{
    static const int round[] = { EF_drive, EF_ok, EF_cancel };
    int step = 0, d = (key == KEY_DOWN) ? 1 : -1, i;
    bool enabled;
    const char *label;

    drive_caption(&enabled);
    switch (key) {
    case '\t':
        step = 1;
        break;
    case KEY_BTAB:
        step = -1;
        break;
    case KEY_LEFT: case KEY_RIGHT:
        /* Round the buttons, the drive button while it is enabled. */
        if (dialog_focus < EF_drive)
            break;
        do {
            i = (dialog_focus - EF_drive + ((key == KEY_RIGHT) ? 1 : 2)) % 3;
            dialog_focus = round[i];
        } while ((dialog_focus == EF_drive) && !enabled);
        break;
    case ' ':
        if (dialog_focus == EF_osd)
            dialog_osd = !dialog_osd;
        else if (dialog_focus == EF_names)
            dialog_usb_lfn = !dialog_usb_lfn;
        break;
    case KEY_UP: case KEY_DOWN:
        if ((dialog_focus == EF_fat) && (dialog_usb_fat + d >= 0)
            && (dialog_usb_fat + d < 2))
            dialog_usb_fat += d;
        else if ((dialog_focus == EF_sfn) && (dialog_usb_sfn + d >= 0)
                 && (dialog_usb_sfn + d < USB_SFN_nr))
            dialog_usb_sfn += d;
        else if ((dialog_focus == EF_names) && (dialog_usb_by + d >= 0)
                 && (dialog_usb_by + d < USB_BY_nr))
            dialog_usb_by += d;
        break;
    case 27:
        dialog = DLG_none;
        return DK_taken;
    case '\n':
        if (dialog_focus == EF_drive)
            return DK_drive;
        dialog = DLG_none;
        return (dialog_focus == EF_cancel) ? DK_taken : DK_externals;
    default:
        for (i = 0; i < EF_nr; i++) {
            label = (i == EF_drive) ? (enabled ? drive_caption(NULL) : NULL)
                : ef_label[i];
            if ((key > 0) && (key < 0x80) && (label != NULL)
                && (hotkey_of(label) == tolower(key)))
                dialog_focus = i;
        }
        break;
    }
    if (step != 0) {
        dialog_focus = (dialog_focus + EF_nr + step) % EF_nr;
        if ((dialog_focus == EF_drive) && !enabled)
            dialog_focus = (dialog_focus + EF_nr + step) % EF_nr;
    }
    dialog_button = (dialog_focus == EF_cancel);
    return DK_taken;
}

/* Gives @key to the dialog, if one is open. */
static int dialog_key(int key)
{
    if (dialog == DLG_none)
        return DK_none;
    if (dialog == DLG_display)
        return display_dialog_key(key);
    if (dialog == DLG_externals)
        return externals_dialog_key(key);

    switch (key) {
    case KEY_LEFT: case KEY_RIGHT: case '\t': case KEY_BTAB:
        if ((dialog == DLG_order) && order_warning_only())
            return DK_taken;
        dialog_button ^= 1;
        return DK_taken;
    }

    if (takes_yes_no(dialog)) {
        if ((key == 'y') || (key == 'Y')) {
            dialog_button = 0;
            key = '\n';
        } else if ((key == 'n') || (key == 'N')) {
            dialog_button = 1;
            key = '\n';
        }
    }

    /* The fdfile dialog goes back to the Flash mem dialog on Esc, its edits
     * kept. */
    if (dialog == DLG_fdfile) {
        if ((key != 27) && (key != '\n'))
            return DK_taken;
        if (key == 27) {
            dialog = DLG_flash;
            return DK_taken;
        }
        return (dialog_button == 0) ? DK_fdfile_yes : DK_fdfile_no;
    }

    /* The unpack and write dialogs go back to the Flash mem dialog unless
     * OK. */
    if ((dialog == DLG_unpack) || (dialog == DLG_write)) {
        int done = (dialog == DLG_unpack) ? DK_unpack : DK_write;
        if ((key != 27) && (key != '\n'))
            return DK_taken;
        dialog = (dialog == DLG_write) ? write_return : DLG_flash;
        return ((key == '\n') && (dialog_button == 0)) ? done : DK_taken;
    }

    /* The rows, emul and order dialogs have no way back: the display or the
     * flash has changed already. */
    if ((dialog == DLG_rows) || (dialog == DLG_emul)
        || (dialog == DLG_order)) {
        bool yes = (key == '\n') && (dialog_button == 0);
        if ((key != 27) && (key != '\n'))
            return DK_taken;
        if (dialog == DLG_emul) {
            dialog = DLG_none;
            return yes ? DK_emul_yes : DK_emul_no;
        }
        if (dialog == DLG_order) {
            dialog = DLG_none;
            return (yes && !order_warning_only()) ? DK_order_yes : DK_order_no;
        }
        dialog = DLG_none;
        return yes ? DK_rows_yes : DK_rows_no;
    }

    if (key == 27)
        dialog = DLG_none;
    if (key == '\n') {
        int done = DK_quit;
        dialog = DLG_none;
        return (dialog_button == 0) ? done : DK_taken;
    }
    return DK_taken;
}

/*
 * Keys and the thread.
 */

static void shut_down(void)
{
    endwin();
    stopped = 1;
}

/* The terminal must be back to normal before the program goes. */
static void leave(int act)
{
    shut_down();
    ui_action(act);
    for (;;)
        pause();
}

/* Sets the display color to the one of the ZX Spectrum's colors 1 to 7. */
/* Sets up the bright twin of pair @cp. */
static void bright_twin(int cp)
{
    short fg, bg;

    if ((COLORS < 16) || (cp + CP_BRIGHT >= COLOR_PAIRS)
        || (pair_content(cp, &fg, &bg) == ERR))
        return;
    init_pair(cp + CP_BRIGHT, ((fg >= 0) && (fg < 8)) ? fg + 8 : fg, bg);
}

/* The LCD's pairs, which have the color of the settings for the panel:
 * the characters are dark on its light, as on a backlit LCD, or bright white
 * on dark blue. */
static void set_lcd_pairs(void)
{
    short panel = (config.display_color & 7)
        + (((config.display_color & 8) && (COLORS >= 16)) ? 8 : 0);
    short ink = !LCD_WHITE_INK() ? COLOR_BLACK
        : (COLORS >= 16) ? 8 + COLOR_WHITE : COLOR_WHITE;

    init_pair(CP_lcd, ink, panel);
    if (COLORS >= 16)
        init_pair(CP_lcd_dark, COLOR_BLACK, 8);
    else
        init_pair(CP_lcd_dark, COLOR_BLUE, COLOR_BLACK);
    init_pair(CP_lcd_stub, (COLORS >= 16) ? 8 + COLOR_MAGENTA : COLOR_MAGENTA,
              panel);
    /* The unlit dots: the panel's color with the other brightness. */
    if (COLORS >= 16) {
        init_pair(CP_lcd_dot, panel ^ 8, panel);
        init_pair(CP_lcd_inkdot, panel ^ 8, ink);
    }
}

static void set_display_color(unsigned int zx, bool bright)
{
    static const uint8_t color_of_zx[8] = {
        COLOR_BLACK, COLOR_BLUE, COLOR_RED, COLOR_MAGENTA, COLOR_GREEN,
        COLOR_CYAN, COLOR_YELLOW, COLOR_WHITE
    };

    config.display_color = color_of_zx[zx] | (bright ? 8 : 0);
    if (has_colors()) {
        init_pair(CP_display, color_of_zx[zx], COLOR_BLACK);
        bright_twin(CP_display);
        set_lcd_pairs();
    }
    rc_save();
}

/* Sets the display color if @key is one of 1 to 7, bright, or the same key
 * with Shift, dim, on a US or a Russian layout. */
static bool color_key(int key)
{
    static const char us[] = "!@#$%^&", ru[] = "!\"#;%:?";
    const char *p;

    if ((key >= '1') && (key <= '7')) {
        set_display_color(key - '0', true);
        return true;
    }
    if ((key <= 0) || (key >= 0x80))
        return false;
    if ((p = strchr(us, key)) != NULL)
        set_display_color(p - us + 1, false);
    else if ((p = strchr(ru, key)) != NULL)
        set_display_color(p - ru + 1, false);
    return p != NULL;
}

/* Sets the rendering style if @key is one of its letters, in either case. */
static bool style_key(int key)
{
    const char *p;

    if ((key <= 0) || (key >= 0x80))
        return false;
    p = strchr(STYLE_KEYS, tolower(key));
    if (p == NULL)
        return false;
    config.style = p - STYLE_KEYS + 1;
    rc_save();
    /* The display's cells change size: repaint everything. */
    clearok(stdscr, TRUE);
    return true;
}

/* A character typed as a key: those of a Russian layout that ffemu uses
 * stand for the keys in their places on a US layout, and the rest that are
 * not ASCII for nothing (-1). */
static int key_of_char(wint_t ch)
{
    static const struct {
        wint_t ru;
        char us;
    } map[] = {
        { 0x439, 'q' }, { 0x419, 'Q' }, { 0x446, 'w' }, { 0x426, 'W' },
        { 0x443, 'e' }, { 0x423, 'E' },
        { 0x445, '[' }, { 0x425, '[' }, { 0x44a, ']' }, { 0x42a, ']' },
        { 0x436, ';' }, { 0x416, ';' },
        { 0x451, '`' }, { 0x401, '`' },
        { 0x2116, '#' } /* the numero sign, Shift+3 */
    };
    unsigned int i;

    if (ch < 0x80)
        return ch;
    for (i = 0; i < ARRAY_SIZE(map); i++)
        if (ch == map[i].ru)
            return map[i].us;
    return -1;
}

/* Drops the rest of a key sequence that curses does not know, @c being its
 * first character after the Esc. */
static void drop_sequence(wint_t c)
{
    unsigned int n;

    for (n = 1; n < 32; n++) {
        if ((n > 1) && (c >= 0x40) && (c <= 0x7e))
            break;
        if (get_wch(&c) == ERR)
            break;
    }
}

/* Power-cycles the device, which brings in the display fitted and what flash
 * holds; first, for an OLED or an LCD, warning if display-order in flash takes
 * fewer rows than the display has, and offering its default if it takes more. */
static void restart_display(void)
{
    uint8_t cfg[256];

    emu_flash_get(order_cfg);
    order_oled = DISP_IS_OLED(config.display);
    order_height = order_oled ? DISP_HEIGHT(config.display) : 0;
    if (order_oled) {
        char font[16];

        order_font_w = 6;
        order_font_h = 16;
        option_value(order_cfg, "oled-font", font, sizeof(font));
        sscanf(font, "%ux%u", &order_font_w, &order_font_h);
    }
    if (DISP_IS_LED(config.display)
        || emu_flash_order_fits(order_cfg, order_oled, &order_taken,
                                &order_room))
        leave(KEY_ACT_reset);
    /* FF.CFG on the drive would set it again on the next boot. */
    order_file = ROWS_FILE_none;
    memcpy(cfg, order_cfg, sizeof(cfg));
    emu_flash_set_option(cfg, "display-order", "default");
    if (ff_cfg_overrides(cfg, "display-order", order_file_value,
                         sizeof(order_file_value))) {
        struct usb_info usb;
        usb_get_info(&usb);
        order_file = (usb.kind == USB_image)
            ? ROWS_FILE_image : ROWS_FILE_writable;
    }
    dialog = DLG_order;
    dialog_button = 0;
}

/* Fits display @display and makes the firmware run the display driver of MCU
 * @mcu, EMU_MCU_*, if either is another than it is, and power-cycles the
 * device; first asking to change display-type in flash if that does not
 * suit the display, even the one fitted already. */
static void set_display(int display, int mcu)
{
    rows_restart = (display != config.display) || (mcu != config.mcu);
    if (rows_restart) {
        config.display = display;
        config.mcu = mcu;
        rc_save();
    }
    emu_flash_get(rows_cfg);
    if (!display_type_fits(rows_cfg, display)) {
        rows_check_file();
        dialog = DLG_rows;
        dialog_button = 0;
        return;
    }
    if (rows_restart)
        restart_display();
}

/*
 * The Flash mem dialog: every option of the configuration in flash, edited
 * as FF.CFG has them, on two tabs, those whose effect ffemu shows and the
 * others, which help to prepare FF.CFG; a third tab has the buttons that
 * write FF.CFG, take FLASH.DMP or load FF.CFG. OK writes the options changed
 * into flash and power-cycles the device.
 */

enum { FV_radio, FV_check, FV_input, FV_ok, FV_cancel,
       FV_save_all, FV_save_nondefault, FV_save_changed, FV_save_dump,
       FV_dump_cfg, FV_load_cfg };
/* What the Display type dialog's Save button writes, as the write dialog
 * names the button it asks for. */
#define FV_save_recommended (FV_load_cfg + 1)

enum { FT_emulated, FT_other, FT_actions, FT_nr };
static const char * const fd_tab_name[FT_nr] = {
    "Emulated features", "Non-ffemu features", "Actions"
};

/* The options of the two tabs of options, as they are laid out: in columns,
 * which "|" ends, the first tab's last "||"; and in groups, which "" ends,
 * with a blank row between groups. An option that this lacks, as one that a
 * later firmware adds, goes at the end of the second tab, in a group of its
 * own. */
static const char * const fd_places[] = {
    "display-type", "",
    "oled-font", "",
    "lcd-charset", "",
    "show-filename-ext", "",
    "show-tracks-short", "show-dir-slash", "show-slot-count", "",
    "write-protect", "|",
    "autoselect-file-secs", "autoselect-folder-secs", "nav-loop", "",
    "twobutton-action", "",
    "rotary", "",
    "folder-sort", "",
    "sort-priority", "",
    "nav-mode", "indexed-prefix", "|",
    "display-order", "selector-display-order", "display-error-wide", "",
    "short-name-codepage", "detect-utf8-in-short-names", "",
    "display-scroll-rate", "display-scroll-pause", "nav-scroll-rate",
        "nav-scroll-pause", "display-scroll-by-pixel", "",
    "display-off-secs", "display-on-activity", "",
    "image-on-startup", "ejected-on-startup", "",
    "step-volume", "notify-volume", "",
    "osd-display-order", "osd-columns", "||",
    "interface", "",
    "host", "|",
    "pin02", "",
    "pin34", "",
    "max-cyl", "",
    "side-select-glitch-filter", "|",
    "track-change", "",
    "write-drain", "",
    "index-suppression", "",
    "head-settle-ms", "motor-delay", "",
    "chgrst", "",
    "display-probe-ms", "",
    "oled-contrast", "",
    "hfe-step", "hfe-rpm", "",
    "da-report-version", "",
    "extend-image"
};

#define FD_ITEMS 24
#define FD_VIEWS (2 * EMU_OPTIONS_MAX + 12)
#define FD_COLS 3

/* The dialog's width, so that with its shadow it fits 99 columns; and that
 * of a text field, which scrolls, narrowed as far as needed for that. */
#define FD_MAX_W 97
#define FD_MAX_H 49
#define FD_TEXT_W 10
#define FD_TEXT_MIN_W 6
static int fd_text_w = FD_TEXT_W;

/* display-type's types and suffixes, which it takes in a form of its own. */
static const char * const fd_display_types[] = {
    "auto", "oled-128x32", "oled-128x64", "lcd-16x02", "lcd-20x02",
    "lcd-20x04", "lcd-40x02"
};
static const char * const fd_display_suffixes[] = {
    "rotate", "hflip", "narrow", "narrower", "inverse", "ztech", "slow"
};

static struct fview {
    int type;
    int tab;            /* -1: on every tab */
    char label[40];     /* '~' around the hotkey letter; "" for none */
    const char *opt;    /* the option it edits */
    int kind;           /* the option's EMU_KIND_* */
    unsigned int size;  /* the option's size in bytes */
    int group;          /* its group of options in fd_places[] */
    /* Radio buttons: the values; check boxes: what each checks, a suffix or
     * flag of @opt, or @opt itself as yes or no if @boolean. */
    const char *items[FD_ITEMS];
    int nr_items;
    bool boolean;
    /* Laid out when the dialog opens: its column, its place and width, and
     * where an input line's field starts in it. */
    int col, y, x, w, field;
    /* Set from flash when the dialog opens. */
    int cur;            /* the chosen value, or the check box in focus */
    unsigned int on;    /* the check boxes checked */
    unsigned int dfl;   /* the items checked or chosen by default */
    char extra[64];     /* a value from flash that no item has */
    char raw[64];       /* a boolean that is neither yes nor no */
    char text[64];      /* an input line */
} fviews[FD_VIEWS];
static int fd_nr;

/* The options, in the configuration's order, and their values when the
 * dialog opened. */
static const char *fd_opt[EMU_OPTIONS_MAX];
static unsigned int fd_nr_opts;
static char fd_orig[EMU_OPTIONS_MAX][64];

/* The rows where the options' columns start, and the Actions tab's buttons:
 * below each one's paragraph. */
static int fd_focus, fd_tab, fd_w, fd_h, fd_top, fd_top_actions;
/* When the PgUp and PgDn that switch tabs were pressed, until when they are
 * lit. */
static uint64_t fd_up_lit, fd_down_lit;

/* @s without its '~' marks, into @buf. */
static const char *unmarked(const char *s, char *buf, size_t size)
{
    size_t n = 0;

    for (; (*s != '\0') && (n < size - 1); s++)
        if (*s != '~')
            buf[n++] = *s;
    buf[n] = '\0';
    return buf;
}

/* The hotkey letter in @s, or 0. */
static int hotkey_of(const char *s)
{
    const char *p = s ? strchr(s, '~') : NULL;

    return p ? tolower((unsigned char)p[1]) : 0;
}

/* @s at (@y,@x), its letter between '~' marks in @hot. */
static void put_marked(int y, int x, int w, attr_t attr, attr_t hot,
                       const char *s)
{
    bool in = false;

    for (; (*s != '\0') && (w > 0); s++) {
        if (*s == '~') {
            in = !in;
            continue;
        }
        put(y, x++, 1, in ? hot : attr, "%c", *s);
        w--;
    }
    for (; (*s == '~'); s++)
        continue;
    if (*s != '\0')
        probe_cut(y, x);
}

/* The rows of a cluster: radio buttons with the value from flash that none
 * has, or the check boxes. */
static int fd_rows(const struct fview *v)
{
    return v->nr_items + (((v->type == FV_radio) && v->extra[0]) ? 1 : 0);
}

/* The rows that view @v takes, its label's included. */
static int fd_height(const struct fview *v)
{
    if ((v->type != FV_radio) && (v->type != FV_check))
        return 1;
    return ((v->label[0] && !v->boolean) ? 1 : 0) + fd_rows(v);
}

static struct fview *fd_find(int type, const char *opt)
{
    int i;

    for (i = 0; i < fd_nr; i++)
        if ((fviews[i].type == type) && fviews[i].opt
            && !strcmp(fviews[i].opt, opt))
            return &fviews[i];
    return NULL;
}

/* The check box of @opt as yes or no if @boolean, else the check boxes of
 * its suffixes or flags; NULL if it has none. */
static struct fview *fd_find_check(const char *opt, bool boolean)
{
    int i;

    for (i = 0; i < fd_nr; i++)
        if ((fviews[i].type == FV_check) && (fviews[i].boolean == boolean)
            && !strcmp(fviews[i].opt, opt))
            return &fviews[i];
    return NULL;
}

/* The value of radio buttons @v as chosen. */
static const char *fd_radio_value(const struct fview *v)
{
    return (v->cur < v->nr_items) ? v->items[v->cur] : v->extra;
}

static void fd_radio_set(struct fview *v, const char *value)
{
    int i;

    for (i = 0; i < v->nr_items; i++) {
        if (!strcmp(v->items[i], value)) {
            v->cur = i;
            return;
        }
    }
    snprintf(v->extra, sizeof(v->extra), "%s", value);
    v->cur = v->nr_items;
}

/* Checks check box @token of the suffixes or flags of @opt. */
static void fd_check_set(const char *opt, const char *token)
{
    struct fview *v = fd_find_check(opt, false);
    int i;

    for (i = 0; v && (i < v->nr_items); i++)
        if (!strcmp(v->items[i], token))
            v->on |= 1u << i;
}

/* Sets the dialog up from @value, the value of option @opt in flash. */
static void fd_load(const char *opt, const char *value)
{
    char s[64], *p, *next;
    size_t n = strnlen(value, sizeof(s) - 1);
    struct fview *v;

    memcpy(s, value, n);
    s[n] = '\0';

    if (!strcmp(opt, "display-type")) {
        /* oled-128xNN, then its suffixes. */
        if (!strncmp(s, "oled-128x", 9) && (strlen(s) >= 11)) {
            for (p = s + 11; *p == '-'; p = next) {
                next = strchr(p + 1, '-');
                if (next)
                    *next = '\0';
                fd_check_set(opt, p + 1);
                if (!next)
                    break;
                *next = '-';
            }
            s[11] = '\0';
        }
        fd_radio_set(fd_find(FV_radio, opt), s);
        return;
    }
    /* A value, then its flags after commas; or a raw number. */
    if (fd_find_check(opt, false) && strncmp(s, "0x", 2)) {
        for (p = strchr(s, ','); p != NULL; p = next) {
            *p++ = '\0';
            next = strchr(p, ',');
            if (next)
                *next = '\0';
            fd_check_set(opt, p);
            if (next)
                *next = ',';
        }
    }
    if ((v = fd_find(FV_radio, opt)) != NULL) {
        fd_radio_set(v, s);
    } else if ((v = fd_find_check(opt, true)) != NULL) {
        if (!strcmp(s, "yes"))
            v->on = 1;
        else if (strcmp(s, "no"))
            snprintf(v->raw, sizeof(v->raw), "%s", s);
    } else if ((v = fd_find(FV_input, opt)) != NULL) {
        /* A string without its quotes. */
        p = s;
        if ((v->kind == EMU_KIND_string) && (p[0] == '"')
            && (strlen(p) >= 2)) {
            p[strlen(p) - 1] = '\0';
            p++;
        }
        snprintf(v->text, sizeof(v->text), "%s", p);
    }
}

/* The value of option @opt as the dialog has it, into @buf. */
static void fd_value(const char *opt, char *buf, size_t size)
{
    struct fview *r = fd_find(FV_radio, opt), *in = fd_find(FV_input, opt);
    struct fview *b = fd_find_check(opt, true), *c = fd_find_check(opt, false);
    const char *base = r ? fd_radio_value(r) : in ? in->text : "";
    size_t n;
    int i;

    if (b != NULL) {
        snprintf(buf, size, "%s", b->raw[0] ? b->raw
                 : b->on ? "yes" : "no");
        return;
    }
    if (in && (in->kind == EMU_KIND_string)) {
        snprintf(buf, size, "\"%s\"", base);
        return;
    }
    snprintf(buf, size, "%s", base);
    if (!c || !strncmp(base, "0x", 2))
        return;
    if (!strcmp(opt, "display-type") && strncmp(base, "oled-", 5))
        return;
    for (i = 0; i < c->nr_items; i++) {
        if (!(c->on & (1u << i)))
            continue;
        n = strlen(buf);
        snprintf(buf + n, size - n, "%s%s",
                 strcmp(opt, "display-type") ? "," : "-", c->items[i]);
    }
}

/* What the dialog edits, above its columns: one paragraph, wrapped to the
 * dialog's width. */
static const char fd_explanation[] =
    "Here are settings stored in the device flash memory. The values are "
    "overwritten by FF.CFG on start. The first tab has the options whose "
    "effect ffemu shows, the second the others, which help to prepare "
    "FF.CFG. Factory defaults are marked with \"=\".";
/* The Actions tab's, what its buttons have in common. */
static const char fd_actions_explanation[] =
    "The \"Save/Unpack ... to FF.CFG\" buttons write FF.CFG on the USB "
    "drive: into its FF folder if it has one, else its root; for a drive "
    "made from an image file, beside the image as <image>.FF.CFG, which the "
    "firmware does not see. An old FF.CFG is kept as FF.CFG.BAK. Flash "
    "changes only on OK, except by the \"Unpack FLASH.DMP to ffemurc\" "
    "button, which also power-cycles the device.";
#define FD_EXPL_MAX 5

/* Whether the drive held a file beside FF.CFG, as the firmware sees it, when
 * last looked at, and the drive's writes and FF.CFG generation then: looked
 * for again when the drive has been written. */
struct fd_seen {
    const char *name;
    bool present;
    unsigned long writes;
    unsigned int gen;
};
static struct fd_seen fd_dump_seen = { "FLASH   DMP", false, ~0ul, 0 };
static struct fd_seen fd_cfg_seen = { "FF      CFG", false, ~0ul, 0 };

static bool fd_present(struct fd_seen *s)
{
    struct usb_info usb;

    usb_get_info(&usb);
    if (!usb.inserted) {
        s->writes = ~0ul;
        return s->present = false;
    }
    if ((usb.nr_writes != s->writes) || (usb.ff_cfg_gen != s->gen)) {
        s->present = usb_read_file(s->name, NULL, 0) >= 0;
        s->writes = usb.nr_writes;
        s->gen = usb.ff_cfg_gen;
    }
    return s->present;
}

/* Whether fview @i is disabled: the display-type suffixes, which only an
 * OLED display type has, while another is chosen; the FLASH.DMP buttons
 * while the drive holds no such file, and Load FF.CFG while it holds no
 * FF.CFG. */
static bool fd_disabled(int i)
{
    const struct fview *v = &fviews[i], *r;

    if ((v->type == FV_save_dump) || (v->type == FV_dump_cfg))
        return !fd_present(&fd_dump_seen);
    if (v->type == FV_load_cfg)
        return !fd_present(&fd_cfg_seen);
    if ((v->type != FV_check) || v->boolean || strcmp(v->opt, "display-type"))
        return false;
    r = fd_find(FV_radio, "display-type");
    return r && strncmp(fd_radio_value(r), "oled-", 5);
}

/* Whether fview @i is on the tab shown. */
static bool fd_shown(int i)
{
    return (fviews[i].tab < 0) || (fviews[i].tab == fd_tab);
}

/* Moves the focus by @dir, 1 or -1, over the fviews of other tabs and the
 * disabled ones. */
static void fd_step(int dir)
{
    do
        fd_focus = (fd_focus + fd_nr + dir) % fd_nr;
    while (!fd_shown(fd_focus) || fd_disabled(fd_focus));
}

/* Whether fview @i is one of the buttons. */
static bool fd_is_button(int i)
{
    return fviews[i].type >= FV_ok;
}

static const char *fd_button_text(int type)
{
    switch (type) {
    case FV_ok: return "   OK   ";
    case FV_cancel: return " Cancel ";
    case FV_save_all: return " Save all to FF.CFG ";
    case FV_save_nondefault: return " Save diff-from-defaults to FF.CFG ";
    case FV_save_changed: return " Save diff-from-flash to FF.CFG ";
    case FV_save_dump: return " Unpack FLASH.DMP to ffemurc ";
    case FV_dump_cfg: return " Unpack FLASH.DMP to FF.CFG ";
    case FV_load_cfg: return " Load FF.CFG over defaults ";
    }
    return "";
}

/* The buttons of the Actions tab, in their order. */
static const int fd_actions[] = {
    FV_save_all, FV_save_nondefault, FV_save_changed, FV_save_dump,
    FV_dump_cfg, FV_load_cfg
};

/* The width of the Actions tab's buttons: that of the longest. */
static int fd_action_w(void)
{
    unsigned int i;
    int n, w = 0;

    for (i = 0; i < ARRAY_SIZE(fd_actions); i++)
        if ((n = strlen(fd_button_text(fd_actions[i]))) > w)
            w = n;
    return w;
}

/* A new fview of @type on tab @tab for option @opt, its items @items of
 * @nr, and its label @label; NULL if there is no room. */
static struct fview *fd_add(int type, int tab, const char *opt,
                            const struct emu_option_info *o,
                            const char * const *items, int nr,
                            const char *label)
{
    struct fview *v;
    int i;

    if (fd_nr == FD_VIEWS)
        return NULL;
    v = &fviews[fd_nr++];
    memset(v, 0, sizeof(*v));
    v->type = type;
    v->tab = tab;
    v->opt = opt;
    v->kind = o ? o->kind : EMU_KIND_text;
    v->size = o ? o->size : 0;
    for (i = 0; (i < nr) && (i < FD_ITEMS); i++)
        v->items[i] = items[i];
    v->nr_items = i;
    snprintf(v->label, sizeof(v->label), "%s", label ? label : "");
    return v;
}

/* Marks a letter of each label as the hotkey that moves the focus to its
 * control: the first letter of one of its words that no label before it on
 * its tab has, else any such letter of it. */
static void fd_hotkeys(void)
{
    unsigned int used[FT_nr] = { 0 }, bit;
    char s[40];
    int i, n, k, pass;

    for (i = 0; i < fd_nr; i++) {
        struct fview *v = &fviews[i];
        if ((v->tab < 0) || !v->label[0])
            continue;
        for (k = -1, pass = 0; (pass < 2) && (k < 0); pass++) {
            for (n = 0; (v->label[n] != '\0') && (k < 0); n++) {
                if (!islower((unsigned char)v->label[n])
                    || (used[v->tab] & (1u << (v->label[n] - 'a'))))
                    continue;
                if ((pass == 0) && (n != 0) && (v->label[n - 1] != '-')
                    && (v->label[n - 1] != ' '))
                    continue;
                k = n;
            }
        }
        if (k < 0)
            continue;
        bit = 1u << (v->label[k] - 'a');
        used[v->tab] |= bit;
        snprintf(s, sizeof(s), "%.*s~%c~%s", k, v->label, v->label[k],
                 v->label + k + 1);
        snprintf(v->label, sizeof(v->label), "%s", s);
    }
}

/* Adds the controls of option @i, as its kind wants them, on tab @tab, in
 * column @col and group @group. */
static void fd_add_option(unsigned int i, int tab, int col, int group)
{
    struct emu_option_info o;
    const char *names[FD_ITEMS], *opt = fd_opt[i];
    struct fview *v;
    unsigned int j, k, nr;
    int first = fd_nr;

    emu_flash_option_info(i, &o);
    if (!strcmp(opt, "display-type")) {
        fd_add(FV_radio, tab, opt, &o, fd_display_types,
               ARRAY_SIZE(fd_display_types), opt);
        fd_add(FV_check, tab, opt, &o, fd_display_suffixes,
               ARRAY_SIZE(fd_display_suffixes), NULL);
    } else {
        switch (o.kind) {
        case EMU_KIND_yes_no:
            names[0] = opt;
            if ((v = fd_add(FV_check, tab, opt, &o, names, 1, opt)))
                v->boolean = true;
            break;
        case EMU_KIND_named:
            /* The names less the aliases. */
            for (j = nr = 0; (j < o.nr_values) && (nr < FD_ITEMS); j++) {
                for (k = 0; k < j; k++)
                    if (o.values[k].value == o.values[j].value)
                        break;
                if (k == j)
                    names[nr++] = o.values[j].name;
            }
            fd_add(FV_radio, tab, opt, &o, names, nr, opt);
            break;
        default:
            fd_add(FV_input, tab, opt, &o, NULL, 0, opt);
            break;
        }
        if (o.nr_flags != 0) {
            for (j = 0; (j < o.nr_flags) && (j < FD_ITEMS); j++)
                names[j] = o.flags[j].name;
            fd_add(FV_check, tab, opt, &o, names, j, NULL);
        }
    }
    for (; first < fd_nr; first++) {
        fviews[first].col = col;
        fviews[first].group = group;
    }
}

/* The fviews: on the first two tabs the controls of each option, where
 * fd_places[] puts them, then the buttons of the Actions tab, then OK and
 * Cancel. */
static void fd_build(void)
{
    bool placed[EMU_OPTIONS_MAX] = { false };
    char value[64];
    unsigned int i, p, flags;
    uint8_t cfg[256];
    int tab = FT_emulated, col = 0, group = 0;
    const char *s;

    emu_flash_cfg_defaults(cfg);
    fd_nr = 0;
    fd_nr_opts = emu_flash_nr_options();
    for (i = 0; i < fd_nr_opts; i++)
        fd_opt[i] = emu_flash_option(i, cfg, value, sizeof(value), &flags);
    for (p = 0; p < ARRAY_SIZE(fd_places); p++) {
        s = fd_places[p];
        if (!strcmp(s, "||")) {
            tab = FT_other;
            col = 0;
        } else if (!strcmp(s, "|")) {
            col++;
        } else if (s[0] != '\0') {
            for (i = 0; (i < fd_nr_opts) && strcmp(fd_opt[i], s); i++)
                continue;
            if ((i < fd_nr_opts) && !placed[i]) {
                placed[i] = true;
                fd_add_option(i, tab, col, group);
            }
            continue;
        }
        group++;
    }
    /* The options that fd_places[] lacks, at the end of the second tab. */
    for (i = 0; i < fd_nr_opts; i++)
        if (!placed[i])
            fd_add_option(i, FT_other, col, ++group);
    for (i = 0; i < ARRAY_SIZE(fd_actions); i++)
        fd_add(fd_actions[i], FT_actions, NULL, NULL, NULL, 0, NULL);
    fd_add(FV_ok, -1, NULL, NULL, NULL, 0, NULL);
    fd_add(FV_cancel, -1, NULL, NULL, NULL, 0, NULL);
    fd_hotkeys();
}

/* The width of the field of input line @v: room for its value and for the
 * cursor. */
static int fd_field_w(const struct fview *v)
{
    switch (v->kind) {
    case EMU_KIND_number:
        return ((v->size == 1) ? 3 : (v->size == 2) ? 5 : 10) + 2;
    case EMU_KIND_string:
        return v->size + 1;
    }
    return fd_text_w;
}

/* The width that fview @v needs, its field at @field if it has one. */
static int fd_view_w(const struct fview *v, int field)
{
    char s[40];
    int i, n = strlen(unmarked(v->label, s, sizeof(s)));

    switch (v->type) {
    case FV_radio:
    case FV_check:
        if (v->boolean)
            return n + 6;
        for (i = 0; i < v->nr_items; i++)
            if ((int)strlen(v->items[i]) + 6 > n)
                n = strlen(v->items[i]) + 6;
        return n;
    case FV_input:
        return field + fd_field_w(v);
    }
    return 0;
}

/* Whether a blank row goes between fviews @a and @b, one under the other:
 * between the groups assigned by fd_places[]. */
static bool fd_gap(const struct fview *a, const struct fview *b)
{
    return a->group != b->group;
}

/* Places the fviews of tab @tab in their columns, top down: rows from the
 * top of the columns. Returns the number of columns, and the rows that the
 * tallest takes in @used. */
static int fd_fill(int tab, int *used)
{
    const struct fview *prev = NULL;
    int i, col = -1, row = 0, nr = 0;

    *used = 0;
    for (i = 0; i < fd_nr; i++) {
        struct fview *v = &fviews[i];
        if ((v->tab != tab) || fd_is_button(i))
            continue;
        if (v->col != col) {
            col = v->col;
            row = 0;
            prev = NULL;
        }
        if ((prev != NULL) && fd_gap(prev, v))
            row++;
        v->y = row;
        row += fd_height(v);
        if (row > *used)
            *used = row;
        if (col + 1 > nr)
            nr = col + 1;
        prev = v;
    }
    return nr;
}

static void fd_layout(void)
{
    const char *lines[FD_EXPL_MAX];
    int len[FD_EXPL_MAX], col_w[FT_nr][FD_COLS], field[FT_nr][FD_COLS];
    int nr_cols[FT_nr], tab_w[FT_nr], h, used, i, c, n, w, x, tab;
    char label[40];
    struct fview *v;

    /* Each tab of options in its columns, and the width that they need, the
     * text fields narrowed as far as needed for the widest tab to fit. */
    for (fd_text_w = FD_TEXT_W; ; fd_text_w--) {
        h = 0;
        for (tab = FT_emulated; tab <= FT_other; tab++) {
            nr_cols[tab] = fd_fill(tab, &used);
            if (used > h)
                h = used;
            for (c = 0; c < FD_COLS; c++)
                col_w[tab][c] = field[tab][c] = 0;
            for (i = 0; i < fd_nr; i++) {
                v = &fviews[i];
                if ((v->tab != tab) || fd_is_button(i)
                    || (v->type != FV_input))
                    continue;
                n = strlen(unmarked(v->label, label, sizeof(label))) + 1;
                if (n > field[tab][v->col])
                    field[tab][v->col] = n;
            }
            for (i = 0; i < fd_nr; i++) {
                v = &fviews[i];
                if ((v->tab != tab) || fd_is_button(i))
                    continue;
                v->field = field[tab][v->col];
                n = fd_view_w(v, v->field);
                if (n > col_w[tab][v->col])
                    col_w[tab][v->col] = n;
            }
            tab_w[tab] = 2;
            for (c = 0; c < nr_cols[tab]; c++)
                tab_w[tab] += col_w[tab][c] + 2;
        }
        if (((tab_w[FT_emulated] <= FD_MAX_W) && (tab_w[FT_other] <= FD_MAX_W))
            || (fd_text_w == FD_TEXT_MIN_W))
            break;
    }

    /* The dialog as wide as it may be, which gives the help row and the
     * Actions tab's texts their room, or as its widest tab if wider. */
    fd_w = FD_MAX_W;
    if (tab_w[FT_emulated] > fd_w)
        fd_w = tab_w[FT_emulated];
    if (tab_w[FT_other] > fd_w)
        fd_w = tab_w[FT_other];

    /* The paragraph from row 2 on, the columns a row below it; each tab's
     * columns widened alike to the dialog's width. */
    fd_top = 3 + wrap_text(fd_explanation, fd_w - 4, lines, len,
                           FD_EXPL_MAX);
    fd_top_actions = 3 + wrap_text(fd_actions_explanation, fd_w - 4, lines,
                                   len, FD_EXPL_MAX);
    for (tab = FT_emulated; tab <= FT_other; tab++) {
        w = (fd_w - tab_w[tab]) / nr_cols[tab];
        for (c = 0, x = 2; c < nr_cols[tab]; c++) {
            /* Emulated features' middle column keeps its natural width; the
             * rightmost column gets its share of the spare room. */
            if ((tab != FT_emulated) || (c != 1))
                col_w[tab][c] += w;
            if (c == nr_cols[tab] - 1)
                col_w[tab][c] = fd_w - 2 - x;
            for (i = 0; i < fd_nr; i++) {
                v = &fviews[i];
                if ((v->tab != tab) || fd_is_button(i) || (v->col != c))
                    continue;
                v->x = x;
                v->y += fd_top;
                v->w = col_w[tab][c];
            }
            x += col_w[tab][c] + 2;
        }
    }

    /* The Actions tab's buttons one under another. */
    n = fd_top_actions - fd_top + 2 * ARRAY_SIZE(fd_actions) - 1;
    if (n > h)
        h = n;
    for (i = 0; i < fd_nr; i++) {
        v = &fviews[i];
        if (v->tab != FT_actions)
            continue;
        for (c = 0; fd_actions[c] != v->type; c++)
            continue;
        v->x = 2;
        v->y = fd_top_actions + 2 * c;
        v->w = fd_action_w();
    }

    /* OK and Cancel at the bottom right, as in Turbo Pascal's dialogs, two
     * columns between OK's shadow and Cancel. */
    fd_h = fd_top + h + 5;
    for (i = 0; i < fd_nr; i++) {
        v = &fviews[i];
        if (v->type == FV_cancel) {
            v->y = fd_h - 4;
            v->x = fd_w - 3 - strlen(fd_button_text(FV_cancel));
        } else if (v->type == FV_ok) {
            v->y = fd_h - 4;
            v->x = fd_w - 6 - strlen(fd_button_text(FV_cancel))
                - strlen(fd_button_text(FV_ok));
        }
    }
}

/* Sets the dialog up from configuration @cfg, the values of its options
 * into @orig, if given, and lays it out for the rows that it then has. */
static void fd_load_all(const uint8_t *cfg, char (*orig)[64])
{
    char value[64];
    unsigned int i, flags;

    for (i = 0; i < (unsigned int)fd_nr; i++) {
        struct fview *v = &fviews[i];
        v->cur = 0;
        v->on = 0;
        v->extra[0] = v->raw[0] = v->text[0] = '\0';
    }
    for (i = 0; i < fd_nr_opts; i++) {
        emu_flash_option(i, cfg, value, sizeof(value), &flags);
        if (orig != NULL)
            snprintf(orig[i], sizeof(orig[i]), "%s", value);
        fd_load(fd_opt[i], value);
    }
    fd_layout();
}

static void fd_open(void)
{
    uint8_t cfg[256];
    int i;

    fd_build();
    /* The items that the firmware's defaults choose or check. */
    emu_flash_cfg_defaults(cfg);
    fd_load_all(cfg, NULL);
    for (i = 0; i < fd_nr; i++) {
        struct fview *v = &fviews[i];
        v->dfl = (v->type == FV_check) && !v->raw[0] ? v->on
            : (v->type == FV_radio) && (v->cur < v->nr_items)
            ? 1u << v->cur : 0;
    }
    emu_flash_get(cfg);
    fd_load_all(cfg, fd_orig);
    fd_tab = FT_emulated;
    fd_focus = fd_nr - 1;
    fd_step(1);
    fd_note[0] = '\0';
    fd_dump_seen.writes = fd_cfg_seen.writes = ~0ul;
    dialog = DLG_flash;
}

/* The configuration in flash with the dialog's edits applied, into @cfg:
 * 1 if an edit changed it, 0 if none did, -1 for a value that its option
 * does not take, which a message box reports. */
static int fd_edited(uint8_t *cfg)
{
    char value[80];
    bool changed = false;
    unsigned int i;
    int j;

    emu_flash_get(cfg);
    for (i = 0; i < fd_nr_opts; i++) {
        fd_value(fd_opt[i], value, sizeof(value));
        /* An option that only the hex holds stays as it is if untouched. */
        if (!strcmp(value, fd_orig[i])
            || (!fd_orig[i][0] && !strcmp(value, "\"\"")))
            continue;
        if (emu_flash_set_option(cfg, fd_opt[i], value) != EMU_SET_ok) {
            char text[160];
            snprintf(text, sizeof(text), "%s = %s: not a value that it takes",
                     fd_opt[i], value);
            show_message(DLG_flash, "Flash mem", text);
            for (j = 0; j < fd_nr; j++)
                if (fviews[j].opt && !strcmp(fviews[j].opt, fd_opt[i]))
                    break;
            if (j < fd_nr) {
                fd_tab = (fviews[j].tab < 0) ? fd_tab : fviews[j].tab;
                fd_focus = j;
            }
            return -1;
        }
        changed = true;
    }
    return changed;
}

/* The options OK changes that FF.CFG on the drive sets to another value,
 * which would undo the change on the next boot, all of them, for the
 * fdfile dialog: their names and new values; the configuration to write
 * once it has asked what to do about them, and display-type as it was, for
 * the emul dialog. */
static bool fd_offer_display(const char *old_type);

static const char *fdf_name[EMU_OPTIONS_MAX];
static char fdf_value[EMU_OPTIONS_MAX][64];
static unsigned int fdf_nr;
static bool fdf_writable;
static uint8_t fdf_cfg[256];
static char fdf_old_type[64];
/* Whether flash is to hold no settings, as a dump with none has it. */
static bool fdf_erase;

/* The options of @cfg that FF.CFG on the drive sets otherwise, among those
 * that the dialog's edits change, or among all if @all, as for a dump. */
static void fd_check_file(const uint8_t *cfg, bool all)
{
    struct usb_info usb;
    char text[80], file[512];
    const char *name;
    unsigned int i, flags;
    unsigned int nr = all ? emu_flash_nr_options() : fd_nr_opts;

    fdf_nr = 0;
    for (i = 0; i < nr; i++) {
        if (all) {
            name = emu_flash_option(i, cfg, text, sizeof(text), &flags);
        } else {
            name = fd_opt[i];
            fd_value(name, text, sizeof(text));
            if (!strcmp(text, fd_orig[i]))
                continue;
        }
        if (!ff_cfg_overrides(cfg, name, file, sizeof(file)))
            continue;
        fdf_name[fdf_nr] = name;
        option_value(cfg, name, fdf_value[fdf_nr], sizeof(fdf_value[0]));
        fdf_nr++;
    }
    usb_get_info(&usb);
    fdf_writable = (usb.kind != USB_image);
}

/* Writes @cfg into flash and power-cycles the device, unless display-type
 * no longer suits the display fitted, which the emul dialog takes up. */
static void fd_commit(const uint8_t *cfg)
{
    emu_flash_save(cfg, fdf_erase ? 0 : emu_flash_cfg_size());
    dialog = DLG_none;
    if (!fd_offer_display(fdf_old_type))
        restart_display();
}

/* What OK goes on with once @cfg holds what flash is to: the question of
 * the fdfile dialog if FF.CFG on the drive would undo some of it on the
 * next boot, else the write and the power cycle. Every option counts if
 * @all, as for a dump, else those that the dialog's edits change. */
static void fd_write(const uint8_t *cfg, bool all)
{
    fd_check_file(cfg, all);
    if (fdf_nr != 0) {
        memcpy(fdf_cfg, cfg, sizeof(fdf_cfg));
        dialog = DLG_fdfile;
        dialog_button = 0;
        return;
    }
    fd_commit(cfg);
}

/* The configuration in FLASH.DMP on the drive into @cfg, or the defaults if
 * it holds none: EMU_DUMP_slot, with the slot in @slot, or EMU_DUMP_none;
 * EMU_DUMP_bad, with the file's length in @len; or -1 for no file. */
static int fd_read_dump(uint8_t *cfg, unsigned int *slot, long *len)
{
    uint8_t area[4096];
    int r;

    *len = usb_read_file("FLASH   DMP", area, sizeof(area));
    if (*len < 0)
        return -1;
    r = emu_flash_parse_dump(area, *len, cfg, slot);
    if (r == EMU_DUMP_none)
        emu_flash_cfg_defaults(cfg);
    return r;
}

/* Whether FF.CFG on the drive sets some option of the dump otherwise, and
 * so would override it after the restart, for the unpack dialog to warn. */
static bool unpack_overridden;

static bool fd_dump_overridden(void)
{
    uint8_t cfg[256];
    char value[80], file[512];
    unsigned int slot, i, flags;
    long len;
    int r = fd_read_dump(cfg, &slot, &len);

    if ((r < 0) || (r == EMU_DUMP_bad))
        return false;
    for (i = 0; i < emu_flash_nr_options(); i++)
        if (ff_cfg_overrides(cfg, emu_flash_option(i, cfg, value,
                                                   sizeof(value), &flags),
                             file, sizeof(file)))
            return true;
    return false;
}

/* The message box for a FLASH.DMP of @len bytes, the wrong size. */
static void fd_bad_dump(long len)
{
    char text[160];

    snprintf(text, sizeof(text), "FLASH.DMP holds %ld bytes, not a dump of "
             "the flash settings.", len);
    show_message(DLG_flash, "FLASH.DMP", text);
}

/* Puts the settings in FLASH.DMP on the drive into flash as OK puts the
 * dialog's: they set the dialog up, its edits dropped, and fd_write() goes
 * on with them; a file of another size gets a message box. */
static void fd_load_dump(void)
{
    uint8_t flash[256], cfg[256];
    unsigned int slot;
    long len;
    int r = fd_read_dump(cfg, &slot, &len);

    if (r < 0)
        return;
    if (r == EMU_DUMP_bad) {
        fd_bad_dump(len);
        return;
    }
    if (r == EMU_DUMP_none)
        host_log("FLASH.DMP holds no settings: flash is to hold none");
    else
        host_log("FLASH.DMP: the settings in its slot %u go into flash",
                 slot);
    emu_flash_get(flash);
    option_value(flash, "display-type", fdf_old_type, sizeof(fdf_old_type));
    fd_load_all(cfg, NULL);
    fdf_erase = (r == EMU_DUMP_none);
    fd_write(cfg, true);
}

/* A line of a question box: @text, then @path if not NULL, shortened at
 * its left with "..." to fit, in @attr. */
struct qline {
    const char *text, *path;
    attr_t attr;
};

/* A question with OK and Cancel over the dialog under it: @title and @nr
 * lines, the box as wide as the longest line, if the window allows. */
static void question_box(const char *title, const struct qline *l, int nr)
{
    int text = 0, max, w, h = nr + 6, y, x, i, n;

    for (i = 0; i < nr; i++) {
        n = strlen(l[i].text) + (l[i].path ? path_cols(l[i].path) : 0);
        if (n > text)
            text = n;
    }
    max = (COLS - 12 < 16) ? 16 : COLS - 12;
    if (text > max)
        text = max;
    w = (text + 8 < 32) ? 32 : text + 8;

    dialog_box(w, h, title, &y, &x);
    for (i = 0; i < nr; i++) {
        put(y + 2 + i, x + 4, w - 5, l[i].attr, "%s", l[i].text);
        if (l[i].path != NULL)
            dots_path(y + 2 + i, x + 4 + strlen(l[i].text),
                      text - strlen(l[i].text), l[i].attr, l[i].path);
    }
    button(y + h - 3, x + w / 2 - 14, button_attr(0), fd_button_text(FV_ok));
    button(y + h - 3, x + w / 2 + 4, button_attr(1),
           fd_button_text(FV_cancel));
}

/* The drive's path as a question shows it, a directory's ending in a slash,
 * into @buf. */
static const char *drive_path(char *buf, size_t size)
{
    struct usb_info usb;
    char t[600];

    usb_get_info(&usb);
    snprintf(buf, size, "%s%s", tilde(usb_path_name, t, sizeof(t)),
             (usb.kind == USB_dir) ? "/" : "");
    return buf;
}

/* Where FLASH.DMP comes from, for a question, into @from: the firmware's own
 * dump, or the drive's file by its folder, the drive's path then going into
 * @drive, else "". */
static void dump_source(char *from, size_t fsize, char *drive, size_t dsize)
{
    drive[0] = '\0';
    if (usb_written_file("FLASH   DMP")) {
        snprintf(from, fsize, "From: FLASH.DMP virtually written by fw");
        return;
    }
    snprintf(from, fsize, "From: %sFLASH.DMP on drive ",
             usb_ff_folder() ? "FF/" : "");
    drive_path(drive, dsize);
}

/* The question of the Unpack button, over the Flash mem dialog: what is
 * unpacked, from where, to where, and what follows; and a warning in dark
 * red if FF.CFG on the drive would override some of it. */
static void draw_unpack_dialog(void)
{
    char from[48], drive[600], buf[600], rc[600];
    const struct qline l[] = {
        { "Unpack flash mem dump into emulated flash mem?", NULL,
          COLOR_PAIR(CP_dialog) },
        { from, drive, COLOR_PAIR(CP_dialog) },
        { "To: [Flash mem] in ", rc, COLOR_PAIR(CP_dialog) },
        { "The dialog's edits are dropped; the device restarts.", NULL,
          COLOR_PAIR(CP_dialog) },
        { "FF.CFG on the drive will then override some of these options "
          "after restart.", NULL, COLOR_PAIR(CP_dlg_hot) }
    };

    dump_source(from, sizeof(from), drive, sizeof(drive));
    snprintf(rc, sizeof(rc), "%s", tilde(config.path, buf, sizeof(buf)));
    question_box("Unpack FLASH.DMP", l, unpack_overridden ? 5 : 4);
}

/* The question before FF.CFG is written by a Save button for a drive made
 * from an image, beside the image, or by the Unpack button for FF.CFG: the
 * button; where the file goes, after "To: ", as a path on the system for
 * an image, else by its place on the drive and the drive's path; whether a
 * file is there already; and for Unpack, where FLASH.DMP comes from. */
static int write_kind;
static bool write_image, write_exists;
static char write_to[600], write_path[4600];
static char write_from[48], write_from_drive[600];

static void draw_write_dialog(void)
{
    struct qline l[5];
    const char *title, *ask;
    int nr = 0;

    if (write_kind == FV_dump_cfg) {
        title = "Unpack FLASH.DMP";
        ask = "Unpack flash mem dump into FF.CFG?";
    } else if (write_kind == FV_save_all) {
        title = "Save all to FF.CFG";
        ask = "Save all options to a file next to the image?";
    } else if (write_kind == FV_save_recommended) {
        title = "Save recommended FF.CFG";
        ask = "Save the options recommended for the display to a file next to "
            "the image?";
    } else if (write_kind == FV_save_nondefault) {
        title = "Save diff-from-defaults to FF.CFG";
        ask = "Save the options that differ from the defaults or from flash to "
            "a file next to the image?";
    } else {
        title = "Save diff-from-flash to FF.CFG";
        ask = "Save the options that differ from flash to a file next to the "
            "image?";
    }
    l[nr++] = (struct qline){ ask, NULL, COLOR_PAIR(CP_dialog) };
    if (write_kind == FV_dump_cfg)
        l[nr++] = (struct qline){ write_from, write_from_drive,
                                  COLOR_PAIR(CP_dialog) };
    l[nr++] = (struct qline){ write_to, write_path, COLOR_PAIR(CP_dialog) };
    l[nr++] = (struct qline){
        write_image ? "The drive is an image, which ffemu never writes: the "
                      "firmware will not see this file."
        : "Flash stays as it is; the firmware reads the file at the next "
          "insertion.", NULL, COLOR_PAIR(CP_dialog) };
    if (write_exists)
        l[nr++] = (struct qline){ "The one there now is kept as .BAK.", NULL,
                                  COLOR_PAIR(CP_dialog) };
    question_box(title, l, nr);
}

/* The options recommended for display @d into @cfg, which holds the
 * defaults: display-type for it where the default does not suit it, the
 * extension of an image where it tells it from another, the track in short,
 * the slot count, folders followed by a slash, and on an OLED names scrolling
 * by pixel, a display-order with the name double width, and an error screen's
 * double rows too. None for an LED display. */
static void recommend(void *cfg, int d)
{
    static const char * const opts[] = {
        "show-filename-ext", "auto", "show-tracks-short", "yes",
        "show-slot-count", "yes", "show-dir-slash", "yes"
    };
    unsigned int i;

    if (DISP_IS_LED(d))
        return;
    if (!display_type_fits(cfg, d)) {
        if (DISP_IS_LCD(d))
            emu_flash_set_lcd(cfg, DISP_LCD_COLS(d), DISP_LCD_ROWS(d));
        else
            emu_flash_set_oled_rows(cfg, DISP_HEIGHT(d));
    }
    for (i = 0; i < ARRAY_SIZE(opts); i += 2)
        emu_flash_set_option(cfg, opts[i], opts[i + 1]);
    if (DISP_IS_OLED(d)) {
        emu_flash_set_option(cfg, "display-scroll-by-pixel", "yes");
        emu_flash_set_option(cfg, "display-error-wide", "yes");
        emu_flash_set_option(cfg, "display-order",
                             (DISP_HEIGHT(d) == 64) ? "D,Nw,S" : "Cw");
    }
}

/* Writes FF.CFG as button @kind asks. A Save button writes what the dialog
 * shows, edits included, and nothing else moves: flash waits for OK, and
 * the firmware reads the file when the drive is next inserted. The Unpack
 * button writes every option of FLASH.DMP, and a file of another size gets
 * a message box. The Display type dialog's Save button writes the options
 * recommended for the display it has chosen. */
static void fd_save(int kind)
{
    uint8_t cfg[256];
    char source[64];
    unsigned int slot;
    long len;
    int r;

    snprintf(source, sizeof(source), "%s",
             (kind == FV_dump_cfg) ? "FLASH.DMP" : "the flash memory");
    if (kind == FV_save_recommended) {
        emu_flash_cfg_defaults(cfg);
        recommend(cfg, dialog_display);
        snprintf(source, sizeof(source), "the recommendation for %s",
                 display_label[dialog_display]);
    } else if (kind == FV_dump_cfg) {
        r = fd_read_dump(cfg, &slot, &len);
        if (r < 0)
            return;
        if (r == EMU_DUMP_bad) {
            fd_bad_dump(len);
            return;
        }
    } else if (fd_edited(cfg) < 0) {
        return;
    }
    if (!ff_cfg_write(cfg, (kind == FV_save_changed) ? FF_CFG_changed
                      : (kind == FV_save_nondefault) ? FF_CFG_nondefault
                      : (kind == FV_save_recommended) ? FF_CFG_from_defaults
                      : FF_CFG_all,
                      source, fd_note, sizeof(fd_note))) {
        show_message(write_return, "FF.CFG", fd_note);
        fd_note[0] = '\0';
        return;
    }
    host_log("%s", fd_note);
}

/* Button @kind pressed, one that writes FF.CFG: the file written at once by
 * a Save button for a drive not made from an image, else once the write
 * dialog has asked. */
static void fd_ask_write(int kind)
{
    struct usb_info usb;
    char dir[4000], place[512], path[4600], t[4600], msg[160];

    usb_get_info(&usb);
    write_image = (usb.kind == USB_image);
    write_return = (kind == FV_save_recommended) ? DLG_display : DLG_flash;
    if (!write_image && (kind != FV_dump_cfg)) {
        fd_save(kind);
        return;
    }
    if (!ff_cfg_target(dir, sizeof(dir), place, sizeof(place), &write_exists,
                       msg, sizeof(msg))) {
        show_message(write_return, "FF.CFG", msg);
        return;
    }
    if (write_image) {
        snprintf(write_to, sizeof(write_to), "To: ");
        snprintf(path, sizeof(path), "%s/%s", dir, place);
        snprintf(write_path, sizeof(write_path), "%s",
                 tilde(path, t, sizeof(t)));
    } else {
        snprintf(write_to, sizeof(write_to), "To: %s on drive ", place);
        drive_path(write_path, sizeof(write_path));
    }
    if (kind == FV_dump_cfg)
        dump_source(write_from, sizeof(write_from), write_from_drive,
                    sizeof(write_from_drive));
    write_kind = kind;
    dialog = DLG_write;
    dialog_button = 0;
}

/* A warning, as soon as the firmware's main menu has asked for FLASH.DMP,
 * that one on the drive's medium will not be the one the Flash mem dialog
 * loads: the firmware writes its own into the store of its writes. */
static void check_flash_dump(void)
{
    static bool pending;
    bool now = emu_flash_dump_pending();

    if (now && !pending && usb_medium_has("FLASH   DMP"))
        show_message((dialog == DLG_message) ? msg_return : dialog,
                     "FLASH.DMP", "The drive holds FLASH.DMP. At the next "
                     "insertion the firmware writes its own over it, in "
                     "ffemu's store of its writes only, and Unpack FLASH.DMP "
                     "to ffemurc in the Flash mem dialog then loads that one, "
                     "not the drive's.");
    pending = now;
}

static void draw_fdfile_dialog(void)
{
    const char *head = fdf_writable
        ? "FF.CFG on the drive will override some of the new values after "
          "restart."
        : "FF.CFG in the drive's image will override some of the new values "
          "after restart.";
    const char *ask = fdf_writable ? "Change them in FF.CFG as well?"
        : "Write flash anyway?";
    int w = strlen(head) + 8, h = 8, y, x;

    dialog_box(w, h, "Flash mem", &y, &x);
    put(y + 2, x + 4, w - 5, COLOR_PAIR(CP_dialog), "%s", head);
    put(y + 3, x + 4, w - 5, COLOR_PAIR(CP_dialog), "%s", ask);
    button(y + h - 3, x + w / 2 - 12, button_attr(0),
           fdf_writable ? "  Yes  " : "  OK  ");
    button(y + h - 3, x + w / 2 + 4, button_attr(1),
           fdf_writable ? "  No  " : " Back ");
}

/* Whether display @d is one that display-type in @cfg suits, to be offered
 * instead of the display fitted: an OLED of the same chip, on an SSD1306 if
 * the one fitted is not an OLED, or an LCD; on the first @pass, only one of
 * the same kind as the display fitted. */
static bool fd_display_offered(const void *cfg, int d, int pass)
{
    int f = config.display;

    if (DISP_IS_LED(d) || !display_type_fits(cfg, d))
        return false;
    if (DISP_IS_OLED(d) && (DISP_IS_SH1106(d) != DISP_IS_SH1106(f)))
        return false;
    return pass || (DISP_IS_OLED(d) == DISP_IS_OLED(f));
}

/* Opens the emul dialog if display-type in flash has changed and no longer
 * suits the display fitted, while another emulated display would suit it,
 * of the same kind if one is. */
static bool fd_offer_display(const char *old_type)
{
    uint8_t cfg[256];
    char type[64];
    int d = DISP_nr, pass;

    emu_flash_get(cfg);
    option_value(cfg, "display-type", type, sizeof(type));
    if (!strcmp(type, old_type) || display_type_fits(cfg, config.display))
        return false;
    for (pass = 0; (pass < 2) && (d == DISP_nr); pass++)
        for (d = 0; d < DISP_nr; d++)
            if (fd_display_offered(cfg, d, pass))
                break;
    if (d == DISP_nr)
        return false;
    emul_display = d;
    dialog = DLG_emul;
    dialog_button = 0;
    return true;
}

/* Sets the dialog up from FF.CFG on the drive over the firmware's defaults:
 * an option that the file names as the file has it, every other as by
 * default. Flash changes only on OK. */
static void fd_load_cfg(void)
{
    uint8_t cfg[256];
    unsigned int nr_set, nr_bad;
    char bad[48] = "";

    emu_flash_cfg_defaults(cfg);
    if (!ff_cfg_load(cfg, &nr_set, &nr_bad)) {
        show_message(DLG_flash, "FF.CFG", "The drive holds no FF.CFG");
        return;
    }
    fd_load_all(cfg, NULL);
    if (nr_bad != 0)
        snprintf(bad, sizeof(bad), ", %u line%s not taken", nr_bad,
                 (nr_bad == 1) ? "" : "s");
    snprintf(fd_note, sizeof(fd_note), "Loaded %u option%s of FF.CFG over "
             "the defaults%s; OK writes them to flash", nr_set,
             (nr_set == 1) ? "" : "s", bad);
    host_log("%s", fd_note);
}

/* Whether the dialog with its shadow fits the window. */
static bool fd_fits(void)
{
    return (fd_w + 2 <= COLS) && (fd_h + 1 <= LINES);
}

/* Shows the tab @dir after the one shown, round; the focus goes to its
 * first control unless it is on one of every tab. */
static void fd_switch_tab(int dir)
{
    fd_tab = (fd_tab + FT_nr + dir) % FT_nr;
    if (!fd_shown(fd_focus) || fd_disabled(fd_focus)) {
        fd_focus = fd_nr - 1;
        fd_step(1);
    }
}

/* The check boxes or input line next to fview @i in its block, below it if
 * @dir is 1, above it if -1, with no blank row between them; -1 if none, or
 * if that one is disabled. */
static int fd_block_next(int i, int dir)
{
    const struct fview *v = &fviews[i];
    int j, top = v->y, bottom = v->y + fd_height(v) - 1;

    for (j = 0; j < fd_nr; j++) {
        const struct fview *u = &fviews[j];
        if ((j == i) || (u->tab != v->tab) || fd_is_button(j)
            || (u->col != v->col)
            || ((u->type != FV_check) && (u->type != FV_input)))
            continue;
        if ((dir > 0) ? (u->y == bottom + 1)
            : (u->y + fd_height(u) - 1 == top - 1))
            return fd_disabled(j) ? -1 : j;
    }
    return -1;
}

/* The most characters that input line @v takes. */
static int fd_input_max(const struct fview *v)
{
    switch (v->kind) {
    case EMU_KIND_number:
        return (v->size == 1) ? 3 : (v->size == 2) ? 5 : 10;
    case EMU_KIND_string:
        return v->size - 1;
    }
    return sizeof(v->text) - 1;
}

static void fd_open_help(void);

static void fd_key(int key)
{
    struct fview *v = &fviews[fd_focus];
    int n = ((v->type == FV_radio) || (v->type == FV_check)) ? fd_rows(v) : 0;
    uint8_t cfg[256];
    int i;

    fd_note[0] = '\0';

    /* Only the message is on the screen: nothing to edit blindly. */
    if (!fd_fits()) {
        if ((key == 27) || (key == '\n'))
            dialog = DLG_none;
        return;
    }
    if ((key == KEY_PPAGE) || (key == KEY_NPAGE)) {
        fd_switch_tab((key == KEY_NPAGE) ? 1 : -1);
        *((key == KEY_NPAGE) ? &fd_down_lit : &fd_up_lit) = lit_end();
        return;
    }
    if (key == KEY_F(1)) {
        if (v->opt != NULL)
            fd_open_help();
        return;
    }

    switch (key) {
    case 27:
        dialog = DLG_none;
        return;
    case '\t':
        fd_step(1);
        return;
    case KEY_BTAB:
        fd_step(-1);
        return;
    case '\n':
        if (v->type == FV_cancel) {
            dialog = DLG_none;
            return;
        }
        if (v->type == FV_save_dump) {
            unpack_overridden = fd_dump_overridden();
            dialog = DLG_unpack;
            dialog_button = 0;
            return;
        }
        if (v->type == FV_load_cfg) {
            fd_load_cfg();
            return;
        }
        if ((v->type == FV_save_all) || (v->type == FV_save_nondefault)
            || (v->type == FV_save_changed) || (v->type == FV_dump_cfg)) {
            fd_ask_write(v->type);
            return;
        }
        emu_flash_get(cfg);
        option_value(cfg, "display-type", fdf_old_type,
                     sizeof(fdf_old_type));
        {
            int r = fd_edited(cfg);
            if (r < 0)
                return;
            if (r == 0) {
                dialog = DLG_none;
                return;
            }
            fdf_erase = false;
            fd_write(cfg, false);
        }
        return;
    /* Up and Down choose within radio buttons; move within check boxes,
     * and on to the check boxes or input line next in the block; and go
     * round the buttons of the tab. */
    case KEY_UP: case KEY_DOWN: {
        int dir = (key == KEY_DOWN) ? 1 : -1;
        if (fd_is_button(fd_focus)) {
            i = fd_focus;
            do
                i = (i + fd_nr + dir) % fd_nr;
            while (!fd_is_button(i) || !fd_shown(i) || fd_disabled(i));
            fd_focus = i;
        } else if ((n != 0) && (v->cur + dir >= 0) && (v->cur + dir < n)) {
            v->cur += dir;
        } else if ((v->type != FV_radio)
                   && ((i = fd_block_next(fd_focus, dir)) >= 0)) {
            fd_focus = i;
            if (fviews[i].type == FV_check)
                fviews[i].cur = (dir > 0) ? 0 : fd_rows(&fviews[i]) - 1;
        }
        return;
    }
    case ' ':
        if (v->type == FV_check) {
            v->on ^= 1u << v->cur;
            v->raw[0] = '\0';
            return;
        }
        break;
    /* Left and Right go between OK and Cancel, which are side by side. */
    case KEY_LEFT: case KEY_RIGHT:
        if ((v->type == FV_ok) || (v->type == FV_cancel))
            for (i = 0; i < fd_nr; i++)
                if (fviews[i].type == ((v->type == FV_ok) ? FV_cancel : FV_ok))
                    fd_focus = i;
        return;
    case KEY_BACKSPACE: case 127: case 8:
        if ((v->type == FV_input) && v->text[0])
            v->text[strlen(v->text) - 1] = '\0';
        return;
    }

    if ((key < ' ') || (key > '~'))
        return;
    if (v->type == FV_input) {
        size_t len = strlen(v->text);
        if ((v->kind == EMU_KIND_number) && !isdigit(key))
            return;
        if ((int)len < fd_input_max(v)) {
            v->text[len] = key;
            v->text[len + 1] = '\0';
        }
        return;
    }
    for (i = 0; i < fd_nr; i++) {
        if (fd_shown(i) && (hotkey_of(fviews[i].label) == tolower(key))) {
            if (!fd_disabled(i))
                fd_focus = i;
            return;
        }
    }
}

/* The help of each control that has one of its own, by its label; another
 * takes its own lines of FF.CFG's comment, as fd_doc_summary() gives them. */
static const struct {
    const char *label, *help;
} fd_label_help[] = {
    { "display-type", "Type of the display connected" },
    { "display-type suffix", "Options for OLED displays" },
    { "oled-font", "Font of the OLED display" },
    { "lcd-charset",
      "Character ROM of the LCD, which names' letters are shown by" },
    { "show-filename-ext", "Whether to show floppy filename extensions" },
    { "show-tracks-short",
      "Whether the status row shows the side and track in short, at its "
      "right: 0T17" },
    { "show-slot-count",
      "Whether the number after the slash is the slot count, not the highest "
      "slot index" },
    { "show-dir-slash",
      "Whether folder names show as /NAME rather than [NAME]" },
    { "display-order",
      "N=name S=status I=info D=dir C=name+trk Z=dir+trk B=blank "
      "d=dbl-hgt w=2x" },
    { "selector-display-order",
      "Rows while browsing; default uses display-order" },
    { "display-error-wide",
      "Whether an error's double-height rows on an OLED are double width "
      "too, scrolling where long" },
    { "display-off-secs",
      "Seconds without activity before the display goes dark, 0-255: 0 is "
      "always off, 255 never" },
    { "display-scroll-rate",
      "Milliseconds per character of a long name scroll, 100..65535: less "
      "is faster" },
    { "display-scroll-pause",
      "Milliseconds a long name scroll rests at each end, 0..65535: 0 "
      "scrolls without rest" },
    { "nav-scroll-rate",
      "Milliseconds per character of a scroll while browsing, 0..65535: "
      "less is faster" },
    { "nav-scroll-pause",
      "Milliseconds before a long name starts to scroll while browsing, "
      "0..65535" },
    { "display-scroll-by-pixel",
      "Whether a long name scrolls on an OLED a pixel at a time, not a "
      "character, at the same speed" },
    { "nav-mode", "How floppies are found on the USB drive" },
    { "folder-sort",
      "A sorted folder must fit in RAM: \"always\" cuts big ones, \"small\" "
      "leaves big ones in FAT order" },
    { "sort-priority",
      "Where the folders go in a sorted folder: before the files, after "
      "them, or mixed by name" },
    { "short-name-codepage",
      "Code page of the short names that have no long name, as MS-DOS "
      "writes them" },
    { "detect-utf8-in-short-names",
      "Read a short name whose bytes above 0x7f form UTF-8 as UTF-8, as "
      "Windows with UTF-8 writes it" },
    { "nav-loop",
      "Whether file/folder navigation loops from the last item to the first "
      "one and vice versa" },
    { "autoselect-file-secs",
      "Seconds a highlighted floppy waits before auto-insert, 0..255: 0 "
      "waits for a button" },
    { "autoselect-folder-secs",
      "Seconds a highlighted folder waits before it is entered, 0..255: 0 "
      "waits for a button" },
    { "indexed-prefix",
      "For \"nav-mode = indexed\", gives the prefix to the floppy numbers, "
      "up to 7 chars or empty" },
    { "twobutton-action", "What the two front buttons do" },
    { "image-on-startup", "Floppy chosen on startup" },
    { "ejected-on-startup",
      "Power up with the floppy ejected, until a button inserts it" },
    { "notify-volume",
      "Speaker volume of the insert, eject and floppy-number beeps, 0..15: 0 "
      "is silent" },
    { "max-cyl",
      "Maximum cylinder that can be stepped to: 255 for the Direct Access "
      "mode of image selectors" },
    { "motor-delay",
      "Milliseconds from motor-on to drive ready, 0..1000, or ignore: the "
      "motor signal is ignored" },
    { "chgrst",
      "Disk-change reset after insertion: step, pa14 (CHGRST on PA14) or "
      "delay-N (N*0.5 s, N 0..15)" },
};

/* The start of FF.CFG's comment on option @opt: its first line, and the
 * lines after it while a sentence goes on and the row has room. */
static const char *fd_doc_summary(const char *opt)
{
    static char buf[128];
    const char *lines[48], *p;
    int len[48], nr = ff_cfg_doc(opt, lines, len, ARRAY_SIZE(lines));
    int i, l, n = 0;
    char last;

    buf[0] = '\0';
    for (i = 0; (i < nr) && (lines[i][0] == '#'); i++) {
        for (p = lines[i], l = len[i]; (l > 0) && ((*p == '#')
                                                   || (*p == ' ')); l--)
            p++;
        if ((i > 0) && ((lines[i][1] != ' ') || (lines[i][2] == ' ')
                        || !strncmp(p, "Values:", 7)
                        || (strcspn(p, ": ") < (size_t)l
                            && p[strcspn(p, ": ")] == ':')))
            break;
        if ((n + 1 + l > 92) && (n > 0))
            break;
        n += snprintf(buf + n, sizeof(buf) - n, "%s%.*s", n ? " " : "", l,
                      p);
        last = n ? buf[n - 1] : '\0';
        if ((last == '.') || (last == '?') || (last == ':') || (last == ')'))
            break;
    }
    return buf;
}

/* The help of each radio button and check box that has one: its option, its
 * item, and the text. */
static const struct {
    const char *opt, *item, *help;
} fd_item_help[] = {
    { "display-type", "auto",
      "Type of the display connected: attempt detecting, including "
      "7-segment LED" },
    { "display-type", "oled-128x32",
      "Type of the display connected" },
    { "display-type", "oled-128x64",
      "Type of the display connected" },
    { "display-type", "lcd-16x02",
      "Type of the display connected: character LCD on I2C backpack, 16 "
      "columns, 2 rows" },
    { "display-type", "lcd-20x02",
      "Type of the display connected: character LCD on I2C backpack, 20 "
      "columns, 2 rows" },
    { "display-type", "lcd-20x04",
      "Type of the display connected: character LCD on I2C backpack, 20 "
      "columns, 4 rows" },
    { "display-type", "lcd-40x02",
      "Type of the display connected: character LCD on I2C backpack, 40 "
      "columns, 2 rows" },
    { "display-type", "rotate",
      "Options for OLED displays: rotate the image 180 degrees, for "
      "displays installed upside-down" },
    { "display-type", "hflip",
      "Options for OLED displays: mirror horizontally, for displays of "
      "such pixel layout" },
    { "display-type", "narrow",
      "Options for OLED displays: for 6x16 font, show only 18 text "
      "columns, for small case cutouts" },
    { "display-type", "narrower",
      "Options for OLED displays: for 6x16 font, show only 16 text "
      "columns, for small case cutouts" },
    { "display-type", "inverse",
      "Options for OLED displays: invert the image, printing "
      "black-on-bright" },
    { "oled-font", "6x16",
      "Makes 21 columns; with \"narrower\" suffix to \"display-type\" it "
      "fits the smallest case cutout" },
    { "oled-font", "8x16",
      "Makes 16 columns; ignores \"narrow\" and \"narrower\" suffixes to "
      "\"display-type\"" },
    { "oled-font", "7x8",
      "Makes 18 columns of ASCII and Cyrillic, with accented Latin letters "
      "shown as plain ASCII" },
    { "oled-font", "8x8",
      "Makes 16 columns of ASCII and Cyrillic, with accented Latin letters "
      "shown as plain ASCII" },
    { "show-filename-ext", "no",
      "Never show floppy filename extensions" },
    { "show-filename-ext", "yes",
      "Always show floppy filename extensions" },
    { "show-filename-ext", "auto",
      "Show extensions only for duplicate names in sorted folders; in "
      "unsorted ones always show them" },
    { "nav-mode", "default",
      "Works as \"native\" unless HXCSDFE.CFG overrides" },
    { "nav-mode", "indexed",
      "Instead of browsing, look for fixed floppy names like DSKA0000 "
      "(see \"indexed-prefix\")" },
    { "nav-mode", "native",
      "Browse actual files and folders on the storage" },
    { "twobutton-action", "zero",
      "Left: previous floppy, right: next floppy, hold: cycle; both "
      "together: go to first" },
    { "twobutton-action", "eject",
      "Left: previous floppy, right: next floppy; both together: eject or "
      "insert the floppy" },
    { "twobutton-action", "rotary",
      "Left: go to parent folder; right: select; useful when having a "
      "rotary encoder" },
    { "twobutton-action", "rotary-fast",
      "Left: previous floppy, right: next floppy, hold: cycle; both "
      "together: go to parent folder" },
    { "twobutton-action", "htu",
      "Enter floppy number by digits: left adds a ten, right a one; both "
      "a hundred, hold 1s for 000" },
    { "image-on-startup", "last",
      "On startup, choose the floppy from IMAGE_A.CFG" },
    { "image-on-startup", "static",
      "On startup, choose the floppy from INIT_A.CFG" },
    { "image-on-startup", "init",
      "On startup, choose the first floppy in the root folder" },
    { "display-type", "ztech",
      "Options for OLED displays: the ZHONGJY_TECH 2.23-inch 128x32 "
      "SSD1305 display" },
    { "display-type", "slow",
      "Options for OLED displays: run the I2C bus slower, if the display "
      "blanks or garbles" },
    { "short-name-codepage", "866",
      "Short names in Cyrillic, as a Russian MS-DOS or Windows writes them" },
    { "short-name-codepage", "mik",
      "Short names in Cyrillic, as a Bulgarian MS-DOS writes them" },
    { "short-name-codepage", "437",
      "Short names in Western European letters, as a US or German MS-DOS "
      "writes them" },
    { "short-name-codepage", "850",
      "Short names in Western European letters, as a Western European "
      "MS-DOS writes them" },
    { "short-name-codepage", "852",
      "Short names in Central European letters, as a Central European "
      "MS-DOS writes them" },
    { "lcd-charset", "jap",
      "Latin + Japanese: A00; most common for generic modules" },
    { "lcd-charset", "eur",
      "Latin with Western European accented letters: A02" },
    { "lcd-charset", "cyr",
      "Cyrillic (Russian/Bulgarian): MELT, Sitronix 0T, Winstar CT" },
    { "twobutton-action", "reverse", "Swap the left and right buttons" },
    { "notify-volume", "slotnr",
      "Beep the floppy number when a floppy is inserted: long beeps count as "
      "5, short - as 1" },
    { "rotary", "reverse",
      "Swap the directions of the rotary encoder, if it works in reverse" },
    { "rotary", "v2",
      "The rotary encoder logic of FlashFloppy v2.x, if that of v3 misses "
      "movements" },
};

/* The rows that display-order = default gives, as the firmware chooses them
 * for the display that the dialog's display-type names, or for auto for the
 * one fitted; NULL for a 7-segment display, which shows no rows. */
static const char *fd_default_display_order(void)
{
    const struct fview *r = fd_find(FV_radio, "display-type");
    const char *t = r ? fd_radio_value(r) : "auto";
    bool oled, tall;

    if (!strcmp(t, "auto")) {
        if (DISP_IS_LED(fitted_display))
            return NULL;
        oled = DISP_IS_OLED(fitted_display);
        tall = oled ? (DISP_HEIGHT(fitted_display) == 64)
            : (DISP_LCD_ROWS(fitted_display) == 4);
    } else {
        oled = !strncmp(t, "oled-", 5);
        tall = !strcmp(t, "oled-128x64") || !strcmp(t, "lcd-20x04");
    }
    return default_order(oled, tall);
}

/* The help of the buttons. */
static const char *fd_button_help(int type)
{
    switch (type) {
    case FV_save_all:
        return "Write all options to FF.CFG on the USB drive as shown "
            "(make .BAK); don't change the flash";
    case FV_save_nondefault:
        return "Write options that differ from defaults or flash to FF.CFG "
            "(make .BAK); don't change the flash";
    case FV_save_changed:
        return "Write the options that differ from flash to FF.CFG (make "
            ".BAK); don't change the flash";
    case FV_save_dump:
        return "Put the settings in FLASH.DMP into flash and ffemurc, and "
            "power-cycle";
    case FV_dump_cfg:
        return "Write all options from FLASH.DMP to FF.CFG (make .BAK); "
            "don't change the flash";
    case FV_load_cfg:
        return "Set each option that FF.CFG names as it has it, the others "
            "to defaults; flash changes on OK";
    case FV_ok:
        return "Write the changed options into flash and power-cycle; FF.CFG "
            "on the drive is checked first";
    case FV_cancel:
        return "Close without writing anything; flash and FF.CFG stay as "
            "they are";
    }
    return "";
}

/* The help of the control in focus: of the item under the cursor, for a
 * cluster whose item has one, else the control's own; for display-order
 * with its default added. */
static const char *fd_help(void)
{
    const struct fview *v = &fviews[fd_focus];
    static char buf[200];
    const char *item = NULL, *h = NULL, *dflt;
    char label[40];
    unsigned int i;

    switch (v->type) {
    case FV_radio:
        if (v->cur < v->nr_items)
            item = v->items[v->cur];
        break;
    case FV_check:
        if (!v->boolean)
            item = v->items[v->cur];
        break;
    case FV_input:
        break;
    default:
        return fd_button_help(v->type);
    }
    for (i = 0; item && (i < ARRAY_SIZE(fd_item_help)); i++)
        if (!strcmp(fd_item_help[i].opt, v->opt)
            && !strcmp(fd_item_help[i].item, item))
            return fd_item_help[i].help;
    unmarked(v->label, label, sizeof(label));
    for (i = 0; i < ARRAY_SIZE(fd_label_help); i++)
        if (!strcmp(fd_label_help[i].label, label))
            h = fd_label_help[i].help;
    if ((h == NULL) && item && ff_cfg_item_doc(v->opt, item, buf,
                                               sizeof(buf)))
        return buf;
    if (h == NULL)
        h = fd_doc_summary(v->opt);
    if ((v->type == FV_input) && !strcmp(v->opt, "display-order")
        && ((dflt = fd_default_display_order()) != NULL)) {
        snprintf(buf, sizeof(buf), "%s; default: %s", h, dflt);
        return buf;
    }
    return h;
}

/* The help box, F1's: the lines of FF.CFG that document the option in
 * focus, as the file has them, below the help of the flag in focus if the
 * control is the option's check boxes of flags; or else the help of the
 * control, wrapped; shown from line @fh_top on. */
static const char *fh_line[96];
static int fh_len[96], fh_nr, fh_top;
static char fh_title[40], fh_text[256];

static void fd_open_help(void)
{
    const struct fview *v = &fviews[fd_focus];
    bool flag = (v->type == FV_check) && !v->boolean;
    int i, n = 0, w = 60;

    snprintf(fh_text, sizeof(fh_text), "%s", fd_help());
    fh_nr = v->opt ? ff_cfg_doc(v->opt, fh_line, fh_len, ARRAY_SIZE(fh_line))
        : 0;
    /* A flag's help above its option's lines, wrapped as wide as they are. */
    if (flag && (fh_nr != 0)) {
        for (i = 0; i < fh_nr; i++)
            if (fh_len[i] > w)
                w = fh_len[i];
        n = wrap_text(fh_text, w, fh_line, fh_len, ARRAY_SIZE(fh_line) / 2);
        fh_line[n] = "";
        fh_len[n++] = 0;
        fh_nr = n + ff_cfg_doc(v->opt, fh_line + n, fh_len + n,
                               ARRAY_SIZE(fh_line) - n);
    }
    if (fh_nr != 0) {
        if (flag)
            snprintf(fh_title, sizeof(fh_title), "%s: %s", v->opt,
                     v->items[v->cur]);
        else
            snprintf(fh_title, sizeof(fh_title), "%s", v->opt);
    } else {
        snprintf(fh_title, sizeof(fh_title), "Help");
        fh_nr = wrap_text(fh_text, 60, fh_line, fh_len, ARRAY_SIZE(fh_line));
    }
    fh_top = 0;
    dialog = DLG_fdhelp;
}

/* The lines that the help box shows at once. */
static int fh_rows(void)
{
    int max = (LINES - 8 < 1) ? 1 : LINES - 8;

    return (fh_nr < max) ? fh_nr : max;
}

static void draw_fdhelp(void)
{
    int w = 40, rows = fh_rows(), y, x, i;

    for (i = 0; i < fh_nr; i++)
        if (fh_len[i] + 6 > w)
            w = fh_len[i] + 6;
    if (w > COLS - 4)
        w = COLS - 4;
    dialog_box(w, rows + 4, fh_title, &y, &x);
    for (i = 0; i < rows; i++)
        put(y + 2 + i, x + 3, w - 6, COLOR_PAIR(CP_dialog), "%.*s",
            fh_len[fh_top + i], fh_line[fh_top + i]);
    if (fh_nr > rows) {
        probe_frame();
        scroll_bar(y, x, w, rows + 4, false, fh_top, fh_nr);
    }
}

/* The help box's keys: Up, Down, PgUp, PgDn, Home and End scroll it; Esc,
 * Enter, Space and F1 close it. */
static void fdhelp_key(int key)
{
    int rows = fh_rows(), max = (fh_nr > rows) ? fh_nr - rows : 0;

    switch (key) {
    case 27: case '\n': case ' ':
        dialog = DLG_flash;
        return;
    case KEY_UP: fh_top--; break;
    case KEY_DOWN: fh_top++; break;
    case KEY_PPAGE: fh_top -= rows; break;
    case KEY_NPAGE: fh_top += rows; break;
    case KEY_HOME: fh_top = 0; break;
    case KEY_END: fh_top = max; break;
    default:
        if (key == KEY_F(1))
            dialog = DLG_flash;
        return;
    }
    if (fh_top > max)
        fh_top = max;
    if (fh_top < 0)
        fh_top = 0;
}

static void draw_flash_dialog(void)
{
    static char caption[ARRAY_SIZE(fd_actions)][48];
    const char *lines[FD_EXPL_MAX + 1];
    attr_t label, item, dim = (COLORS >= 16) ? 0 : A_BOLD;
    int y0, x0, i, r, y, x, n, len[FD_EXPL_MAX + 1];
    /* A letter moves the focus only while the dialog has the keys and the
     * focus is on no text field, which takes letters as text. */
    bool hot = (dialog == DLG_flash) && (fviews[fd_focus].type != FV_input);
    uint64_t now = emu_time_ns();
    const char *expl = (fd_tab == FT_actions) ? fd_actions_explanation
        : fd_explanation;

    if (!fd_fits()) {
        message_box("Flash mem", "Window too small for dialog.");
        return;
    }
    y0 = (LINES - fd_h) / 2;
    x0 = (COLS - fd_w) / 2;
    colored_box_at(y0, x0, fd_w, fd_h, "Flash mem", x0 + 2,
                   COLOR_PAIR(CP_dialog), BRIGHT(CP_dlg_frame));

    /* The tabs' handles after the title, in the frame, each in brackets: the
     * tab shown as a pressed button, bright white on dark green, the others
     * in black. */
    probe_frame();
    x = x0 + 2 + strlen(" Flash mem ") + 2;
    for (i = 0; i < FT_nr; i++) {
        n = strlen(fd_tab_name[i]) + 2;
        put(y0, x, 1, BRIGHT(CP_dlg_frame), "[");
        put(y0, x + 1, n, (i == fd_tab) ? BRIGHT(CP_button_on)
            : COLOR_PAIR(CP_dialog), " %s ", fd_tab_name[i]);
        put(y0, x + 1 + n, 1, BRIGHT(CP_dlg_frame), "]");
        x += n + 4;
    }
    /* The keys that switch tabs, at the top right, lit a moment when
     * pressed. */
    x = x0 + fd_w - 13;
    put(y0, x, 1, BRIGHT(CP_dlg_frame), " ");
    put(y0, x + 1, 4, (now < fd_up_lit) ? COLOR_PAIR(CP_ctl_on)
        : COLOR_PAIR(CP_dlg_hot), "PgUp");
    put(y0, x + 5, 1, BRIGHT(CP_dlg_frame), "/");
    put(y0, x + 6, 4, (now < fd_down_lit) ? COLOR_PAIR(CP_ctl_on)
        : COLOR_PAIR(CP_dlg_hot), "PgDn");
    put(y0, x + 10, 1, BRIGHT(CP_dlg_frame), " ");

    /* The tab's paragraph: the options', or the Actions tab's own. */
    probe_part("explanation");
    n = wrap_text(expl, fd_w - 4, lines, len, FD_EXPL_MAX + 1);
    if (n > FD_EXPL_MAX) {
        n = FD_EXPL_MAX;
        probe_cut(y0 + 1 + n, x0 + 2 + len[n - 1]);
    }
    for (i = 0; i < n; i++)
        put(y0 + 2 + i, x0 + 2, len[i], COLOR_PAIR(CP_dialog), "%.*s",
            len[i], lines[i]);

    for (i = 0; i < fd_nr; i++) {
        struct fview *v = &fviews[i];
        bool focused = (i == fd_focus), off;
        if (!fd_shown(i))
            continue;
        off = fd_disabled(i);
        if (!fd_is_button(i))
            probe_part(v->label[0] ? v->label : v->items[0]);
        y = y0 + v->y;
        x = x0 + v->x;
        label = off ? COLOR_PAIR(CP_dlg_off) | dim
            : focused ? BRIGHT(CP_dlg_frame)
            : COLOR_PAIR(CP_dialog);

        switch (v->type) {
        case FV_radio:
        case FV_check:
            if (v->label[0] && !v->boolean)
                put_marked(y++, x, v->w, label,
                           (off || !hot) ? label : COLOR_PAIR(CP_dlg_hot),
                           v->label);
            for (r = 0; r < fd_rows(v); r++, y++) {
                bool cursor = focused && (r == v->cur);
                item = off ? COLOR_PAIR(CP_cluster_off) | dim
                    : cursor ? BRIGHT(CP_cluster_hi)
                    : COLOR_PAIR(CP_cluster);
                put(y, x, v->w, off ? item : COLOR_PAIR(CP_cluster),
                    "%*s", v->w, "");
                if (((v->dfl >> r) & 1) && !off)
                    put(y, x, 1, COLOR_PAIR(CP_cluster_dfl), "=");
                /* Disabled, it shows no value: FF.CFG can hold none. */
                if (v->type == FV_radio) {
                    if ((r == v->cur) && !off)
                        put_wide(y, x + 1, item, radio_on, 3);
                    else
                        put(y, x + 1, 3, item, "( )");
                } else {
                    put(y, x + 1, 3, item, "[%c]", off ? ' '
                        : v->raw[0] ? '?' : (v->on >> r) & 1 ? 'X' : ' ');
                }
                if (v->boolean)
                    put_marked(y, x + 5, v->w - 6, item,
                               (off || !hot) ? item
                               : COLOR_PAIR(CP_cluster_hot), v->label);
                else if (r < v->nr_items)
                    put(y, x + 5, v->w - 6, item, "%s", v->items[r]);
                else
                    put(y, x + 5, v->w - 6, cursor ? item
                        : COLOR_PAIR(CP_cluster_raw), "%s (raw)", v->extra);
            }
            break;
        case FV_input: {
            /* The end of the text, if it is longer than the field, and
             * then the cursor, in the field. */
            int fx = x + v->field, fw = v->w - v->field;
            int room = fw - 1 - (focused ? 1 : 0);
            int len = strlen(v->text);
            const char *t = v->text + ((len > room) ? len - room : 0);
            put_marked(y, x, v->field - 1, label,
                       hot ? COLOR_PAIR(CP_dlg_hot) : label, v->label);
            put(y, fx, fw, BRIGHT(CP_input), " %-*s", fw - 1, t);
            if (focused)
                put(y, fx + 1 + strlen(t), 1, COLOR_PAIR(CP_ctl_on), " ");
            break;
        }
        case FV_ok:
        case FV_cancel: {
            /* OK is the default while the focus is on no button. */
            bool dflt = (v->type == FV_ok) && !fd_is_button(fd_focus);
            button(y, x, button_face(focused, dflt), fd_button_text(v->type));
            break;
        }
        default: {
            /* A button of the Actions tab, all as wide as the widest. */
            int k;
            for (k = 0; fd_actions[k] != v->type; k++)
                continue;
            snprintf(caption[k], sizeof(caption[k]), "%-*s", v->w,
                     fd_button_text(v->type));
            button(y, x, off ? COLOR_PAIR(CP_cluster_off) | dim
                   : button_face(focused, false), caption[k]);
            break;
        }
        }
    }

    probe_part("help row");
    /* What the control in focus is, on the dialog's last row; or what the
     * last Save did, in dark green, its path shortened to fit. A text too
     * long for the row all the same is cut at the frame, where a bright
     * green mark says so, as in the panes. */
    {
        const char *t = fd_note[0] ? fd_note : fd_help();
        int hy = y0 + fd_h - 2, room = fd_w - 3;
        if (put_message(hy, x0 + 2, room, fd_note[0]
                        ? COLOR_PAIR(CP_bar_crop) : COLOR_PAIR(CP_dlg_help),
                        t))
            put(hy, x0 + fd_w - 1, 1, BRIGHT(CP_bar_crop), ">");
    }

}

/* The FDD action of @key, or -1: the keys under the signals in the Controls
 * window; also = for +, and / for the backslash, which the Russian layout
 * types there. */
static int fdd_key(int key)
{
    switch (key) {
    case '[':
        return FDD_ACT_sel;
    case ';':
        return FDD_ACT_write;
    case ']':
        return FDD_ACT_motor;
    case '-':
        return FFEMU_APPLE2 ? FDD_ACT_phase_out : FDD_ACT_dir;
    case '+': case '=':
        return FFEMU_APPLE2 ? FDD_ACT_phase_in : FDD_ACT_step;
    case '\\': case '/':
        return FFEMU_APPLE2 ? FDD_ACT_release : FDD_ACT_side;
    }
    return -1;
}

/* When to renew the screen, or 0. */
static uint64_t renew_at;
#define RENEW_DELAY_NS 400000000u

/* At the next refresh, the whole screen anew in a new alternate screen: a
 * Windows pseudo console passes on only what changed in its copy of the
 * screen, while its terminal may have broken rows in a width just changed. */
static void renew_screen(void)
{
    endwin();
    clearok(stdscr, TRUE);
}

/* The terminal resized: the next refresh repaints everything, and a pseudo
 * console's terminal gets the screen anew once the size has settled. */
static void resized(void)
{
    clearok(stdscr, TRUE);
#ifdef __CYGWIN__
    if (pseudo_console())
        renew_at = clock_ns() + RENEW_DELAY_NS;
#endif
}

/* Reads the terminal's size, since the runtime of Windows loses the signal of
 * a resize when another call has read the new size before. */
static void check_size(void)
{
    struct winsize ws;

    if ((ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0) && (ws.ws_row > 0)
        && (ws.ws_col > 0) && is_term_resized(ws.ws_row, ws.ws_col)) {
        resizeterm(ws.ws_row, ws.ws_col);
        resized();
    }
}

/* Opens the Display type dialog with the settings in use. */
static void open_display_dialog(void)
{
    dialog = DLG_display;
    dialog_button = 0;
    dialog_display = config.display;
    dialog_lcd_rom = config.lcd_rom;
    dialog_mcu = config.mcu;
    dialog_focus = DF_display;
    fd_note[0] = '\0';
}

/* Opens the Externals dialog with the settings in use. */
static void open_externals_dialog(void)
{
    dialog = DLG_externals;
    dialog_button = 0;
    dialog_usb_fat = config.usb_fat16;
    dialog_usb_sfn = config.usb_sfn;
    dialog_usb_lfn = config.usb_lfn;
    dialog_usb_by = config.usb_by;
    dialog_osd = config.osd;
    dialog_focus = EF_fat;
    ef_note[0] = '\0';
}

static void handle_key(int key)
{
    unsigned int i;
    int act;

    if ((key == '\r') || (key == KEY_ENTER))
        key = '\n';

    /* Ctrl+L, for a terminal that has lost part of the screen. */
    if (key == ('L' & 0x1f)) {
        renew_screen();
        return;
    }
    if (key == KEY_RESIZE) {
        resized();
        return;
    }

    if (dialog == DLG_message) {
        if ((key == '\n') || (key == 27) || (key == ' '))
            dialog = msg_return;
        return;
    }
    if (dialog == DLG_fdhelp) {
        fdhelp_key(key);
        return;
    }
    if (dialog == DLG_flash) {
        fd_key(key);
        return;
    }

    switch (dialog_key(key)) {
    case DK_taken:
        return;
    case DK_quit:
        leave(KEY_ACT_quit);
    case DK_display:
        if (dialog_lcd_rom != config.lcd_rom) {
            config.lcd_rom = dialog_lcd_rom;
            hd44780_set_rom(config.lcd_rom);
            rc_save();
        }
        set_display(dialog_display, dialog_mcu);
        return;
    case DK_rows_yes: {
        char then[64], msg[160];
        fit_display_type(rows_cfg);
        emu_flash_save(rows_cfg, emu_flash_cfg_size());
        /* FF.CFG on the drive would undo it on the next boot. */
        if (rows_file == ROWS_FILE_writable) {
            option_value(rows_cfg, "display-type", then, sizeof(then));
            ff_cfg_set_option("display-type", then, msg, sizeof(msg));
            host_log("%s", msg);
        }
        restart_display();
        return;
    }
    case DK_rows_no:
        if (rows_restart)
            restart_display();
        return;
    case DK_emul_yes:
        config.display = emul_display;
        rc_save();
        restart_display();
        return;
    case DK_emul_no:
        restart_display();
        return;
    case DK_order_yes: {
        char msg[160];
        emu_flash_set_option(order_cfg, "display-order", "default");
        emu_flash_save(order_cfg, emu_flash_cfg_size());
        if (order_file == ROWS_FILE_writable) {
            ff_cfg_set_option("display-order", "default", msg, sizeof(msg));
            host_log("%s", msg);
        }
        leave(KEY_ACT_reset);
    }
    case DK_order_no:
        leave(KEY_ACT_reset);
    case DK_externals:
        ui_usb_set_drive(dialog_usb_fat == 1, dialog_usb_sfn,
                         dialog_usb_lfn, dialog_usb_by);
        /* The firmware finds FF OSD as it starts: a change restarts the
         * device. */
        if (dialog_osd != config.osd) {
            config.osd = dialog_osd;
            rc_save();
            leave(KEY_ACT_reset);
        }
        return;
    case DK_drive:
        drive_button();
        return;
    case DK_fdfile_yes: {
        const char *values[EMU_OPTIONS_MAX];
        char msg[160];
        unsigned int i;
        if (fdf_writable) {
            for (i = 0; i < fdf_nr; i++)
                values[i] = fdf_value[i];
            ff_cfg_set_options(fdf_name, values, fdf_nr, msg, sizeof(msg));
            host_log("%s", msg);
        }
        fd_commit(fdf_cfg);
        return;
    }
    case DK_fdfile_no:
        if (fdf_writable)
            fd_commit(fdf_cfg);
        else
            dialog = DLG_flash;
        return;
    case DK_unpack:
        fd_load_dump();
        return;
    case DK_write:
        fd_save(write_kind);
        return;
    case DK_recommend:
        if (DISP_IS_LED(dialog_display))
            snprintf(fd_note, sizeof(fd_note), "Nothing to recommend for %s",
                     display_label[dialog_display]);
        else
            fd_ask_write(FV_save_recommended);
        return;
    }

    if ((key == key_ctrl_pgup) || (key == key_ctrl_pgdn)) {
        int step = (ff_cfg_rows > 1) ? ff_cfg_rows - 1 : 1;
        ff_cfg_top += (key == key_ctrl_pgdn) ? step : -step;
        *((key == key_ctrl_pgdn) ? &ff_cfg_down_lit : &ff_cfg_up_lit) =
            lit_end();
        return;
    }

    if ((key == key_alt_pgup) || (key == key_alt_pgdn)) {
        int step = (imgcfg_rows > 1) ? imgcfg_rows - 1 : 1;
        imgcfg_top += (key == key_alt_pgdn) ? step : -step;
        *((key == key_alt_pgdn) ? &imgcfg_down_lit : &imgcfg_up_lit) =
            lit_end();
        return;
    }

    if ((key == KEY_PPAGE) || (key == KEY_NPAGE)) {
        /* A page less a line, which stays in view. */
        flash_top += (key == KEY_NPAGE) ? PANE_ROWS - 1 : 1 - PANE_ROWS;
        *((key == KEY_NPAGE) ? &flash_down_lit : &flash_up_lit) = lit_end();
        return;
    }

    if (key == FLASH_KEY) {
        fd_open();
        return;
    }

    if (key == DISPLAY_KEY) {
        open_display_dialog();
        return;
    }

    if (key == EXTERNALS_KEY) {
        open_externals_dialog();
        return;
    }

    act = fdd_key(key);
    if (act >= 0) {
        if (ui_fdd_has(act))
            fdd_lit_until[act] = lit_end();
        ui_fdd_action(act);
        return;
    }

    for (i = 0; i < KEY_ACT_nr; i++) {
        if (key != ((i == KEY_ACT_relaunch) ? key_ctrl_home : key_code[i]))
            continue;
        key_lit_until[i] = lit_end();
        if (i == KEY_ACT_quit) {
            dialog = DLG_quit;
            dialog_button = 0;
        } else if ((i == KEY_ACT_reset) || (i == KEY_ACT_relaunch)) {
            leave(i);
        } else {
            ui_action(i);
        }
        return;
    }

    if (key == OSD_KEY) {
        struct osd_view ov;
        osd_get_view(&ov);
        if (ov.present) {
            config.osd_braille = !config.osd_braille;
            rc_save();
            clearok(stdscr, TRUE);
        }
        return;
    }

    if (!style_key(key))
        color_key(key);
}

/* Whether the terminal has gone with no hangup signal for ffemu: a wait for
 * a key ended at once with none, while the terminal reads as ready. */
static bool terminal_gone(uint64_t waited_ns)
{
    static unsigned int early;
    struct pollfd p = { .fd = STDIN_FILENO, .events = POLLIN };

    if ((waited_ns < FRAME_MS * 1000000ull / 4) && (poll(&p, 1, 0) > 0))
        early++;
    else
        early = 0;
    return early >= 3;
}

/* The color pairs, where the terminal has colors. */
static void init_colors(void)
{
    int i;

    if (has_colors()) {
        start_color();
        /* Else curses takes white on black for what nothing is drawn on. */
        use_default_colors();
        init_pair(CP_text, COLOR_WHITE, COLOR_BLUE);
        init_pair(CP_value, COLOR_YELLOW, COLOR_BLUE);
        init_pair(CP_display, config.display_color & 7, COLOR_BLACK);
        init_pair(CP_dframe, COLOR_WHITE, COLOR_BLACK);
        init_pair(CP_path, COLOR_CYAN, COLOR_BLUE);
        init_pair(CP_bar, COLOR_BLACK, COLOR_WHITE);
        init_pair(CP_hotkey, COLOR_RED, COLOR_WHITE);
        init_pair(CP_warn, COLOR_WHITE,
                  (COLORS >= 16) ? 8 + COLOR_MAGENTA : COLOR_MAGENTA);
        init_pair(CP_good, COLOR_GREEN, COLOR_BLUE);
        init_pair(CP_ctl_off, (COLORS >= 16) ? 9 : COLOR_RED, COLOR_BLUE);
        init_pair(CP_ctl_latch, COLOR_RED, COLOR_WHITE);
        /* Bright yellow is color 11 where the terminal has 16 colors. */
        init_pair(CP_ctl_on, COLOR_RED, (COLORS >= 16) ? 11 : COLOR_YELLOW);
        init_pair(CP_crop, COLOR_GREEN, COLOR_BLUE);
        init_pair(CP_note, COLOR_MAGENTA, COLOR_BLACK);
        init_pair(CP_focus, COLOR_WHITE, COLOR_BLUE);
        init_pair(CP_dialog, COLOR_BLACK, COLOR_WHITE);
        init_pair(CP_dlg_frame, COLOR_WHITE, COLOR_WHITE);
        init_pair(CP_button, COLOR_BLACK, COLOR_GREEN);
        init_pair(CP_button_on, COLOR_WHITE, COLOR_GREEN);
        init_pair(CP_shadow, COLOR_BLACK, COLOR_BLACK);
        init_pair(CP_dark, (COLORS >= 16) ? 8 : COLOR_BLACK, COLOR_BLUE);
        init_pair(CP_ghost, (COLORS >= 16) ? 8 : COLOR_BLACK, COLOR_BLACK);
        init_pair(CP_off, COLOR_WHITE, (COLORS >= 16) ? 8 : COLOR_BLACK);
        init_pair(CP_scroll, COLOR_BLUE, COLOR_CYAN);
        init_pair(CP_raw, COLOR_MAGENTA, COLOR_BLUE);
        init_pair(CP_bar_crop, COLOR_GREEN, COLOR_WHITE);
        init_pair(CP_dlg_hot, COLOR_RED, COLOR_WHITE);
        init_pair(CP_cluster, COLOR_BLACK, COLOR_CYAN);
        init_pair(CP_cluster_hi, COLOR_WHITE, COLOR_CYAN);
        init_pair(CP_cluster_hot, COLOR_RED, COLOR_CYAN);
        init_pair(CP_cluster_raw, COLOR_MAGENTA, COLOR_CYAN);
        /* With 8 colors there is no dark gray paper: dark gray on the
         * dialog's light gray then, black made bright by bold. */
        if (COLORS >= 16)
            init_pair(CP_cluster_off, COLOR_WHITE, 8);
        else
            init_pair(CP_cluster_off, COLOR_BLACK, COLOR_WHITE);
        init_pair(CP_cluster_dfl, (COLORS >= 16) ? 8 : COLOR_BLACK,
                  COLOR_CYAN);
        init_pair(CP_dlg_off, (COLORS >= 16) ? 8 : COLOR_BLACK, COLOR_WHITE);
        init_pair(CP_dlg_help, COLOR_BLUE, COLOR_WHITE);
        init_pair(CP_input, COLOR_WHITE, COLOR_BLUE);
        init_pair(CP_button_def, COLOR_CYAN, COLOR_GREEN);
        init_pair(CP_button_hot, COLOR_YELLOW, COLOR_GREEN);
        init_pair(CP_button_off, (COLORS >= 16) ? 8 : COLOR_BLACK,
                  COLOR_GREEN);
        init_pair(CP_signal, COLOR_BLACK, COLOR_YELLOW);
        init_pair(CP_key, COLOR_RED, COLOR_BLUE);
        init_pair(CP_osd, COLOR_GREEN, COLOR_BLACK);
        set_lcd_pairs();
        for (i = 1; i < CP_nr; i++)
            bright_twin(i);
    }
}

static void *tui_thread(void *unused)
{
    int key, rc;
    unsigned int step, failed = 0;
    bool new_step;
    uint64_t t;
    wint_t ch;

    crash_name_thread("TUI");
    fitted_display = config.display;
    initscr();
    cbreak();
    noecho();
    nonl();
    keypad(stdscr, TRUE);
    prepare_fatal_seq();
    key_ctrl_pgup = ctrl_key("kPRV5", "\033[5;5~", KEY_MAX + 0x101);
    key_ctrl_pgdn = ctrl_key("kNXT5", "\033[6;5~", KEY_MAX + 0x102);
    key_ctrl_home = ctrl_key("kHOM5", "\033[1;5H", KEY_MAX + 0x103);
    key_alt_pgup = ctrl_key("kPRV3", "\033[5;3~", KEY_MAX + 0x104);
    key_alt_pgdn = ctrl_key("kNXT3", "\033[6;3~", KEY_MAX + 0x105);
    curs_set(0);
    /* A lone Esc is held back this long for the rest of a key's sequence:
     * htop's 25 ms where the terminal writes it whole, 200 ms in an ssh
     * session, which delivers it in pieces now and then; ESCDELAY, if the
     * user set it, wins. */
    if (getenv("ESCDELAY") == NULL)
        set_escdelay((getenv("SSH_TTY") != NULL) ? 200 : 25);
    timeout(FRAME_MS);

    init_colors();

    for (;;) {
        if (stop_request) {
            shut_down();
            for (;;)
                pause();
        }

        /* Waits for a key for up to one frame time. Characters come as
         * Unicode, since a layout sets what Shift+digit gives. */
        t = emu_time_ns();
        rc = get_wch(&ch);
        /* Reads fail at once on a terminal that has gone, and the loop would
         * spin: end as the hangup signal would have ended ffemu. */
        if ((rc == ERR) && terminal_gone(emu_time_ns() - t))
            raise(SIGHUP);
        while (rc != ERR) {
            timeout(0);
            if ((rc == OK) && (ch == 27)) {
                /* The Esc key alone, or a key sequence that curses does not
                 * know for this terminal. */
                wint_t next;
                if (get_wch(&next) != ERR) {
                    drop_sequence(next);
                    rc = get_wch(&ch);
                    continue;
                }
            }
            key = (rc == KEY_CODE_YES) ? (int)ch : key_of_char(ch);
            if (key >= 0)
                handle_key(key);
            rc = get_wch(&ch);
        }
        timeout(FRAME_MS);

        ui_poll();
        check_flash_dump();
        /* Each step of the spinner is written to the terminal: when two in a
         * row fail, the terminal has gone with no hangup signal, as a
         * terminal window does when its process is killed. */
        step = clock_ns() / SPIN_STEP_NS;
        new_step = (step != spin_step);
        spin_step = step;
        if (new_step)
            check_size();
        if ((renew_at != 0) && (clock_ns() >= renew_at)) {
            renew_at = 0;
            renew_screen();
        }
        redraw();
        if (new_step) {
            failed = ((write_errno == EIO) || (write_errno == EPIPE)
                || (write_errno == EBADF)) ? failed + 1 : 0;
            if (failed >= 2)
                raise(SIGHUP);
#ifdef __CYGWIN__
            check_console_bars();
#endif
        }
    }

    return NULL;
}

void tui_start(void)
{
    started = 1;
    if (pthread_create(&thread, NULL, tui_thread, NULL) != 0) {
        started = 0;
        cpu_quit(3, "ffemu: cannot create a thread");
    }
}

void tui_stop(void)
{
    unsigned int i;

    if (!started || stopped)
        return;

    if (pthread_equal(pthread_self(), thread)) {
        shut_down();
        return;
    }

    /* Curses is not thread-safe: have its thread leave it. */
    stop_request = 1;
    for (i = 0; (i < 500) && !stopped; i++)
        usleep(1000);
    if (!stopped)
        shut_down();
}

/*
 * The dialog check, the script command check-dialogs: every dialog drawn in
 * each focus and state that changes what it shows, on a screen of 120 by 50
 * that goes nowhere. Each part of one drawn over another part or over the
 * dialog's frame, and a Flash mem dialog over its size limits, is printed.
 */

static const char check_path[] = "/home/someone/a folder whose name is "
    "rather long, as folders of disk images often are/and one more/FF.CFG";
static const char check_text[] = "A message as long as the longest ones, "
    "which wraps over several lines of its box: the folder of a drive that "
    "holds this many characters in its name cannot be written, and so the "
    "file was not saved where it was asked to go";

/* Draws dialog @d as it is set up, noting which part writes each cell. */
static void check_dialog(int d)
{
    erase();
    memset(probe_owner, 0, sizeof(probe_owner));
    probe_now = 0;
    probe_name[0] = probe_title = "?";
    probing = true;
    dialog = d;
    draw_dialog();
    probing = false;
    probe_nr_drawn++;
}

/* Draws dialog @d with each of its @nr buttons in focus. */
static void check_buttons(int d, int nr)
{
    for (dialog_button = 0; dialog_button < nr; dialog_button++)
        check_dialog(d);
}

/* Draws dialog @d in each state that changes what it shows. */
static void check_dialog_states(int d)
{
    static const int write_kinds[] = {
        FV_dump_cfg, FV_save_all, FV_save_nondefault, FV_save_changed,
        FV_save_recommended
    };
    static const int message_over[] = {
        DLG_none, DLG_flash, DLG_display, DLG_externals
    };
    unsigned int i, j;

    switch (d) {
    case DLG_quit:
        check_buttons(d, 2);
        break;
    case DLG_display:
        open_display_dialog();
        for (dialog_focus = 0; dialog_focus < DF_nr; dialog_focus++)
            check_dialog(d);
        break;
    case DLG_rows:
        emu_flash_get(rows_cfg);
        snprintf(rows_file_value, sizeof(rows_file_value), "oled-128x64");
        for (i = ROWS_FILE_none; i <= ROWS_FILE_image; i++) {
            rows_file = i;
            check_buttons(d, 2);
        }
        break;
    case DLG_flash:
        fd_open();
        if ((fd_w > FD_MAX_W) && (probe_nr_found < ARRAY_SIZE(probe_found)))
            snprintf(probe_found[probe_nr_found++], sizeof(probe_found[0]),
                     "Flash mem: %d columns wide, more than %d", fd_w,
                     FD_MAX_W);
        if ((fd_h > FD_MAX_H) && (probe_nr_found < ARRAY_SIZE(probe_found)))
            snprintf(probe_found[probe_nr_found++], sizeof(probe_found[0]),
                     "Flash mem: %d rows high, more than %d", fd_h, FD_MAX_H);
        for (fd_tab = 0; fd_tab < FT_nr; fd_tab++) {
            for (fd_focus = 0; fd_focus < fd_nr; fd_focus++) {
                if (!fd_shown(fd_focus) || fd_disabled(fd_focus))
                    continue;
                check_dialog(d);
            }
        }
        fd_tab = 0;
        fd_focus = 0;
        snprintf(fd_note, sizeof(fd_note), "Wrote %c%s%c", MSG_USER,
                 check_path, MSG_USER);
        check_dialog(d);
        fd_note[0] = '\0';
        break;
    case DLG_fdhelp:
        fd_open();
        for (fd_tab = 0; fd_tab < FT_nr; fd_tab++) {
            for (fd_focus = 0; fd_focus < fd_nr; fd_focus++) {
                if (!fd_shown(fd_focus) || fd_disabled(fd_focus)
                    || !fviews[fd_focus].opt)
                    continue;
                fd_open_help();
                check_dialog(d);
            }
        }
        fd_tab = 0;
        fd_focus = 0;
        break;
    case DLG_emul:
        for (emul_display = 0; emul_display < DISP_nr; emul_display++)
            check_buttons(d, 2);
        break;
    case DLG_externals:
        open_externals_dialog();
        for (dialog_focus = 0; dialog_focus < EF_nr; dialog_focus++)
            check_dialog(d);
        break;
    case DLG_order:
        emu_flash_get(order_cfg);
        snprintf(order_file_value, sizeof(order_file_value), "D,Nw,S,I");
        order_height = 64;
        order_font_w = 7;
        order_font_h = 8;
        for (i = 0; i < 8; i++) {
            /* An OLED or an LCD of 2 or 4 rows, given more or fewer. */
            order_oled = i & 1;
            order_room = (i & 2) ? 4 : 2;
            order_taken = (i & 4) ? order_room + 2 : order_room - 1;
            for (j = ROWS_FILE_none; j <= ROWS_FILE_image; j++) {
                order_file = j;
                check_buttons(d, order_warning_only() ? 1 : 2);
                if ((order_w > 99)
                    && (probe_nr_found < ARRAY_SIZE(probe_found)))
                    snprintf(probe_found[probe_nr_found++],
                             sizeof(probe_found[0]),
                             "Display order: %u columns wide, more than 99",
                             order_w);
            }
        }
        break;
    case DLG_message:
        fd_open();
        open_display_dialog();
        for (i = 0; i < ARRAY_SIZE(message_over); i++) {
            show_message(message_over[i], "Message", check_text);
            check_dialog(d);
        }
        break;
    case DLG_fdfile:
        for (i = 0; i < 2; i++) {
            fdf_writable = i;
            check_buttons(d, 2);
        }
        break;
    case DLG_unpack:
        fd_open();
        for (i = 0; i < 2; i++) {
            unpack_overridden = i;
            check_buttons(d, 2);
        }
        break;
    case DLG_write:
        fd_open();
        open_display_dialog();
        snprintf(write_from, sizeof(write_from),
                 "From: FF/FLASH.DMP on drive ");
        snprintf(write_from_drive, sizeof(write_from_drive), "%s", check_path);
        snprintf(write_path, sizeof(write_path), "%s", check_path);
        for (i = 0; i < ARRAY_SIZE(write_kinds); i++) {
            for (j = 0; j < 2; j++) {
                write_kind = write_kinds[i];
                write_return = (write_kind == FV_save_recommended)
                    ? DLG_display : DLG_flash;
                write_image = j;
                snprintf(write_to, sizeof(write_to), "%s",
                         j ? "To: " : "To: FF/FF.CFG on drive ");
                check_buttons(d, 2);
            }
        }
        break;
    default:
        if (probe_nr_found < ARRAY_SIZE(probe_found))
            snprintf(probe_found[probe_nr_found++], sizeof(probe_found[0]),
                     "dialog %d: no states to check it in", d);
        break;
    }
}

int ui_check_dialogs(void)
{
    static const int sigs[] = { SIGINT, SIGQUIT, SIGTERM, SIGTSTP, SIGWINCH };
    struct sigaction old[ARRAY_SIZE(sigs)];
    FILE *out = fopen("/dev/null", "w"), *in = fopen("/dev/null", "r");
    SCREEN *screen = NULL;
    unsigned int i;
    int d;

    /* Curses takes these signals for a screen of its own. */
    for (i = 0; i < ARRAY_SIZE(sigs); i++)
        sigaction(sigs[i], NULL, &old[i]);
    if ((out != NULL) && (in != NULL))
        screen = newterm("xterm-256color", out, in);
    if (screen == NULL) {
        printf("check-dialogs: no curses screen of xterm-256color\n");
    } else {
        resize_term(50, 120);
        init_colors();
        probe_nr_found = probe_nr_drawn = 0;
        for (d = DLG_none + 1; d < DLG_nr; d++)
            check_dialog_states(d);
        dialog = DLG_none;
        endwin();
        delscreen(screen);
    }
    if (out != NULL)
        fclose(out);
    if (in != NULL)
        fclose(in);
    for (i = 0; i < ARRAY_SIZE(sigs); i++)
        sigaction(sigs[i], &old[i], NULL);
    if (screen == NULL)
        return -1;
    for (i = 0; i < probe_nr_found; i++)
        printf("%s\n", probe_found[i]);
    printf("dialogs: %u drawn, %u overlaps\n", probe_nr_drawn, probe_nr_found);
    return probe_nr_found;
}

/*
 * Local variables:
 * mode: C
 * c-file-style: "Linux"
 * c-basic-offset: 4
 * tab-width: 4
 * indent-tabs-mode: nil
 * End:
 */
