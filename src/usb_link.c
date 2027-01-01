/*
 * usb_link.c
 * 
 * Report our status and settings to an attached USB device which emulates a
 * drive, so that it can show them. See option usb-link in FF.CFG, and
 * docs/usb-link.md for a description of the protocol.
 * 
 * This is free and unencumbered software released into the public domain.
 * See the file COPYING for more details, or visit <http://unlicense.org>.
 */

/* The device asks for reports by placing this file in the root folder:
 *  Sector 0:   Written by the device. Begins with LINK_MAGIC, which a line
 *              "request = number word" may follow.
 *  Sector 1:   Our status.
 *  Sector 2-7: Our settings, by their names and values in FF.CFG.
 * Status and settings are text: A line "name = value" for each item, and
 * ended by a NUL. We write to the sectors directly, bypassing the filesystem.
 * The device sees the sector writes. */
#define LINK_FILE  "USBLINK.SYS"
#define LINK_MAGIC "USBLINK2"
#define LINK_SECS  8
#define LINK_REQUEST_SEC  0
#define LINK_STATUS_SEC   1
#define LINK_SETTINGS_SEC 2

static struct {
    LBA_t lba; /* Start of LINK_FILE, or 0 if there is no such device. */
    time_t time; /* Time of last report */
    uint32_t seq; /* Number of last report */
    uint32_t settings_seq; /* Number of last report of settings */
    uint16_t settings_crc; /* CRC of ff_cfg as last reported */
    uint8_t prev[4]; /* What we last reported */
    time_t request_time; /* When we last looked for a request */
    uint32_t request; /* Number of the last request that we know */
    bool_t reload; /* We are about to mount the volume again */
} link;

/* A sector of text. */
static struct {
    uint32_t buf[512/4];
    unsigned int pos;
    LBA_t sec; /* offset in LINK_FILE */
    bool_t ok;
} out;

/* Seconds since we were started. */
static uint32_t uptime;
static struct timer uptime_timer;

static void uptime_tick(void *unused)
{
    uptime++;
    timer_set(&uptime_timer, uptime_timer.deadline + time_ms(1000));
}

/* Call this once, early on. */
void link_init(void)
{
    timer_init(&uptime_timer, uptime_tick, NULL);
    timer_set(&uptime_timer, time_now() + time_ms(1000));
}

/* Finds the device's request in its sector: its number, or 0 if there is
 * none. */
static uint32_t parse_request(const char *p, const char **word)
{
    const static char name[] = "\nrequest = ";
    uint32_t nr = 0;

    p += strlen(LINK_MAGIC);
    if (strncmp(p, name, strlen(name)))
        return 0;
    for (p += strlen(name); (*p >= '0') && (*p <= '9'); p++)
        nr = nr*10 + *p - '0';
    if (*p++ != ' ')
        return 0;
    *word = p;
    return nr;
}

/* Call this when a volume is mounted. May be cancelled on disk error. */
void link_mount(FATFS *fatfs, FIL *fp)
{
    char magic[64];
    const char *word;
    UINT nr;
    /* Room for the map of a file in one piece, and no more. */
    DWORD cltbl[4] = { ARRAY_SIZE(cltbl) };

    link.lba = 0;
    link.reload = FALSE;
    if (F_try_open(fp, LINK_FILE, FA_READ) != FR_OK)
        return;
    F_read(fp, magic, sizeof(magic)-1, &nr);
    magic[nr] = '\0';
    fp->cltbl = cltbl;
    if (!strncmp(magic, LINK_MAGIC, strlen(LINK_MAGIC))
        && (f_size(fp) >= LINK_SECS*512)
        && (f_lseek(fp, CREATE_LINKMAP) == FR_OK)) {
        link.lba = fatfs->database
            + (LBA_t)fatfs->csize * (fp->obj.sclust - 2);
        link.time = time_now() - time_ms(2000);
        link.settings_seq = 0;
        /* A request from before is not for us. */
        link.request = parse_request(magic, &word);
        link.request_time = time_now();
        printk("USB link at %u\n", link.lba);
    }
    fp->cltbl = NULL;
    F_close(fp);
}

