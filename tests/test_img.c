/*
 * test_img.c
 *
 * Raw sector images, of IBM PC floppies, TR-DOS disks and JVC images, and
 * ImageDisk images: the FM and MFM tracks they stream, decoded back into
 * sectors and compared with the image, and sectors written to them.
 *
 * Written & released by Mike Shevchenko <mike.shevchenko@gmail.com>
 *
 * This is free and unencumbered software released into the public domain.
 * See the file COPYING for more details, or visit <http://unlicense.org>.
 */

#include "harness.h"

#define MAX_SECS 32

struct sector {
    uint8_t c, h, r, n;
    bool_t data_ok;
    uint32_t data_cell; /* where the data starts in the track's cells */
    uint8_t data[1024];
};

/* An image's geometry: sectors numbered from 1, cylinder by cylinder. */
struct geom {
    unsigned int cyls, heads, secs, size;
    int id_head; /* the head in the sectors' IDs, -1 for the side */
};

static const struct geom pc720 = { 80, 2, 9, 512, -1 };
static const struct geom pc1440 = { 80, 2, 18, 512, -1 };

static uint8_t img[80*2*18*512];
static uint8_t cells[64*1024];
static struct sector secs[MAX_SECS];

static uint8_t *sector(const struct geom *g, unsigned int c, unsigned int h,
                       unsigned int r)
{
    return &img[((c*g->heads + h)*g->secs + r-1) * g->size];
}

/* The made-up contents of each sector: its cylinder, head and number, then
 * steps of 37. */
static void make_img(const struct geom *g)
{
    unsigned int c, h, r, i;
    uint8_t *p;

    for (c = 0; c < g->cyls; c++) {
        for (h = 0; h < g->heads; h++) {
            for (r = 1; r <= g->secs; r++) {
                p = sector(g, c, h, r);
                p[0] = c;
                p[1] = h;
                p[2] = r;
                for (i = 3; i < g->size; i++)
                    p[i] = c*7 + h*91 + r*13 + i*37;
            }
        }
    }
}

static uint32_t img_size(const struct geom *g)
{
    return g->cyls * g->heads * g->secs * g->size;
}

static unsigned int cell(uint32_t i)
{
    return (cells[i/8] >> (7 - (i & 7))) & 1;
}

/* The byte whose MFM cells start at cell @i: the data bits are the odd
 * cells. */
static uint8_t mfm_byte(uint32_t i)
{
    unsigned int k, b = 0;
    for (k = 0; k < 8; k++)
        b = (b << 1) | cell(i + 2*k + 1);
    return b;
}

static uint16_t mfm_word(uint32_t i)
{
    unsigned int k, w = 0;
    for (k = 0; k < 16; k++)
        w = (w << 1) | cell(i + k);
    return w;
}

/* The sectors of a track of @nr_cells cells: an ID or a data mark after each
 * sync, in MFM three A1 with a missing clock, cells 4489, and in FM the mark
 * itself, its clock C7. */
static unsigned int track_decode(uint32_t nr_cells, bool_t fm)
{
    struct sector *s = NULL;
    uint8_t buf[4 + 1024 + 2];
    unsigned int nr = 0, i, len, pre = fm ? 0 : 3;
    uint32_t pos, mark;

    for (pos = 0; pos + 48 + 16 < nr_cells; pos++) {
        if (fm) {
            if ((mfm_word(pos) != fm_sync(0xfe, FM_SYNC_CLK))
                && (mfm_word(pos) != fm_sync(0xfb, FM_SYNC_CLK)))
                continue;
            mark = pos;
        } else {
            if ((mfm_word(pos) != 0x4489) || (mfm_word(pos + 16) != 0x4489)
                || (mfm_word(pos + 32) != 0x4489))
                continue;
            mark = pos + 48;
        }
        memset(buf, 0xa1, pre);
        buf[pre] = mfm_byte(mark);
        if ((buf[pre] == 0xfe) && (nr < MAX_SECS)) {
            len = pre + 1 + 4 + 2;
            for (i = pre + 1; i < len; i++)
                buf[i] = mfm_byte(mark + (i - pre) * 16);
            if (crc16_ccitt(buf, len, 0xffff) != 0)
                continue;
            s = &secs[nr++];
            s->c = buf[pre + 1];
            s->h = buf[pre + 2];
            s->r = buf[pre + 3];
            s->n = buf[pre + 4];
            s->data_ok = FALSE;
        } else if ((buf[pre] == 0xfb) && (s != NULL) && (s->n <= 3)) {
            len = pre + 1 + (128 << s->n) + 2;
            for (i = pre + 1; i < len; i++)
                buf[i] = mfm_byte(mark + (i - pre) * 16);
            s->data_ok = (crc16_ccitt(buf, len, 0xffff) == 0);
            s->data_cell = mark + 16;
            memcpy(s->data, &buf[pre + 1], 128 << s->n);
            s = NULL;
        } else {
            continue;
        }
        pos = mark + (len - pre) * 16 - 1;
    }
    return nr;
}

static unsigned int mfm_decode(uint32_t nr_cells)
{
    return track_decode(nr_cells, FALSE);
}

/* Checks that track @cyl, @head streams each of its sectors once, with the
 * image's contents. */
static void check_track(const struct geom *g, unsigned int cyl,
                        unsigned int head)
{
    unsigned int len, nr, i, r, seen = 0;
    unsigned int id_head = (g->id_head < 0) ? head : g->id_head;

    len = image_stream(cyl*2 + head, cells, sizeof(cells));
    nr = mfm_decode(len * 8);
    if (nr != g->secs)
        ft_fail(__FILE__, __LINE__, "track %u.%u: %u sectors, not %u",
                cyl, head, nr, g->secs);
    for (i = 0; i < nr; i++) {
        struct sector *s = &secs[i];
        r = s->r;
        if ((s->c != cyl) || (s->h != id_head) || (r < 1) || (r > g->secs)
            || ((128u << s->n) != g->size) || (seen & (1u << r))) {
            ft_fail(__FILE__, __LINE__, "track %u.%u: unexpected sector"
                    " C%u H%u R%u N%u", cyl, head, s->c, s->h, r, s->n);
            continue;
        }
        seen |= 1u << r;
        CHECK(s->data_ok);
        if (!CHECK_MEM(s->data, sector(g, cyl, head, r), g->size))
            ft_fail(__FILE__, __LINE__, "track %u.%u, sector %u",
                    cyl, head, r);
    }
}

