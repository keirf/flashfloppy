/*
 * main.c
 * 
 * System initialisation and navigation main loop.
 * 
 * Written & released by Keir Fraser <keir.xen@gmail.com>
 * 
 * This is free and unencumbered software released into the public domain.
 * See the file COPYING for more details, or visit <http://unlicense.org>.
 */

int EXC_reset(void) __attribute__((alias("main")));

static const char image_a[] = "IMAGE_A.CFG";
static const char init_image_a[] = "INIT_A.CFG";

static FATFS fatfs;
static struct {
    FIL file;
    DIR dp;
    FILINFO fp;
    char buf[512];
} *fs;

struct native_dirent {
    uint32_t dir_sect;
    uint16_t dir_off;
    uint8_t attr;
    uint8_t base_len; /* length of name up to the dot of its extension */
    char name[0];
};

static struct {
    uint16_t slot_nr, max_slot_nr;
    uint8_t slot_map[1000/8];
    struct short_slot autoboot;
    struct short_slot hxcsdfe;
    struct short_slot imgcfg;
    struct slot slot, clipboard;
    uint32_t cfg_cdir, cur_cdir;
    struct native_dirent **sorted;
    struct {
        uint32_t cdir;
        uint16_t slot;
    } stack[20];
    uint8_t depth;
    bool_t usb_power_fault;
    uint8_t dirty_slot_nr:1;
    uint8_t dirty_slot_name:1;
    uint8_t hxc_mode:1;
    uint8_t ejected:1;
    uint8_t ima_ej_flag:1; /* "\\EJ" flag in IMAGE_A.CFG? */
    uint8_t slot_show_ext:1; /* image's extension shown with its name */
    /* FF.CFG values which override HXCSDFE.CFG. */
    uint8_t ffcfg_has_step_volume:1;
    uint8_t ffcfg_has_display_off_secs:1;
    uint8_t ffcfg_has_display_scroll_rate:1;
} cfg;

/* If TRUE, reset to start of filename when selecting a new image. 
 * If FALSE, try to maintain scroll offset when browsing through images. */
#define cfg_scroll_reset TRUE

uint8_t board_id;

#define BUTTON_SCAN_HZ 500
#define BUTTON_SCAN_MS (1000/BUTTON_SCAN_HZ)
static uint32_t display_ticks;
static uint8_t display_state;
enum { BACKLIGHT_OFF, BACKLIGHT_SWITCHING_ON, BACKLIGHT_ON };
enum { LED_NORMAL, LED_TRACK, LED_TRACK_QUIESCENT,
       LED_BUTTON_HELD, LED_BUTTON_RELEASED };

static void native_get_slot_map(bool_t sorted_only);

/* Hack inside the guts of FatFS. */
void flashfloppy_fill_fileinfo(FIL *fp);

#if LEVEL == LEVEL_logfile
/* Logfile must be written to config dir. */
#define logfile_flush(_file) do {               \
    fatfs.cdir = cfg.cfg_cdir;                  \
    logfile_flush(_file);                       \
    fatfs.cdir = cfg.cur_cdir;                  \
} while(0)
#endif

bool_t lba_within_fat_volume(uint32_t lba)
{
    /* Also disallows access to the boot/bpb sector of the mounted volume. */
    return (lba > fatfs.volbase) && (lba <= fatfs.volend);
}

static bool_t slot_valid(unsigned int i)
{
    if (i > cfg.max_slot_nr)
        return FALSE;
    if (!cfg.hxc_mode)
        return TRUE;
    if (i >= (sizeof(cfg.slot_map)*8))
        return FALSE;
    return !!(cfg.slot_map[i/8] & (0x80>>(i&7)));
}

uint16_t get_slot_nr(void)
{
    return cfg.slot_nr;
}

bool_t set_slot_nr(uint16_t slot_nr)
{
    if (!slot_valid(slot_nr))
        return FALSE;
    cfg.slot_nr = slot_nr;
    cfg.dirty_slot_nr = TRUE;
    return TRUE;
}

void set_slot_name(const char *name)
{
    snprintf(cfg.slot.name, sizeof(cfg.slot.name), "%s", name);
    cfg.dirty_slot_name = TRUE;
}

/* Turn the LCD backlight on, reset the switch-off handler and ticker. */
static void lcd_on(void)
{
    if (display_type != DT_LCD_OLED)
        return;
    display_ticks = 0;
    barrier();
    display_state = BACKLIGHT_ON;
    barrier();
    lcd_backlight(ff_cfg.display_off_secs != 0);
}

static bool_t slot_type(const char *str)
{
    char ext[8];
    filename_extension(cfg.slot.name, ext, sizeof(ext));
    if (!strcmp(ext, str))
        return TRUE;
    return !strcmp(cfg.slot.type, str);
}

#define NAME_PLACE 0
#define COMBINED_PLACE 1
#define DIR_PLACE 2
#define DIR_TRACK_PLACE 3
#define ERR_PLACE 4

/* The slot name as the display shows it: with the file extension when
 * show-filename-ext asks for it, see update_slot_show_ext(). */
static char disp_name[sizeof(cfg.slot.name) + sizeof(cfg.slot.type) + 1];
#ifndef MINIMAL_UI
static bool_t disp_slash[ERR_PLACE + 1];
#endif
static void update_disp_name(void)
{
#ifndef MINIMAL_UI
    disp_slash[NAME_PLACE] = disp_slash[COMBINED_PLACE] = *cfg.slot.name == '/';
#endif
    snprintf(disp_name, sizeof(disp_name), "%s%s%s", cfg.slot.name,
             cfg.slot_show_ext ? "." : "",
             cfg.slot_show_ext ? cfg.slot.type : "");
}

#define wp_column ((lcd_columns > 16) ? 8 : 7)

#ifndef MINIMAL_UI
/* The columns of a row's text, in its layout of half width if @wide, which
 * an OLED shows where display-order draws the row double width. */
static unsigned int layout_columns(unsigned int wide)
{
    return wide ? lcd_columns / 2 : lcd_columns;
}

/* 1 where display-order draws row @row double width, else 0. */
static unsigned int row_wide(unsigned int row)
{
    return lcd_row_columns(row) < lcd_columns;
}
#endif

#ifdef MINIMAL_UI
struct scroll {
    uint16_t off, end;
    int32_t ticks;
};
static struct {
    uint16_t pause, rate;
    struct scroll v[1];
} lcd_scroll;

/* Writes @msg to the status row. */
static void status_write(const char *msg)
{
    lcd_write(/*col=*/0, /*row=*/1, /*min=*/-1, msg);
}

static void scroll_write(unsigned int row, unsigned int wide, const char *s)
{
    lcd_write(/*col=*/0, row, /*min=*/-1, s);
}

void display_write_name(const char *name)
{
    scroll_write(/*row=*/0, /*wide=*/0, name);
}

static void display_write_dir(const char *name)
{
    lcd_write(/*col=*/0, /*row=*/3, /*min=*/-1, name);
}

/* No scrolling: each name is written once, cut at its row's end. */
static void scroll_init(unsigned int i)
{
    memset(&lcd_scroll.v[i], 0, sizeof(lcd_scroll.v[i]));
}

static void scroll_draw(unsigned int i)
{
    scroll_write(/*row=*/0, /*wide=*/0, disp_name);
}

static inline void reset_combined_rows(void)
{
}

static inline void write_wide_slot_info(const char *typename)
{
}

static void draw_names(void)
{
    scroll_draw(/*i=*/0);
}
#else
/* Writes @msg to the status row, in its layout of half width too. */
static void status_write(const char *msg)
{
    lcd_write(/*col=*/0, /*row=*/1, /*min=*/-1, msg);
    lcd_write(/*col=*/0, /*row=*/1 | LCD_WIDE, /*min=*/-1, msg);
}

/* Combined rows 4 and 5 of display-order: the image's name or current
 * directory, and the track in short at the row's right. Row 4 also has the
 * image's number where the row has room for it beside the name. */

/* The cells of a combined row's track of two digits, in its layout of half
 * width if @wide: a blank and the side, the mode and the track; in Apple2 mode
 * the phase digit after the blank on an LCD, the phase spinner of two cells on
 * an OLED; in the layout of half width no blank and a spinner of one cell. */
static unsigned int track_combined_cells(unsigned int wide)
{
    return wide ? 4 : 5;
}

/* The combined rows' track as last written, in normal and half-width layouts,
 * empty while no image is in. */
static char track_combined[2][12];

/* The column of row 4 where the name starts, in its layout of half width if
 * @wide: after the image's number, with an image in, on a row that leaves 8
 * columns or more to the name. */
static unsigned int name4_column(unsigned int wide)
{
    return (!wide && track_combined[0][0] && (lcd_columns >= 21)) ? 8 : 0;
}

/* The cells that a combined row's track takes: none while no image is in, one
 * more for a track of three digits. */
static unsigned int track_combined_width(unsigned int wide)
{
    return track_combined[wide][0] ? max_t(unsigned int,
        strlen(track_combined[wide]), track_combined_cells(wide)) : 0;
}

/* Writes a combined row's track at its right. */
static void write_track_combined(unsigned int row, unsigned int wide)
{
    lcd_write(/*col=*/layout_columns(wide) - track_combined_width(wide),
              row | (wide ? LCD_WIDE : 0), /*min=*/-1, track_combined[wide]);
}

/* Whether display-order shows row 4. */
static bool_t row4_shown(void)
{
    uint16_t order = lcd_display_order();
    unsigned int i;

    if (order != DORD_default)
        for (i = 0; i < 4; i++, order >>= DORD_shift)
            if ((order & DORD_row) == 4)
                return TRUE;
    return FALSE;
}

/* The current folder's name, which rows 3 and 5 show. */
static char disp_dir[sizeof(cfg.slot.name)];

/* The image and folder names scroll within the columns that their combined
 * rows leave them, each layout at its own offset. */
static const uint8_t scroll_rows[] = { 0, 4, 3, 5, 1 };
/* The error's message while one is shown, the image's name after it where
 * the error screen has a row for both, else "". */
static char err_msg[17 + 2 + sizeof(disp_name)];
static const unsigned int scroll_gap = 4;
struct scroll {
    uint16_t off, end;
    int32_t ticks;
    /* The pixels shifted beyond off, on an OLED that scrolls by pixel. */
    uint8_t px;
};
static struct {
    uint16_t pause, rate;
    struct scroll v[2 * ARRAY_SIZE(scroll_rows)];
} lcd_scroll;

/* Writes @s to scrolling entry @i, shifted @px pixels left, with a combined
 * row's track after it. A folder row's slash stays outside the window. */
static void scroll_write(unsigned int i, const char *s, unsigned int px)
{
    unsigned int place = i / 2, wide = i & 1;
    unsigned int row = scroll_rows[place];
    unsigned int r = row | (wide ? LCD_WIDE : 0), col = 0;
    unsigned int nr = layout_columns(wide);

    if ((row == 4) || (row == 5)) {
        col = (row == 4) ? name4_column(wide) : 0;
        nr -= col + track_combined_width(wide);
    }
    if (disp_slash[place]) {
        lcd_write(/*col=*/col, r, /*min=*/1, "/");
        col++;
        nr--;
    }
    lcd_write_shifted(/*col=*/col, r, nr, px, s);
    if ((row == 4) || (row == 5))
        write_track_combined(row, wide);
}

void display_write_name(const char *name)
{
    bool_t slash = *name == '/';
    unsigned int w;

    disp_slash[NAME_PLACE] = disp_slash[COMBINED_PLACE] = slash;
    if (slash)
        name++;
    for (w = 0; w < 2; w++) {
        scroll_write(w, name, /*px=*/0);
        scroll_write(2 + w, name, /*px=*/0);
    }
}

/* Writes the current folder's name to its plain and combined rows. */
static void display_write_dir(const char *name)
{
    unsigned int place, w, i;

    disp_slash[DIR_PLACE] = disp_slash[DIR_TRACK_PLACE] =
        ff_cfg.show_dir_slash && strcmp(name, "/");
    snprintf(disp_dir, sizeof(disp_dir), "%s", name);
    for (place = DIR_PLACE; place <= DIR_TRACK_PLACE; place++) {
        for (w = 0; w < 2; w++) {
            i = 2 * place + w;
            lcd_scroll.v[i].off = lcd_scroll.v[i].end = 0;
            lcd_scroll.v[i].px = 0;
            scroll_write(i, disp_dir, 0);
        }
    }
}

/* The text that scrolling place @p scrolls. */
static const char *scroll_text(unsigned int p)
{
    return (p == ERR_PLACE) ? err_msg
        : ((p == DIR_PLACE) || (p == DIR_TRACK_PLACE)) ? disp_dir : disp_name;
}

/* Sets where scrolling @i ends, by the columns that its row's layout has
 * for its text. */
static void scroll_init(unsigned int i)
{
    struct scroll *sc = &lcd_scroll.v[i];
    unsigned int place = i / 2, row = scroll_rows[place], wide = i & 1;
    int diff = sc->off - sc->end;
    unsigned int columns = layout_columns(wide);
    const char *s = scroll_text(place);

    if ((row == 4) || (row == 5))
        columns -= ((row == 4) ? name4_column(wide) : 0)
            + track_combined_width(wide);
    if (disp_slash[place]) {
        columns--;
        if (place <= COMBINED_PLACE)
            s++;
    }
    /* One bound for every text, the largest buffer's, as each text ends
     * with a NUL within its own: a bound for each would cost code. */
    sc->end = max_t(int, strnlen(s, sizeof(err_msg)) - columns, 0);
    if (sc->end && !lcd_scroll.pause)
        sc->end += columns;
    if (!sc->end || (sc->off > sc->end)) {
        sc->off = lcd_scroll.pause || !sc->end ? 0 : sc->end + diff;
        sc->px = 0;
    }
}

/* Writes the text of scrolling @i at its offset, and the character after the
 * columns that show it. */
static void scroll_draw(unsigned int i)
{
    struct scroll *sc = &lcd_scroll.v[i];
    unsigned int place = i / 2;
    const char *s = scroll_text(place);
    char msg[lcd_columns+2];

    if ((place <= COMBINED_PLACE) && disp_slash[place])
        s++;
    if (lcd_scroll.pause || !sc->end)
        snprintf(msg, sizeof(msg), "%s", s + sc->off);
    else if (sc->off <= sc->end)
        snprintf(msg, sizeof(msg), "%s%*s%s",
                 s + sc->off, scroll_gap, "", s);
    else
        snprintf(msg, sizeof(msg), "%*s%s",
                 scroll_gap - (sc->off - sc->end), "", s);
    scroll_write(i, msg, sc->px);
}

static void reset_combined_rows(void)
{
    unsigned int w;

    /* No track in the combined rows until an image is in. */
    for (w = 0; w < 2; w++) {
        track_combined[w][0] = '\0';
        lcd_write_spinner(/*row=*/4 | (w ? LCD_WIDE : 0), /*col=*/0,
                          /*width=*/0, /*phases=*/0);
        lcd_write_spinner(/*row=*/5 | (w ? LCD_WIDE : 0), /*col=*/0,
                          /*width=*/0, /*phases=*/0);
        scroll_init(2 * COMBINED_PLACE + w);
        scroll_init(2 * DIR_TRACK_PLACE + w);
        scroll_draw(2 * DIR_TRACK_PLACE + w);
    }
}

static void draw_names(void)
{
    unsigned int i;

    for (i = 0; i < 4; i++)
        scroll_draw(i);
}

static void slot_nr_text(char s[4], unsigned int nr);

static void write_wide_slot_info(const char *typename)
{
    char msg[lcd_columns+1], slot[4];

    /* The slot number at the left, the type at the right. */
    slot_nr_text(slot, cfg.slot_nr);
    snprintf(msg, sizeof(msg), "%s%*s%s", slot,
             layout_columns(TRUE) - strlen(slot) - strlen(typename), "",
             typename);
    lcd_write(/*col=*/0, /*row=*/1 | LCD_WIDE, /*min=*/-1, msg);
    lcd_write_spinner(/*row=*/1 | LCD_WIDE, /*col=*/0, /*width=*/0,
                      /*phases=*/0);
}
#endif

/* Takes the name's scrolling back to its start: rows 0 and 4's. */
static void lcd_scroll_reset(void)
{
#ifdef MINIMAL_UI
    lcd_scroll.v[0].off = lcd_scroll.v[0].end = 0;
#else
    memset(lcd_scroll.v, 0, 2 * DIR_PLACE * sizeof(lcd_scroll.v[0]));
#endif
}

/* Starts the name's scrolling, at @pause and @rate, its first step @ticks
 * away, and the folder's from its start; elsewhere the folder's goes on. */
static void lcd_scroll_init(uint16_t pause, uint16_t rate, int32_t ticks)
{
    unsigned int i;

    update_disp_name();
    lcd_scroll.pause = pause;
    lcd_scroll.rate = rate;
    for (i = 0; i < ARRAY_SIZE(lcd_scroll.v); i++) {
        scroll_init(i);
        if ((i < 4) || (lcd_scroll.v[i].off == 0))
            lcd_scroll.v[i].ticks = ticks;
    }
}

/* Where the name's scrolling ends in the longest of the rows that show it,
 * each in the layout that display-order draws. */
static unsigned int lcd_scroll_end(void)
{
#ifdef MINIMAL_UI
    return lcd_scroll.v[0].end;
#else
    unsigned int end = lcd_scroll.v[2 * NAME_PLACE + row_wide(0)].end;

    if (row4_shown())
        end = max_t(unsigned int, end,
                    lcd_scroll.v[2 * COMBINED_PLACE + row_wide(4)].end);
    return end;
#endif
}

/* Scrolls each row whose step is due, in each layout, @ticks after the last
 * call: by a pixel on an OLED with display-scroll-by-pixel, else by a
 * column. */