static void out_start(LBA_t sec)
{
    memset(out.buf, 0, sizeof(out.buf));
    out.pos = 0;
    out.sec = sec;
    out.ok = TRUE;
}

static void out_flush(void)
{
    LBA_t sec = out.sec;
    if (out.ok && (disk_write(0, (BYTE *)out.buf, link.lba + sec, 1)
                   != RES_OK))
        out.ok = FALSE;
    memset(out.buf, 0, sizeof(out.buf));
    out.pos = 0;
    out.sec = sec + 1;
}

static void out_char(char c)
{
    /* Leave room for the final NUL. */
    if (((out.sec == LINK_SECS-1) || (out.sec == LINK_STATUS_SEC))
        && (out.pos == sizeof(out.buf)-1))
        return;
    ((char *)out.buf)[out.pos++] = c;
    if (out.pos == sizeof(out.buf))
        out_flush();
}

static void out_str(const char *p)
{
    while (*p != '\0')
        out_char(*p++);
}

static void out_num(unsigned int x)
{
    char s[12];
    snprintf(s, sizeof(s), "%u", x);
    out_str(s);
}

static void out_line(const char *name, const char *val)
{
    out_str(name);
    out_str(" = ");
    out_str(val);
    out_char('\n');
}

static void out_line_num(const char *name, unsigned int x)
{
    out_str(name);
    out_str(" = ");
    out_num(x);
    out_char('\n');
}

static void out_line_bool(const char *name, bool_t x)
{
    out_line(name, x ? "yes" : "no");
}

/* A quoted string, which need not end in a NUL. */
static void out_quoted(const char *p, unsigned int nr)
{
    out_char('"');
    while (nr-- && (*p != '\0'))
        out_char(*p++);
    out_char('"');
}

static void out_pin(uint8_t pin)
{
    static const char *const words[] = {
        [PIN_auto] = "auto",
        [PIN_high] = "high",
        [PIN_rdy]  = "rdy",
        [PIN_dens] = "dens",
        [PIN_chg]  = "chg"
    };
    if (pin == PIN_low) {
        out_str("low");
        return;
    }
    if (pin & PIN_invert) {
        out_char('n');
        pin &= ~PIN_invert;
    }
    out_str(((pin < ARRAY_SIZE(words)) && words[pin]) ? words[pin] : "auto");
}

static void out_display_order(uint16_t order)
{
    unsigned int i;

    if (order == DORD_default) {
        out_str("default");
        return;
    }
    for (i = 0; !i || (order != 0x7777); i++) {
        if (i)
            out_char(',');
        out_char('0' + (order & DORD_row));
        if (order & DORD_double)
            out_char('d');
        order = (order >> DORD_shift) | (DORD_row << (3*DORD_shift));
    }
}

static void out_display_type(uint16_t type)
{
    if (type & DISPLAY_oled) {
        static const struct { uint16_t flag; char name[10]; } flags[] = {
            { DISPLAY_rotate,   "-rotate" },
            { DISPLAY_narrower, "-narrower" },
            { DISPLAY_narrow,   "-narrow" },
            { DISPLAY_inverse,  "-inverse" },
            { DISPLAY_ztech,    "-ztech" },
            { DISPLAY_slow,     "-slow" },
            { DISPLAY_hflip,    "-hflip" } };
        unsigned int i;
        out_str((type & DISPLAY_oled_64) ? "oled-128x64" : "oled-128x32");
        for (i = 0; i < ARRAY_SIZE(flags); i++)
            if (type & flags[i].flag)
                out_str(flags[i].name);
    } else if (type & DISPLAY_lcd) {
        unsigned int cols = (type >> _DISPLAY_lcd_columns) & 63;
        out_str("lcd");
        if (cols) {
            char s[12];
            snprintf(s, sizeof(s), "-%02ux%02u",
                     cols, type >> _DISPLAY_lcd_rows);
            out_str(s);
        }
    } else {
        out_str("auto");
    }
}