/* The 16 MFM cells of byte @b at cell *@pos: a clock 1 between two 0
 * data bits. */
static void put_mfm(uint8_t *w, uint32_t *pos, unsigned int b,
                    unsigned int *prev)
{
    unsigned int i, bit, cells = 0;
    for (i = 0; i < 8; i++) {
        bit = (b >> (7 - i)) & 1;
        cells = (cells << 2) | (!(*prev | bit) << 1) | bit;
        *prev = bit;
    }
    w[*pos/8] = cells >> 8;
    w[*pos/8 + 1] = cells;
    *pos += 16;
}

/* A data field as a controller writes it after a sector's ID: 12 bytes 00,
 * three A1 with a missing clock, the mark FB, the data, its CRC, wrong if
 * @bad_crc, then gap bytes. Returns its length in cells. */
static uint32_t make_dam_write(uint8_t *w, const uint8_t *data,
                               unsigned int len, bool_t bad_crc)
{
    static const uint8_t mark[4] = { 0xa1, 0xa1, 0xa1, 0xfb };
    uint32_t pos = 0;
    unsigned int i, prev = 0;
    uint16_t crc;

    for (i = 0; i < 12; i++)
        put_mfm(w, &pos, 0x00, &prev);
    for (i = 0; i < 3; i++) {
        w[pos/8] = 0x44;
        w[pos/8 + 1] = 0x89;
        pos += 16;
    }
    prev = 1;
    put_mfm(w, &pos, 0xfb, &prev);
    for (i = 0; i < len; i++)
        put_mfm(w, &pos, data[i], &prev);
    crc = crc16_ccitt(data, len, crc16_ccitt(mark, 4, 0xffff));
    crc ^= bad_crc;
    put_mfm(w, &pos, crc >> 8, &prev);
    put_mfm(w, &pos, crc & 0xff, &prev);
    for (i = 0; i < 150; i++)
        put_mfm(w, &pos, 0x4e, &prev);
    return pos;
}

/* The 16 FM cells of byte @b with clock @clk. */
static void put_fm(uint8_t *w, uint32_t *pos, uint8_t b, uint8_t clk)
{
    uint16_t cells = fm_sync(b, clk);
    w[*pos/8] = cells >> 8;
    w[*pos/8 + 1] = cells;
    *pos += 16;
}

/* An FM data field as a controller writes it after a sector's ID: 6 bytes
 * 00, the mark FB with clock C7, the data, its CRC, then gap bytes. */
static uint32_t make_fm_dam_write(uint8_t *w, const uint8_t *data,
                                  unsigned int len)
{
    uint32_t pos = 0;
    unsigned int i;
    uint16_t crc;

    for (i = 0; i < 6; i++)
        put_fm(w, &pos, 0x00, 0xff);
    put_fm(w, &pos, 0xfb, FM_SYNC_CLK);
    for (i = 0; i < len; i++)
        put_fm(w, &pos, data[i], 0xff);
    crc = crc16_ccitt(data, len, FM_DAM_CRC);
    put_fm(w, &pos, crc >> 8, 0xff);
    put_fm(w, &pos, crc & 0xff, 0xff);
    for (i = 0; i < 20; i++)
        put_fm(w, &pos, 0xff, 0xff);
    return pos;
}

/* New contents @p of @size bytes for sector @s, decoded from its track,
 * and the data field that writes them into @w, in FM if @fm: returns its
 * length in cells, and in @start the cell where a controller starts it. */
static uint32_t new_data(const struct sector *s, uint8_t *p,
                         unsigned int size, bool_t fm, bool_t bad_crc,
                         uint8_t *w, uint32_t *start)
{
    unsigned int i;

    for (i = 0; i < size; i++)
        p[i] ^= 0xff;
    if (fm) {
        /* The data field's 6 bytes 00 come first. */
        *start = s->data_cell - 7*16;
        return make_fm_dam_write(w, p, size);
    }
    /* The data field's 12 bytes 00 and its mark come first. */
    *start = s->data_cell - 16*16;
    return make_dam_write(w, p, size, bad_crc);
}

/* New contents of sector @r of the track, put into img[] as expected, and
 * the data field that writes them, as new_data(). */
static uint32_t new_sector(const struct geom *g, unsigned int cyl,
                           unsigned int head, unsigned int r, bool_t bad_crc,
                           uint8_t *w, uint32_t *start)
{
    unsigned int i, len, nr;

    len = image_stream(cyl*2 + head, cells, sizeof(cells));
    nr = mfm_decode(len * 8);
    for (i = 0; (i < nr) && (secs[i].r != r); i++)
        continue;
    REQUIRE(i < nr);
    return new_data(&secs[i], sector(g, cyl, head, r), g->size, FALSE,
                    bad_crc, w, start);
}

static void write_sector(const struct geom *g, unsigned int cyl,
                         unsigned int head, unsigned int r, bool_t bad_crc)
{
    static uint8_t w[2048];
    uint32_t start, nr_cells;

    nr_cells = new_sector(g, cyl, head, r, bad_crc, w, &start);
    image_write(cyl*2 + head, start, w, nr_cells);
}

#define DD_CELL 144 /* WDATA timer ticks of a 2 us bit cell */

/* The same, written by a host by flux on WDATA, its clock 0.7% slow and
 * each flux reversal up to a tenth of a cell early or late. */
static void host_write_sector(const struct geom *g, unsigned int cyl,
                              unsigned int head, unsigned int r)
{
    static uint8_t w[2048];
    uint32_t start, nr_cells;

    nr_cells = new_sector(g, cyl, head, r, FALSE, w, &start);
    host_write(start * DD_CELL, w, nr_cells, DD_CELL + 1, DD_CELL / 10);
}

static uint8_t file[80*2*9*512];