static void lcd_scroll_name(int32_t ticks)
{
#ifndef MINIMAL_UI
    static struct track_info ti;
    struct scroll *sc;
    bool_t track_read = FALSE;
    unsigned int i, steps = 1;

    if (ff_cfg.display_scroll_by_pixel && is_oled_display)
        steps = lcd_column_pixels();

    for (i = 0; i < ARRAY_SIZE(lcd_scroll.v); i++) {
        sc = &lcd_scroll.v[i];
        if (((sc->ticks -= ticks) > 0) || (sc->end == 0))
            continue;

        if (!track_read) {
            floppy_get_track(&ti);
            track_read = TRUE;
        }
        if (ti.in_da_mode) {
            /* Display controlled by src/image/da.c */
            return;
        }

        /* The next step a step after this one was due, so that the steps by
         * pixel take as long as one by column. */
        sc->ticks = max_t(int32_t, 0,
                          sc->ticks + time_ms(lcd_scroll.rate) / steps);
        if ((++sc->px < steps)
            && ((lcd_scroll.pause == 0) || (sc->off < sc->end))) {
            scroll_draw(i);
            continue;
        }
        sc->px = 0;
        sc->off++;
        if (lcd_scroll.pause != 0) {
            if (sc->off > sc->end)
                sc->off = 0;
            if ((sc->off == 0) || (sc->off == sc->end))
                sc->ticks = time_ms(lcd_scroll.pause);
        } else if ((sc->off - sc->end) == scroll_gap) {
            sc->off = 0;
        }
        scroll_draw(i);
    }
#endif
}

static void slot_nr_text(char s[4], unsigned int nr)
{
    if (nr > 999)
        strcpy(s, "???");
    else
        snprintf(s, 4, "%03u", nr);
}


/* Write slot info to display. */
static void display_write_slot(bool_t nav_mode)
{
    const struct image_type *type;
    char msg[lcd_columns+1], typename[4] = "", slot[4], max[4];
    unsigned int i;

    update_disp_name();
    if (display_type != DT_LCD_OLED) {
        if (display_type == DT_LED_7SEG)
            led_7seg_write_decimal(cfg.slot_nr);
        return;
    }

    display_mode = DM_selector;
    reset_combined_rows();

    if (nav_mode && !cfg_scroll_reset) {
        lcd_scroll_init(/*pause=*/0, ff_cfg.nav_scroll_rate, /*ticks=*/0);
        draw_names();
    } else {
        snprintf(msg, sizeof(msg), "%s", disp_name);
        display_write_name(msg);
    }

    if (slot_type("v9t9")) {
        snprintf(typename, sizeof(typename), "T99");
    } else if (!(cfg.slot.attributes & AM_DIR)) {
        char ext[8];
        filename_extension(cfg.slot.name, ext, sizeof(ext));
        for (type = &image_type[0]; type->open != NULL; type++)
            if (image_type_is(type, ext)
                || image_type_is(type, cfg.slot.type))
                break;
        if (type->open != NULL) {
            for (i = 0; i < sizeof(typename) - 1; i++)
                typename[i] = toupper(type->ext[i]);
        }
    }

    slot_nr_text(slot, cfg.slot_nr);
    slot_nr_text(max, cfg.max_slot_nr + ff_cfg.show_slot_count);
    snprintf(msg, sizeof(msg), "%s/%s%*s%3s D:%u", slot, max,
             (lcd_columns > 16) ? 3 : 1, "",
             typename, cfg.depth);

    if (cfg.hxc_mode) {
        /* HxC mode: Exclude depth from the info message. */
        char *p = strrchr(msg, 'D');
        if (p)
            *p = '\0';
    }

    lcd_write(/*col=*/0, /*row=*/1, /*min=*/-1, msg);
    write_wide_slot_info(typename);
    lcd_write_spinner(/*row=*/1, /*col=*/0, /*width=*/0, /*phases=*/0);
    lcd_on();
}

/* The track info that the status row shows. */
static struct track_info lcd_ti;

#ifndef MINIMAL_UI
/* Writes the side or phase indicator to @s: spaces for a spinner of
 * @spinner_width cells on an Apple2 OLED, its width into @width, else a text
 * digit preceded by @lead if nonzero and zero into @width. */
static char *track_indicator(char *s, const struct track_info *ti,
                             unsigned int spinner_width, char lead,
                             unsigned int *width)
{
    *width = 0;
    if ((TARGET == TARGET_apple2) && spinner_width && is_oled_display) {
        *width = spinner_width;
        while (spinner_width--)
            *s++ = ' ';
    } else {
        if (lead)
            *s++ = lead;
        *s++ = (TARGET == TARGET_apple2)
            ? "0123456789ABCDEF"[ti->phases & 0xf] : '0' + ti->side;
    }
    return s;
}

/* The track in short into @s: the side or phase indicator, then @mode and the
 * track. */
static void track_short(char *s, const struct track_info *ti, char mode,
                        unsigned int spinner_width, unsigned int *width)
{
    s = track_indicator(s, ti, spinner_width, /*lead=*/'\0', width);
    snprintf(s, 5, "%c%02u", mode, ti->cyl);
}

/* The track in long into @s: "T:", the track and the side or phase indicator. */
static void track_long(char *s, const struct track_info *ti,
                       unsigned int *width)
{
    snprintf(s, 6, "T:%02u", ti->cyl);
    s = track_indicator(s + strlen(s), ti, /*spinner_width=*/2, /*lead=*/'.',
        width);
    *s = '\0';
}

/* Writes track info @ti to the status row, in its layout of half width if
 * @wide, the track alone; @mode for the drive's state: `T`, `W` while
 * writing, `*` for a write-protected image, `-` for a button press. In short,
 * the track at the row's right, after the image's number if @wide; else @mode,
 * a blank for `T`, after the image's number, then the track in long. */
static void write_status_track(unsigned int wide, const struct track_info *ti,
                               char mode)
{
    char msg[lcd_columns+1], s[12], slot[4];
    bool_t in_short = ff_cfg.show_tracks_short;
    unsigned int col = wide ? 0 : in_short ? 7 : wp_column;
    unsigned int n = layout_columns(wide) - col;
    unsigned int width;

    if (in_short) {
        track_short(s, ti, mode, /*spinner_width=*/wide ? 1 : 2, &width);
        if (wide) {
            slot_nr_text(slot, cfg.slot_nr);
            snprintf(msg, sizeof(msg), "%s%*s%s", slot,
                     n - 3 - strlen(s), "", s);
        } else {
            snprintf(msg, sizeof(msg), "%*s%s", n - strlen(s), "", s);
        }
    } else {
        track_long(s, ti, &width);
        snprintf(msg, sizeof(msg), "%c%*s%s", (mode == 'T') ? ' ' : mode,
                 wide ? n - 1 - strlen(s) : 1, "", s);
    }
    lcd_write(/*col=*/col, /*row=*/1 | (wide ? LCD_WIDE : 0), /*min=*/-1, msg);
    lcd_write_spinner(/*row=*/1 | (wide ? LCD_WIDE : 0),
                      col + strlen(msg) - (in_short ? strlen(s) : width),
                      width, ti->phases);
}

/* Writes track info @ti, @mode for the drive's state, to the status row and
 * the combined rows. */
static void lcd_write_track(const struct track_info *ti, char mode)
{
    char *p, nr[8];
    unsigned int w, row, place, i, cells, width;

    write_status_track(/*wide=*/FALSE, ti, mode);
    if (row_wide(1))
        write_status_track(/*wide=*/TRUE, ti, mode);

    /* A blank between the content and the track, but for the spinner; in the
     * layout of half width neither, and a spinner of one cell. A track of
     * three digits takes a column of the content, and gives it back. */
    for (w = 0; w < 2; w++) {
        p = track_combined[w];
        cells = track_combined_width(w);
        if (!w && !((TARGET == TARGET_apple2) && is_oled_display))
            *p++ = ' ';
        track_short(p, ti, mode, /*spinner_width=*/w ? 1 : 2, &width);
        for (row = 4; row <= 5; row++) {
            place = (row == 4) ? COMBINED_PLACE : DIR_TRACK_PLACE;
            i = 2 * place + w;
            lcd_write_spinner(/*row=*/row | (w ? LCD_WIDE : 0),
                /*col=*/layout_columns(w) - track_combined_width(w)
                + (p - track_combined[w]), /*width=*/width,
                /*phases=*/ti->phases);
            if (track_combined_width(w) != cells) {
                /* The image's number comes with the track. */
                if ((row == 4) && (cells == 0) && (name4_column(w) != 0)) {
                    char slot[4], max[4];
                    slot_nr_text(slot, cfg.slot_nr);
                    slot_nr_text(max, cfg.max_slot_nr + ff_cfg.show_slot_count);
                    snprintf(nr, sizeof(nr), "%s/%s", slot, max);
                    lcd_write(/*col=*/0, /*row=*/4 | (w ? LCD_WIDE : 0),
                              /*min=*/name4_column(w), nr);
                }
                scroll_init(i);
                if (!ti->in_da_mode) {
                    scroll_draw(i);
                    continue;
                }
            }
            write_track_combined(row, w);
        }
    }
}
#else
/* The track in short into @s: the side or phase indicator, then @mode and the
 * track. */
static void track_short(char *s, const struct track_info *ti, char mode)
{
    *s++ = (TARGET == TARGET_apple2)
        ? "0123456789ABCDEF"[ti->phases & 0xf] : '0' + ti->side;
    snprintf(s, 5, "%c%02u", mode, ti->cyl);
}

/* Compact status-row track writer without wide or combined rows. */
static void lcd_write_track(const struct track_info *ti, char mode)
{
    char msg[lcd_columns+1], s[12];
    unsigned int n = lcd_columns - 7;

    if (ff_cfg.show_tracks_short) {
        track_short(s, ti, mode);
        snprintf(msg, sizeof(msg), "%*s%s", n - strlen(s), "", s);
        lcd_write(7, 1, -1, msg);
    } else {
#if TARGET == TARGET_apple2
        snprintf(msg, sizeof(msg), "%c T:%02u.%c",
                 (mode == 'T') ? ' ' : mode, ti->cyl,
                 "0123456789ABCDEF"[ti->phases & 0xf]);
#else
        snprintf(msg, sizeof(msg), "%c T:%02u.%u",
                 (mode == 'T') ? ' ' : mode, ti->cyl, ti->side);
#endif
        lcd_write(wp_column, 1, -1, msg);
    }
}
#endif

/* Write track number to LCD. */
static void lcd_write_track_info(bool_t force)
{
    struct track_info ti;

    if (display_type != DT_LCD_OLED)
        return;

    display_mode = DM_normal;
    floppy_get_track(&ti);
    ASSERT(ti.side <= 1);

    if (force || (ti.cyl != lcd_ti.cyl)
        || ((ti.side != lcd_ti.side) && ti.sel)
        || (ti.writing != lcd_ti.writing)
        || ((TARGET == TARGET_apple2) && (ti.phases != lcd_ti.phases))) {
        lcd_write_track(&ti, (cfg.slot.attributes & AM_RDO) ? '*'
                        : ti.writing ? 'W' : 'T');
        if (ff_cfg.display_on_activity != DISPON_no)
            lcd_on();
        lcd_ti = ti;
    } else if ((ff_cfg.display_on_activity == DISPON_sel) && ti.sel) {
        lcd_on();
    }
}

static void led_7seg_update_track(bool_t force)
{
    static struct track_info led_ti;
    static bool_t showing_track;
    static uint8_t active_countdown;

    bool_t changed;
    struct track_info ti;
    char msg[4];

    if (display_type != DT_LED_7SEG)
        return;

    floppy_get_track(&ti);
    changed = (ti.cyl != led_ti.cyl) || ((ti.side != led_ti.side) && ti.sel)
        || (ti.writing != led_ti.writing)
        || ((TARGET == TARGET_apple2) && (ti.phases != led_ti.phases));

    if (force) {
        /* First call afer mounting new image: forcibly show track nr. */
        display_state = LED_TRACK;
        showing_track = FALSE;
        changed = TRUE;
    }

    if (ti.in_da_mode) {
        /* Display controlled by src/image/da.c */
        display_state = LED_NORMAL;
    }

    if (changed) {
        /* We will show new track nr unless overridden by a button press. */
        if (display_state == LED_TRACK_QUIESCENT)
            display_state = LED_TRACK;
        active_countdown = 50*4;
        led_ti = ti;
    } else if (active_countdown != 0) {
        /* Count down towards reverting to showing image nr. */
        active_countdown--;
    }

    if ((display_state != LED_TRACK) || (active_countdown == 0)) {
        if (showing_track)
            display_write_slot(FALSE);
        showing_track = FALSE;
        active_countdown = 0;
        /* Atomic: Avoids racing a button press that changes the state. */
        cmpxchg(&display_state, LED_TRACK, LED_TRACK_QUIESCENT);
        return;
    }

    if (!showing_track || changed) {
        const static char status[] = { 'k', 'm', 'v', 'w' };
        if ((TARGET == TARGET_apple2) && (led_7seg_nr_digits() == 3)
            && (ti.cyl < 100)) {
            /* The stepper phases on as the four segments of the lower half
             * of the first digit, phases 0 to 3 clockwise round its loop:
             * d, e, g and c, so that a seek turns an arc, and its top
             * segment, a, lit while writing. Then the track; one of three
             * digits takes all three, as below. */
            unsigned int ph = ti.phases;
            snprintf(msg, sizeof(msg), "%c%02u",
                     0x80 | ((ph & 3) << 3) | ((ph & 4) << 4)
                     | ((ph & 8) >> 1) | ti.writing,
                     ti.cyl);
        } else {
            snprintf(msg, sizeof(msg), "%2u%c", ti.cyl,
                     status[ti.side|(ti.writing<<1)]);
        }
        led_7seg_write_string(msg);
        showing_track = TRUE;
    }
}

/* Handle switching the LCD backlight. */
static uint8_t lcd_handle_backlight(uint8_t b)
{
    if ((ff_cfg.display_off_secs == 0)
        || (ff_cfg.display_off_secs == 0xff))
        return b;

    switch (display_state) {
    case BACKLIGHT_OFF:
        if (!b)
            break;
        /* First button press turns on the backlight. Nothing more. */
        b = 0;
        display_state = BACKLIGHT_SWITCHING_ON;
        lcd_backlight(TRUE);
        break;
    case BACKLIGHT_SWITCHING_ON:
        /* We sit in this state until the button is released. */
        if (!b)
            display_state = BACKLIGHT_ON;
        b = 0;
        display_ticks = 0;
        break;
    case BACKLIGHT_ON:
        /* After a period with no button activity we turn the backlight off. */
        if (b)
            display_ticks = 0;
        if (display_ticks++ >= BUTTON_SCAN_HZ*ff_cfg.display_off_secs) {
            lcd_backlight(FALSE);
            display_state = BACKLIGHT_OFF;
        }
        break;
    }

    return b;
}

static uint8_t led_handle_display(uint8_t b)
{
    switch (display_state) {
    case LED_TRACK:
        if (!b)
            break;
        /* First button press switches to image number. Nothing more. */
        b = 0;
        display_state = LED_BUTTON_HELD;
        break;
    case LED_BUTTON_HELD:
        /* We sit in this state until the button is released. */
        if (!b)
            display_state = LED_BUTTON_RELEASED;
        b = 0;
        display_ticks = 0;
        break;
    case LED_BUTTON_RELEASED:
        /* After a period with no button activity we return to track number. */
        if (display_ticks++ >= BUTTON_SCAN_HZ*3)
            display_state = LED_TRACK;
        break;
    }

    return b;
}

static uint8_t v2_read_rotary(uint8_t rotary)
{
    /* Rotary encoder outputs a Gray code, counting clockwise: 00-01-11-10. */
    const uint32_t rotary_transitions[] = {
        [ROT_none]    = 0x00000000, /* No encoder */
        [ROT_full]    = 0x20000100, /* 4 transitions (full cycle) per detent */
        [ROT_half]    = 0x24000018, /* 2 transitions (half cycle) per detent */
        [ROT_quarter] = 0x24428118  /* 1 transition (quarter cyc) per detent */
    };
    return (rotary_transitions[ff_cfg.rotary & 3] >> (rotary << 1)) & 3;
}

static uint8_t read_rotary(uint8_t rotary)
{
    /* Rotary encoder outputs a Gray code, counting clockwise: 00-01-11-10. */
    const uint32_t rotary_transitions = 0x24428118;

    /* Number of back-to-back transitions we see per detent on various 
     * types of rotary encoder. */
    const uint8_t rotary_transitions_per_detent[] = {
        [ROT_full] = 4, [ROT_half] = 2, [ROT_quarter] = 1
    };

    /* p_t(x) returns the previous valid transition in same direction. 
     * eg. p_t(0b0111) == 0b0001 */
#define p_t(x) (((x)>>2)|((((x)^3)&3)<<2))

    /* Bitmask of which valid 4-bit transition codes we have seen in each 
     * direction (CW and CCW). */
    static uint16_t t_seen[2];

    uint16_t ts;
    uint8_t rb;

    /* Check if we have seen a valid CW or CCW state transition. */
    rb = (rotary_transitions >> (rotary << 1)) & 3;
    if (likely(!rb))
        return 0; /* Nope */

    /* Have we seen the /previous/ transition in this direction? If not, any 
     * previously-recorded transitions are not in a contiguous step-wise
     * sequence, and should be discarded as switch bounce. */
    ts = t_seen[rb-1];
    if (!(ts & (1<<p_t(rotary))))
        ts = 0; /* Clear any existing bounce transitions. */

    /* Record this transition and check if we have seen enough to get 
     * us from one detent to another. */
    ts |= (1<<rotary);
    if ((popcount(ts) < rotary_transitions_per_detent[ff_cfg.rotary & 3])
        || (((ff_cfg.rotary & 3) == ROT_full) && ((rotary & 3) != 3))) {
        /* Not enough transitions yet: Remember where we are for next time. */
        t_seen[rb-1] = ts;
        return 0;
    }

    /* This is a valid movement between detents. Clear transition state 
     * and return the movement to the caller. */
    t_seen[0] = t_seen[1] = 0;
    return rb;
#undef p_t
}