static void out_flag(uint8_t x, const char *name)
{
    if (x) {
        out_char(',');
        out_str(name);
    }
}

/* Options, in the order of ff_cfg_opts[]. */
enum {
#define x(n,o,v) LINKOPT_##o,
#include "ff_cfg_defaults.h"
#undef x
    LINKOPT_nr
};

/* What type is an option, judging by its C type? If it takes more than a
 * number, a string, or yes and no, then out_option() must know about it. */
enum { OPTTYPE_bool, OPTTYPE_u8, OPTTYPE_u16, OPTTYPE_str };
#define OPTTYPE(o)                                                          \
    (__builtin_types_compatible_p(typeof(ff_cfg.o), bool_t) ? OPTTYPE_bool  \
     : __builtin_types_compatible_p(typeof(ff_cfg.o), uint8_t) ? OPTTYPE_u8 \
     : __builtin_types_compatible_p(typeof(ff_cfg.o), uint16_t)             \
     ? OPTTYPE_u16 : OPTTYPE_str)

static const struct {
    uint8_t off, type, size;
} link_opts[LINKOPT_nr] = {
#define x(n,o,v) [LINKOPT_##o] = {                                          \
    offsetof(struct ff_cfg, o), OPTTYPE(o), sizeof(ff_cfg.o) },
#include "ff_cfg_defaults.h"
#undef x
};

/* The word for value @x of a keyword option. */
#define out_word(x, ...) do {                                               \
    static const char *const words[] = { __VA_ARGS__ };                     \
    _out_word(words, ARRAY_SIZE(words), x);                                 \
} while (0)
static void _out_word(const char *const *words, unsigned int nr, uint8_t x)
{
    if ((x < nr) && words[x])
        out_str(words[x]);
    else
        out_num(x);
}