TEST(img_write_sectors)
{
    drive_reset();
    make_img(&pc720);
    drive_add("PC720.IMG", img, img_size(&pc720));
    REQUIRE(image_mount("PC720.IMG") == FR_OK);

    write_sector(&pc720, 10, 1, 5, FALSE);
    write_sector(&pc720, 10, 1, 1, FALSE);
    write_sector(&pc720, 79, 0, 9, FALSE);
    image_sync();
    CHECK(!log_has("Bad CRC"));
    CHECK_EQ(drive_get("PC720.IMG", file, sizeof(file)), sizeof(file));
    CHECK_MEM(file, img, sizeof(file));
    check_track(&pc720, 10, 1);
    check_track(&pc720, 79, 0);
}

/* A data field whose CRC is wrong is written all the same, and logged. */
TEST(img_write_bad_crc)
{
    drive_reset();
    make_img(&pc720);
    drive_add("PC720.IMG", img, img_size(&pc720));
    REQUIRE(image_mount("PC720.IMG") == FR_OK);

    write_sector(&pc720, 33, 0, 4, TRUE);
    image_sync();
    CHECK(log_has("Bad CRC"));
    CHECK_EQ(drive_get("PC720.IMG", file, sizeof(file)), sizeof(file));
    CHECK_MEM(file, img, sizeof(file));
}

/* Sectors that a Shugart host writes through the floppy code: WGATE, the
 * timer's captures of WDATA, and the main loop writing them to the image. */
TEST(img_write_flux)
{
    drive_reset();
    make_img(&pc720);
    drive_add("PC720.IMG", img, img_size(&pc720));
    floppy_boot();
    floppy_insert_image("PC720.IMG");

    floppy_head(10, 1);
    host_write_sector(&pc720, 10, 1, 5);
    host_write_sector(&pc720, 10, 1, 1);
    floppy_head(79, 0);
    host_write_sector(&pc720, 79, 0, 9);
    floppy_cancel();
    CHECK(!log_has("Bad CRC"));
    CHECK_EQ(drive_get("PC720.IMG", file, sizeof(file)), sizeof(file));
    CHECK_MEM(file, img, sizeof(file));
}

/* The same when the floppy code finds DMA's count at 0 at the end of the WDATA
 * ring, not yet reloaded: taken as an index past the end of the ring, it
 * would leave the WDATA IRQ in an endless loop. */
TEST(img_write_flux_ring_end)
{
    unsigned int r;

    drive_reset();
    make_img(&pc720);
    drive_add("PC720.IMG", img, img_size(&pc720));
    floppy_boot();
    wdata_reloads_late = TRUE;
    floppy_insert_image("PC720.IMG");

    floppy_head(10, 1);
    for (r = 1; r <= 9; r++)
        host_write_sector(&pc720, 10, 1, r);
    floppy_cancel();
    CHECK(!log_has("Bad CRC"));
    CHECK_EQ(drive_get("PC720.IMG", file, sizeof(file)), sizeof(file));
    CHECK_MEM(file, img, sizeof(file));
}

/*
 * HFE: bit cells written as they come, LSB first in the file.
 */

static uint8_t rbit8(uint8_t x)
{
    unsigned int i, y = 0;
    for (i = 0; i < 8; i++)
        y |= ((x >> i) & 1) << (7 - i);
    return y;
}

#define HFE_TRK 12500 /* bytes of cells of side 0 */

/* A single-sided MFM HFE of one track of @trk, as the file holds it. */
static uint32_t make_hfe(uint8_t *hfe, const uint8_t *trk)
{
    unsigned int i;

    memset(hfe, 0xff, 1024);
    memcpy(hfe, "HXCPICFE", 8);
    hfe[8] = 0; /* revision */
    hfe[9] = 1; /* tracks */
    hfe[10] = 1; /* sides */
    hfe[11] = 0; /* ISO MFM */
    hfe[12] = 250; /* kbit/s */
    hfe[13] = 0;
    hfe[14] = hfe[15] = 0; /* rpm */
    hfe[16] = 0xff; /* interface mode */
    hfe[18] = 1; /* track list at block 1 */
    hfe[19] = 0;
    hfe[512] = 2; /* track 0 at block 2 */
    hfe[513] = 0;
    hfe[514] = (HFE_TRK * 2) & 0xff; /* both sides */
    hfe[515] = (HFE_TRK * 2) >> 8;
    memset(&hfe[1024], 0, ((HFE_TRK + 255) / 256) * 512);
    for (i = 0; i < HFE_TRK; i++)
        hfe[1024 + (i / 256) * 512 + (i % 256)] = trk[i];
    return 1024 + ((HFE_TRK + 255) / 256) * 512;
}

TEST(hfe_write_cells)
{
    static const struct { uint32_t start, len; } writes[2] = {
        { 1000, 300 }, { 250, 600 } /* the second across two blocks */
    };
    static uint8_t trk[HFE_TRK], hfe[32*1024], back[32*1024], w[1024];
    unsigned int i, j;
    uint32_t len, x = 1;

    drive_reset();
    for (i = 0; i < HFE_TRK; i++)
        trk[i] = (x = x * 1103515245 + 12345) >> 16;
    len = make_hfe(hfe, trk);
    drive_add("MFM.HFE", hfe, len);
    REQUIRE(image_mount("MFM.HFE") == FR_OK);

    for (i = 0; i < 2; i++) {
        for (j = 0; j < writes[i].len; j++) {
            w[j] = (x = x * 1103515245 + 12345) >> 16;
            trk[writes[i].start + j] = rbit8(w[j]);
        }
        image_write(0, writes[i].start * 8, w, writes[i].len * 8);
    }
    image_sync();
    make_hfe(hfe, trk);
    CHECK_EQ(drive_get("MFM.HFE", back, sizeof(back)), len);
    CHECK_MEM(back, hfe, len);
    CHECK_EQ(image_stream(0, back, sizeof(back)), HFE_TRK);
    CHECK_MEM(back, trk, HFE_TRK);
}

/* An HFE whose header names Apple II GCR, which no Shugart host reads, is
 * refused; one whose header says none is served. */