static struct timer button_timer;
static volatile uint8_t buttons, velocity;
static uint8_t rotary, rb;

void IRQ_rotary(void)
{
    if ((ff_cfg.rotary & ROT_typemask) != ROT_full)
        return;
    rotary = ((rotary << 2) | board_get_rotary()) & 15;
    rb = read_rotary(rotary) ?: rb;
}

static void set_rotary_exti(void)
{
    exti->imr &= ~board_rotary_exti_mask;
    board_rotary_exti_mask = 0;
    if ((ff_cfg.rotary & ROT_typemask) == ROT_full)
        board_setup_rotary_exti();
}

static void button_timer_fn(void *unused)
{
    const uint8_t rotary_reverse[4] = {
        [B_LEFT] = B_RIGHT, [B_RIGHT] = B_LEFT
    };

    static uint16_t cur_time, prev_time;
    static uint32_t _b[3]; /* 0 = left, 1 = right, 2 = select */
    uint8_t x, b = osd_buttons_rx;
    bool_t twobutton_rotary =
        (ff_cfg.twobutton_action & TWOBUTTON_mask) == TWOBUTTON_rotary;
    int i, twobutton_reverse = !!(ff_cfg.twobutton_action & TWOBUTTON_reverse);

    cur_time++;
    if ((uint16_t)(cur_time - prev_time) > 0x7fff)
        prev_time = cur_time - 0x7fff;
    velocity = 0;

    /* Check PA5 (USBFLT, active low). */
    if (gotek_enhanced() && !gpio_read_pin(gpioa, 5)) {
        /* Latch the error and disable USBENA. */
        cfg.usb_power_fault = TRUE;
        gpio_write_pin(gpioa, 4, HIGH);
    }

    /* We debounce the switches by waiting for them to be pressed continuously 
     * for 32 consecutive sample periods (32 * 2ms == 64ms) */
    x = ~board_get_buttons();
    for (i = 0; i < 3; i++) {
        _b[i] <<= 1;
        _b[i] |= x & 1;
        x >>= 1;
    }

    if (_b[twobutton_reverse] == 0)
        b |= twobutton_rotary ? B_LEFT|B_RIGHT : B_LEFT;

    if (_b[!twobutton_reverse] == 0)
        b |= twobutton_rotary ? B_SELECT : B_RIGHT;

    if (_b[2] == 0)
        b |= B_SELECT;

    rotary = ((rotary << 2) | board_get_rotary()) & 15;
    switch (ff_cfg.rotary & ROT_typemask) {

    case ROT_trackball: {
        static uint16_t count, thresh, dir;
        rb = rotary_reverse[(rotary ^ (rotary >> 2)) & 3];
        if (rb == 0) {
            /* Idle: Increase threshold, decay the counter. */
            thresh = min_t(int, thresh + BUTTON_SCAN_MS, 360);
            count = max_t(int, count - BUTTON_SCAN_MS, 0);
        } else if (rb != dir) {
            /* Change of direction: Put the brakes on. */
            dir = rb;
            count = rb = 0;
            thresh = 360;
        } else {
            /* Step in same direction: Increase count, decay the threshold. */
            count += 160;
            thresh = max_t(int, 0, thresh - 40);
            if (count >= thresh) {
                /* Count exceeds threshold: register a press. */
                count = 0;
            } else {
                /* Don't register a press yet. */
                rb = 0;
            }
        }
        break;
    }

    case ROT_buttons:
        rb = rotary_reverse[rotary & 3];
        break;

    case ROT_none:
        break;

    default: /* rotary encoder */ {
        rb = (ff_cfg.rotary & ROT_v2) ? v2_read_rotary(rotary)
            : (read_rotary(rotary) ?: rb);
        if (rb) {
            uint16_t delta = cur_time - prev_time;
            velocity = (BUTTON_SCAN_HZ/10)/(delta?:1);
            velocity = range_t(int, velocity, 0, 20);
            prev_time = cur_time;
        }
        break;
    }

    }
    if (ff_cfg.rotary & ROT_reverse)
        rb = rotary_reverse[rb];
    b |= rb;
    rb = 0;

    switch (display_type) {
    case DT_LCD_OLED:
        b = lcd_handle_backlight(b);
        break;
    case DT_LED_7SEG:
        b = led_handle_display(b);
        break;
    }

    /* Latch final button state and reset the timer. */
    buttons = b;
    timer_set(&button_timer, button_timer.deadline + time_ms(BUTTON_SCAN_MS));
}

static void canary_init(void)
{
    _irq_stackbottom[0] = _thread_stackbottom[0] = 0xdeadbeef;
}

static void canary_check(void)
{
    ASSERT(_irq_stackbottom[0] == 0xdeadbeef);
    ASSERT(_thread_stackbottom[0] == 0xdeadbeef);
}

static void fix_hxc_short_slot(struct short_slot *short_slot)
{
    char *dot;
    /* Get rid of trailing file extension. */
    short_slot->name[51] = '\0';
    if (((dot = strrchr(short_slot->name, '.')) != NULL)
        && !strcmp(dot+1, short_slot->type))
        *dot = '\0';
}

static void slot_from_short_slot(
    struct slot *slot, const struct short_slot *short_slot)
{
    memcpy(slot->name, short_slot->name, sizeof(short_slot->name));
    slot->name[sizeof(short_slot->name)] = '\0';
    memcpy(slot->type, short_slot->type, sizeof(short_slot->type));
    slot->type[sizeof(short_slot->type)] = '\0';
    slot->attributes = short_slot->attributes;
    slot->firstCluster = short_slot->firstCluster;
    slot->size = short_slot->size;
    slot->dir_ptr = NULL;
    slot->dir_sect = 0;
}

static void fatfs_to_short_slot(
    struct short_slot *slot, FIL *file, const char *name)
{
    char *dot;
    unsigned int i;

    slot->attributes = file->obj.attr;
    slot->firstCluster = file->obj.sclust;
    slot->size = file->obj.objsize;
    snprintf(slot->name, sizeof(slot->name), "%s", name);
    if ((dot = strrchr(slot->name, '.')) != NULL) {
        memcpy(slot->type, dot+1, sizeof(slot->type));
        for (i = 0; i < sizeof(slot->type); i++)
            slot->type[i] = tolower(slot->type[i]);
        *dot = '\0';
    } else {
        memset(slot->type, 0, sizeof(slot->type));
    }
}

void fatfs_from_slot(FIL *file, const struct slot *slot, BYTE mode)
{
    memset(file, 0, sizeof(*file));
    file->obj.fs = &fatfs;
    file->obj.id = fatfs.id;
    file->obj.attr = slot->attributes;
    file->obj.sclust = slot->firstCluster;
    file->obj.objsize = slot->size;
    file->flag = mode;
    file->dir_sect = slot->dir_sect;
    file->dir_ptr = slot->dir_ptr;
}

static void fatfs_to_slot(struct slot *slot, FIL *file, const char *name)
{
    char *dot;
    unsigned int i;

    slot->attributes = file->obj.attr;
    slot->firstCluster = file->obj.sclust;
    slot->size = file->obj.objsize;
    slot->dir_sect = file->dir_sect;
    slot->dir_ptr = file->dir_ptr;
    snprintf(slot->name, sizeof(slot->name), "%s", name);
    if ((dot = strrchr(slot->name, '.')) != NULL) {
        snprintf(slot->type, sizeof(slot->type), "%s", dot+1);
        for (i = 0; i < sizeof(slot->type); i++)
            slot->type[i] = tolower(slot->type[i]);
        *dot = '\0';
    } else {
        memset(slot->type, 0, sizeof(slot->type));
    }
}

bool_t get_img_cfg(struct slot *slot)
{
    if (!cfg.imgcfg.size)
        return FALSE;
    slot_from_short_slot(slot, &cfg.imgcfg);
    return TRUE;
}

static void dump_file(void)
{
    F_lseek(&fs->file, 0);
#if LEVEL == LEVEL_debug
    printk("[");
    do {
        F_read(&fs->file, fs->buf, sizeof(fs->buf), NULL);
        printk("%s", fs->buf);
    } while (!f_eof(&fs->file));
    printk("]\n");
    F_lseek(&fs->file, 0);
#endif
}

static bool_t native_dir_next(void)
{
    for (;;) {
        F_readdir(&fs->dp, &fs->fp);
        if (fs->fp.fname[0] == '\0')
            return FALSE;
        /* Skip dot files. */
        if (fs->fp.fname[0] == '.')
            continue;
        /* Skip hidden files/folders. */
        if (fs->fp.fattrib & AM_HID)
            continue;
        /* Allow folder navigation when LCD/OLED display is attached. */
        if ((fs->fp.fattrib & AM_DIR) && (display_type == DT_LCD_OLED)
            /* Skip FF/ in root folder */
            && ((cfg.depth != 0) || strcmp(fs->fp.fname, "FF"))
            /* Skip __MACOSX/ zip-file resource-fork folder */
            && strcmp(fs->fp.fname, "__MACOSX"))
            break;
        /* Allow valid image files. */
        if (image_valid(&fs->fp))
            break;
    }
    return TRUE;
}

int strcmp_lower(const char *s1, const char *s2)
{
    for (;;) {
        int diff = charset_key(*s1) - charset_key(*s2);
        if (diff || !*s1)
            return diff;
        s1++; s2++;
    }
    return 0;
}

/* Compares the names of two entries up to the dots of their extensions,
 * letter case aside. */
static int native_base_cmp(const struct native_dirent *da,
                           const struct native_dirent *db)
{
    unsigned int i;
    int diff;

    for (i = 0; (i < da->base_len) && (i < db->base_len); i++)
        if ((diff = charset_key(da->name[i])
             - charset_key(db->name[i])) != 0)
            return diff;
    return da->base_len - db->base_len;
}

/* Sorts by base name, then by extension: "GAME.DSK" before "GAME 2.DSK",
 * which a comparison of whole names would reverse. */
static int native_dir_cmp(const void *a, const void *b)
{
    const struct native_dirent *da = a;
    const struct native_dirent *db = b;
    if ((da->attr ^ db->attr) & AM_DIR) {
        switch (ff_cfg.sort_priority) {
        case SORTPRI_folders:
            return (da->attr & AM_DIR) ? -1 : 1;
        case SORTPRI_files:
            return (da->attr & AM_DIR) ? 1 : -1;
        }
    }
    return native_base_cmp(da, db)
        ?: strcmp_lower(da->name + da->base_len, db->name + db->base_len);
}

/* Returns -1 if not read & sorted. */
static int native_read_and_sort_dir(void)
{
    struct native_dirent **p_ent;
    struct native_dirent *ent = arena_alloc(0);
    char *start = arena_alloc(0);
    char *end = start + arena_avail();
    char *dot;
    int nr;

    if (ff_cfg.folder_sort == SORT_never)
        return -1;

    volume_cache_destroy();

    F_opendir(&fs->dp, "");
    p_ent = (struct native_dirent **)end;
    while (((char *)p_ent - (char *)ent)
           > (FF_MAX_LFN + 1 + sizeof(*ent) + sizeof(ent))) {
        if (!native_dir_next())
            goto complete;
        *--p_ent = ent;
        ASSERT((unsigned int)(fs->fp.dir_ptr - fatfs.win) < 512u);
        ent->dir_sect = fs->fp.dir_sect;
        ent->dir_off = fs->fp.dir_ptr - fatfs.win;
        ent->attr = fs->fp.fattrib;
        strcpy(ent->name, fs->fp.fname);
        /* A folder's name has no extension. */
        dot = (ent->attr & AM_DIR) ? NULL : strrchr(ent->name, '.');
        ent->base_len = dot ? dot - ent->name : strlen(ent->name);
        ent = (struct native_dirent *)(
            ((uintptr_t)ent + sizeof(*ent) + strlen(ent->name) + 1 + 3) & ~3);
    }

    if (ff_cfg.folder_sort == SORT_always)
        goto complete;

    volume_cache_init(start, end);
    cfg.sorted = NULL;
    return -1;

complete:
    nr = (struct native_dirent **)end - p_ent;

    qsort_p(p_ent, nr, native_dir_cmp);

    F_closedir(&fs->dp);
    image_log_hidden();

    volume_cache_init(ent, p_ent);
    cfg.sorted = p_ent;
    return nr;
}

static void update_slot_by_name(void)
{
    const char *name = cfg.slot.name;
    int len = strnlen(name, 256);
    int nr = ~0, max;

    if (cfg.sorted) {

        max = cfg.max_slot_nr;
        if (cfg.depth)
            max--;
        for (nr = 0; nr <= max; nr++)
            if (!strncmp(cfg.sorted[nr]->name, name, len))
                break;
        if (cfg.depth)
            nr++;

    }

    else if (!cfg.hxc_mode) {

        nr = cfg.depth ? 1 : 0;
        F_opendir(&fs->dp, "");
        while (native_dir_next() && strncmp(fs->fp.fname, name, len))
            nr++;
        F_closedir(&fs->dp);

    } else if (ff_cfg.nav_mode != NAVMODE_indexed) {

        struct _hxc{
            struct hxcsdfe_cfg cfg;
            struct v1_slot v1_slot;
            struct v2_slot v2_slot;
        } *hxc = (struct _hxc *)fs->buf;
        struct slot *slot = (struct slot *)hxc;
        
        slot_from_short_slot(slot, &cfg.hxcsdfe);
        fatfs_from_slot(&fs->file, slot, FA_READ);
        F_read(&fs->file, &hxc->cfg, sizeof(hxc->cfg), NULL);
        if (hxc->cfg.index_mode)
            goto out;
        for (nr = 1; nr <= cfg.max_slot_nr; nr++) {
            if (!slot_valid(nr))
                continue;
            switch (hxc->cfg.signature[9]-'0') {
            case 1:
                F_lseek(&fs->file, 1024 + nr*128);
                F_read(&fs->file, &hxc->v1_slot, sizeof(hxc->v1_slot), NULL);
                memcpy(&hxc->v2_slot.type, &hxc->v1_slot.name[8], 3);
                memcpy(&hxc->v2_slot.attributes, &hxc->v1_slot.attributes,
                       1+4+4+17);
                hxc->v2_slot.name[17] = '\0';
                break;
            case 2:
                F_lseek(&fs->file, hxc->cfg.slots_position*512
                    + nr*64*hxc->cfg.number_of_drive_per_slot);
                F_read(&fs->file, &hxc->v2_slot, sizeof(hxc->v2_slot), NULL);
                break;
            }
            fix_hxc_short_slot(&hxc->v2_slot);
            if (!strncmp(hxc->v2_slot.name, name,
                         min_t(int, len, sizeof(hxc->v2_slot.name))))
                break;
        }

    }

    set_slot_nr(nr);
out:
    cfg.dirty_slot_nr = TRUE;
}

/* Parse pinNN= config value. */
static uint8_t parse_pin_str(const char *s)
{
    uint8_t pin = 0;
    if (*s == 'n') {
        pin = PIN_invert;
        s++;
    }
    pin ^= !strcmp(s, "low") ? PIN_low
        : !strcmp(s, "high") ? PIN_high
        : !strcmp(s, "c") ? (PIN_invert | PIN_nc)
        : !strcmp(s, "rdy") ? PIN_rdy
        : !strcmp(s, "dens") ? PIN_dens
        : !strcmp(s, "chg") ? PIN_chg
        : PIN_auto;
    return pin;
}

/* The content row of display-order's item @c: its digit, or its row's
 * initial in either case; B, the blank row 7, and anything else blank. */
static unsigned int display_order_row(char c)
{
    static const char initials[] = "NSIDCZ";
    unsigned int i;

    if ((unsigned int)(c - '0') < 10)
        return (c - '0') & 7;
    for (i = 0; i < sizeof(initials) - 1; i++)
        if (initials[i] == (c & ~0x20))
            return i;
    return 7;
}

/* A display-order value: the order, and through @wide the rows that are
 * double width as well. */
static uint16_t parse_display_order(const char *p, uint8_t *wide)
{
    int sh = 0;
    uint16_t order = 0;
    unsigned int row;

#ifndef MINIMAL_UI
    *wide = 0;
#endif
    if (!strcmp(p, "default"))
        return DORD_default;

    while (p != NULL) {
        row = display_order_row(p[0]);
        order |= row << sh;
        if ((p[1] == 'd') || (p[1] == 'w'))
            order |= DORD_double << sh;
#ifndef MINIMAL_UI
        if (p[1] == 'w')
            *wide |= 1 << (sh / DORD_shift);
#endif
        sh += DORD_shift;
        if ((p = strchr(p, ',')) == NULL)
            break;
        p++;
    }

    if (sh < 16)
        order |= 0x7777 << sh;

    return order;
}

/* Ends the item that starts at @p at the next @sep, or at the end of the
 * list, and returns the start of the next item. */
static char *next_item(char *p, char sep)
{
    while (*p && (*p != sep))
        p++;
    if (*p)
        *p++ = '\0';
    return p;
}