static void out_option(unsigned int opt)
{
    const char *p = (const char *)&ff_cfg + link_opts[opt].off;
    const uint8_t x = *(const uint8_t *)p;
    uint16_t x16;

    memcpy(&x16, p, sizeof(x16));

    switch (opt) {

    case LINKOPT_interface:
        if (x == FINTF_JC)
            out_str("jc");
        else
            out_word(x, [FINTF_SHUGART] = "shugart", [FINTF_IBMPC] = "ibmpc",
                     [FINTF_IBMPC_HDOUT] = "ibmpc-hdout",
                     [FINTF_JPPC_HDOUT] = "jppc-hdout",
                     [FINTF_AMIGA] = "amiga", [FINTF_JPPC] = "jppc");
        break;

    case LINKOPT_host:
        out_word(x, [HOST_unspecified] = "unspecified", [HOST_akai] = "akai",
                 [HOST_gem] = "gem", [HOST_ensoniq] = "ensoniq",
                 [HOST_acorn] = "acorn", [HOST_ti99] = "ti99",
                 [HOST_memotech] = "memotech", [HOST_uknc] = "uknc",
                 [HOST_pc98] = "pc98", [HOST_pc_dos] = "pc-dos",
                 [HOST_msx] = "msx", [HOST_dec] = "dec",
                 [HOST_tandy_coco] = "tandy-coco", [HOST_fluke] = "fluke",
                 [HOST_nascom] = "nascom", [HOST_casio] = "casio",
                 [HOST_ibm_3174] = "ibm-3174");
        break;

    case LINKOPT_pin02:
    case LINKOPT_pin34:
        out_pin(x);
        break;

    case LINKOPT_track_change:
        out_word(x, [TRKCHG_instant] = "instant",
                 [TRKCHG_realtime] = "realtime");
        break;

    case LINKOPT_write_drain:
        out_word(x, [WDRAIN_instant] = "instant",
                 [WDRAIN_realtime] = "realtime", [WDRAIN_eot] = "eot");
        break;

    case LINKOPT_motor_delay:
        if (x == MOTOR_ignore)
            out_str("ignore");
        else
            out_num(x * 10);
        break;

    case LINKOPT_chgrst:
        if (x == CHGRST_step) {
            out_str("step");
        } else if (x == CHGRST_pa14) {
            out_str("pa14");
        } else {
            out_str("delay-");
            out_num(x);
        }
        break;

    case LINKOPT_image_on_startup:
        out_word(x, [IMGS_last] = "last", [IMGS_static] = "static",
                 [IMGS_init] = "init");
        break;

    case LINKOPT_folder_sort:
        out_word(x, [SORT_never] = "never", [SORT_always] = "always",
                 [SORT_small] = "small");
        break;

    case LINKOPT_sort_priority:
        out_word(x, [SORTPRI_folders] = "folders", [SORTPRI_files] = "files",
                 [SORTPRI_none] = "none");
        break;

    case LINKOPT_nav_mode:
        out_word(x, [NAVMODE_default] = "default",
                 [NAVMODE_indexed] = "indexed", [NAVMODE_native] = "native");
        break;

    case LINKOPT_twobutton_action:
        out_word(x & TWOBUTTON_mask, [TWOBUTTON_zero] = "zero",
                 [TWOBUTTON_eject] = "eject", [TWOBUTTON_rotary] = "rotary",
                 [TWOBUTTON_rotary_fast] = "rotary-fast",
                 [TWOBUTTON_htu] = "htu");
        out_flag(x & TWOBUTTON_reverse, "reverse");
        break;

    case LINKOPT_rotary:
        out_word(x & ROT_typemask, [ROT_none] = "none", [ROT_full] = "full",
                 [ROT_half] = "half", [ROT_quarter] = "quarter",
                 [ROT_trackball] = "trackball", [ROT_buttons] = "buttons");
        out_flag(x & ROT_v2, "v2");
        out_flag(x & ROT_reverse, "reverse");
        break;

    case LINKOPT_display_type:
        out_display_type(x16);
        break;

    case LINKOPT_oled_font:
        out_str((x == FONT_8x16) ? "8x16" : "6x13");
        break;

    case LINKOPT_display_order:
    case LINKOPT_osd_display_order:
        out_display_order(x16);
        break;

    case LINKOPT_display_on_activity:
        out_word(x, [DISPON_no] = "no", [DISPON_yes] = "yes",
                 [DISPON_sel] = "sel");
        break;

    case LINKOPT_show_filename_ext:
        out_word(x, [SHOWEXT_no] = "no", [SHOWEXT_yes] = "yes",
                 [SHOWEXT_auto] = "auto");
        break;

    case LINKOPT_notify_volume:
        out_num(x & NOTIFY_volume_mask);
        out_flag(x & NOTIFY_slotnr, "slotnr");
        break;

    default:
        switch (link_opts[opt].type) {
        case OPTTYPE_bool: out_str(x ? "yes" : "no"); break;
        case OPTTYPE_u8:   out_num(x); break;
        case OPTTYPE_u16:  out_num(x16); break;
        case OPTTYPE_str:  out_quoted(p, link_opts[opt].size); break;
        }
        break;

    }
}

static bool_t report_settings(void)
{
    const char *name = ff_cfg_opts;
    unsigned int i;

    out_start(LINK_SETTINGS_SEC);
    for (i = 0; i < LINKOPT_nr; i++) {
        out_str(name);
        out_str(" = ");
        out_option(i);
        out_char('\n');
        name += strlen(name) + 1;
    }
    out_flush();
    return out.ok;
}

/* Call this often, whenever a volume is mounted. Reports changes at most every
 * 50ms, so as not to get in the way of floppy data. */