TEST(hfe_encodings)
{
    static const uint8_t encodings[5] = { 0x00, 0x02, 0x06, 0x07, 0xff };
    static uint8_t trk[HFE_TRK], hfe[32*1024];
    unsigned int i;
    uint32_t len;

    memset(trk, 0x49, HFE_TRK); /* no four 0 cells in a row */
    for (i = 0; i < ARRAY_SIZE(encodings); i++) {
        bool_t ok = (encodings[i] != 0x06) && (encodings[i] != 0x07);
        FRESULT fr;
        drive_reset();
        ft_fw_log_clear();
        len = make_hfe(hfe, trk);
        hfe[11] = encodings[i];
        drive_add("A.HFE", hfe, len);
        fr = image_mount("A.HFE");
        if ((fr == FR_OK) != ok)
            ft_fail(__FILE__, __LINE__, "encoding %02x: mount gave %d",
                    encodings[i], fr);
        if (!ok)
            CHECK(log_has("HFE unfit: GCR"));
    }
}

TEST(img_pc_720k)
{
    drive_reset();
    make_img(&pc720);
    drive_add("PC720.IMG", img, img_size(&pc720));
    REQUIRE(image_mount("PC720.IMG") == FR_OK);
    CHECK_EQ(im->nr_cyls, 80);
    CHECK_EQ(im->nr_sides, 2);
    check_track(&pc720, 0, 0);
    check_track(&pc720, 41, 1);
    check_track(&pc720, 79, 1);
}

TEST(img_pc_1440k)
{
    drive_reset();
    make_img(&pc1440);
    drive_add("PC1440.IMG", img, img_size(&pc1440));
    REQUIRE(image_mount("PC1440.IMG") == FR_OK);
    CHECK_EQ(im->nr_cyls, 80);
    CHECK_EQ(im->nr_sides, 2);
    check_track(&pc1440, 0, 1);
    check_track(&pc1440, 79, 0);
}

/* A fragmented image, with the floppy code's fast-seek table and
 * without it. */
TEST(img_fragmented)
{
    unsigned int fast;

    for (fast = 0; fast < 2; fast++) {
        drive_reset();
        make_img(&pc720);
        CHECK_EQ(drive_add_fragmented("PC720.IMG", img, img_size(&pc720)),
                 360);
        REQUIRE((fast ? image_mount_fast_seek : image_mount)("PC720.IMG")
                == FR_OK);
        check_track(&pc720, 0, 0);
        check_track(&pc720, 41, 1);
        check_track(&pc720, 79, 1);
    }
}

/* A revolution from mid-track is the track from the index, turned; the
 * handler may start up to a byte's 16 cells early. A start within a
 * sector's data regenerates it whole, its CRC included; a start within the
 * CRC itself leaves it wrong in this first revolution, when no host can
 * read the sector, having missed its marks, so those 32 cells are not
 * compared. */
TEST(img_mid_track)
{
    static const uint32_t starts[] = {
        16, 1000, 31337, 31337 + 512*16, 99984
    };
    static const unsigned int tracks[2] = { 3*2 + 1, 60*2 };
    static uint8_t full[2][12500], got[12500], turned[12500];
    unsigned int i, t, k, nr, in_data = 0;
    uint32_t s, nr_bits, crc_cell;

    drive_reset();
    make_img(&pc720);
    drive_add("PC720.IMG", img, img_size(&pc720));
    REQUIRE(image_mount("PC720.IMG") == FR_OK);
    for (t = 0; t < 2; t++)
        REQUIRE(image_stream(tracks[t], full[t], sizeof(full[t]))
                == sizeof(full[t]));
    nr_bits = sizeof(full[0]) * 8;
    for (i = 0; i < ARRAY_SIZE(starts); i++) {
        for (t = 0; t < 2; t++) {
            s = image_stream_from(tracks[t], starts[i], got, nr_bits);
            CHECK((s <= starts[i]) && (starts[i] - s < 16));
            bits_rotate(turned, full[t], nr_bits, s);
            memcpy(cells, full[t], sizeof(full[t]));
            nr = mfm_decode(nr_bits);
            for (k = 0; k < nr; k++) {
                crc_cell = secs[k].data_cell + 512*16;
                in_data += (s >= secs[k].data_cell) && (s < crc_cell);
                if ((s < crc_cell) || (s >= crc_cell + 32))
                    continue;
                crc_cell = (crc_cell + nr_bits - s) % nr_bits;
                memcpy(&got[crc_cell/8], &turned[crc_cell/8], 4);
            }
            if (!CHECK_MEM(got, turned, sizeof(got)))
                ft_fail(__FILE__, __LINE__, "track %u from bit %u",
                        tracks[t], s);
        }
    }
    /* Some starts fall within a sector's data. */
    CHECK(in_data != 0);
}

/*
 * TR-DOS: 16 sectors of 256 bytes a track, the head 0 in the IDs of both
 * sides, and the geometry from the disk's info sector, track 0 sector 9,
 * or from the file's size when that holds more.
 */

/* A WD177x ends a write a byte after the data's CRC. A sector that is not
 * aligned in the file, as after a JVC image's header (of any size), is still
 * written whole: its last piece within a block may be short. */
TEST(jvc_write_1k_sectors)
{
    static const struct geom jvc_1k = { 40, 1, 5, 1024, -1 };
    static const uint8_t hdr[5] = { 5, 1, 3, 1, 0 }; /* 5x1K, 1 side */
    /* The zeroes and mark, the data, its CRC and the gap, two bytes each. */
    static uint8_t w[2*(16 + 1024 + 2 + 150)], back[5 + 40*5*1024];
    const struct geom *g = &jvc_1k;
    uint32_t len = sizeof(hdr) + img_size(g), start, nr_cells;
    unsigned int r;

    make_img(g);
    memcpy(file, hdr, sizeof(hdr));
    memcpy(file + sizeof(hdr), img, img_size(g));
    drive_reset();
    drive_add("1K.JVC", file, len);
    REQUIRE(image_mount("1K.JVC") == FR_OK);
    for (r = 1; r <= g->secs; r++) {
        nr_cells = new_sector(g, 0, 0, r, FALSE, w, &start);
        /* make_dam_write()'s 150 gap bytes, but one. */
        image_write(0, start, w, nr_cells - 149*16);
    }
    image_sync();
    memcpy(file + sizeof(hdr), img, img_size(g));
    CHECK_EQ(drive_get("1K.JVC", back, sizeof(back)), len);
    CHECK_MEM(back, file, len);
    check_track(g, 0, 0);
}

static const struct geom trd_ds80 = { 80, 2, 16, 256, 0 };
static const struct geom trd_ss80 = { 80, 1, 16, 256, 0 };