static void read_ff_cfg(void)
{
    enum {
#define x(n,o,v) FFCFG_##o,
#include "ff_cfg_defaults.h"
#undef x
        FFCFG_nr
    };

    const static char ff_cfg_opts[] =
#define x(n,o,v) #n "\0"
#include "ff_cfg_defaults.h"
#undef x
        ;

    FRESULT fr;
    int option;
    bool_t yes;
    struct opts opts = {
        .file = &fs->file,
        .opts = ff_cfg_opts,
        .nr = FFCFG_nr,
        .arg = fs->buf,
        .argmax = sizeof(fs->buf)-1
    };

    fatfs.cdir = cfg.cfg_cdir;
    fr = F_try_open(&fs->file, "FF.CFG", FA_READ);
    if (fr)
        return;

    while ((option = get_next_opt(&opts)) != -1) {

        /* One comparison for all yes/no options, results in shorter code. */
        yes = !strcmp(opts.arg, "yes");

        switch (option) {

            /* DRIVE EMULATION */

        case FFCFG_interface: {
            const static uint8_t v[] = {
                FINTF_SHUGART, FINTF_IBMPC, FINTF_IBMPC_HDOUT, FINTF_JPPC,
                FINTF_JPPC_HDOUT, FINTF_JPPC_HDOUT, FINTF_AMIGA, FINTF_JC };
            ff_cfg.interface = v[word_index(
                opts.arg, "shugart\0ibmpc\0ibmpc-hdout\0jppc\0jppc-hdout\0"
                "akai-s950\0amiga\0")];
            break;
        }

        case FFCFG_host: {
            const static uint8_t v[] = {
                HOST_acorn, HOST_akai, HOST_casio, HOST_dec, HOST_ensoniq,
                HOST_fluke, HOST_gem, HOST_ibm_3174, HOST_memotech, HOST_msx,
                HOST_nascom, HOST_pc98, HOST_pc_dos, HOST_tandy_coco,
                HOST_ti99, HOST_uknc, HOST_unspecified };
            ff_cfg.host = v[word_index(
                opts.arg, "acorn\0akai\0casio\0dec\0ensoniq\0fluke\0gem\0"
                "ibm-3174\0memotech\0msx\0nascom\0pc98\0pc-dos\0"
                "tandy-coco\0ti99\0uknc\0")];
            break;
        }

        case FFCFG_pin02:
            ff_cfg.pin02 = parse_pin_str(opts.arg);
            break;

        case FFCFG_pin34:
            ff_cfg.pin34 = parse_pin_str(opts.arg);
            break;

        case FFCFG_write_protect:
            ff_cfg.write_protect = yes;
            break;

        case FFCFG_max_cyl:
            ff_cfg.max_cyl = strtol(opts.arg, NULL, 10);
            break;

        case FFCFG_side_select_glitch_filter:
            ff_cfg.side_select_glitch_filter = strtol(opts.arg, NULL, 10);
            break;

        case FFCFG_track_change:
            ff_cfg.track_change =
                !strcmp(opts.arg, "realtime") ? TRKCHG_realtime
                : TRKCHG_instant;
            break;

        case FFCFG_write_drain: {
            const static uint8_t v[] = {
                WDRAIN_realtime, WDRAIN_eot, WDRAIN_instant };
            ff_cfg.write_drain = v[word_index(opts.arg, "realtime\0eot\0")];
            break;
        }

        case FFCFG_index_suppression:
            ff_cfg.index_suppression = yes;
            break;

        case FFCFG_head_settle_ms:
            ff_cfg.head_settle_ms = strtol(opts.arg, NULL, 10);
            break;

        case FFCFG_motor_delay:
            ff_cfg.motor_delay =
                !strcmp(opts.arg, "ignore") ? MOTOR_ignore
                : (strtol(opts.arg, NULL, 10) + 9) / 10;
            break;

        case FFCFG_chgrst:
            ff_cfg.chgrst =
                !strncmp(opts.arg, "delay-", 6)
                  ? CHGRST_delay(strtol(opts.arg+6, NULL, 10))
                : !strcmp(opts.arg, "pa14") ? CHGRST_pa14
                : CHGRST_step;
            break;

            /* STARTUP / INITIALISATION */

        case FFCFG_ejected_on_startup:
            ff_cfg.ejected_on_startup = yes;
            break;

        case FFCFG_image_on_startup: {
            const static uint8_t v[] = { IMGS_static, IMGS_last, IMGS_init };
            ff_cfg.image_on_startup = v[word_index(opts.arg,
                                                   "static\0last\0")];
            break;
        }

        case FFCFG_display_probe_ms:
            ff_cfg.display_probe_ms = strtol(opts.arg, NULL, 10);
            break;

            /* IMAGE NAVIGATION */

        case FFCFG_autoselect_file_secs:
            ff_cfg.autoselect_file_secs = strtol(opts.arg, NULL, 10);
            break;

        case FFCFG_autoselect_folder_secs:
            ff_cfg.autoselect_folder_secs = strtol(opts.arg, NULL, 10);
            break;

        case FFCFG_folder_sort: {
            const static uint8_t v[] = { SORT_never, SORT_small, SORT_always };
            ff_cfg.folder_sort = v[word_index(opts.arg, "never\0small\0")];
            break;
        }

        case FFCFG_sort_priority: {
            const static uint8_t v[] = {
                SORTPRI_none, SORTPRI_files, SORTPRI_folders };
            ff_cfg.sort_priority = v[word_index(opts.arg, "none\0files\0")];
            break;
        }

        case FFCFG_short_name_codepage: {
            const static uint8_t v[] = {
                CODEPAGE_mik, CODEPAGE_437, CODEPAGE_850, CODEPAGE_852,
                CODEPAGE_866 };
            ff_cfg.short_name_codepage =
                v[word_index(opts.arg, "mik\0" "437\0" "850\0" "852\0")];
            break;
        }

        case FFCFG_detect_utf8_in_short_names:
            ff_cfg.detect_utf8_in_short_names = yes;
            break;

        case FFCFG_lcd_charset: {
            const static uint8_t v[] = {
                LCDCS_jap, LCDCS_eur, LCDCS_cyr,
                LCDCS_jap, LCDCS_eur, LCDCS_jap };
            ff_cfg.lcd_charset = v[word_index(
                opts.arg, "jap\0" "eur\0" "cyr\0" "a00\0" "a02\0")];
            break;
        }

        case FFCFG_nav_mode: {
            const static uint8_t v[] = {
                NAVMODE_native, NAVMODE_indexed, NAVMODE_default };
            ff_cfg.nav_mode = v[word_index(opts.arg, "native\0indexed\0")];
            break;
        }

        case FFCFG_nav_loop:
            ff_cfg.nav_loop = yes;
            break;

        case FFCFG_twobutton_action: {
            char *p, *q;
            ff_cfg.twobutton_action = TWOBUTTON_zero;
            for (p = opts.arg; *p != '\0'; p = q) {
                q = next_item(p, ',');
                if (!strcmp(p, "reverse")) {
                    ff_cfg.twobutton_action |= TWOBUTTON_reverse;
                } else {
                    const static uint8_t v[] = {
                        TWOBUTTON_rotary, TWOBUTTON_rotary_fast,
                        TWOBUTTON_eject, TWOBUTTON_htu, TWOBUTTON_zero };
                    ff_cfg.twobutton_action &= TWOBUTTON_reverse;
                    ff_cfg.twobutton_action |= v[word_index(
                        p, "rotary\0rotary-fast\0eject\0htu\0")];
                }
            }
            break;
        }

        case FFCFG_rotary: {
            char *p, *q;
            ff_cfg.rotary = ROT_full;
            for (p = opts.arg; *p != '\0'; p = q) {
                q = next_item(p, ',');
                if (!strcmp(p, "reverse")) {
                    ff_cfg.rotary |= ROT_reverse;
                } else if (!strcmp(p, "v2")) {
                    ff_cfg.rotary |= ROT_v2;
                } else {
                    const static uint8_t v[] = {
                        ROT_quarter, ROT_half, ROT_trackball, ROT_buttons,
                        ROT_none, ROT_full };
                    ff_cfg.rotary &= ~ROT_typemask;
                    ff_cfg.rotary |= v[word_index(
                        p, "quarter\0half\0trackball\0buttons\0none\0")];
                }
            }
            break;
        }

        case FFCFG_indexed_prefix:
            memset(ff_cfg.indexed_prefix, 0,
                   sizeof(ff_cfg.indexed_prefix));
            snprintf(ff_cfg.indexed_prefix,
                     sizeof(ff_cfg.indexed_prefix),
                     "%s", opts.arg);
            break;

            /* DISPLAY */

        case FFCFG_display_type: {
            char *p, *q, *r;
            ff_cfg.display_type = DISPLAY_auto;
            for (p = opts.arg; *p != '\0'; p = q) {
                q = next_item(p, '-');
                if (!strcmp(p, "lcd")) {
                    ff_cfg.display_type = DISPLAY_lcd;
                } else if (!strcmp(p, "oled")) {
                    ff_cfg.display_type = DISPLAY_oled;
                } else if ((r = strchr(p, 'x')) != NULL) {
                    unsigned int w, h;
                    *r++ = '\0';
                    w = strtol(p, NULL, 10);
                    h = strtol(r, NULL, 10);
                    if (ff_cfg.display_type & DISPLAY_oled) {
                        if (h == 64)
                            ff_cfg.display_type |= DISPLAY_oled_64;
                    } else if (ff_cfg.display_type & DISPLAY_lcd) {
                        ff_cfg.display_type |= DISPLAY_lcd_columns(w);
                        ff_cfg.display_type |= DISPLAY_lcd_rows(h);
                    }
                } else if (ff_cfg.display_type & DISPLAY_oled) {
                    if (!strcmp(p, "rotate")) {
                        ff_cfg.display_type |= DISPLAY_rotate;
                    } else if (!strncmp(p, "narrow", 6)) {
                        ff_cfg.display_type |=
                            (p[6] == 'e') ? DISPLAY_narrower : DISPLAY_narrow;
                    } else if (!strcmp(p, "inverse")) {
                        ff_cfg.display_type |= DISPLAY_inverse;
                    } else if (!strcmp(p, "ztech")) {
                        ff_cfg.display_type |= DISPLAY_ztech;
                    } else if (!strcmp(p, "slow")) {
                        ff_cfg.display_type |= DISPLAY_slow;
                    } else if (!strcmp(p, "hflip")) {
                        ff_cfg.display_type |= DISPLAY_hflip;
                    }
                }
            }
            break;
        }

        case FFCFG_oled_font:
            ff_cfg.oled_font =
                !strcmp(opts.arg, "6x16") ? FONT_6x16
                : !strcmp(opts.arg, "7x8") ? FONT_7x8
                : !strcmp(opts.arg, "8x8") ? FONT_8x8
                : FONT_8x16;
            break;

        case FFCFG_oled_contrast:
            ff_cfg.oled_contrast = strtol(opts.arg, NULL, 10);
            break;

        case FFCFG_display_order: {
            uint8_t wide;

            ff_cfg.display_order = parse_display_order(opts.arg, &wide);
#ifndef MINIMAL_UI
            ff_cfg.display_order_wide = wide;
#endif
            break;
        }

        case FFCFG_selector_display_order: {
            uint8_t wide;

            ff_cfg.selector_display_order = parse_display_order(opts.arg, &wide);
#ifndef MINIMAL_UI
            ff_cfg.selector_display_order_wide = wide;
#endif
            break;
        }

        case FFCFG_osd_display_order: {
            uint8_t wide; /* FF OSD draws no row wide */
            ff_cfg.osd_display_order = parse_display_order(opts.arg, &wide);
            break;
        }

        case FFCFG_osd_columns:
            ff_cfg.osd_columns = strtol(opts.arg, NULL, 10);
            break;

        case FFCFG_display_off_secs:
            ff_cfg.display_off_secs = strtol(opts.arg, NULL, 10);
            cfg.ffcfg_has_display_off_secs = TRUE;
            break;

        case FFCFG_display_on_activity: {
            const static uint8_t v[] = { DISPON_no, DISPON_sel, DISPON_yes };
            ff_cfg.display_on_activity = v[word_index(opts.arg,
                                                      "no\0sel\0")];
            break;
        }

        case FFCFG_show_tracks_short:
            ff_cfg.show_tracks_short = yes;
            break;

        case FFCFG_show_slot_count:
            ff_cfg.show_slot_count = yes;
            break;

        case FFCFG_show_filename_ext:
            ff_cfg.show_filename_ext =
                yes ? SHOWEXT_yes
                : !strcmp(opts.arg, "auto") ? SHOWEXT_auto
                : SHOWEXT_no;
            break;

#ifndef MINIMAL_UI
        case FFCFG_show_dir_slash:
            ff_cfg.show_dir_slash = yes;
            break;
#endif

        case FFCFG_display_scroll_rate:
            ff_cfg.display_scroll_rate = strtol(opts.arg, NULL, 10);
            if (ff_cfg.display_scroll_rate < 100)
                ff_cfg.display_scroll_rate = 100;
            cfg.ffcfg_has_display_scroll_rate = TRUE;
            break;

#ifndef MINIMAL_UI
        case FFCFG_display_scroll_by_pixel:
            ff_cfg.display_scroll_by_pixel = yes;
            break;
#endif
#ifndef MINIMAL_UI
        case FFCFG_display_error_wide:
            ff_cfg.display_error_wide = yes;
            break;
#endif

        case FFCFG_display_scroll_pause:
            ff_cfg.display_scroll_pause = strtol(opts.arg, NULL, 10);
            break;

        case FFCFG_nav_scroll_rate:
            ff_cfg.nav_scroll_rate = strtol(opts.arg, NULL, 10);
            break;

        case FFCFG_nav_scroll_pause:
            ff_cfg.nav_scroll_pause = strtol(opts.arg, NULL, 10);
            break;

            /* HFE OVERRIDES */

        case FFCFG_hfe_step:
            ff_cfg.hfe_step = strtol(opts.arg, NULL, 10);
            break;

        case FFCFG_hfe_rpm:
            ff_cfg.hfe_rpm = strtol(opts.arg, NULL, 10);
            break;

            /* MISCELLANEOUS */

        case FFCFG_step_volume: {
            int volume = strtol(opts.arg, NULL, 10);
            if (volume <= 0) volume = 0;
            if (volume >= 20) volume = 20;
            ff_cfg.step_volume = volume;
            cfg.ffcfg_has_step_volume = TRUE;
            break;
        }

        case FFCFG_notify_volume: {
            char *p, *q;
            ff_cfg.notify_volume = 0;
            for (p = opts.arg; *p != '\0'; p = q) {
                q = next_item(p, ',');
                if (!strcmp(p, "slotnr")) {
                    ff_cfg.notify_volume |= NOTIFY_slotnr;
                } else {
                    ff_cfg.notify_volume &= ~NOTIFY_volume_mask;
                    ff_cfg.notify_volume |= strtol(p, NULL, 10)
                        & NOTIFY_volume_mask;
                }
            }
            break;
        }

        case FFCFG_da_report_version:
            memset(ff_cfg.da_report_version, 0,
                   sizeof(ff_cfg.da_report_version));
            snprintf(ff_cfg.da_report_version,
                     sizeof(ff_cfg.da_report_version),
                     "%s", opts.arg);
            break;

        case FFCFG_extend_image:
            ff_cfg.extend_image = yes;
            break;

        }
    }

    F_close(&fs->file);

    flash_ff_cfg_update(fs->buf);
}

static void process_ff_cfg_opts(const struct ff_cfg *old)
{
    /* chgrst, motor-delay: Reset EXTI handlers. */
    if ((ff_cfg.motor_delay != old->motor_delay)
        || (ff_cfg.chgrst != old->chgrst)) {
        exti->imr &= ~motor_chgrst_exti_mask;
        motor_chgrst_exti_mask = 0;
    }

    /* rotary, chgrst, motor-delay: Inform the rotary-encoder subsystem. 
     * It is harmless to reset rotary EXTI handlers unconditionally. */
    set_rotary_exti();

    /* interface, pin02, pin34, chgrst, motor-delay: Inform the floppy
     * subsystem.  */
    if ((ff_cfg.interface != old->interface)
        || (ff_cfg.pin02 != old->pin02)
        || (ff_cfg.pin34 != old->pin34)
        || (ff_cfg.motor_delay != old->motor_delay)
        || (ff_cfg.chgrst != old->chgrst)) {
        floppy_set_fintf_mode();
        motor_chgrst_setup_exti();
    }

    /* max-cyl: Inform the floppy subsystem. */
    if (ff_cfg.max_cyl != old->max_cyl)
        floppy_set_max_cyl();

    /* ejected-on-startup: Set the ejected state appropriately. */
    if (ff_cfg.ejected_on_startup)
        cfg.ejected = TRUE;

    /* oled-font, display-type, lcd-charset: Reinitialise the display
     * subsystem. */
    if ((ff_cfg.oled_font != old->oled_font)
        || (ff_cfg.oled_contrast != old->oled_contrast)
        || (ff_cfg.display_type != old->display_type)
        || (ff_cfg.lcd_charset != old->lcd_charset))
        system_reset(); /* hit it with a hammer */
}

/* Set from the main menu: the Flash configuration area is written to
 * FLASH.DMP when a drive is next mounted. */
static bool_t is_dump_flash_cfg_needed;

/* Writes FLASH.DMP into the folder of FF.CFG, as Flash is before FF.CFG
 * can change it, if the main menu asked for it. */
static void dump_flash_cfg(void)
{
    if (!is_dump_flash_cfg_needed)
        return;
    is_dump_flash_cfg_needed = FALSE;
    F_open(&fs->file, "FLASH.DMP", FA_CREATE_ALWAYS|FA_WRITE);
    F_write(&fs->file, flash_ff_cfg_area(), FLASH_PAGE_SIZE, NULL);
    F_close(&fs->file);
}

