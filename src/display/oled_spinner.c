/*
 * oled_spinner.c
 *
 * The stepper phase spinner of the Apple2 mode on the OLED, included by
 * lcd_common.c, which draws it over spaces at its recorded position in a
 * rendered text row.
 *
 * Written & released by Mike Shevchenko <mike.shevchenko@gmail.com>
 *
 * This is free and unencumbered software released into the public domain.
 * See the file COPYING for more details, or visit <http://unlicense.org>.
 */

/* A square over one or two cells whose sides are the phases, 0 the bottom, 1
 * the left, 2 the top and 3 the right. The squares, one per font, are
 * symmetric, so only their top right quarters are kept, including the middle
 * row and column where those exist: a row of pixels per line, 1 for a pixel. */
static const uint8_t oled_spinner_9[] = {
    0b11100,
    0b11100,
    0b00011,
    0b00011,
    0b00011,
};
#ifdef font_extra
static const uint8_t oled_spinner_8[] = {
    0b1100,
    0b1100,
    0b0011,
    0b0011,
};
static const uint8_t oled_spinner_14[] = {
    0b1100000,
    0b1111000,
    0b0110000,
    0b0000010,
    0b0000110,
    0b0000111,
    0b0000011,
};
#endif

/* Draws the spinner for @phases at @q. A small font has an 8x8 spinner in a
 * reserved area of 2*@w columns, vertically centered in a double-height row.
 * Otherwise it is 9x9 at (2, 3), or 14x14 at (1, 0) for 8x16, in two cells;
 * @half selects half of a double-height row. A pixel belongs to the side whose
 * triangle holds it. */
static void oled_spinner(uint8_t *q, unsigned int w, unsigned int phases,
                         unsigned int half, bool_t small)
{
    const uint8_t *glyph = oled_spinner_9;
    unsigned int i, x, y, side, n = 9, left = 2, top = 3;
    unsigned int raise = 0;
    uint32_t out;

#ifdef font_extra
    if (small) {
        glyph = oled_spinner_8;
        n = 8;
        left = (2*w - n) / 2;
        top = half ? 4 : 0;
    } else if (w == 8) {
        glyph = oled_spinner_14;
        n = 14;
        left = 1;
        top = 0;
        raise = 1;
    }
#endif

    /* A column outside the glyph, whose x is out of range as an unsigned,
     * comes out blank. */
    for (i = 0; i < 2*w; i++) {
        x = i - left;
        out = 0;
        for (y = 0; (x < n) && (y < n); y++) {
            if (!(glyph[min(y, n-1-y)] & (1u << min(x, n-1-x))))
                continue;
            side = (y < x) ? ((y < n-1-x) ? 2 : 3) : ((y > n-1-x) ? 0 : 1);
            if (phases & (1u<<side))
                out |= 1u<<y;
        }
        out <<= top;
        if (!small && (half == 2))
            out <<= 8 - raise;
        else if (!small && (half == 1))
            out >>= 8 + raise;
        q[i] = out;
        q[128+i] = out >> 8;
    }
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