/* The info sector's geometry: the first free sector and track, the disk
 * type, the number of free sectors, and the TR-DOS id. */
static void make_trd_info(unsigned int type, unsigned int tot_secs)
{
    uint8_t *p = &img[0x8e0];
    unsigned int nr_free = tot_secs - 16;

    p[1] = 0; /* first free sector */
    p[2] = 1; /* first free track */
    p[3] = type;
    p[4] = 0; /* files */
    p[5] = nr_free & 0xff;
    p[6] = nr_free >> 8;
    p[7] = 0x10;
}

TEST(trd_640k)
{
    drive_reset();
    make_img(&trd_ds80);
    make_trd_info(0x16, 80*2*16);
    drive_add("DISK.TRD", img, img_size(&trd_ds80));
    REQUIRE(image_mount("DISK.TRD") == FR_OK);
    CHECK_EQ(im->nr_cyls, 80);
    CHECK_EQ(im->nr_sides, 2);
    check_track(&trd_ds80, 0, 0);
    check_track(&trd_ds80, 0, 1);
    check_track(&trd_ds80, 40, 1);
    check_track(&trd_ds80, 79, 1);
}

TEST(trd_single_sided)
{
    drive_reset();
    make_img(&trd_ss80);
    make_trd_info(0x18, 80*16);
    drive_add("DISK.TRD", img, img_size(&trd_ss80));
    REQUIRE(image_mount("DISK.TRD") == FR_OK);
    CHECK_EQ(im->nr_cyls, 80);
    CHECK_EQ(im->nr_sides, 1);
    check_track(&trd_ss80, 0, 0);
    check_track(&trd_ss80, 79, 0);
}

/* A file shorter than its disk, as TR-DOS tools save it, takes the info
 * sector's geometry; the tracks it holds read as usual. */
TEST(trd_short_file)
{
    drive_reset();
    make_img(&trd_ds80);
    make_trd_info(0x16, 80*2*16);
    drive_add("SHORT.TRD", img, 20*16*256);
    REQUIRE(image_mount("SHORT.TRD") == FR_OK);
    CHECK_EQ(im->nr_cyls, 80);
    CHECK_EQ(im->nr_sides, 2);
    check_track(&trd_ds80, 0, 0);
    check_track(&trd_ds80, 9, 1);
}

/* An odd number of tracks leaves the last cylinder's second side empty. */
TEST(trd_odd_tracks)
{
    unsigned int len, nr;

    drive_reset();
    make_img(&trd_ds80);
    make_trd_info(0x16, 81*16);
    drive_add("ODD.TRD", img, 81*16*256);
    REQUIRE(image_mount("ODD.TRD") == FR_OK);
    CHECK_EQ(im->nr_cyls, 41);
    check_track(&trd_ds80, 40, 0);
    len = image_stream(40*2 + 1, cells, sizeof(cells));
    nr = mfm_decode(len * 8);
    CHECK_EQ(nr, 0);
}

TEST(trd_write_sectors)
{
    drive_reset();
    make_img(&trd_ds80);
    make_trd_info(0x16, 80*2*16);
    drive_add("DISK.TRD", img, img_size(&trd_ds80));
    REQUIRE(image_mount("DISK.TRD") == FR_OK);

    write_sector(&trd_ds80, 41, 1, 7, FALSE);
    write_sector(&trd_ds80, 0, 0, 16, FALSE);
    image_sync();
    CHECK(!log_has("Bad CRC"));
    CHECK_EQ(drive_get("DISK.TRD", file, sizeof(file)),
             img_size(&trd_ds80));
    CHECK_MEM(file, img, img_size(&trd_ds80));
    check_track(&trd_ds80, 41, 1);
    check_track(&trd_ds80, 0, 0);
}

/*
 * ImageDisk (IMD): a record for each track, of its mode, sector IDs and
 * maps of the cylinder and head in them, then each sector's data, whole or
 * as the one byte that fills it. Mounting expands the latter in the file.
 */

#define IMD_CYL_MAP  0x80
#define IMD_HEAD_MAP 0x40
#define IMD_SIG "IMD 1.18: 19/12/2026 12:00:00\r\n"

struct imd_trk {
    uint8_t mode, cyl, head, nr_secs, n; /* head: side, and map flags */
    uint8_t ids[MAX_SECS], cyls[MAX_SECS], heads[MAX_SECS];
};

static struct imd_trk imd_trks[2*80];
static unsigned int imd_nr_trks;
static uint8_t imd_file[512*1024], imd_back[512*1024];
static uint32_t imd_sec_off[2*80][MAX_SECS]; /* in the expanded file */

/* Sector @i of track @t: a fill byte for one in three, else steps of 37. */
static bool_t imd_is_fill(const struct imd_trk *t, unsigned int i)
{
    return ((t->cyl + (t->head&1) + i) % 3) == 0;
}

static void imd_sec_data(const struct imd_trk *t, unsigned int i, uint8_t *p)
{
    unsigned int k, sz = 128 << t->n;
    for (k = 0; k < sz; k++)
        p[k] = imd_is_fill(t, i) ? t->cyl*16 + i : t->cyl*7 + i*13 + k*37;
}

/* The file of imd_trks[], with a comment of @comment_len bytes, the fill
 * sectors compressed if @compress: returns its length. */
static uint32_t make_imd(uint8_t *f, unsigned int comment_len,
                         bool_t compress)
{
    uint32_t len = strlen(IMD_SIG);
    unsigned int i, j, sz;

    memcpy(f, IMD_SIG, len);
    memset(&f[len], 'x', comment_len);
    len += comment_len;
    f[len++] = 0x1a;
    for (i = 0; i < imd_nr_trks; i++) {
        struct imd_trk *t = &imd_trks[i];
        sz = 128 << t->n;
        memcpy(&f[len], t, 5);
        len += 5;
        memcpy(&f[len], t->ids, t->nr_secs);
        len += t->nr_secs;
        if (t->head & IMD_CYL_MAP) {
            memcpy(&f[len], t->cyls, t->nr_secs);
            len += t->nr_secs;
        }
        if (t->head & IMD_HEAD_MAP) {
            memcpy(&f[len], t->heads, t->nr_secs);
            len += t->nr_secs;
        }
        for (j = 0; j < t->nr_secs; j++) {
            if (compress && imd_is_fill(t, j)) {
                f[len++] = 2;
                imd_sec_data(t, j, &f[len]);
                len++;
            } else {
                f[len++] = 1;
                imd_sec_data(t, j, &f[len]);
                if (!compress)
                    imd_sec_off[i][j] = len;
                len += sz;
            }
        }
    }
    return len;
}