static void cfg_init(void)
{
    struct ff_cfg old_ff_cfg = ff_cfg;
    struct hxcsdfe_cfg *hxc_cfg;
    unsigned int sofar;
    char *p;
    FRESULT fr;

    memset(&cfg.clipboard, 0, sizeof(cfg.clipboard));
    cfg.dirty_slot_nr = FALSE;
    cfg.dirty_slot_name = FALSE;
    cfg.hxc_mode = FALSE;
    cfg.ima_ej_flag = FALSE;
    cfg.slot_nr = cfg.depth = 0;
    cfg.cur_cdir = fatfs.cdir;

    fr = f_chdir("FF");
    cfg.cfg_cdir = fatfs.cdir;

    dump_flash_cfg();

    memset(&cfg.imgcfg, 0, sizeof(cfg.imgcfg));
    fr = F_try_open(&fs->file, "IMG.CFG", FA_READ);
    if (!fr) {
        fatfs_to_short_slot(&cfg.imgcfg, &fs->file, "IMG.CFG");
        F_close(&fs->file);
    }

    read_ff_cfg();
    process_ff_cfg_opts(&old_ff_cfg);

    switch (ff_cfg.nav_mode) {
    case NAVMODE_native:
        goto native_mode;
    case NAVMODE_indexed:
        cfg.hxc_mode = TRUE;
        goto out;
    default:
        break;
    }

    /* Probe for HxC compatibility mode. */
    fatfs.cdir = cfg.cur_cdir;
    fr = F_try_open(&fs->file, "HXCSDFE.CFG", FA_READ|FA_WRITE);
    if (fr)
        goto native_mode;
    fatfs_to_short_slot(&cfg.hxcsdfe, &fs->file, "HXCSDFE.CFG");
    hxc_cfg = (struct hxcsdfe_cfg *)fs->buf;
    F_read(&fs->file, hxc_cfg, sizeof(*hxc_cfg), NULL);
    if (hxc_cfg->startup_mode & HXCSTARTUP_slot0) {
        /* Startup mode: slot 0. */
        hxc_cfg->slot_index = hxc_cfg->cur_slot_number = 0;
        F_lseek(&fs->file, 0);
        F_write(&fs->file, hxc_cfg, sizeof(*hxc_cfg), NULL);
    }
    if (hxc_cfg->startup_mode & HXCSTARTUP_ejected) {
        /* Startup mode: eject. */
        cfg.ejected = TRUE;
    }
    hxc_cfg = NULL;
    F_close(&fs->file);

    /* Slot 0 is a dummy image unless AUTOBOOT.HFE exists. */
    memset(&cfg.autoboot, 0, sizeof(cfg.autoboot));
    snprintf(cfg.autoboot.name, sizeof(cfg.autoboot.name), "(Empty)");
    cfg.autoboot.firstCluster = ~0u; /* flag to dummy_open() */

    fr = F_try_open(&fs->file, "AUTOBOOT.HFE", FA_READ);
    if (!fr) {
        fatfs_to_short_slot(&cfg.autoboot, &fs->file, "AUTOBOOT.HFE");
        cfg.autoboot.attributes |= AM_RDO; /* default read-only */
        F_close(&fs->file);
    }

    cfg.hxc_mode = TRUE;
    goto out;

native_mode:
    /* Native mode (direct navigation). */
    fatfs.cdir = cfg.cfg_cdir;

    sofar = 0;
    if (ff_cfg.image_on_startup == IMGS_static) {
        fr = F_try_open(&fs->file, init_image_a, FA_READ);
        if (!fr) {
            sofar = min_t(unsigned int, f_size(&fs->file), sizeof(fs->buf));
            F_read(&fs->file, fs->buf, sofar, NULL);
            F_close(&fs->file);
        }
    }

    F_open(&fs->file, image_a, FA_READ | FA_WRITE | FA_OPEN_ALWAYS);

    if (ff_cfg.image_on_startup != IMGS_last) {
        F_lseek(&fs->file, 0);
        F_truncate(&fs->file);
        F_write(&fs->file, fs->buf, sofar, NULL);
        F_lseek(&fs->file, 0);
    }

    /* Process IMAGE_A.CFG file. */
    sofar = 0; /* bytes consumed so far */
    fatfs.cdir = cfg.cur_cdir;
    display_write_dir("/");
    for (;;) {
        int nr;
        bool_t ok;
        /* Read next pathname section, search for its terminating slash. */
        F_read(&fs->file, fs->buf, sizeof(fs->buf), NULL);
        fs->buf[sizeof(fs->buf)-1] = '\0';
        for (p = fs->buf; *p && (*p != '/'); p++)
            continue;
        /* No terminating slash: we're done. */
        if ((p == fs->buf) || !*p)
            break;
        /* Terminate the name section, push curdir onto stack, then chdir. */
        *p++ = '\0';
        printk("%u:D: '%s'\n", cfg.depth, fs->buf);
        display_write_dir(fs->buf);
        if (cfg.depth == ARRAY_SIZE(cfg.stack))
            F_die(FR_PATH_TOO_DEEP);
        /* Find slot nr, and stack it */
        if ((nr = native_read_and_sort_dir()) != -1) {
            while (--nr >= 0)
                if (!strcmp(cfg.sorted[nr]->name, fs->buf))
                    break;
            ok = (nr >= 0);
            cfg.sorted = NULL;
        } else {
            F_opendir(&fs->dp, "");
            while ((ok = native_dir_next()) && strcmp(fs->fp.fname, fs->buf))
                nr++;
            F_closedir(&fs->dp);
        }
        if (!ok)
            goto clear_image_a;
        nr += cfg.depth ? 1 : 0;
        cfg.stack[cfg.depth].slot = nr;
        cfg.stack[cfg.depth++].cdir = fatfs.cdir;
        fr = f_chdir(fs->buf);
        if (fr)
            goto clear_image_a;
        /* Seek on to next pathname section. */
        sofar += p - fs->buf;
        F_lseek(&fs->file, sofar);
    }
    if (cfg.depth != 0) {
        /* No subfolder support on LED display. */
        if (display_type != DT_LCD_OLED)
            goto clear_image_a; /* no subfolder support on LED display */
        /* Skip '..' entry. */
        cfg.slot_nr = 1;
    }
    while ((p != fs->buf) && isspace(p[-1]))
        *--p = '\0'; /* Strip trailing whitespace */
    if (((p - fs->buf) >= 3) && !strcmp(p-3, "\\EJ")) {
        /* Eject flag "\\EJ" is found. Act on it and then skip over it. */
        cfg.ejected = TRUE;
        cfg.ima_ej_flag = TRUE;
        p -= 3;
        *p = '\0';
    }
    if (p != fs->buf) {
        /* If there was a non-empty non-terminated pathname section, it 
         * must be the name of the currently-selected image file. */
        bool_t ok;
        int i, nr;
        printk("%u:F: '%s' %s\n", cfg.depth, fs->buf,
               cfg.ima_ej_flag ? "(EJ)" : "");
        native_get_slot_map(TRUE);
        cfg.slot_nr = cfg.depth ? 1 : 0;
        if (cfg.sorted) {
            nr = cfg.max_slot_nr + 1 - cfg.slot_nr;
            for (i = 0; i < nr; i++)
                if (!strcmp(cfg.sorted[i]->name, fs->buf))
                    break;
            ok = (i < nr);
            cfg.slot_nr += i;
        } else {
            F_opendir(&fs->dp, "");
            while ((ok = native_dir_next()) && strcmp(fs->fp.fname, fs->buf))
                cfg.slot_nr++;
            F_closedir(&fs->dp);
        }
        if (!ok)
            goto clear_image_a;
    }
    F_close(&fs->file);
    cfg.cur_cdir = fatfs.cdir;

out:
    printk("Mode: %s\n", cfg.hxc_mode ? "HxC" : "Native");
    fatfs.cdir = cfg.cur_cdir;
    return;

clear_image_a:
    /* Error! Clear the IMAGE_A.CFG file. */
    printk("Bad IMAGE_A.CFG: clearing\n");
    F_lseek(&fs->file, 0);
    display_write_dir("/");
    F_truncate(&fs->file);
    F_close(&fs->file);
    cfg.slot_nr = cfg.depth = 0;
    cfg.ima_ej_flag = FALSE;
    cfg.sorted = NULL;
    goto out;
}

static void native_get_slot_map(bool_t sorted_only)
{
    int i;

    /* Populate slot_map[]. */
    memset(&cfg.slot_map, 0xff, sizeof(cfg.slot_map));
    cfg.max_slot_nr = cfg.depth ? 1 : 0;

    if ((i = native_read_and_sort_dir()) != -1) {
        cfg.max_slot_nr += i;
    } else {
        if (sorted_only)
            return;
        F_opendir(&fs->dp, "");
        while (native_dir_next())
            cfg.max_slot_nr++;
        F_closedir(&fs->dp);
        image_log_hidden();
    }

    /* Adjust max_slot_nr. Must be at least one 'slot'. */
    if (!cfg.max_slot_nr)
        F_die(FR_NO_DIRENTS);
    cfg.max_slot_nr--;

    /* Select last disk_index if not greater than available slots. */
    cfg.slot_nr = (cfg.slot_nr <= cfg.max_slot_nr) ? cfg.slot_nr : 0;
}

#define CFG_KEEP_SLOT_NR  0 /* Do not re-read slot number from config */
#define CFG_READ_SLOT_NR  1 /* Read slot number afresh from config */
#define CFG_WRITE_SLOT_NR 2 /* Write new slot number to config */

static void native_update(uint8_t slot_mode)
{
    int i;

    if ((slot_mode == CFG_READ_SLOT_NR) && !cfg.sorted)
        native_get_slot_map(FALSE);

    if (slot_mode == CFG_WRITE_SLOT_NR) {
        char *p, *q;
        fatfs.cdir = cfg.cfg_cdir;
        F_open(&fs->file, image_a, FA_READ|FA_WRITE);
        printk("Before: "); dump_file();
        /* Read final section of the file. */
        if (f_size(&fs->file) > sizeof(fs->buf))
            F_lseek(&fs->file, f_size(&fs->file) - sizeof(fs->buf));
        F_read(&fs->file, fs->buf, sizeof(fs->buf), NULL);
        F_lseek(&fs->file, (f_size(&fs->file) > sizeof(fs->buf)
                            ? f_size(&fs->file) - sizeof(fs->buf) : 0));
        /* Find end of last subfolder name, if any. */
        if ((p = strrchr(fs->buf, '/')) != NULL) {
            /* Found: seek to after the trailing '/'. */
            F_lseek(&fs->file, f_tell(&fs->file) + (p+1 - fs->buf));
        } else {
            /* No subfolder: we overwrite the entire file. */
            F_lseek(&fs->file, 0);
        }
        if (cfg.slot.attributes & AM_DIR) {
            if (!strcmp(fs->fp.fname, "..")) {
                /* Strip back to next '/' */
                if (!p) F_die(FR_BAD_IMAGECFG); /* must exist */
                *p = '\0';
                if ((q = strrchr(fs->buf, '/')) != NULL) {
                    /* We need to find the next preceding '/' so we can update 
                     * multi-row LCD/OLED display with subfolder info. */
                    long sz, pos = f_tell(&fs->file) - (p-q);
                    /* pos-1 = offset of end of subfolder name. */
                    sz = min_t(long, pos-1, sizeof(fs->buf));
                    F_lseek(&fs->file, pos-1-sz);
                    F_read(&fs->file, fs->buf, sz, NULL);
                    fs->buf[sz] = '\0';
                    /* q = pointer to '/' preceding the subfolder name. */
                    q = strrchr(fs->buf, '/');
                    display_write_dir(q ? q+1 : fs->buf);
                    F_lseek(&fs->file, pos);
                } else {
                    F_lseek(&fs->file, 0);
                    display_write_dir("/");
                }
            } else {
                /* Add name plus '/' */
                F_write(&fs->file, fs->fp.fname,
                        strnlen(fs->fp.fname, sizeof(fs->fp.fname)), NULL);
                F_write(&fs->file, "/", 1, NULL);
                display_write_dir(fs->fp.fname);
            }
        } else {
            /* Add name */
            F_write(&fs->file, fs->fp.fname,
                    strnlen(fs->fp.fname, sizeof(fs->fp.fname)), NULL);
        }
        F_truncate(&fs->file);
        printk("After: "); dump_file();
        F_close(&fs->file);
        fatfs.cdir = cfg.cur_cdir;
        cfg.ima_ej_flag = FALSE;
    }
    
    /* Populate current slot. */
    if ((i = cfg.depth ? 1 : 0) > cfg.slot_nr) {
        /* Must be the ".." folder. */
        snprintf(fs->fp.fname, sizeof(fs->fp.fname), "..");
        fs->fp.fattrib = AM_DIR;
        goto is_dir;
    }

    if (cfg.sorted) {

        struct native_dirent *ent = cfg.sorted[cfg.slot_nr-i];
        snprintf(fs->fp.fname, sizeof(fs->fp.fname), "%s", ent->name);
        fs->file.obj.fs = &fatfs;
        fs->file.dir_sect = ent->dir_sect;
        fs->file.dir_ptr = fatfs.win + ent->dir_off;
        flashfloppy_fill_fileinfo(&fs->file);
        fs->fp.fattrib = fs->file.obj.attr;
        if (fs->file.obj.attr & AM_DIR)
            goto is_dir;
        fatfs_to_slot(&cfg.slot, &fs->file, fs->fp.fname);

    } else {

        F_opendir(&fs->dp, "");
        while (native_dir_next()) {
            if (i >= cfg.slot_nr)
                break;
            i++;
        }
        F_closedir(&fs->dp);
        if (fs->fp.fattrib & AM_DIR) {
        is_dir:
            /* Leave the full pathname cached in fs->fp. */
            cfg.slot.attributes = fs->fp.fattrib;
            {
                const char *fmt = "[%s]";
#ifndef MINIMAL_UI
                if (ff_cfg.show_dir_slash)
                    fmt = "/%s";
#endif
                snprintf(cfg.slot.name, sizeof(cfg.slot.name), fmt,
                         fs->fp.fname);
            }
        } else {
            F_open(&fs->file, fs->fp.fname, FA_READ);
            fs->file.obj.attr = fs->fp.fattrib;
            fatfs_to_slot(&cfg.slot, &fs->file, fs->fp.fname);
            F_close(&fs->file);
        }

    }
}

static void ima_mark_ejected(bool_t ej)
{
    if (cfg.hxc_mode || (cfg.ima_ej_flag == ej))
        return;

    fatfs.cdir = cfg.cfg_cdir;
    F_open(&fs->file, image_a, FA_READ|FA_WRITE);
    printk("Before: "); dump_file();
    if (ej) {
        F_lseek(&fs->file, f_size(&fs->file));
        F_write(&fs->file, "\\EJ", 3, NULL);
    } else {
        F_lseek(&fs->file, max_t(int, f_size(&fs->file)-3, 0));
        F_truncate(&fs->file);
    }
    printk("After: "); dump_file();
    F_close(&fs->file);
    fatfs.cdir = cfg.cur_cdir;
    cfg.ima_ej_flag = ej;
}