void link_update(bool_t ejected, uint8_t error)
{
    struct track_info ti = { 0 };
    uint8_t now[4];
    int32_t elapsed;
    uint16_t crc;
    bool_t settings_ok = TRUE;

    if (!link.lba || !ff_cfg.usb_link)
        return;

    elapsed = time_since(link.time);
    if ((elapsed < time_ms(50)) && !error)
        return;

    if (!ejected && !error)
        floppy_get_track(&ti);
    now[0] = ti.cyl;
    now[1] = ti.side;
    now[2] = (!!ti.sel << 0) | (!!ti.writing << 1)
        | (!!ti.in_da_mode << 2) | (!!ejected << 3);
    now[3] = error;
    if ((elapsed < time_ms(1000)) && !memcmp(now, link.prev, sizeof(now)))
        return;

    /* Settings go first, so that they are complete once the status refers to
     * them. */
    crc = crc16_ccitt(&ff_cfg, sizeof(ff_cfg), 0xffff);
    if (!link.settings_seq || (crc != link.settings_crc)) {
        settings_ok = report_settings();
        link.settings_seq = link.seq + 1;
        link.settings_crc = crc;
    }

    if (settings_ok) {
        out_start(LINK_STATUS_SEC);
        out_line_num("report", ++link.seq);
        out_line("version", fw_ver);
        out_line("mcu", (MCU == MCU_stm32f105) ? "stm32f105" : "at32f435");
        out_line("chip", (MCU == MCU_at32f435) ? "AT32F435"
                 : is_artery_mcu ? "AT32F415" : "STM32F105");
        out_line_num("uptime", uptime);
        out_line("reset", (reset_cause == RESET_power) ? "power"
                 : (reset_cause == RESET_software) ? "software" : "other");
        out_line_num("track", now[0]);
        out_line_num("side", now[1]);
        out_line_bool("selected", ti.sel);
        out_line_bool("writing", ti.writing);
        out_line_bool("direct-access", ti.in_da_mode);
        out_line_bool("ejected", ejected);
        out_line_num("error", error);
        out_line_num("settings", link.settings_seq);
        out_line_num("request", link.request);
        out_line_bool("reload", link.reload);
        out_flush();
    }

    /* On error the link is off until the next mount. */
    if (!out.ok)
        link.lba = 0;

    memcpy(link.prev, now, sizeof(now));
    link.time = time_now();
}

/* Call this often, wherever a request can be fulfilled. Looks at the device's
 * sector four times a second, but never while the host uses the drive. */
uint8_t link_get_request(bool_t ejected)
{
    struct track_info ti;
    const char *p = (const char *)out.buf, *word;
    uint32_t nr;

    if (!link.lba || !ff_cfg.usb_link
        || (time_since(link.request_time) < time_ms(250)))
        return LINK_none;

    if (!ejected) {
        floppy_get_track(&ti);
        if (ti.sel || ti.writing || ti.in_da_mode)
            return LINK_none;
    }

    link.request_time = time_now();
    /* The device changes this sector itself, so the cache is of no use. */
    if (volume_read_uncached((BYTE *)out.buf, link.lba + LINK_REQUEST_SEC, 1)
        != RES_OK) {
        link.lba = 0;
        return LINK_none;
    }
    ((char *)out.buf)[sizeof(out.buf)-1] = '\0';

    nr = strncmp(p, LINK_MAGIC, strlen(LINK_MAGIC))
        ? 0 : parse_request(p, &word);
    if (!nr || (nr == link.request))
        return LINK_none;

    /* Report it at once, together with its effect. */
    link.request = nr;
    link.time = time_now() - time_ms(1000);
    if (ejected && !strncmp(word, "reload\n", 7)) {
        /* Tell the device before we go: Then it may change everything. */
        link.reload = TRUE;
        link_update(TRUE, 0);
        return LINK_reload;
    }
    return !strncmp(word, "eject\n", 6) ? LINK_eject
        : !strncmp(word, "insert\n", 7) ? LINK_insert : LINK_none;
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