/* A track of @nr sectors of size code @n, numbered from @base by @step. */
static struct imd_trk *imd_add(unsigned int mode, unsigned int cyl,
                               unsigned int side, unsigned int nr,
                               unsigned int n, unsigned int base,
                               unsigned int step)
{
    struct imd_trk *t = &imd_trks[imd_nr_trks++];
    unsigned int i;

    memset(t, 0, sizeof(*t));
    t->mode = mode;
    t->cyl = cyl;
    t->head = side;
    t->nr_secs = nr;
    t->n = n;
    for (i = 0; i < nr; i++) {
        t->ids[i] = base + (i * step) % nr;
        t->cyls[i] = cyl;
        t->heads[i] = side;
    }
    return t;
}

/* An RML 480Z disk: 40 cylinders of two sides, cylinder 0 of 16 FM sectors
 * of 128 bytes, the rest of 9 MFM sectors of 512 bytes, interleaved 2:1,
 * and head 0 in the IDs of both sides. */
static void make_rm480z(void)
{
    unsigned int c, h;
    struct imd_trk *t;

    imd_nr_trks = 0;
    for (c = 0; c < 40; c++) {
        for (h = 0; h < 2; h++) {
            t = (c == 0) ? imd_add(2, c, h, 16, 0, 1, 1)
                : imd_add(5, c, h, 9, 2, 1, 5);
            if (h == 1) {
                t->head |= IMD_HEAD_MAP;
                memset(t->heads, 0, t->nr_secs);
            }
        }
    }
}

/* The cells of a revolution of a track of mode @mode at 300rpm, in a whole
 * number of 32: modes 0-2 are FM, 3-5 MFM, at 500, 300 and 250kbps; a
 * 300kbps track is the 250kbps disk that ImageDisk read in a 360rpm drive. */
static uint32_t imd_cells(unsigned int mode)
{
    static const unsigned int kbps[3] = { 500, 250, 250 };
    return ((kbps[mode % 3] * 400 / ((mode < 3) ? 2 : 1)) + 31) & ~31;
}

/* Checks that track @t streams its sectors in the order recorded, with
 * their IDs and data, at its data rate. */
static void check_imd_track(const struct imd_trk *t)
{
    static uint8_t data[1024];
    unsigned int len, nr, i;
    const struct sector *s;

    len = image_stream(t->cyl*2 + (t->head&1), cells, sizeof(cells));
    CHECK_EQ(len * 8, imd_cells(t->mode));
    nr = track_decode(len * 8, t->mode < 3);
    if (nr != t->nr_secs) {
        ft_fail(__FILE__, __LINE__, "track %u.%u: %u sectors, not %u",
                t->cyl, t->head&1, nr, t->nr_secs);
        return;
    }
    for (i = 0; i < nr; i++) {
        s = &secs[i];
        if ((s->c != t->cyls[i]) || (s->h != t->heads[i])
            || (s->r != t->ids[i]) || (s->n != t->n)) {
            ft_fail(__FILE__, __LINE__, "track %u.%u: sector %u is"
                    " C%u H%u R%u N%u", t->cyl, t->head&1, i,
                    s->c, s->h, s->r, s->n);
            continue;
        }
        CHECK(s->data_ok);
        imd_sec_data(t, i, data);
        if (!CHECK_MEM(s->data, data, 128 << t->n))
            ft_fail(__FILE__, __LINE__, "track %u.%u, sector %u",
                    t->cyl, t->head&1, i);
    }
}

TEST(imd_rm480z)
{
    uint32_t len, exp_len;
    unsigned int i;

    drive_reset();
    make_rm480z();
    len = make_imd(imd_file, 0, TRUE);
    drive_add("RM.IMD", imd_file, len);
    REQUIRE(image_mount("RM.IMD") == FR_OK);
    CHECK(log_has("IMD: Expanding"));
    CHECK_EQ(im->nr_cyls, 40);
    CHECK_EQ(im->nr_sides, 2);
    exp_len = make_imd(imd_file, 0, FALSE);
    CHECK_EQ(drive_get("RM.IMD", imd_back, sizeof(imd_back)), exp_len);
    CHECK_MEM(imd_back, imd_file, exp_len);
    CHECK(!drive_has("RM.IMD.ffbak"));
    for (i = 0; i < imd_nr_trks; i++)
        check_imd_track(&imd_trks[i]);

    /* Mounted again, it has nothing to expand. */
    ft_fw_log_clear();
    REQUIRE(image_mount("RM.IMD") == FR_OK);
    CHECK(!log_has("IMD: Expanding"));
    check_imd_track(&imd_trks[0]);
    check_imd_track(&imd_trks[41]);
}

/* An expansion cut short is done again from the copy of the image left
 * beside it; a copy left beside an image that is whole is deleted. */