static void hxc_cfg_update(uint8_t slot_mode)
{
    struct _hxc {
        struct hxcsdfe_cfg cfg;
        struct v1_slot v1_slot;
        struct v2_slot v2_slot;
    } *hxc = (struct _hxc *)fs->buf;
    BYTE mode = FA_READ;
    int i;

    if (slot_mode == CFG_WRITE_SLOT_NR)
        mode |= FA_WRITE;

    if (ff_cfg.nav_mode == NAVMODE_indexed) {
        FRESULT fr;
        char slot[10];
        hxc->cfg.index_mode = TRUE;
        fatfs.cdir = cfg.cfg_cdir;
        switch (slot_mode) {
        case CFG_READ_SLOT_NR:
            cfg.slot_nr = 0;
            if (ff_cfg.image_on_startup == IMGS_init)
                break;
            if ((fr = F_try_open(&fs->file, image_a, FA_READ)) != FR_OK)
                break;
            F_read(&fs->file, slot, sizeof(slot), NULL);
            F_close(&fs->file);
            slot[sizeof(slot)-1] = '\0';
            cfg.slot_nr = strtol(slot, NULL, 10);
            break;
        case CFG_WRITE_SLOT_NR:
            if (ff_cfg.image_on_startup != IMGS_last)
                break;
            snprintf(slot, sizeof(slot), "%u", cfg.slot_nr);
            F_open(&fs->file, image_a, FA_WRITE | FA_OPEN_ALWAYS);
            F_write(&fs->file, slot, strnlen(slot, sizeof(slot)), NULL);
            F_truncate(&fs->file);
            F_close(&fs->file);
            break;
        }
        fatfs.cdir = cfg.cur_cdir;
        goto indexed_mode;
    }

    slot_from_short_slot(&cfg.slot, &cfg.hxcsdfe);
    fatfs_from_slot(&fs->file, &cfg.slot, mode);
    F_read(&fs->file, &hxc->cfg, sizeof(hxc->cfg), NULL);
    if (strncmp("HXCFECFGV", hxc->cfg.signature, 9))
        goto bad_signature;

    if (slot_mode == CFG_READ_SLOT_NR) {
        /* buzzer_step_duration seems to range 0xFF-0xD8. */
        if (!cfg.ffcfg_has_step_volume)
            ff_cfg.step_volume = hxc->cfg.step_sound
                ? (0x100 - hxc->cfg.buzzer_step_duration) / 2 : 0;
        if (!cfg.ffcfg_has_display_off_secs)
            ff_cfg.display_off_secs = hxc->cfg.back_light_tmr;
        /* Interpret HxC scroll speed as updates per minute. */
        if (!cfg.ffcfg_has_display_scroll_rate && hxc->cfg.lcd_scroll_speed)
            ff_cfg.display_scroll_rate = 60000u / hxc->cfg.lcd_scroll_speed;
    }

    switch (hxc->cfg.signature[9]-'0') {

    case 1: {
        if (slot_mode != CFG_READ_SLOT_NR) {
            /* Keep the already-configured slot number. */
            hxc->cfg.slot_index = cfg.slot_nr;
            if (slot_mode == CFG_WRITE_SLOT_NR) {
                /* Update the config file with new slot number. */
                F_lseek(&fs->file, 0);
                F_write(&fs->file, &hxc->cfg, sizeof(hxc->cfg), NULL);
            }
        }
        cfg.slot_nr = hxc->cfg.slot_index;
        if (hxc->cfg.index_mode)
            break;
        /* Slot mode: initialise slot map and current slot. */
        if (slot_mode == CFG_READ_SLOT_NR) {
            cfg.max_slot_nr = hxc->cfg.number_of_slot - 1;
            memset(&cfg.slot_map, 0xff, sizeof(cfg.slot_map));
        }
        /* Slot mode: read current slot file info. */
        if (cfg.slot_nr == 0) {
            slot_from_short_slot(&cfg.slot, &cfg.autoboot);
        } else {
            F_lseek(&fs->file, 1024 + cfg.slot_nr*128);
            F_read(&fs->file, &hxc->v1_slot, sizeof(hxc->v1_slot), NULL);
            memcpy(&hxc->v2_slot.type, &hxc->v1_slot.name[8], 3);
            memcpy(&hxc->v2_slot.attributes, &hxc->v1_slot.attributes,
                   1+4+4+17);
            hxc->v2_slot.name[17] = '\0';
            fix_hxc_short_slot(&hxc->v2_slot);
            slot_from_short_slot(&cfg.slot, &hxc->v2_slot);
        }
        break;
    }

    case 2:
        if (slot_mode != CFG_READ_SLOT_NR) {
            hxc->cfg.cur_slot_number = cfg.slot_nr;
            if (slot_mode == CFG_WRITE_SLOT_NR) {
                F_lseek(&fs->file, 0);
                F_write(&fs->file, &hxc->cfg, sizeof(hxc->cfg), NULL);
            }
        }
        cfg.slot_nr = hxc->cfg.cur_slot_number;
        if (hxc->cfg.index_mode)
            break;
        /* Slot mode: initialise slot map and current slot. */
        if (slot_mode == CFG_READ_SLOT_NR) {
            cfg.max_slot_nr = hxc->cfg.max_slot_number - 1;
            F_lseek(&fs->file, hxc->cfg.slots_map_position*512);
            F_read(&fs->file, &cfg.slot_map, sizeof(cfg.slot_map), NULL);
            cfg.slot_map[0] |= 0x80; /* slot 0 always available */
            /* Find true max_slot_nr: */
            while (!slot_valid(cfg.max_slot_nr))
                cfg.max_slot_nr--;
        }
        /* Slot mode: read current slot file info. */
        if (cfg.slot_nr == 0) {
            slot_from_short_slot(&cfg.slot, &cfg.autoboot);
        } else if (slot_valid(cfg.slot_nr)) {
            F_lseek(&fs->file, hxc->cfg.slots_position*512
                    + cfg.slot_nr*64*hxc->cfg.number_of_drive_per_slot);
            F_read(&fs->file, &hxc->v2_slot, sizeof(hxc->v2_slot), NULL);
            fix_hxc_short_slot(&hxc->v2_slot);
            slot_from_short_slot(&cfg.slot, &hxc->v2_slot);
        } else {
            memset(&cfg.slot, 0, sizeof(cfg.slot));
        }
        break;

    default:
    bad_signature:
        hxc->cfg.signature[15] = '\0';
        printk("Bad signature '%s'\n", hxc->cfg.signature);
        F_die(FR_BAD_HXCSDFE);

    }

    F_close(&fs->file);

indexed_mode:
    if (hxc->cfg.index_mode) {

        char name[16];

        /* Index mode: populate slot_map[]. */
        if (slot_mode == CFG_READ_SLOT_NR) {
            memset(&cfg.slot_map, 0, sizeof(cfg.slot_map));
            cfg.max_slot_nr = 0;
            snprintf(name, sizeof(name), "%s*.*", ff_cfg.indexed_prefix);
            for (F_findfirst(&fs->dp, &fs->fp, "", name);
                 fs->fp.fname[0] != '\0';
                 F_findnext(&fs->dp, &fs->fp)) {
                const char *p = fs->fp.fname
                    + strnlen(ff_cfg.indexed_prefix,
                            sizeof(ff_cfg.indexed_prefix));
                unsigned int idx = 0;
                /* Skip directories. */
                if (fs->fp.fattrib & AM_DIR)
                    continue;
                /* Parse 4-digit index number. */
                for (i = 0; i < 4; i++) {
                    if ((*p < '0') || (*p > '9'))
                        break;
                    idx *= 10;
                    idx += *p++ - '0';
                }
                /* Expect a 4-digit number range 0-999. */
                if ((i != 4) || (idx > 999))
                    continue;
                /* A file type we support? */
                if (!image_valid(&fs->fp))
                    continue;
                /* All is fine, populate the 'slot'. */
                cfg.slot_map[idx/8] |= 0x80 >> (idx&7);
                cfg.max_slot_nr = max_t(
                    uint16_t, cfg.max_slot_nr, idx);
            }
            F_closedir(&fs->dp);
            if (!slot_valid(cfg.max_slot_nr))
                F_die(FR_NO_DIRENTS);
        }

        /* Index mode: populate current slot. */
        snprintf(name, sizeof(name), "%s%04u*.*",
                 ff_cfg.indexed_prefix, cfg.slot_nr);
        printk("[%s]\n", name);
        F_findfirst(&fs->dp, &fs->fp, "", name);
        F_closedir(&fs->dp);
        if (fs->fp.fname[0]) {
            /* Found a valid image. */
            F_open(&fs->file, fs->fp.fname, FA_READ);
            fs->file.obj.attr = fs->fp.fattrib;
            fatfs_to_slot(&cfg.slot, &fs->file, fs->fp.fname);
            F_close(&fs->file);
        } else {
            memset(&cfg.slot, 0, sizeof(cfg.slot));
        }
    }

    for (i = 0; i < sizeof(cfg.slot.type); i++)
        cfg.slot.type[i] = tolower(cfg.slot.type[i]);
}

/* Whether another image of the folder has the slot's name with another
 * extension, so that the name alone does not tell them apart. Such images
 * sort next to each other; in an unsorted folder every name counts as such,
 * which costs no directory pass. */
static bool_t slot_name_ambiguous(void)
{
    const struct native_dirent *ent, *nbr;
    int first, i;

    if (cfg.hxc_mode)
        return FALSE;
    if (!cfg.sorted)
        return TRUE;

    first = cfg.depth ? 1 : 0;
    ent = cfg.sorted[cfg.slot_nr - first];
    for (i = cfg.slot_nr - 1; i <= cfg.slot_nr + 1; i += 2) {
        if ((i < first) || (i > cfg.max_slot_nr))
            continue;
        nbr = cfg.sorted[i - first];
        if (!(nbr->attr & AM_DIR) && !native_base_cmp(ent, nbr))
            return TRUE;
    }
    return FALSE;
}

/* Per show-filename-ext: the extension is shown always, or only when the name
 * is ambiguous in the folder, or never. */
static void update_slot_show_ext(void)
{
    cfg.slot_show_ext = !(cfg.slot.attributes & AM_DIR)
        && (cfg.slot.type[0] != '\0')
        && ((ff_cfg.show_filename_ext == SHOWEXT_yes)
            || ((ff_cfg.show_filename_ext == SHOWEXT_auto)
                && slot_name_ambiguous()));
}

/* Always updates cfg.slot info for current slot_nr. Additionally:
 * Native (Direct Navigation):
 *  READ_SLOT:  Update slot_map/max_slot_nr for current directory.
 *  WRITE_SLOT: Update IMAGE_A.CFG based on cached fs->fp.fname.
 * NAVMODE_indexed (FF-native indexed mode):
 *  READ_SLOT:  Update slot_nr from IMAGE_A.CFG. Update slot_map/max_slot_nr.
 *  WRITE_SLOT: Update IMAGE_A.CFG from slot_nr.
 * HxC Indexed Mode:
 *  READ_SLOT:  Update slot_nr from HXCSDFE.CFG. Update slot_map/max_slot_nr.
 *  WRITE_SLOT: Update HXCSDFE.CFG from slot_nr.
 * HxC Selector Mode:
 *  READ_SLOT:  Update slot_nr/slot_map/max_slot_nr from HXCSDFE.CFG.
 *  WRITE_SLOT: Update HXCSDFE.CFG from slot_nr. */
static void cfg_update(uint8_t slot_mode)
{
    if (cfg.hxc_mode)
        hxc_cfg_update(slot_mode);
    else
        native_update(slot_mode);
    update_slot_show_ext();
    if (!(cfg.slot.attributes & AM_DIR)
        && (ff_cfg.write_protect || volume_readonly()))
        cfg.slot.attributes |= AM_RDO;
}

static void htu_choose_new_image(uint8_t b)
{
    int digits[3], pos, i;
    time_t t = time_now();

    /* Isolate the digits of the current slot number. */
    i = cfg.slot_nr;
    for (pos = 0; pos < 3; pos++) {
        digits[pos] = i % 10;
        i /= 10;
    }

    /* Tens or Units depending on which button is pressed. */
    pos = !(b & B_RIGHT);

    do {
        if (!(b ^ (B_LEFT|B_RIGHT))) {
            /* Both Buttons: Hundreds. */
            pos = 2;
            if (time_since(t) > time_ms(1000)) {
                /* After 1sec with both buttons held, immediately update the
                 * display to show the reset to 000. */
                i = 0;
                goto out;
            }
        }
    } while ((b = buttons&(B_LEFT|B_RIGHT)) != 0);

    /* Increment the selected digit. */
    digits[pos] = (digits[pos] + 1) % 10;

    /* Reconstitute the slot number. Reset the selected digit on overflow. */
    i = digits[0] + digits[1]*10 + digits[2]*100;
    if (i > cfg.max_slot_nr) {
        digits[pos] = 0;
        i = digits[0] + digits[1]*10 + digits[2]*100;
    }

out:
    cfg.slot_nr = i;
    cfg_update(CFG_KEEP_SLOT_NR);
    display_write_slot(TRUE);
    while (b && buttons)
        continue;
}

/* Based on button presses, change which floppy image is selected. */
static bool_t choose_new_image(uint8_t init_b)
{
    uint8_t b, prev_b;
    time_t last_change = 0;
    int old_slot = cfg.slot_nr, i, changes = 0;
    uint8_t twobutton_action = ff_cfg.twobutton_action & TWOBUTTON_mask;

    for (prev_b = 0, b = init_b;
         (b &= (B_LEFT|B_RIGHT)) != 0;
         prev_b = b, b = buttons) {

        if (prev_b == b) {
            /* Decaying delay between image steps while button pressed. */
            time_t delay = time_ms(1000) / (changes + 1);
            if (delay < time_ms(50))
                delay = time_ms(50);
            if (twobutton_action == TWOBUTTON_rotary_fast)
                delay = time_ms(40);
            if (time_diff(last_change, time_now()) < delay)
                continue;
            changes++;
        } else {
            /* Different button pressed. Takes immediate effect, resets 
             * the continuous-press decaying delay. */
            changes = 0;
        }
        last_change = time_now();

        if (twobutton_action == TWOBUTTON_htu) {
            htu_choose_new_image(b);
            return FALSE;
        }

        i = cfg.slot_nr;
        if (!(b ^ (B_LEFT|B_RIGHT))) {
            if (twobutton_action == TWOBUTTON_eject) {
                cfg.slot_nr = old_slot;
                cfg.ejected = TRUE;
                cfg_update(CFG_KEEP_SLOT_NR);
                break;
            }
            i = cfg.slot_nr = 0;
            cfg_update(CFG_KEEP_SLOT_NR);
            if ((twobutton_action == TWOBUTTON_rotary)
                || (twobutton_action == TWOBUTTON_rotary_fast)) {
                /* Wait for button release, then update display, or
                 * immediately enter parent-dir (if we're in a subfolder). */
                while (buttons)
                    continue;
                if (cfg.depth == 0)
                    display_write_slot(TRUE);
                return (cfg.depth != 0);
            }
            display_write_slot(TRUE);
            /* Ignore changes while user is releasing the buttons. */
            while ((time_diff(last_change, time_now()) < time_ms(1000))
                   && buttons)
                continue;
        } else if (b & B_LEFT) {
            i -= velocity ?: 1;
            if ((i < 0) && !ff_cfg.nav_loop) {
                i = 0;
                goto b_right;
            }
            while (i < 0)
                i += cfg.max_slot_nr + 1;
        b_left:
            while (!slot_valid(i)) {
                if (i-- == 0) {
                    if (!ff_cfg.nav_loop)
                        goto b_right;
                    i = cfg.max_slot_nr;
                }
            } while (!slot_valid(i));
        } else { /* b & B_RIGHT */
            i += velocity ?: 1;
            if ((i > cfg.max_slot_nr) && !ff_cfg.nav_loop) {
                i = cfg.max_slot_nr;
                goto b_left;
            }
            i = i % (cfg.max_slot_nr + 1);
        b_right:
            while (!slot_valid(i)) {
                if (i++ >= cfg.max_slot_nr) {
                    if (!ff_cfg.nav_loop)
                        goto b_left;
                    i = 0;
                }
            }
        }

        cfg.slot_nr = i;
        cfg_update(CFG_KEEP_SLOT_NR);
        display_write_slot(TRUE);
    }

    return FALSE;
}

static void assert_volume_connected(void)
{
    if (!volume_connected() || cfg.usb_power_fault)
        F_die(FR_DISK_ERR);
}

static int run_floppy(void *_b)
{
    volatile uint8_t *pb = _b;
    time_t t_now, t_prev, t_diff;
    int32_t update_ticks;

    floppy_insert(0, &cfg.slot);

    led_7seg_update_track(TRUE);

    update_ticks = time_ms(20);
    t_prev = time_now();
    while (((*pb = buttons) == 0) && !floppy_handle()) {
        t_now = time_now();
        t_diff = time_diff(t_prev, t_now);
        if ((update_ticks -= t_diff) <= 0) {
            led_7seg_update_track(FALSE);
            lcd_write_track_info(FALSE);
            update_ticks = time_ms(20);
        }
        if (display_type == DT_LCD_OLED)
            lcd_scroll_name(t_diff);
        canary_check();
        assert_volume_connected();
        t_prev = t_now;
    }

    return 0;
}

static void floppy_arena_setup(void)
{
    arena_init();

    fs = arena_alloc(sizeof(*fs));

    if (cfg.sorted) {
        native_get_slot_map(FALSE);
    } else {
        unsigned int cache_len = arena_avail();
        uint8_t *cache_start = arena_alloc(0);
        volume_cache_init(cache_start, cache_start + cache_len);
    }
}

static void floppy_arena_teardown(void)
{
    fs = NULL;
    volume_cache_destroy();
}

#ifndef MINIMAL_UI
static void write_wide_volume_info(const char *msg, unsigned int free,
                                   unsigned int total)
{
    char wide[25];
    const char *p;
    unsigned int n = layout_columns(TRUE);

    if (fatfs.free_clst < fatfs.n_fatent-2) {
        /* Without the label, at the row's right; to whole gigabytes where the
         * row has no room for tenths, the total first. */
        p = msg + 5;
        if ((strlen(p) > n) && (total >= 1000)) {
            snprintf(wide, sizeof(wide), "%u.%u/%uG",
                     free/1000, (free%1000)/100, (total+450)/1000);
            if ((strlen(wide) > n) && (free >= 1000))
                snprintf(wide, sizeof(wide), "%u/%uG",
                         (free+450)/1000, (total+450)/1000);
            p = wide;
        }
        n -= min_t(unsigned int, strlen(p), n);
    } else {
        p = msg + 8;
        n = 0;
    }
    lcd_write(/*col=*/0, /*row=*/2 | LCD_WIDE, /*min=*/n, "");
    lcd_write(/*col=*/n, /*row=*/2 | LCD_WIDE, /*min=*/-1, p);
}
#else
static inline void write_wide_volume_info(const char *msg, unsigned int free,
                                          unsigned int total)
{
}
#endif

static void noinline volume_space(void)
{
    char msg[25];
    unsigned int free = (fatfs.free_clst*fatfs.csize+1953/2)/1953 + 100/2;
    unsigned int total = (fatfs.n_fatent*fatfs.csize+1953/2)/1953 + 100/2;

    if (fatfs.free_clst < fatfs.n_fatent-2)
        snprintf(msg, sizeof(msg), "Free:%u.%u/%u.%uG",
                 free/1000, (free%1000)/100,
                 total/1000, (total%1000)/100);
    else
        snprintf(msg, sizeof(msg), "Volume: %u.%uG",
                 total/1000, (total%1000)/100);
    lcd_write(/*col=*/0, /*row=*/2, /*min=*/-1, msg);
    write_wide_volume_info(msg, free, total);
}

/* Wait 50ms for 2-button press. */
static uint8_t wait_twobutton_press(uint8_t b)
{
    unsigned int wait;

    for (wait = 0; wait < 50; wait++) {
        if ((buttons & (B_LEFT|B_RIGHT)) == (B_LEFT|B_RIGHT))
            b = B_SELECT;
        if (b & B_SELECT)
            break;
        delay_ms(1);
    }

    return b;
}

static uint8_t menu_wait_button(bool_t twobutton_eject, const char *led_msg)
{
    unsigned int wait = 0;
    uint8_t b;

    /* Wait for any button to be pressed. */
    while ((b = buttons) == 0) {
        /* Bail if USB disconnects. */
        assert_volume_connected();
        /* Update the display. */
        delay_ms(1);
        switch (display_type) {
        case DT_LED_7SEG:
            /* Alternate the 7-segment display. */
            if ((++wait % 1000) == 0) {
                switch (wait / 1000) {
                case 1:
                    led_7seg_write_decimal(cfg.slot_nr);
                    break;
                default:
                    led_7seg_write_string(led_msg);
                    wait = 0;
                    break;
                }
            }
            break;
        case DT_LCD_OLED:
            /* Continue to scroll long filename. */
            lcd_scroll_name(time_ms(1));
            break;
        }
    }

    return twobutton_eject ? wait_twobutton_press(b) : b;
}

/* Error @fres as the display shows it into @msg of @size: its code, `E` for
 * FlashFloppy's own and `F` for FatFS's, and on an LCD or OLED what it
 * means. */
static void error_text(char *msg, size_t size, FRESULT fres)
{
#ifdef MINIMAL_UI
    /* Save the flash on meanings: show only the code, as the LED does. */
    snprintf(msg, size, "%c%02u", (fres >= FR_DISK_FULL) ? 'E' : 'F', fres);
#else
    snprintf(msg, size, "%c%02u %s", (fres >= FR_DISK_FULL) ? 'E' : 'F',
             fres, fresult_hint(fres));
    if (display_type == DT_LED_7SEG)
        msg[3] = '\0';
#endif
}

#ifndef MINIMAL_UI
/* Shows error message @msg, and the image's name @name after it unless
 * NULL, in the status row, which the error screen's modes show, both
 * layouts, scrolling at the display's scroll rate where the row cannot hold
 * it. */
static void show_error(const char *msg, const char *name)
{
    unsigned int i;

    snprintf(err_msg, sizeof(err_msg), name ? "%s: %s" : "%s", msg, name);
    status_write(err_msg);
    lcd_scroll.pause = ff_cfg.display_scroll_pause;
    lcd_scroll.rate = ff_cfg.display_scroll_rate;
    for (i = 2 * ERR_PLACE; i < 2 * ERR_PLACE + 2; i++) {
        memset(&lcd_scroll.v[i], 0, sizeof(lcd_scroll.v[i]));
        scroll_init(i);
        lcd_scroll.v[i].ticks = time_ms(lcd_scroll.pause);
        scroll_draw(i);
    }
}

/* Ends show_error() and the error screen: the status row keeps the message
 * until written again. */
static void end_error(void)
{
    display_mode = DM_normal;
    err_msg[0] = '\0';
    memset(&lcd_scroll.v[2 * ERR_PLACE], 0, 2 * sizeof(lcd_scroll.v[0]));
}
#endif

static uint8_t noinline display_error(FRESULT fres, uint8_t b)
{
#ifdef MINIMAL_UI
    bool_t twobutton_eject =
        (ff_cfg.twobutton_action & TWOBUTTON_mask) == TWOBUTTON_eject;
    char msg[17];

    display_mode = DM_menu;
    error_text(msg, sizeof(msg), fres);
    switch (display_type) {
    case DT_LED_7SEG:
        led_7seg_write_string(msg);
        break;
    case DT_LCD_OLED:
        /* The whole status row, the slot counter's place included. */
        lcd_write(/*col=*/0, /*row=*/1, /*min=*/-1, msg);
        lcd_on();
        break;
    }

    while (buttons != 0)
        continue;
    b = menu_wait_button(twobutton_eject, msg);
    while (b & B_SELECT) {
        b = buttons;
        if (twobutton_eject && b) {
            /* Wait for 2-button release. */
            b = B_SELECT;
        }
    }
    display_mode = DM_normal;
    return b;
#else
    bool_t twobutton_eject =
        (ff_cfg.twobutton_action & TWOBUTTON_mask) == TWOBUTTON_eject;
    char msg[17];
    unsigned int w;
    bool_t one_row;

    error_text(msg, sizeof(msg), fres);
    switch (display_type) {
    case DT_LED_7SEG:
        led_7seg_write_string(msg);
        break;
    case DT_LCD_OLED:
        /* The image is out: row 4 is its name alone, as row 0 is. The error
         * screen shows the name above the message, or on a 128x32 OLED after
         * it in one double row. */
        reset_combined_rows();
        for (w = 0; w < 2; w++)
            scroll_draw(2 + w);
        one_row = is_oled_display
            && !(ff_cfg.display_type & DISPLAY_oled_64);
        display_mode = one_row ? DM_error : DM_error_name;
        show_error(msg, one_row ? disp_name : NULL);
        lcd_on();
        break;
    }

    /* Wait for buttons to be released. */
    while (buttons != 0)
        continue;

    /* Wait for any button to be pressed. */
    b = menu_wait_button(twobutton_eject, msg);

    while (b & B_SELECT) {
        b = buttons;
        if (twobutton_eject && b) {
            /* Wait for 2-button release. */
            b = B_SELECT;
        }
    }

    end_error();
    return b;
#endif
}

static bool_t confirm(const char *op)
{
    char msg[17];
    uint8_t b;

    snprintf(msg, sizeof(msg), "Confirm %s?", op);
    status_write(msg);

    while (buttons)
        continue;

    while ((b = menu_wait_button(TRUE, "")) == 0)
        continue;

    return (b == B_SELECT);
}

static void image_copy(void)
{
    cfg.clipboard = cfg.slot;
}

static void image_paste(const char *subfolder)
{
    time_t t;
    uint32_t cur_cdir = fatfs.cdir;
    int i, baselen, todo, idx, max_idx = -1;
    char *p, *q;
    FIL *nfil;
    bool_t use_basename = FALSE;
    const struct slot *slot = &cfg.clipboard;

    if (!slot->size || !confirm("Paste"))
        return;

    if (subfolder)
        F_chdir(subfolder);

    /* Is the source filename of the form '*_000'? */
    strcpy(fs->buf, slot->name);
    if ((p = q = strrchr(fs->buf, '_')) != NULL) {
        for (i = 0; i < 3; i++) {
            char c = *++p;
            if ((c < '0') || (c > '9'))
                break;
        }
        p = ((i == 3) && (p[1] == '\0')) ? q : NULL;
    }

    if (p == NULL) {
        /* Source filename is not of the form '*_000'. Does it exist at the 
         * destinaton? */
        FRESULT fres;
        p = fs->buf + strlen(fs->buf);
        snprintf(p, sizeof(fs->buf)-(p-fs->buf), ".%s", slot->type);
        fres = f_stat(fs->buf, &fs->fp);
        /* If it doesn't exist, we use the same exact name for the clone. */
        use_basename = (fres == FR_NO_FILE);
    }

    if (use_basename) {

        /* Clone the original source filename. */
        t = time_now();
        status_write("Pasting...");

    } else {

        /* Search for next available three-digit clone identifier. */
        baselen = p - fs->buf;
        snprintf(p, sizeof(fs->buf) - baselen, "_*.%s", slot->type);

        for (F_findfirst(&fs->dp, &fs->fp, "", fs->buf);
             fs->fp.fname[0] != '\0';
             F_findnext(&fs->dp, &fs->fp)) {
            p = fs->fp.fname + baselen + 1;
            /* Parse 3-digit index number. */
            idx = 0;
            for (i = 0; i < 3; i++) {
                if ((*p < '0') || (*p > '9'))
                    break;
                idx *= 10;
                idx += *p++ - '0';
            }
            /* Expect a 3-digit number. */
            if ((i != 3) || (*p != '.'))
                continue;
            max_idx = max_t(int, max_idx, idx);
        }
        F_closedir(&fs->dp);

        /* Is there already a '*_999' file? */
        t = time_now();
        if (max_idx >= 999) {
            status_write("No spare slots!");
            goto out;
        }

        snprintf(fs->buf, sizeof(fs->buf), "Pasting (%03u)...", max_idx+1);
        status_write(fs->buf);

        strcpy(fs->buf, slot->name);
        snprintf(fs->buf + baselen, sizeof(fs->buf) - baselen, "_%03u.%s",
                 max_idx+1, slot->type);

    }

    volume_cache_destroy();
    fatfs_from_slot(&fs->file, slot, FA_READ);
    nfil = arena_alloc(sizeof(*nfil));
    F_open(nfil, fs->buf, FA_CREATE_NEW|FA_WRITE);
    todo = f_size(&fs->file); 
    while (todo != 0) {
        int nr = min_t(int, todo, arena_avail());
        void *p = arena_alloc(0);
        F_read(&fs->file, p, nr, NULL);
        F_write(nfil, p, nr, NULL);
        todo -= nr;
    }
    F_close(nfil);
    fatfs.cdir = cfg.cur_cdir;
    floppy_arena_setup();
    if (!cfg.sorted)
        cfg_update(CFG_READ_SLOT_NR);

out:
    fatfs.cdir = cur_cdir;
    delay_from(t, time_ms(2000));
}

static bool_t image_delete(void)
{
    FRESULT fres;
    time_t t = time_now();
    bool_t ok = FALSE;

    if (!confirm("Delete"))
        return FALSE;

    status_write("Deleting...");

    /* Kill the clipboard if we're deleting the copy source. */
    if (cfg.slot.firstCluster == cfg.clipboard.firstCluster)
        memset(&cfg.clipboard, 0, sizeof(cfg.clipboard));

    snprintf(fs->buf, sizeof(fs->buf), "%s.%s",
             cfg.slot.name, cfg.slot.type);
    fres = f_unlink(fs->buf);
    if (fres != FR_OK) {
        snprintf(fs->buf, sizeof(fs->buf), "Failed (%d)", fres);
        t = time_now();
    }

    cfg.slot_nr = min_t(uint16_t, cfg.slot_nr, cfg.max_slot_nr-1);
    cfg.sorted = NULL;
    cfg_update(CFG_READ_SLOT_NR);
    ok = TRUE;

    delay_from(t, time_ms(2000));
    return ok;
}

enum {
    EJM_header = 0,
    EJM_wrprot,
    EJM_copy,
    EJM_paste,
    EJM_delete,
    EJM_exit_to_selector,
    EJM_exit_reinsert,
    EJM_nr
};

static int construct_eject_menu(uint8_t *menu)
{
    int i, j;
    for (i = j = 0; i < EJM_nr; i++) {
        if ((i == EJM_paste) && !cfg.clipboard.size)
            continue;
        if ((i >= EJM_copy) && (i <= EJM_delete) && cfg.hxc_mode)
            continue;
        menu[j++] = i;
    }
    return j-1;
}

static uint8_t noinline eject_menu(uint8_t b)
{
    const static char *menu_s[] = {
        [EJM_header] = "**Eject Menu**",
        [EJM_copy]   = "Copy",
        [EJM_paste]  = "Paste",
        [EJM_delete] = "Delete",
        [EJM_exit_to_selector] = "Exit to Selector",
        [EJM_exit_reinsert] = "Exit & Re-Insert",
    };

    char msg[17];
    uint8_t menu[EJM_nr];
    unsigned int wait;
    int sel = 0, sel_max;
    bool_t twobutton_eject =
        ((ff_cfg.twobutton_action & TWOBUTTON_mask) == TWOBUTTON_eject)
        || (display_type == DT_LCD_OLED); /* or two buttons can't exit menu */

    display_mode = DM_menu;

    ima_mark_ejected(TRUE);

    sel_max = construct_eject_menu(menu);

    for (;;) {

        switch (display_type) {
        case DT_LED_7SEG:
            led_7seg_write_string("EJE");
            break;
        case DT_LCD_OLED:
            switch (menu[sel]) {
            case EJM_wrprot:
                snprintf(msg, sizeof(msg), "Write Prot.: O%s",
                         (cfg.slot.attributes & AM_RDO) ? "N" : "FF");
                lcd_write(0, 1, -1, msg);
                break;
            default:
                lcd_write(0, 1, -1, menu_s[menu[sel]]);
                break;
            }
            lcd_on();
            break;
        }

        /* Wait for buttons to be released. */
        wait = 0;
        while (buttons != 0) {
            delay_ms(1);
            if ((display_type != DT_LCD_OLED) && (wait++ >= 2000)) {
            toggle_wp:
                wait = 0;
                cfg.slot.attributes ^= AM_RDO;
                if (volume_readonly()) {
                    /* Read-only filesystem: force AM_RDO always. */
                    cfg.slot.attributes |= AM_RDO;
                }
                if (display_type == DT_LED_7SEG)
                    led_7seg_write_string((cfg.slot.attributes & AM_RDO)
                                          ? "RDO" : "RIT");
            }
        }

        /* Wait for any button to be pressed. */
        b = menu_wait_button(twobutton_eject, "EJE");

        if (b & B_LEFT)
            sel--;
        if (b & B_RIGHT)
            sel++;
        if ((sel != 0) && (display_type != DT_LCD_OLED))
            goto out;

        if (sel < 0)
            sel = sel_max;
        if (sel > sel_max)
            sel = 0;

        if (b & B_SELECT) {
            /* Wait for eject button to be released. */
            wait = 0;
            while (b & B_SELECT) {
                b = buttons;
                if (twobutton_eject && b) {
                    /* Wait for 2-button release. */
                    b = B_SELECT;
                }
                delay_ms(1);
                if ((display_type != DT_LCD_OLED) && (wait++ >= 2000))
                    goto toggle_wp;
            }
            /* LED display: No menu, we exit straight out. */
            if (display_type != DT_LCD_OLED)
                goto out;
            switch (menu[sel]) {
            case EJM_wrprot: /* Toggle W.Protect */
                cfg.slot.attributes ^= AM_RDO;
                if (volume_readonly()) {
                    /* Read-only filesystem: force AM_RDO always. */
                    cfg.slot.attributes |= AM_RDO;
                }
                break;
            case EJM_copy:
                image_copy();
                sel_max = construct_eject_menu(menu);
                break;
            case EJM_paste:
                image_paste(NULL);
                break;
            case EJM_delete:
                if (!image_delete())
                    break;
                b = 0xff; /* selector */
                goto out;
            case EJM_exit_to_selector:
                display_write_slot(TRUE);
                b = 0xff; /* selector */
                goto out;
            case EJM_header:
            case EJM_exit_reinsert:
                b = 0;
                goto out;
            }
        }
 
    }

out:
    ima_mark_ejected(FALSE);
    display_mode = DM_normal;
    return b;
}

static void folder_menu(void)
{
    if (display_type != DT_LCD_OLED)
        return;

    /* HACK: image_paste() clobbers fs->fp.fname so we make use of
     * cfg.slot.name instead. */
    snprintf(cfg.slot.name, sizeof(cfg.slot.name),
             "%s", fs->fp.fname);
    image_paste(cfg.slot.name);

    /* Now we must refresh the display */
    cfg_update(CFG_KEEP_SLOT_NR);
    display_write_slot(TRUE);
}

static int floppy_main(void *unused)
{
    FRESULT fres = FR_OK;
    uint8_t b = 0;
    uint32_t i;
    bool_t exited_empty_folder = FALSE;

    /* If any buttons are pressed when USB drive is mounted then we start 
     * in ejected state. */
    cfg.ejected = (buttons != 0);

    cfg.sorted = NULL;
    floppy_arena_setup();

    lcd_clear();
    display_mode = DM_normal;

    cfg_init();
    cfg_update(CFG_READ_SLOT_NR);

    /* If we start on a folder, go directly into the image selector. */
    if (cfg.slot.attributes & AM_DIR) {
        volume_space();
        display_write_slot(FALSE);
        b = buttons;
        goto select;
    }

    for (;;) {

        volume_space();

        lcd_scroll_reset();
        lcd_scroll_init(ff_cfg.display_scroll_pause,
                        ff_cfg.display_scroll_rate,
                        time_ms(ff_cfg.display_scroll_pause)
                        ?: time_ms(ff_cfg.display_scroll_rate));

        /* Make sure slot index is on a valid slot. Find next valid slot if 
         * not (and update config). */
        i = cfg.slot_nr;
        if (!slot_valid(i)) {
            while (!slot_valid(i))
                if (i++ >= cfg.max_slot_nr)
                    i = 0;
            printk("Updated slot %u -> %u\n", cfg.slot_nr, i);
            cfg.slot_nr = i;
            cfg_update(CFG_WRITE_SLOT_NR);
        }

        if (cfg.slot.attributes & AM_DIR) {
            if (cfg.hxc_mode) {
                /* No directory support in HxC selector/indexed modes. */
                F_die(FR_BAD_IMAGE);
            }
            if (!strcmp(fs->fp.fname, "..")) {
                if (cfg.depth == 0)
                    F_die(FR_BAD_IMAGECFG);
                exited_empty_folder = (cfg.max_slot_nr == 0);
                fatfs.cdir = cfg.cur_cdir = cfg.stack[--cfg.depth].cdir;
                cfg.slot_nr = cfg.stack[cfg.depth].slot;
            } else {
                if (cfg.depth == ARRAY_SIZE(cfg.stack))
                    F_die(FR_PATH_TOO_DEEP);
                cfg.stack[cfg.depth].slot = cfg.slot_nr;
                cfg.stack[cfg.depth++].cdir = cfg.cur_cdir;
                F_chdir(fs->fp.fname);
                cfg.cur_cdir = fatfs.cdir;
                cfg.slot_nr = 1;
            }
            cfg.sorted = NULL;
            cfg_update(CFG_READ_SLOT_NR);
            display_write_slot(FALSE);
            b = buttons;
            goto select;
        }

        display_write_slot(FALSE);
        if (display_type == DT_LCD_OLED)
            lcd_write_track_info(TRUE);

        printk("Current slot: %u/%u\n", cfg.slot_nr, cfg.max_slot_nr);
        printk("Name: '%s' Type: %s\n", cfg.slot.name, cfg.slot.type);
        printk("Attr: %02x Clus: %08x Size: %u\n",
               cfg.slot.attributes, cfg.slot.firstCluster, cfg.slot.size);

        logfile_flush(&fs->file);

        if (cfg.ejected) {
            cfg.ejected = FALSE;
            b = B_SELECT;
        } else {
            floppy_arena_teardown();
            speaker_notify_insert(cfg.slot_nr);
            fres = F_call_cancellable(run_floppy, &b);
            if (display_type == DT_LED_7SEG)
                display_state = LED_NORMAL;
            floppy_cancel();
            speaker_notify_eject();
            assert_volume_connected();
            if ((b != 0) && (display_type == DT_LCD_OLED)) {
                /* Immediate visual indication of button press. */
                lcd_write_track(&lcd_ti, '-');
                lcd_on();
            }
            floppy_arena_setup();
            logfile_flush(&fs->file);
            volume_space();
        }

        if (cfg.dirty_slot_name) {
            cfg.dirty_slot_name = FALSE;
            update_slot_by_name();
        }

        if (cfg.dirty_slot_nr) {
            cfg.dirty_slot_nr = FALSE;
            if (!cfg.hxc_mode)
                cfg_update(CFG_KEEP_SLOT_NR); /* get correct fs->fp */
            cfg_update(CFG_WRITE_SLOT_NR);
        }

        if (fres) {
            b = display_error(fres, b);
            fres = FR_OK;
            if (b == 0)
                continue;
        }

        if (b & B_SELECT) {
            b = eject_menu(b);
            if (b == 0)
                continue;
            if (b == 0xff) {
                display_write_slot(FALSE);
                b = 0;
                goto select;
            }
        }

        /* No buttons pressed: we probably just exited D-A mode. */
        if (b == 0) {
            /* If using HXCSDFE.CFG then re-read as it may have changed. */
            if (cfg.hxc_mode && (ff_cfg.nav_mode != NAVMODE_indexed))
                cfg_update(CFG_READ_SLOT_NR);
            continue;
        }

    select:
        lcd_scroll_reset();
        do {
            unsigned int wait_ms;

            /* While buttons are pressed we poll them and update current image
             * accordingly. */
            cfg.ejected = FALSE;
            if (choose_new_image(b) || cfg.ejected)
                break;

            /* Wait a few seconds for further button presses before acting on 
             * the new image selection. */
            if (cfg_scroll_reset)
                lcd_scroll_reset();
            lcd_scroll_init(/*pause=*/0, ff_cfg.nav_scroll_rate,
                            time_ms(ff_cfg.nav_scroll_pause));
            wait_ms = (cfg.slot.attributes & AM_DIR) ?
                ff_cfg.autoselect_folder_secs : ff_cfg.autoselect_file_secs;
            wait_ms *= 1000;
            if (exited_empty_folder) {
                /* Entering the folder just left again unasked, which holds
                 * nothing to mount, would go in and out of it forever: wait
                 * for a button instead. */
                wait_ms = 0;
                exited_empty_folder = FALSE;
            }
            if (wait_ms && (display_type == DT_LCD_OLED)) {
                /* Allow time for full name to scroll through. */
                unsigned int scroll_ms = ff_cfg.nav_scroll_pause;
                scroll_ms += lcd_scroll_end() * ff_cfg.nav_scroll_rate;
                wait_ms = max(wait_ms, scroll_ms);
            }
            for (i = 0; (wait_ms == 0) || (i < wait_ms); i++) {
                b = buttons;
                if (b != 0)
                    break;
                assert_volume_connected();
                delay_ms(1);
                lcd_scroll_name(time_ms(1));
            }

            /* Wait for select button to be released. */
            for (i = 0; !cfg.ejected && ((b = buttons) & B_SELECT); i++) {
                delay_ms(1);
                if (i >= 1500) { /* 1.5 seconds */
                    if (cfg.slot.attributes & AM_DIR) {
                        /* Display Folder Menu. */
                        folder_menu();
                        /* We go back into the selector, and to do this we 
                         * need to wait for all buttons released. */
                        while (buttons)
                            continue;
                        goto select;
                    } else {
                        cfg.ejected = TRUE;
                    }
                }
            }

        } while (!cfg.ejected && (b != 0));

        /* Write the slot number resulting from the latest round of button 
         * presses back to the config file. */
        cfg_update(CFG_WRITE_SLOT_NR);
    }

    ASSERT(0);
    return 0;
}