TEST(imd_expand_again)
{
    static uint8_t orig[sizeof(imd_file)];
    uint32_t len, exp_len, cut;

    make_rm480z();
    len = make_imd(orig, 0, TRUE);
    exp_len = make_imd(imd_file, 0, FALSE);

    /* Cut short at its start, its middle, and before its first byte was
     * written back. */
    for (cut = 0; cut <= exp_len; cut += exp_len/2) {
        drive_reset();
        memcpy(imd_back, imd_file, exp_len);
        memcpy(imd_back + cut, orig + cut, (cut < len) ? len - cut : 0);
        imd_back[0] = 0;
        drive_add("RM.IMD", imd_back, max_t(uint32_t, cut, len));
        drive_add("RMBAK", orig, len);
        drive_rename("RMBAK", "RM.IMD.ffbak");
        ft_fw_log_clear();
        REQUIRE(image_mount("RM.IMD") == FR_OK);
        CHECK(log_has("IMD: Expanding again from RM.imd.ffbak"));
        CHECK_EQ(drive_get("RM.IMD", imd_back, sizeof(imd_back)), exp_len);
        CHECK_MEM(imd_back, imd_file, exp_len);
        CHECK(!drive_has("RM.IMD.ffbak"));
        check_imd_track(&imd_trks[41]);
    }

    /* Cut short by the power at every point, it is done in the end. */
    for (cut = 1; ; cut++) {
        drive_reset();
        drive_add("RM.IMD", orig, len);
        drive_cut_after(cut);
        if (image_mount("RM.IMD") == FR_OK)
            break;
        drive_remount();
        if ((image_mount("RM.IMD") != FR_OK)
            || (drive_get("RM.IMD", imd_back, sizeof(imd_back)) != exp_len)
            || memcmp(imd_back, imd_file, exp_len)
            || drive_has("RM.IMD.ffbak"))
            ft_abort(__FILE__, __LINE__, "cut after %u sectors", cut);
    }
    CHECK(cut > (len + exp_len)/512); /* the copy, then the image */

    /* Cut short while the copy was made, or before it was deleted. */
    drive_reset();
    drive_add("RM.IMD", orig, len);
    drive_add("RMBAK", orig, len/2);
    drive_rename("RMBAK", "RM.IMD.ffbak");
    REQUIRE(image_mount("RM.IMD") == FR_OK);
    CHECK_EQ(drive_get("RM.IMD", imd_back, sizeof(imd_back)), exp_len);
    CHECK_MEM(imd_back, imd_file, exp_len);
    CHECK(!drive_has("RM.IMD.ffbak"));
    drive_reset();
    drive_add("RM.IMD", imd_file, exp_len);
    drive_add("RMBAK", orig, len);
    drive_rename("RMBAK", "RM.IMD.ffbak");
    ft_fw_log_clear();
    REQUIRE(image_mount("RM.IMD") == FR_OK);
    CHECK(!log_has("IMD: Expanding"));
    CHECK(!drive_has("RM.IMD.ffbak"));
}

/* Writes new contents to the @i'th sector recorded of track imd_trks[@t],
 * and puts them into the expanded file imd_file[] as expected. The write
 * ends a byte after the CRC, as a WD177x's does. */
static void imd_write(unsigned int t, unsigned int i)
{
    static uint8_t w[2*(1024+64)*2];
    const struct imd_trk *trk = &imd_trks[t];
    bool_t fm = trk->mode < 3;
    unsigned int len, nr, sz = 128 << trk->n;
    uint8_t *p = &imd_file[imd_sec_off[t][i]];
    uint32_t start, nr_cells;

    len = image_stream(trk->cyl*2 + (trk->head&1), cells, sizeof(cells));
    nr = track_decode(len * 8, fm);
    REQUIRE(i < nr);
    new_data(&secs[i], p, sz, fm, FALSE, w, &start);
    /* The zeroes and mark (7 bytes in FM, 16 in MFM), the data, its CRC,
     * one gap byte. */
    nr_cells = ((fm ? 7 : 16) + sz + 2 + 1) * 16;
    image_write(trk->cyl*2 + (trk->head&1), start, w, nr_cells);
}

/* Sectors are written in place, those that were compressed among them. */
TEST(imd_write_sectors)
{
    uint32_t len;

    drive_reset();
    make_rm480z();
    len = make_imd(imd_file, 0, TRUE);
    drive_add("RM.IMD", imd_file, len);
    REQUIRE(image_mount("RM.IMD") == FR_OK);
    len = make_imd(imd_file, 0, FALSE);

    REQUIRE(imd_is_fill(&imd_trks[0], 3));
    imd_write(0, 3); /* FM */
    imd_write(1, 15); /* FM, side 1 */
    REQUIRE(imd_is_fill(&imd_trks[2*12+1], 2));
    imd_write(2*12+1, 2);
    imd_write(2*39+1, 8);
    image_sync();
    CHECK(!log_has("Bad CRC"));
    CHECK_EQ(drive_get("RM.IMD", imd_back, sizeof(imd_back)), len);
    CHECK_MEM(imd_back, imd_file, len);
}

/* A sector of 1024 bytes, its data at no particular alignment in the file,
 * is written in pieces of whole words; the comment's length puts the first
 * sector's data just past the start of a 512-byte block, so that its last
 * piece is shorter than the decoder's lookahead for marks. */
TEST(imd_write_1k_sectors)
{
    unsigned int comment;
    uint32_t len;

    imd_nr_trks = 0;
    imd_add(5, 0, 0, 5, 3, 1, 1);
    imd_add(5, 1, 0, 5, 3, 1, 1);
    for (comment = 0; comment < 512; comment++) {
        make_imd(imd_file, comment, FALSE);
        if ((imd_sec_off[0][0] & 511) - 1 < 64)
            break;
    }
    drive_reset();
    len = make_imd(imd_file, comment, TRUE);
    drive_add("1K.IMD", imd_file, len);
    REQUIRE(image_mount("1K.IMD") == FR_OK);
    len = make_imd(imd_file, comment, FALSE);
    REQUIRE((imd_sec_off[0][0] & 511) - 1 < 64);
    REQUIRE((imd_sec_off[1][0] & 3) && (imd_sec_off[0][4] & 3));

    imd_write(0, 0);
    imd_write(1, 0);
    imd_write(0, 4);
    image_sync();
    CHECK(!log_has("Bad CRC"));
    CHECK_EQ(drive_get("1K.IMD", imd_back, sizeof(imd_back)), len);
    CHECK_MEM(imd_back, imd_file, len);
}

/* A disk of 40 cylinders formatted in an 80-cylinder drive, the IDs of
 * cylinder 2c naming cylinder c; the odd cylinders unformatted, recorded at
 * 500kbps with no sectors, or not recorded at all. A track read at 300kbps
 * of a copy-protected disk has two sectors of one number, their IDs of two
 * heads. The header's comment is longer than the firmware reads at once. */
TEST(imd_maps)
{
    struct imd_trk *t;
    unsigned int c, len, nr;

    drive_reset();
    imd_nr_trks = 0;
    for (c = 0; c < 80; c += 2) {
        t = imd_add(5, c, 0, 9, 2, 1, 1);
        t->head |= IMD_CYL_MAP;
        memset(t->cyls, c/2, t->nr_secs);
        if (c < 40)
            imd_add(3, c+1, 0, 0, 2, 1, 1);
    }
    t = imd_add(4, 0, 1, 10, 2, 1, 1);
    t->head |= IMD_HEAD_MAP;
    t->ids[9] = 8; /* a second sector 8, of head 0 */
    t->heads[9] = 0;
    len = make_imd(imd_file, 1500, TRUE);
    drive_add("MAPS.IMD", imd_file, len);
    REQUIRE(image_mount("MAPS.IMD") == FR_OK);
    CHECK_EQ(im->nr_cyls, 79);
    CHECK_EQ(im->nr_sides, 2);
    check_imd_track(&imd_trks[0]); /* cylinder 0 */
    check_imd_track(&imd_trks[1]); /* 1: no sectors */
    check_imd_track(&imd_trks[40]); /* 40 */
    check_imd_track(&imd_trks[imd_nr_trks-1]); /* 0, side 1 */
    len = image_stream(41*2, cells, sizeof(cells)); /* not recorded */
    nr = mfm_decode(len * 8);
    CHECK_EQ(nr, 0);
}

/* What the firmware cannot serve: a sector record with no data, a table of
 * sector sizes; and a compressed image on a drive with no room to expand
 * it, which is left as it was. */
TEST(imd_unsupported)
{
    uint32_t len, clus;
    DWORD free;
    FATFS *fs;

    drive_reset();
    imd_nr_trks = 0;
    imd_add(5, 0, 0, 9, 2, 1, 1);
    len = make_imd(imd_file, 0, FALSE);
    imd_file[imd_sec_off[0][4] - 1] = 0;
    drive_add("NODATA.IMD", imd_file, imd_sec_off[0][4]);
    CHECK_EQ(image_mount("NODATA.IMD"), FR_BAD_IMAGE);
    CHECK(log_has("IMD: Unsupported sector record type 0"));

    imd_file[strlen(IMD_SIG) + 1 + 4] = 0xff; /* track 0's size code */
    drive_add("SIZES.IMD", imd_file, len);
    CHECK_EQ(image_mount("SIZES.IMD"), FR_BAD_IMAGE);
    CHECK(log_has("IMD: Unsupported track record"));

    drive_reset();
    make_rm480z();
    len = make_imd(imd_file, 0, TRUE);
    drive_add("RM.IMD", imd_file, len);
    drive_fill("FULL.BIN");
    CHECK_EQ(image_mount("RM.IMD"), FR_DISK_FULL);
    CHECK_EQ(drive_get("RM.IMD", imd_back, sizeof(imd_back)), len);
    CHECK_MEM(imd_back, imd_file, len);
    CHECK(!drive_has("RM.IMD.ffbak"));

    /* Room for the copy, but not for the image expanded. */
    drive_reset();
    drive_add("RM.IMD", imd_file, len);
    REQUIRE(drive_has("RM.IMD")); /* mounts the drive */
    REQUIRE(f_getfree("", &free, &fs) == FR_OK);
    clus = fs->csize * 512;
    drive_reset();
    drive_add("RM.IMD", imd_file, len);
    drive_add("PAD.BIN", NULL, (free - (len + clus - 1) / clus - 1) * clus);
    CHECK_EQ(image_mount("RM.IMD"), FR_DISK_FULL);
    CHECK_EQ(drive_get("RM.IMD", imd_back, sizeof(imd_back)), len);
    CHECK_MEM(imd_back, imd_file, len);
    CHECK(!drive_has("RM.IMD.ffbak"));
}

/* A compressed image that cannot be expanded is served as it is, and
 * read-only: write-protected, mounted with no directory entry (as HxC mode
 * and autoboot mount it), or of a name too long for a copy beside it. */
TEST(imd_read_only)
{
    static const char *why[] = {
        "R/O", "not mounted from its folder", "name too long" };
    static char name[FF_MAX_LFN + 1], msg[80];
    uint32_t len;
    unsigned int i, how;

    /* The longest name FatFS takes. */
    memset(name, 'L', sizeof(name));
    strcpy(&name[FF_MAX_LFN - 4], ".IMD");

    make_rm480z();
    len = make_imd(imd_file, 0, TRUE);
    for (how = 0; how < 3; how++) {
        drive_reset();
        drive_add("RM.IMD", imd_file, len);
        if (how == 2)
            drive_rename("RM.IMD", name);
        ft_fw_log_clear();
        REQUIRE(((how == 0) ? image_mount_ro("RM.IMD")
                 : (how == 1) ? image_mount_no_dir("RM.IMD")
                 : image_mount(name)) == FR_OK);
        snprintf(msg, sizeof(msg), "IMD: Compressed sectors, served"
                 " read-only: %s\n", why[how]);
        CHECK(log_has(msg));
        CHECK(im->disk_handler->write_track == NULL);
        for (i = 0; i < imd_nr_trks; i++)
            check_imd_track(&imd_trks[i]);
        CHECK_EQ(drive_get((how == 2) ? name : "RM.IMD", imd_back,
                           sizeof(imd_back)), len);
        CHECK_MEM(imd_back, imd_file, len);
        if (how != 2)
            CHECK(!drive_has("RM.IMD.ffbak"));
    }

    /* The longest name with room for its copy's: expanded as ever. One
     * longer is served read-only. */
    for (i = 0; i < 2; i++) {
        memset(name, 'L', sizeof(name));
        strcpy(&name[FF_MAX_LFN - strlen(".imd.ffbak") + i], ".IMD");
        drive_reset();
        drive_add("RM.IMD", imd_file, len);
        drive_rename("RM.IMD", name);
        ft_fw_log_clear();
        REQUIRE(image_mount(name) == FR_OK);
        CHECK_EQ(log_has("IMD: Expanding compressed sectors"), !i);
        CHECK_EQ(log_has("served read-only: name too long"), i);
        CHECK_EQ(im->disk_handler->write_track != NULL, !i);
    }

    /* Expanded, it is written as ever. */
    len = make_imd(imd_file, 0, FALSE);
    drive_reset();
    drive_add("RM.IMD", imd_file, len);
    drive_rename("RM.IMD", name);
    REQUIRE(image_mount(name) == FR_OK);
    CHECK(im->disk_handler->write_track != NULL);
    REQUIRE(image_mount_no_dir(name) == FR_OK);
    CHECK(im->disk_handler->write_track != NULL);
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