static bool_t main_menu_confirm(const char *op)
{
    char msg[17];
    uint8_t b;

    snprintf(msg, sizeof(msg), "Confirm %s?", op);
    lcd_write(0, 1, -1, msg);

    while ((b = buttons) == 0)
        continue;

    return wait_twobutton_press(b) == B_SELECT;
}

static void noinline mcu_info(void)
{
#if MCU == MCU_stm32f105
    static const char * const mcus[] = {
        "STM32F105", "AT32F415"
    };
    const char * const mcu = mcus[!!is_artery_mcu];
#elif MCU == MCU_at32f435
    const static char mcu[] = "AT32F435";
#endif
    char msg[20];
    snprintf(msg, sizeof(msg), "%uMHz, %ukB", SYSCLK_MHZ, ram_kb);
    lcd_write(0, 0, -1, mcu);
    lcd_write(0, 1, -1, msg);
    while (!buttons)
        continue;
}

static void factory_reset(void)
{
    /* Inform user that factory reset is about to occur. */
    switch (display_type) {
    case DT_LED_7SEG:
        led_7seg_write_string("RST");
        break;
    case DT_LCD_OLED:
        lcd_clear();
        display_mode = DM_banner; /* double height row 0 */
        lcd_write(0, 0, 0, "Reset Flash");
        lcd_write(0, 1, 0, "Configuration");
        lcd_on();
        break;
    }

    /* Wait for buttons to be released... */
    while (buttons)
        continue;

    /* ...and then do the Flash erase. */
    flash_ff_cfg_erase();

    /* Linger so user sees it is done. */
    delay_ms(2000);

    /* Reset so that changes take effect. */
    system_reset();
}

static void update_firmware(void)
{
#if MCU == MCU_stm32f105
    if (!is_artery_mcu) {
        /* Power up the backup-register interface and allow writes. */
        rcc->apb1enr |= RCC_APB1ENR_PWREN | RCC_APB1ENR_BKPEN;
        pwr->cr |= PWR_CR_DBP;

        /* Indicate to bootloader that we want to perform firmware update. */
        bkp->dr1[0] = 0xdead;
        bkp->dr1[1] = 0xbeef;
    }
#endif

    _reset_flag = RESET_FLAG_BOOTLOADER;

    system_reset();
}

static void ff_osd_configure(void)
{
    if (!has_osd || !main_menu_confirm("OSD Cnf"))
        return;

    lcd_write(0, 1, -1, "Exit: Power Off");

    for (;;) {
        time_t t = time_now();
        uint8_t b = buttons;
        if (b == (B_LEFT|B_RIGHT)) {
            osd_buttons_tx = B_SELECT;
            /* Wait for two-button release. */
            while ((time_diff(t, time_now()) < time_ms(1000)) && buttons)
                continue;
        } else if (b & (B_LEFT|B_RIGHT)) {
            /* Wait 50ms for a two-button press. */
            while ((b == buttons) && (time_diff(t, time_now()) < time_ms(50)))
                continue;
            osd_buttons_tx = (buttons == (B_LEFT|B_RIGHT)) ? B_SELECT : b;
        } else {
            osd_buttons_tx = b;
        }
        /* Hold button-held state for a while to make sure it gets 
         * transferred to the OSD. */
        if (osd_buttons_tx)
            delay_ms(100);
    }
}

#ifndef MINIMAL_UI
/* Shows every code of the display with its glyph, 16 to a text row and
 * their codes on the row below, a page of one or two such pairs at a time:
 * Left and Right page through the codes, Select goes back. */
static void font_test(void)
{
    unsigned int pairs = lcd_shown_rows() / 2, base = 0, i;
    char label[24];
    uint8_t b;

    display_mode = DM_glyphs;

    for (;;) {

        for (i = 0; i < pairs; i++) {
            unsigned int first = (base + 16*i) & 0xff;
            lcd_write_glyphs(2*i, first);
            snprintf(label, sizeof(label), "%02X-%02X", first, first + 15);
            lcd_write(/*col=*/0, /*row=*/2*i + 1, /*min=*/-1, label);
        }
        lcd_on();

        /* Wait for buttons to be released. */
        while (buttons != 0)
            continue;

        /* Wait for any button to be pressed. */
        while ((b = buttons) == 0)
            continue;
        b = wait_twobutton_press(b);

        if (b & B_SELECT)
            break;
        if (b & B_LEFT)
            base -= 16*pairs;
        if (b & B_RIGHT)
            base += 16*pairs;

    }

    /* Wait for buttons to be released. */
    while (buttons)
        continue;

    lcd_clear();
    display_mode = DM_menu;
}
#endif

static void main_menu(void)
{
    const static char *menu[] = {
        "MCU Info",
        "Factory Reset",
        "Update Firmware",
        "Configure FF OSD",
        "Save FLASH.DMP",
#ifndef MINIMAL_UI
        "Font Test",
#endif
        "Exit",
    };

    int sel = 0;
    uint8_t b;

    /* Not available to 7-segment display. */
    if (display_type != DT_LCD_OLED)
        return;

    display_mode = DM_menu;

    for (;;) {

        if (sel < 0)
            sel += ARRAY_SIZE(menu);
        if (sel >= ARRAY_SIZE(menu))
            sel -= ARRAY_SIZE(menu);

        lcd_write(0, 0, -1, "**Main Menu**");
        lcd_write(0, 1, -1, menu[sel]);
        lcd_on();

        /* Wait for buttons to be released. */
        while (buttons != 0)
            continue;

        /* Wait for any button to be pressed. */
        while ((b = buttons) == 0)
            continue;
        b = wait_twobutton_press(b);

        if (b & B_LEFT)
            sel--;
        if (b & B_RIGHT)
            sel++;

        if (b & B_SELECT) {
            /* Wait for buttons to be released. */
            while (buttons)
                continue;
            switch (sel) {
            case 0: /* MCU Info */
                mcu_info();
                break;
            case 1: /* Factory Reset */
                if (main_menu_confirm("Reset"))
                    factory_reset();
                break;
            case 2: /* Update Firmware */
                if (main_menu_confirm("Update"))
                    update_firmware();
                break;
            case 3: /* Configure FF OSD */
                ff_osd_configure();
                break;
            case 4: /* Save FLASH.DMP */
                /* Written once a drive is mounted, which none is now. */
                is_dump_flash_cfg_needed = TRUE;
                lcd_write(0, 1, -1, "Insert USB drive");
                delay_ms(1500);
                goto out;
#ifndef MINIMAL_UI
            case 5: /* Font Test */
                font_test();
                break;
#endif
            case ARRAY_SIZE(menu) - 1: /* Exit */
                goto out;
            }
        }
 
    }

out:
    display_mode = DM_normal;
}

static void noinline banner(void)
{
    char msg[2][41];

    switch (display_type) {

    case DT_LED_7SEG:
#if MCU == MCU_stm32f105
#define sep_ch "-"
#elif MCU == MCU_at32f435
#define sep_ch "z"
#endif
        led_7seg_write_string(
#if LEVEL == LEVEL_logfile
            "LOG"
#elif TARGET == TARGET_quickdisk
            (led_7seg_nr_digits() == 3) ? "Q"sep_ch"D" : "QD"
#else
            (led_7seg_nr_digits() == 3) ? "F"sep_ch"F" : "FF"
#endif
            );
#undef sep_ch
        break;

    case DT_LCD_OLED: {
        const char *mark = "";
        char mem[8];
        unsigned int version_width;

        lcd_clear();
        display_mode = DM_banner; /* double height row 0 */
#if LEVEL == LEVEL_logfile
        mark = "Log";
#elif TARGET == TARGET_quickdisk
        mark = "QD";
#elif TARGET == TARGET_apple2
        mark = "A2";
#endif
#if MCU == MCU_stm32f105
        snprintf(msg[0], sizeof(msg[0]), "FlashFloppy%*s%s",
                 lcd_columns - 11 - strlen(mark), "", mark);
#elif MCU == MCU_at32f435
        snprintf(msg[0], sizeof(msg[0]), "FlashFloppy+%*s%s",
                 lcd_columns - 12 - strlen(mark), "", mark);
#endif
        lcd_write(/*col=*/0, /*row=*/0, /*min=*/0, msg[0]);

        snprintf(msg[0], sizeof(msg[0]), "%s", fw_ver);
        snprintf(mem, sizeof(mem), " %uK", ram_kb);
        version_width = lcd_columns - strlen(mem);
        if (strlen(msg[0]) > version_width)
            msg[0][version_width] = '\0';
        snprintf(msg[1], sizeof(msg[1]), "%s%*s%s", msg[0],
                 lcd_columns - strlen(msg[0]) - strlen(mem), "", mem);
        lcd_write(/*col=*/0, /*row=*/1, /*min=*/0, msg[1]);
        lcd_on();
        break;
    }

    }
}

static void check_buttons(void)
{
    unsigned int i;
    uint8_t b = buttons;

    /* Need both LEFT and RIGHT pressed, or SELECT alone. */
    if ((b != (B_LEFT|B_RIGHT)) && (b != B_SELECT))
        return;

    /* Buttons must be continuously pressed for three seconds. */
    for (i = 0; (i < 3000) && (buttons == b); i++)
        delay_ms(1);

    if (buttons == b)
        factory_reset();
    else
        main_menu();

    banner();
}

static void maybe_show_version(void)
{
    uint8_t b, nb;
    const char *p, *np;
    char msg[3];
    int len;

    /* LCD/OLED already displays version info in idle state. */
    if (display_type != DT_LED_7SEG)
        return;

    /* Check if right button is pressed and released. */
    if ((b = buttons) != B_RIGHT)
        return;
    while ((nb = buttons) == b)
        continue;
    if (nb)
        return;

    led_7seg_write_string("CPU");
    delay_ms(1000);

    led_7seg_write_decimal(SYSCLK_MHZ);
    delay_ms(1000);

    led_7seg_write_string("RAN");
    delay_ms(1000);

    led_7seg_write_decimal(ram_kb);
    delay_ms(1000);

    led_7seg_write_string("UER");
    delay_ms(1000);

    /* Iterate through the dotted sections of the version number. */
    for (p = fw_ver; p != NULL; p = np ? np+1 : NULL) {
        np = strchr(p, '.');
        len = np ? np - p : strlen(p);
        while (len) {
            int l = min_t(int, len, led_7seg_nr_digits());
            memset(msg, ' ', sizeof(msg));
            memcpy(msg, p, l);
            led_7seg_write_string(msg);
            delay_ms(1000);
            len -= l;
            p += l;
        }
    }

    banner();
}

static void handle_errors(FRESULT fres)
{
    char msg[17];
    bool_t pwr = cfg.usb_power_fault;

    if (pwr) {
        printk("USB Power Fault detected!\n");
        snprintf(msg, sizeof(msg), "USB Power Fault");
    } else if (volume_connected() && (fres != FR_OK)) {
#ifdef MINIMAL_UI
        printk("**Error %u\n", fres);
#else
        printk("**Error %u %s\n", fres, fresult_hint(fres));
#endif
        error_text(msg, sizeof(msg), fres);
    } else {
        /* No error. Do nothing. */
        return;
    }

    switch (display_type) {
    case DT_LED_7SEG:
        led_7seg_write_string(msg);
        break;
    case DT_LCD_OLED:
#ifdef MINIMAL_UI
        display_mode = DM_menu; /* double-height row 1 */
        lcd_write(/*col=*/0, /*row=*/0, /*min=*/-1, "***************");
        lcd_write(/*col=*/0, /*row=*/1, /*min=*/-1, msg);
#else
        /* The message alone on the error screen. */
        display_mode = DM_error;
        lcd_clear();
        reset_combined_rows();
        memset(lcd_scroll.v, 0, sizeof(lcd_scroll.v));
        show_error(msg, NULL);
#endif
        lcd_on();
        break;
    }

    /* Wait for buttons to be released, pressed and released again. */
    while (buttons)
        continue;
#ifdef MINIMAL_UI
    while (!buttons && (pwr || volume_connected()))
        continue;
#else
    while (!buttons && (pwr || volume_connected())) {
        delay_ms(1);
        lcd_scroll_name(time_ms(1));
    }
#endif
    while (buttons)
        continue;
#ifndef MINIMAL_UI
    end_error();
#endif

    /* On USB power fault we simply reset. */
    if (pwr)
        system_reset();
}

int main(void)
{
    static const char * const board_name[] = {
        [BRDREV_Gotek_standard] = "Standard",
        [BRDREV_Gotek_enhanced] = "Enhanced",
        [BRDREV_Gotek_sd_card]  = "Enhanced + SD"
    };

    FRESULT fres;

    /* Relocate DATA. Initialise BSS. */
    if (&_sdat[0] != &_ldat[0])
        memcpy(_sdat, _ldat, _edat-_sdat);
    memset(_sbss, 0, _ebss-_sbss);

    canary_init();
    stm32_init();
    time_init();
    console_init();
    board_init();
    console_crash_on_input();
    delay_ms(200); /* 5v settle */

    printk("\n** FlashFloppy %s\n", fw_ver);
    printk("** Keir Fraser <keir.xen@gmail.com>\n");
    printk("** github:keirf/flashfloppy\n\n");

    printk("Build: %s %s\n", build_date, build_time);
    printk("Board: %s\n", board_name[board_id]);

    speaker_init();

    flash_ff_cfg_read();

    floppy_init();

    display_init();

    while (floppy_ribbon_is_reversed()) {
        printk("** Error: Ribbon cable upside down?\n");
        switch (display_type) {
        case DT_LED_7SEG:
            led_7seg_write_string("RIB");
            break;
        case DT_LCD_OLED:
            lcd_write(0, 0, -1, "Ribbon Cable May");
            lcd_write(0, 1, -1, "Be Upside Down? ");
            lcd_on();
            break;
        }
    }

    usbh_msc_init();

    rotary = board_get_rotary();
    set_rotary_exti();
    timer_init(&button_timer, button_timer_fn, NULL);
    timer_set(&button_timer, time_now());

    for (;;) {

        banner();

        arena_init();
        usbh_msc_buffer_set(arena_alloc(512));
        while ((f_mount(&fatfs, "", 1) != FR_OK) && !cfg.usb_power_fault) {
            maybe_show_version();
            check_buttons();
            usbh_msc_process();
        }
        usbh_msc_buffer_set((void *)0xdeadbeef);

        fres = F_call_cancellable(floppy_main, NULL);
        osd_buttons_tx = 0;
        floppy_cancel();
        floppy_arena_teardown();

        handle_errors(fres);
    }

    return 0;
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
