"""The LCD's and the OLED's rows as the firmware lays them out: the status
row's track, in the long form or in short with show-tracks-short, as the apple2
firmware always gives it, with the phases; display-order's row 4, the image's
name and its track in short; rows of double width; the folders' names, which
row 3 scrolls and the image selector shows in brackets or after a slash; a long
name's scrolling by pixel; the error screen in its own layout; and the Main
Menu's font test. An OLED's rows are read as FF OSD gets them, beside it on the
I2C bus: the display's text, as many columns as it has; or from its pixels, by
the firmware's glyphs."""

import os
import re
import unittest

import ffemu_run as fr

PC = {"A.IMG": bytes(737280)}
DSK = {"TEST.DSK": bytes(35 * 4096)}


def steps(nr):
    """@nr steps of a Shugart host, which ffemu starts with the drive selected
    and DIR inward."""
    return ["key step", "sleep 5"] * nr


def half_tracks(nr):
    """@nr half tracks of an Apple2 host's seek inward, two states of its
    phases each: the next phase on beside the last, then alone."""
    return ["key phase-in", "sleep 20"] * (2 * nr)


# The image selector on an image, as it waits there, with
# autoselect-file-secs = 0: it starts on a folder, which it sorts first, and
# waits there too, autoselect-folder-secs = 0.
SELECTOR = ["sleep 3000", "key right"]
SELECTOR_FLASH = ["autoselect-folder-secs = 0", "autoselect-file-secs = 0"]
SELECTOR_FILES = {"GAMES/A.IMG": bytes(737280), "B.IMG": bytes(737280)}


def slot_files(count, slot=0):
    """A native directory of @count slots, with a valid image at @slot."""
    image = bytes(737280)
    files = {"A.IMG": image}
    files.update(("B%04u.IMG" % i, b"x") for i in range(count - 1))
    if slot:
        name = "B%04u.IMG" % (slot - 1)
        files[name] = image
        files["IMAGE_A.CFG"] = name
    return files



FONT_W = {"6x16": 6, "8x16": 8, "7x8": 7, "8x8": 8}
FONT_H = {"6x16": 16, "8x16": 16, "7x8": 8, "8x8": 8}


def oled_glyphs(font):
    """The firmware's glyphs of @font for ASCII by their columns' bytes, the
    top page's and then the bottom page's, bit 0 a column's top pixel, from
    the generated font as the harness decodes it."""
    w = FONT_W[font]
    glyphs = fr.font_glyphs(font)
    return {bytes([c & 0xff for c in glyphs[code]]
                  + [c >> 8 for c in glyphs[code]]): chr(code)
            for code in range(0x20, 0x7f)}


def oled_text(pixels, top, font, tall=True, wide=False):
    """The text of the OLED's row from pixel row @top of @pixels, rows of
    "." and "#": double height unless @tall is false, and double width if
    @wide. Each cell is the glyph that it shows, "@" for none, such as the
    phase spinner's."""
    glyphs, w, h = oled_glyphs(font), FONT_W[font], FONT_H[font]
    margin = 1 if w == 6 else 0
    sx, sy = (2 if wide else 1), (2 if tall else 1)
    text = ""
    for i in range((128 - margin) // w // sx):
        cols = []
        for page in (0, 8):
            for j in range(w):
                x = sx * (margin + i*w + j)
                cols.append(0 if page >= h else sum(
                    (pixels[top + sy * (page+b)][x] == "#") << b
                    for b in range(8)))
        text += glyphs.get(bytes(cols), "@")
    return text


# The image selector on an image, as it waits there, with
# autoselect-file-secs = 0: it starts on a folder, which it sorts first, and
# waits there too, autoselect-folder-secs = 0.
SELECTOR = ["sleep 3000", "key right"]
SELECTOR_FLASH = ["autoselect-folder-secs = 0", "autoselect-file-secs = 0"]
SELECTOR_FILES = {"GAMES/A.IMG": bytes(737280), "B.IMG": bytes(737280)}

class Case(fr.Case):

    def rows(self, name, commands, display, flash=(), files=PC):
        """The rows of the display, through FF OSD for an OLED, once the image
        is in and @commands have run."""
        r = fr.run(
            name, ["wait 10000 log Name:"] + list(commands)
            + ["sleep 500", "dump", "osd"],
            settings=["display = " + display]
            + ["lcd-rom = cyr"] * display.startswith("hd44780"),
            flash=flash, files=files)
        self.assertWaits(r, 1)
        lcd = display.startswith("hd44780")
        out = r.stdout.split("\nosd: ")
        rows = [
            line[1:-1] for line in out[0 if lcd else 1].splitlines()
            if line.startswith("|") and line.endswith("|")]
        return rows, r


class ThreeDigits(Case, unittest.TestCase):
    """A track over 99 shows all of its digits, on 16 columns too."""

    def test_lcd_16_columns(self):
        rows, r = self.rows("ffemu", steps(100), "hd44780-16x2")
        self.assertEqual(rows[1], "000/000  T:100.0", r.report())

    def test_oled_8x16(self):
        rows, r = self.rows(
            "ffemu", steps(100), "ssd1306-128x64",
            flash=["oled-font = 8x16"])
        self.assertEqual(rows[2], "000/000  T:100.0", r.report())


class SlotNumbers(Case, unittest.TestCase):
    """The denominator is the highest slot index by default, or the potential
    slot count with show-slot-count. Fields too wide for their
    three display cells show `???`."""

    COUNT = ["show-slot-count = yes"]

    def test_max_by_default(self):
        rows, r = self.rows(
            "ffemu", [], "hd44780-16x2", files=slot_files(13, 12))
        self.assertEqual(rows[1], "012/012  T:00.0 ", r.report())

    def test_count(self):
        rows, r = self.rows(
            "ffemu", [], "hd44780-16x2", files=slot_files(13, 12),
            flash=self.COUNT)
        self.assertEqual(rows[1], "012/013  T:00.0 ", r.report())

    def test_count_1000(self):
        rows, r = self.rows(
            "ffemu", [], "hd44780-16x2", files=slot_files(1000),
            flash=self.COUNT)
        self.assertEqual(rows[1], "000/???  T:00.0 ", r.report())

    def test_indexed_count(self):
        image = bytes(737280)
        files = {"DSKA0000.IMG": image, "DSKA0012.IMG": image}
        rows, r = self.rows(
            "ffemu", [], "hd44780-16x2", files=files,
            flash=self.COUNT + ["nav-mode = indexed"])
        self.assertEqual(rows[1], "000/013  T:00.0 ", r.report())

    def test_name_status_count(self):
        rows, r = self.rows(
            "ffemu", steps(3), "ssd1306-128x32", files=slot_files(13, 12),
            flash=self.COUNT + ["display-order = C,S", "osd-display-order = C,S"])
        self.assertEqual(rows[0], "012/013 B0011    0T03", r.report())

    def test_lcd_overflow(self):
        rows, r = self.rows(
            "ffemu", [], "hd44780-16x2", files=slot_files(1001, 1000))
        self.assertEqual(rows[1], "???/???  T:00.0 ", r.report())

    def test_name_status_overflow(self):
        rows, r = self.rows(
            "ffemu", steps(3), "ssd1306-128x64", files=slot_files(1001, 1000),
            flash=["display-order = 4,1", "osd-display-order = 4,1"])
        self.assertEqual(rows[0], "???/??? B0999    0T03", r.report())

    def check_led_overflow(self, display, count, slot, expected):
        r = fr.run(
            "ffemu", ["wait 10000 log Name:", "key select",
                      "wait 3000 segments " + expected],
            settings=["display = " + display], files=slot_files(count, slot))
        self.assertWaits(r, 2)

    def test_led_overflow(self):
        self.check_led_overflow(
            "tm1651-3digit", 1001, 1000, fr.led_segments("???"))

    def test_led_overflow_2_digits(self):
        self.check_led_overflow(
            "74hc164-2digit", 101, 100, fr.led_segments("??"))


class TracksShort(Case, unittest.TestCase):
    """show-tracks-short = yes: the side, `T` and the track at the status
    row's right; `W` in place of `T` while writing, `*` for a write-protected
    image."""

    SHORT = ["show-tracks-short = yes"]

    def test_lcd_16_columns(self):
        rows, r = self.rows(
            "ffemu", steps(3), "hd44780-16x2", flash=self.SHORT)
        self.assertEqual(rows[1], "000/000     0T03", r.report())

    def test_lcd_20_columns(self):
        rows, r = self.rows(
            "ffemu", steps(3) + ["key side"], "hd44780-20x4",
            flash=self.SHORT + ["display-type = lcd-20x04"])
        self.assertEqual(rows[2], "000/000         1T03", r.report())

    def test_oled(self):
        rows, r = self.rows(
            "ffemu", steps(100), "ssd1306-128x32", flash=self.SHORT)
        self.assertEqual(rows[2], "000/000         0T100", r.report())

    def test_writing(self):
        rows, r = self.rows(
            "ffemu", ["key write"], "hd44780-16x2", flash=self.SHORT)
        self.assertEqual(rows[1], "000/000     0W00", r.report())

    def test_write_protected(self):
        rows, r = self.rows(
            "ffemu", [], "hd44780-16x2",
            flash=self.SHORT + ["write-protect = yes"])
        self.assertEqual(rows[1], "000/000     0*00", r.report())

    def test_long_by_default(self):
        rows, r = self.rows("ffemu", steps(3), "hd44780-16x2")
        self.assertEqual(rows[1], "000/000  T:03.0 ", r.report())


class Apple2(Case, unittest.TestCase):
    """The apple2 firmware uses the long track layout by default and the short
    one with show-tracks-short. An LCD and FF OSD show the four phase bits as
    one uppercase hex digit; an OLED shows the phase spinner."""

    def test_lcd_16_columns(self):
        rows, r = self.rows(
            "ffemu-apple2", half_tracks(2), "hd44780-16x2", files=DSK)
        self.assertEqual(rows[1], "000/000  T:01.4 ", r.report())

    def test_lcd_20_columns(self):
        rows, r = self.rows(
            "ffemu-apple2", half_tracks(2), "hd44780-20x4",
            flash=["display-type = lcd-20x04"], files=DSK)
        self.assertEqual(rows[2], "000/000   T:01.4    ", r.report())

    def test_osd(self):
        rows, r = self.rows(
            "ffemu-apple2", half_tracks(2), "ssd1306-128x32", files=DSK)
        self.assertEqual(rows[2], "000/000   T:01.4     ", r.report())

    def test_osd_8x16(self):
        rows, r = self.rows(
            "ffemu-apple2", half_tracks(2), "ssd1306-128x64",
            flash=["oled-font = 8x16"], files=DSK)
        self.assertEqual(rows[2], "000/000  T:01.4 ", r.report())

    def test_short(self):
        rows, r = self.rows(
            "ffemu-apple2", half_tracks(2), "hd44780-16x2", files=DSK,
            flash=["show-tracks-short = yes"])
        self.assertEqual(rows[1], "000/000     4T01", r.report())

    def test_short_osd(self):
        rows, r = self.rows(
            "ffemu-apple2", half_tracks(2), "ssd1306-128x32", files=DSK,
            flash=["show-tracks-short = yes"])
        self.assertEqual(rows[2], "000/000          4T01", r.report())

    def test_three_digits(self):
        rows, r = self.rows(
            "ffemu-apple2", half_tracks(200), "ssd1306-128x32", files=DSK)
        self.assertEqual(rows[2], "000/000   T:100.1    ", r.report())

    def test_three_digits_8x16(self):
        rows, r = self.rows(
            "ffemu-apple2", half_tracks(200), "ssd1306-128x64",
            flash=["oled-font = 8x16"], files=DSK)
        self.assertEqual(rows[2], "000/000  T:100.1", r.report())

    def status_pixels(self, order, font, tracks=1, size=64):
        """The OLED's pixels, as rows of `.` and `#`, with display-order
        @order on a panel @size pixels high, once the head is @tracks half
        tracks in."""
        r = fr.run(
            "ffemu-apple2", ["wait 10000 log Name:"] + half_tracks(tracks)
            + ["sleep 500", "dump"],
            settings=["display = ssd1306-128x%d" % size],
            flash=["display-type = oled-128x%d" % size,
                   "display-order = " + order, "oled-font = " + font],
            files=DSK)
        self.assertWaits(r, 1)
        return [line for line in r.lines if line and set(line) <= set(".#")]

    def test_spinner_6x16_geometry(self):
        """Each phase is a rectangle, together 9x9 at (2, 3) in 12x16."""
        frames = [self.status_pixels("0,1", "6x16", n) for n in range(1, 5)]
        left = 1 + 14*6
        bars = {
            0: (range(4, 9), range(10, 12)),
            1: (range(2, 4), range(5, 10)),
            2: (range(4, 9), range(3, 5)),
            3: (range(9, 11), range(5, 10)),
        }
        for frame, side in zip(frames, (1, 2, 3, 0)):
            actual = {(x-left, y-16) for y in range(16, 32)
                      for x in range(left, left + 12) if frame[y][x] == "#"}
            xs, ys = bars[side]
            self.assertEqual(actual, {(x, y) for x in xs for y in ys},
                             f"phase {side}")

    def test_spinner_8x16_geometry(self):
        """The 14x14 glyph preserves its original shape exactly."""
        glyph = (0b1100000, 0b1111000, 0b0110000, 0b0000010,
                 0b0000110, 0b0000111, 0b0000011)
        frames = [self.status_pixels("0,1", "8x16", n) for n in range(1, 5)]
        for frame, side in zip(frames, (1, 2, 3, 0)):
            expected = set()
            for x in range(14):
                for y in range(14):
                    if not (glyph[min(y, 13-y)] & (1 << min(x, 13-x))):
                        continue
                    s = ((2 if y < 13-x else 3) if y < x
                         else (0 if y > 13-x else 1))
                    if s == side:
                        expected.add((105+x, 16+y))
            actual = {(x, y) for y in range(16, 32) for x in range(104, 120)
                      if frame[y][x] == "#"}
            self.assertEqual(actual, expected, f"phase {side}")

    def test_spinner_small_geometry(self):
        """Small fonts have the same 8x8 square, with four-pixel bars."""
        bars = {
            0: (range(2, 6), range(6, 8)),
            1: (range(0, 2), range(2, 6)),
            2: (range(2, 6), range(0, 2)),
            3: (range(6, 8), range(2, 6)),
        }
        for font, w, col in (("7x8", 7, 14), ("8x8", 8, 13)):
            left = col*w + (2*w - 8)//2
            for size, order, top in ((32, "N,S", 8), (32, "N,Sd,I", 12),
                                     (64, "N,S", 20)):
                with self.subTest(font=font, size=size, order=order):
                    frames = [self.status_pixels(order, font, n, size)
                              for n in range(1, 5)]
                    for frame, side in zip(frames, (1, 2, 3, 0)):
                        actual = {(x-left, y-top) for y in range(top, top+8)
                                  for x in range(left, left+8)
                                  if frame[y][x] == "#"}
                        xs, ys = bars[side]
                        expected = {(x, y) for x in xs for y in ys}
                        self.assertEqual(actual, expected, f"phase {side}")

    def check_spinner(self, font, x, w):
        """The spinner, @w pixels wide from @x, in the status row of double
        height is that of normal height, centered."""
        normal = self.status_pixels("0,1", font)
        tall = self.status_pixels("0,1d", font)
        spinner = [row[x:x+w] for row in normal[16:32]]
        self.assertIn("#", "".join(spinner))
        blank = ["." * w] * (7 if font == "8x16" else 8)
        bottom = ["." * w] * (9 if font == "8x16" else 8)
        self.assertEqual(
            [row[x:x+w] for row in tall[16:48]], blank + spinner + bottom)

    def test_spinner_double_height(self):
        self.check_spinner("6x16", 1 + 14*6, 12)

    def test_spinner_double_height_8x16(self):
        self.check_spinner("8x16", 13*8, 16)

    def test_error(self):
        """A mount error takes the whole status row, the phase spinner with
        it, as FF OSD gets the error screen's rows: the name, the message."""
        rows, r = self.rows(
            "ffemu-apple2", ["sleep 1000"], "ssd1306-128x64",
            flash=["display-type = oled-128x64", "oled-font = 8x16"],
            files={"BAD.HFE": b"HXCPICFE" + bytes(600)})
        self.assertTrue(rows[1].startswith("E31"), r.report())
        self.assertNotIn("000", rows[1], r.report())


class NameStatus(Case, unittest.TestCase):
    """Row 4 of display-order: the image's name, then its track in short at
    the row's right, a blank apart from the name, or the phase spinner on an
    OLED in Apple2 mode; on a row of 21 columns or more, the image's number
    before the name."""

    ORDER = ["display-order = 4,1", "osd-display-order = 4,1"]

    def test_lcd_16_columns(self):
        rows, r = self.rows(
            "ffemu", steps(3), "hd44780-16x2", flash=self.ORDER)
        self.assertEqual(rows[0], "A           0T03", r.report())

    def test_writing(self):
        rows, r = self.rows(
            "ffemu", ["key write"], "hd44780-16x2", flash=self.ORDER)
        self.assertEqual(rows[0], "A           0W00", r.report())

    def test_three_digits(self):
        rows, r = self.rows(
            "ffemu", steps(100), "hd44780-16x2", flash=self.ORDER)
        self.assertEqual(rows[0], "A          0T100", r.report())

    def test_oled(self):
        rows, r = self.rows(
            "ffemu", steps(3), "ssd1306-128x32", flash=self.ORDER)
        self.assertEqual(rows[0], "000/000 A        0T03", r.report())

    def test_lcd_40_columns(self):
        rows, r = self.rows(
            "ffemu", steps(3), "hd44780-40x2",
            flash=self.ORDER + ["display-type = lcd-40x02"])
        self.assertEqual(rows[0], "000/000 A" + 27 * " " + "0T03", r.report())

    def test_long_name_scrolls(self):
        """Within the columns that the track leaves it."""
        r = fr.run(
            "ffemu",
            ["wait 10000 log Name:",
             "wait 10000 display BCDEFGHIJKL 0T00"],
            settings=["display = hd44780-16x2"], flash=self.ORDER,
            files={"ABCDEFGHIJKLMNOPQRST.IMG": bytes(737280)})
        self.assertWaits(r, 2)

    def test_rows_scroll_apart(self):
        """The name scrolls in row 4, within the columns that the track
        leaves it, and not in row 0, which holds it whole."""
        r = fr.run(
            "ffemu", ["wait 10000 log Name:",
                      "wait 10000 display BCDEFGHIJKL 0T00", "sleep 50",
                      "dump"],
            settings=["display = hd44780-16x2"],
            flash=["display-order = 0,4"],
            files={"ABCDEFGHIJKLMNOP.IMG": bytes(737280)})
        self.assertWaits(r, 2)
        rows = [line[1:-1] for line in r.lines
                if line.startswith("|") and line.endswith("|")]
        self.assertEqual(rows[0], "ABCDEFGHIJKLMNOP", r.report())

    def test_three_digits_scroll(self):
        """A name that fits beside a track of two digits scrolls beside one
        of three."""
        r = fr.run(
            "ffemu", ["wait 10000 log Name:"] + steps(100)
            + ["wait 10000 display BCDEFGHIJK 0T100"],
            settings=["display = hd44780-16x2"], flash=self.ORDER,
            files={"ABCDEFGHIJK.IMG": bytes(737280)})
        self.assertWaits(r, 2)

    def selector_rows(self, display, flash=(), name="ABCDEFGHIJKLMNOP.IMG"):
        """The LCD's rows while the image selector waits on image @name."""
        r = fr.run(
            "ffemu", SELECTOR + ["sleep 500", "dump"],
            settings=["display = " + display],
            flash=self.ORDER + SELECTOR_FLASH + list(flash),
            files={"GAMES/A.IMG": bytes(737280), name: bytes(737280)})
        self.assertWaits(r, 0)
        return [line[1:-1] for line in r.lines
                if line.startswith("|") and line.endswith("|")], r

    def test_selector(self):
        """While no image is in, the row is the name's alone."""
        rows, r = self.selector_rows("hd44780-16x2")
        self.assertEqual(rows[0], "ABCDEFGHIJKLMNOP", r.report())

    def test_selector_40_columns(self):
        """Without the image's number either, which comes with the track."""
        rows, r = self.selector_rows(
            "hd44780-40x2", ["display-type = lcd-40x02"], "B.IMG")
        self.assertEqual(rows[0], "B" + 39 * " ", r.report())

    def test_apple2_lcd(self):
        rows, r = self.rows(
            "ffemu-apple2", half_tracks(2), "hd44780-16x2", flash=self.ORDER,
            files=DSK)
        self.assertEqual(rows[0], "TEST        4T01", r.report())

    def test_apple2_oled(self):
        """The spinner, which FF OSD gets as a hex digit, and the image's
        number on 21 columns, leaving eight columns for the name."""
        rows, r = self.rows(
            "ffemu-apple2", half_tracks(2), "ssd1306-128x32",
            flash=self.ORDER, files=DSK)
        self.assertEqual(rows[0], "000/000 TEST     4T01", r.report())

    def test_apple2_lcd_40_columns(self):
        rows, r = self.rows(
            "ffemu-apple2", half_tracks(2), "hd44780-40x2",
            flash=self.ORDER + ["display-type = lcd-40x02"], files=DSK)
        self.assertEqual(
            rows[0], "000/000 TEST" + 24 * " " + "4T01", r.report())


class SelectorOrder(Case, unittest.TestCase):
    """selector-display-order overrides display-order only while browsing;
    its default inherits display-order, including its wide rows."""

    def orders(self, display, flash):
        """The selector's rows, then the mounted image's rows."""
        r = fr.run(
            "ffemu", SELECTOR + ["sleep 500", "dump", "key select",
                                 "wait 10000 log Name:", "sleep 500", "dump"],
            settings=["display = " + display],
            flash=SELECTOR_FLASH + list(flash),
            files={"GAMES/A.IMG": bytes(737280), "B.IMG": bytes(737280)})
        self.assertWaits(r, 1)
        rows = [line[1:-1] for line in r.lines
                if line.startswith("|") and line.endswith("|")]
        self.assertEqual(len(rows), 4, r.report())
        return rows[:2], rows[2:], r

    def test_override(self):
        selector, mounted, r = self.orders(
            "hd44780-16x2",
            ["display-order = S,N", "selector-display-order = D,N"])
        self.assertEqual(selector, ["/" + 15 * " ", "B" + 15 * " "],
                         r.report())
        self.assertEqual(mounted, ["001/001  T:00.0 ", "B" + 15 * " "],
                         r.report())

    def test_inherits_display_order(self):
        selector, mounted, r = self.orders(
            "hd44780-16x2", ["display-order = D,N"])
        expected = ["/" + 15 * " ", "B" + 15 * " "]
        self.assertEqual(selector, expected, r.report())
        self.assertEqual(mounted, expected, r.report())

    def test_wide(self):
        """An explicit selector order has its own wide-row mask."""
        r = fr.run(
            "ffemu", SELECTOR + ["sleep 500", "dump"],
            settings=["display = ssd1306-128x32"],
            flash=SELECTOR_FLASH + ["display-type = oled-128x32",
                                    "selector-display-order = Nw,S"],
            files={"GAMES/A.IMG": bytes(737280), "B.IMG": bytes(737280)})
        self.assertWaits(r, 0)
        pixels = [line for line in r.lines if line and set(line) <= set(".#")]
        self.assertEqual(oled_text(pixels, 0, "6x16", wide=True), "B".ljust(10),
                         r.report())


class DoubleWidth(Case, unittest.TestCase):
    """A row given as `w` in display-order, double height and double width on
    an OLED: the left half of the row, magnified. The status row has a layout
    of its own there, the track alone at the row's right, the mode of the long
    form at its left. A 16-row font's default Apple2 spinner stretches with the
    row, while compact and small-font spinners keep their normal size. Row 4
    keeps its compact layout."""

    def pixels(self, name, commands, order, font, flash=(), files=PC,
               mounted=True):
        """The pixels of a 128x64 OLED, with display-order @order, once the
        image is in, if @mounted, and @commands have run."""
        wait = ["wait 10000 log Name:"] if mounted else []
        r = fr.run(
            name, wait + list(commands) + ["sleep 500", "dump"],
            settings=["display = ssd1306-128x64"],
            flash=["display-type = oled-128x64", "display-order = " + order,
                   "oled-font = " + font] + list(flash),
            files=files)
        self.assertWaits(r, len(wait))
        return [line for line in r.lines if line and set(line) <= set(".#")]

    def check(self, name, commands, order, expected, flash=(), files=PC,
              mounted=True):
        """The text of the double-width row that @order puts first, in each
        font, as @expected gives it."""
        for font, text in expected.items():
            with self.subTest(font=font):
                pixels = self.pixels(
                    name, commands, order, font, flash, files, mounted)
                self.assertEqual(oled_text(pixels, 0, font, wide=True), text)

    def test_name(self):
        self.check(
            "ffemu", [], "0w,1", {"6x16": "ABCDEFGHIJ", "8x16": "ABCDEFGH"},
            files={"ABCDEFGHIJKL.IMG": bytes(737280)})

    def test_status(self):
        self.check(
            "ffemu", steps(3), "1w,0",
            {"6x16": "    T:03.0", "8x16": "  T:03.0"})

    def test_status_three_digits(self):
        self.check(
            "ffemu", steps(100), "1w,0",
            {"6x16": "   T:100.0", "8x16": " T:100.0"})

    def test_status_short(self):
        self.check(
            "ffemu", steps(3), "1w,0",
            {"6x16": "000   0T03", "8x16": "000 0T03"},
            flash=["show-tracks-short = yes"])

    def test_status_short_three_digits(self):
        self.check(
            "ffemu", steps(100), "1w,0",
            {"6x16": "000  0T100", "8x16": "0000T100"},
            flash=["show-tracks-short = yes"])

    def test_status_slot_overflow(self):
        self.check(
            "ffemu", [], "1w,0",
            {"6x16": "???   0T00", "8x16": "??? 0T00"},
            flash=["show-tracks-short = yes"], files=slot_files(1001, 1000))

    def test_status_unmounted(self):
        """The slot number at the left, the image's type at the right."""
        self.check(
            "ffemu", SELECTOR, "1w,0",
            {"6x16": "001    IMG", "8x16": "001  IMG"},
            flash=SELECTOR_FLASH, files=SELECTOR_FILES,
            mounted=False)

    def test_info_unmounted(self):
        """The drive's free and total space at the row's right."""
        self.check(
            "ffemu", SELECTOR, "2w,0",
            {"6x16": "  0.3/0.3G", "8x16": "0.3/0.3G"},
            flash=SELECTOR_FLASH, files=SELECTOR_FILES,
            mounted=False)

    def test_name_status_unmounted(self):
        """Row 4 is the name's alone while no image is in."""
        self.check(
            "ffemu", SELECTOR, "4w,0",
            {"6x16": "ABCDEFGH  ", "8x16": "ABCDEFGH"},
            flash=SELECTOR_FLASH,
            files={"GAMES/A.IMG": bytes(737280),
                   "ABCDEFGH.IMG": bytes(737280)},
            mounted=False)

    def test_info_mounted(self):
        """The image's encoding, then its sides, density and cylinders at the
        row's right."""
        self.check(
            "ffemu", [], "2w,0", {"6x16": "MFM   DD80", "8x16": "MFM DD80"})

    def test_name_status(self):
        self.check(
            "ffemu", steps(3), "4w,1",
            {"6x16": "A     0T03", "8x16": "A   0T03"})

    def test_name_status_long(self):
        """A name that the row cannot hold, at the start of its scrolling:
        no blank before the track."""
        self.check(
            "ffemu", steps(3), "4w,1",
            {"6x16": "ABCDEF0T03", "8x16": "ABCD0T03"},
            files={"ABCDEFGHIJKL.IMG": bytes(737280)})

    def test_apple2_status(self):
        """The default long track, with the spinner enlarged with the row."""
        self.check(
            "ffemu-apple2", ["key phase-in"], "1w,0",
            {"6x16": "    T:00@@", "8x16": "  T:00@@"}, files=DSK)

    def test_apple2_status_short(self):
        self.check(
            "ffemu-apple2", ["key phase-in"], "1w,0",
            {"6x16": "000   @T00", "8x16": "000 @T00"}, files=DSK,
            flash=["show-tracks-short = yes"])

    def test_apple2_status_three_digits(self):
        self.check(
            "ffemu-apple2", half_tracks(200), "1w,0",
            {"6x16": "   T:100@@", "8x16": " T:100@@"}, files=DSK)

    def test_apple2_name_status(self):
        self.check(
            "ffemu-apple2", half_tracks(200), "4w,1",
            {"6x16": "ABC  @T100", "8x16": "ABC@T100"},
            files={"ABC.DSK": DSK["TEST.DSK"]})

    def test_name_status_osd(self):
        """FF OSD gets row 4 laid out for the row's whole width."""
        rows, r = self.rows(
            "ffemu", steps(3), "ssd1306-128x64",
            flash=["display-type = oled-128x64", "display-order = 4w,1",
                   "osd-display-order = 4,1"])
        self.assertEqual(rows[0], "000/000 A        0T03", r.report())

    def test_name_scrolls_apart(self):
        """The name scrolls in the double-width row, whose columns cannot
        hold it, and not in the row of normal width that FF OSD gets: one
        step in, after the first pause."""
        r = fr.run(
            "ffemu", ["wait 10000 log Name:", "sleep 2100", "dump", "osd"],
            settings=["display = ssd1306-128x64"],
            flash=["display-type = oled-128x64", "display-order = 0w,1",
                   "osd-display-order = 0,1"],
            files={"ABCDEFGHIJKLMNOP.IMG": bytes(737280)})
        self.assertWaits(r, 1)
        pixels = [line for line in r.lines if line and set(line) <= set(".#")]
        self.assertEqual(
            oled_text(pixels, 0, "6x16", wide=True), "BCDEFGHIJK", r.report())
        osd = [line[1:-1] for line in r.stdout.split("\nosd: ")[1].splitlines()
               if line.startswith("|") and line.endswith("|")]
        self.assertEqual(osd[0], "ABCDEFGHIJKLMNOP     ", r.report())

    def test_apple2_spinner(self):
        """The default wide row stretches the spinner in both dimensions."""
        for font, x, w, wide_x in (
                ("6x16", 85, 12, 98), ("8x16", 104, 16, 96)):
            with self.subTest(font=font):
                normal = self.pixels(
                    "ffemu-apple2", ["key phase-in"], "0,1", font, files=DSK)
                wide = self.pixels(
                    "ffemu-apple2", ["key phase-in"], "1w,0", font, files=DSK)
                spinner = [row[x:x+w] for row in normal[16:32]]
                scaled = ["".join(c * 2 for c in row)
                          for row in spinner for _ in range(2)]
                self.assertEqual(
                    [row[wide_x:wide_x+2*w] for row in wide[0:32]], scaled)

    def test_apple2_small_spinner_not_scaled(self):
        """Small-font spinners stay 8x8 and centered in wide rows too."""
        for font, normal_x, compact_x in (
                ("7x8", 101, 73), ("8x8", 108, 68)):
            with self.subTest(font=font):
                normal = self.pixels(
                    "ffemu-apple2", ["key phase-in"], "0,1", font, files=DSK)
                wide = self.pixels(
                    "ffemu-apple2", ["key phase-in"], "1w,0", font, files=DSK)
                compact = self.pixels(
                    "ffemu-apple2", ["key phase-in"], "1w,0", font, files=DSK,
                    flash=["show-tracks-short = yes"])
                expected = [row[normal_x:normal_x+8] for row in normal[20:28]]
                self.assertIn("#", "".join(expected))
                self.assertEqual(
                    [row[108:116] for row in wide[4:12]], expected)
                self.assertEqual(
                    [row[compact_x:compact_x+8] for row in compact[4:12]],
                    expected)

    def test_apple2_compact_spinner(self):
        """The compact wide row keeps the normal-sized 6x16 spinner."""
        normal = self.pixels(
            "ffemu-apple2", ["key phase-in"], "0,1", "6x16", files=DSK)
        wide = self.pixels(
            "ffemu-apple2", ["key phase-in"], "1w,0", "6x16", files=DSK,
            flash=["show-tracks-short = yes"])
        spinner = [row[85:97] for row in normal[16:32]]
        self.assertIn("#", "".join(spinner))
        blank = ["." * 12] * 8
        self.assertEqual(
            [row[75:87] for row in wide[0:32]], blank + spinner + blank)

    def test_osd(self):
        """FF OSD gets the status row of normal width."""
        rows, r = self.rows(
            "ffemu", steps(3), "ssd1306-128x64",
            flash=["display-type = oled-128x64", "display-order = 1w,0"])
        self.assertEqual(rows[2], "000/000   T:03.0     ", r.report())

    def test_lcd(self):
        """An LCD takes `w` as `d`: as a row of normal height."""
        rows, r = self.rows(
            "ffemu", steps(3), "hd44780-16x2",
            flash=["display-order = 1w,0"])
        self.assertEqual(rows, ["000/000  T:03.0 ", "A" + 15 * " "])

    def test_ff_cfg(self):
        """From FF.CFG, which the firmware puts in flash and resets: a reset
        ends a wait, so it is slept through. ffemu gives the rows by their
        letters."""
        files = dict(PC, **{"FF.CFG": "display-order = 1w,0\n"})
        r = fr.run(
            "ffemu", ["sleep 6000", "wait 10000 log Name:", "sleep 500",
                      "dump", "flash"],
            settings=["display = ssd1306-128x32"], files=files)
        self.assertWaits(r, 1)
        self.assertEqual(r.flash().get("display-order"), "Sw,N", r.report())
        pixels = [line for line in r.lines if line and set(line) <= set(".#")]
        self.assertEqual(oled_text(pixels, 0, "6x16", wide=True), "    T:00.0")


class DirectoryTrack(Case, unittest.TestCase):
    """Row Z combines the current directory with the same short track as C;
    without an image, the directory has the whole row."""

    def test_lcd(self):
        rows, r = self.rows(
            "ffemu", steps(3), "hd44780-16x2", flash=["display-order = Z,N"])
        self.assertEqual(rows[0], "/" + 11 * " " + "0T03", r.report())
        self.assertEqual(rows[1], "A" + 15 * " ", r.report())

    def test_apple2(self):
        rows, r = self.rows(
            "ffemu-apple2", half_tracks(2), "hd44780-16x2",
            flash=["display-order = Z,N"], files=DSK)
        self.assertEqual(rows[0], "/" + 11 * " " + "4T01", r.report())

    def test_wide(self):
        for font, expected in (("6x16", "/" + 5 * " " + "0T03"),
                               ("8x16", "/" + 3 * " " + "0T03")):
            with self.subTest(font=font):
                r = fr.run(
                    "ffemu", ["wait 10000 log Name:"] + steps(3)
                    + ["sleep 500", "dump"],
                    settings=["display = ssd1306-128x64"],
                    flash=["display-type = oled-128x64",
                           "display-order = Zw,N", "oled-font = " + font],
                    files=PC)
                self.assertWaits(r, 1)
                pixels = [line for line in r.lines
                          if line and set(line) <= set(".#")]
                self.assertEqual(oled_text(pixels, 0, font, wide=True), expected,
                                 r.report())

    def test_scrolls_within_remaining_columns(self):
        r = fr.run(
            "ffemu", ["wait 15000 log Name:",
                      "wait 10000 display /BCDEFGHIJK 0T00"],
            settings=["display = hd44780-16x2"],
            flash=["display-order = Z,N", "show-dir-slash = yes"],
            files={"ABCDEFGHIJKLMNOPQR/A.IMG": bytes(737280)})
        self.assertWaits(r, 2)

    def test_selector_has_no_track(self):
        selector, mounted, r = SelectorOrder.orders(
            self, "hd44780-16x2",
            ["display-order = S,N", "selector-display-order = Z,N"])
        self.assertEqual(selector[0], "/" + 15 * " ", r.report())
        self.assertEqual(mounted[0], "001/001  T:00.0 ", r.report())


class Letters(Case, unittest.TestCase):
    """display-order's rows by their initials, N, S, I, D, C, Z, and B for
    the blank row: the same layouts as the digits, which stay taken, in either
    case, in osd-display-order too; ffemu writes the letters back."""

    def oled(self, order):
        """A 128x64 OLED's pixels with display-order @order, once the image
        is in."""
        r = fr.run(
            "ffemu", ["wait 10000 log Name:"] + steps(3)
            + ["sleep 500", "dump"],
            settings=["display = ssd1306-128x64"],
            flash=["display-type = oled-128x64", "display-order = " + order],
            files=PC)
        self.assertWaits(r, 1)
        return [line for line in r.lines if line and set(line) <= set(".#")]

    def test_oled(self):
        self.assertEqual(self.oled("D,Nw,S"), self.oled("3,0w,1"))

    def test_lower_case(self):
        self.assertEqual(self.oled("d,nw,s"), self.oled("3,0w,1"))

    def test_lcd(self):
        """Combined, blank, status, info on a 20x4 LCD."""
        flash = ["display-type = lcd-20x04"]
        letters, r = self.rows("ffemu", steps(3), "hd44780-20x4",
                               flash=flash + ["display-order = C,B,S,I"])
        digits, _ = self.rows("ffemu", steps(3), "hd44780-20x4",
                              flash=flash + ["display-order = 4,7,1,2"])
        self.assertEqual(letters, digits, r.report())
        self.assertEqual(letters[1], " " * 20, r.report())

    def test_osd(self):
        letters, r = self.rows("ffemu", steps(3), "ssd1306-128x32",
                               ["osd-display-order = S,N"])
        digits, _ = self.rows("ffemu", steps(3), "ssd1306-128x32",
                              ["osd-display-order = 1,0"])
        self.assertEqual(letters, digits, r.report())

    def test_ff_cfg(self):
        """Through the firmware's own parser, from FF.CFG, in either case:
        the flash that it writes, as ffemu gives it."""
        files = dict(PC, **{"FF.CFG": "display-order = b,Sw,n\n"})
        r = fr.run("ffemu", ["sleep 6000", "wait 10000 log Name:", "flash"],
                   files=files)
        self.assertWaits(r, 1)
        self.assertEqual(r.flash().get("display-order"), "B,Sw,N",
                         r.report())

    def test_written_back(self):
        """Letters in flash come back as letters, digits as letters too."""
        for order, back in (("D,Nd,S", "D,Nd,S"), ("c,b,s", "C,B,S"),
                            ("z,b,s", "Z,B,S"), ("4w,1", "Cw,S"),
                            ("5w,1", "Zw,S")):
            with self.subTest(order=order):
                r = fr.run("ffemu", ["flash"],
                           flash=["display-order = " + order])
                self.assertEqual(r.flash().get("display-order"), back,
                                 r.report())


class FolderScroll(fr.Case, unittest.TestCase):
    """The folder's name scrolls in row 3, as the image's in row 0, where the
    row cannot hold it whole; in a double-width row within the columns that
    show, while FF OSD gets it whole. The image selector starts on the
    folder, the root's only entry, and enters it after
    autoselect-folder-secs, then mounts its image."""

    def test_lcd(self):
        """Once the image is in: the selector's name, the folder's in
        brackets, scrolls too."""
        r = fr.run(
            "ffemu", ["wait 15000 log Name:",
                      "wait 10000 display BCDEFGHIJKLMNOPQRSTU"],
            settings=["display = hd44780-20x4"],
            flash=["display-type = lcd-20x04", "show-dir-slash = no"],
            files={"ABCDEFGHIJKLMNOPQRSTUVWXY/A.IMG": bytes(737280)})
        self.assertWaits(r, 2)

    def test_slash_stays(self):
        """A slash prefix stays at the left while the name scrolls in the
        remaining 15 columns."""
        r = fr.run(
            "ffemu", ["wait 15000 log Name:",
                      "wait 10000 display /BCDEFGHIJKLMNOP"],
            settings=["display = hd44780-16x2"],
            flash=["display-type = lcd-16x02", "display-order = D,S",
                   "show-dir-slash = yes"],
            files={"ABCDEFGHIJKLMNOPQRSTUVWXY/A.IMG": bytes(737280)})
        self.assertWaits(r, 2)

    def test_double_width(self):
        """Seen every 200 ms for 5 s, through the pauses at its ends."""
        r = fr.run(
            "ffemu", ["wait 15000 log Name:"]
            + ["sleep 200", "dump", "osd"] * 25,
            settings=["display = ssd1306-128x64"],
            flash=["display-type = oled-128x64", "display-order = 3w,0",
                   "osd-display-order = 3,0"],
            files={"ABCDEFGHIJKL/A.IMG": bytes(737280)})
        self.assertWaits(r, 1)
        pixels = [line for line in r.lines if line and set(line) <= set(".#")]
        wide = {oled_text(pixels[i:i+64], 0, "6x16", wide=True)
                for i in range(0, len(pixels), 64)}
        self.assertIn("ABCDEFGHIJ", wide, r.report())
        self.assertIn("CDEFGHIJKL", wide, r.report())
        osd = {[line for line in part.splitlines() if line.startswith("|")][0]
               for part in r.stdout.split("\nosd: ")[1:]}
        self.assertEqual(osd, {"|ABCDEFGHIJKL         |"}, r.report())


class SmallFonts(fr.Case, unittest.TestCase):
    """The 7x8 and 8x8 fonts: four native rows on 128x32, and four rows of
    double height on 128x64, where display-order's single rows are doubled."""

    def rows(self, font, size, order, tall_rows=()):
        """Four text rows of an OLED of @size pixels high with @order."""
        r = fr.run(
            "ffemu", ["wait 10000 log Name:"] + steps(3)
            + ["sleep 100", "dump"],
            settings=["display = ssd1306-128x%d" % size],
            flash=["display-type = oled-128x%d" % size,
                   "display-order = " + order, "oled-font = " + font],
            files=PC)
        pixels = [line for line in r.lines if line and set(line) <= set(".#")]
        return [oled_text(pixels, top, font,
                          tall=(size == 64) or (index in tall_rows))
                for index, top in enumerate(range(0, size, size // 4))], r

    def check_contents(self, font, rows, report):
        """Name, status, info and directory on their respective rows."""
        self.assertTrue(rows[0].startswith("A"), report)
        self.assertIn("T:03.0", rows[1], report)
        self.assertIn("MFM", rows[2], report)
        self.assertTrue(rows[3].startswith("/"), report)

    def test_native_and_doubled_rows(self):
        for font in ("7x8", "8x8"):
            for size in (32, 64):
                with self.subTest(font=font, size=size):
                    rows, r = self.rows(font, size, "N,S,I,D")
                    self.check_contents(font, rows, r.report())

    def test_explicit_double_height_on_32(self):
        """A `d` row takes two of the four native 8-pixel rows."""
        for font in ("7x8", "8x8"):
            with self.subTest(font=font):
                rows, r = self.rows(font, 32, "N,Sd,I", (1,))
                self.assertTrue(rows[0].startswith("A"), r.report())
                self.assertIn("T:03.0", rows[1],
                              r.report())
                self.assertIn("MFM", rows[3], r.report())

    def test_double_width_on_64(self):
        """A `w` row is doubled in both dimensions, as with a 16-row font."""
        for font in ("7x8", "8x8"):
            with self.subTest(font=font):
                r = fr.run(
                    "ffemu", ["wait 10000 log Name:", "sleep 100", "dump"],
                    settings=["display = ssd1306-128x64"],
                    flash=["display-type = oled-128x64",
                           "display-order = Nw,S", "oled-font = " + font],
                    files=PC)
                pixels = [line for line in r.lines
                          if line and set(line) <= set(".#")]
                name = oled_text(pixels, 0, font, wide=True)
                status = oled_text(pixels, 16, font)
                self.assertTrue(name.startswith("A"), r.report())
                self.assertIn("T:00.0", status, r.report())

    def test_same_row_with_different_widths(self):
        """Repeated content rows keep their own `d` and `w` suffixes."""
        for font, expected in (("7x8", "ABCDE0T03"), ("8x8", "ABCD0T03")):
            with self.subTest(font=font):
                r = fr.run(
                    "ffemu", ["wait 10000 log Name:"] + steps(3)
                    + ["sleep 100", "dump", "flash"],
                    settings=["display = ssd1306-128x64"],
                    flash=["display-type = oled-128x64",
                           "display-order = Cd,Cw,C", "oled-font = " + font,
                           "show-tracks-short = no"],
                    files={"ABCDEFGHIJKL.IMG": bytes(737280)})
                self.assertWaits(r, 1)
                self.assertEqual(r.flash().get("display-order"), "Cd,Cw,C",
                                 r.report())
                pixels = [line for line in r.lines
                          if line and set(line) <= set(".#")]
                first = oled_text(pixels, 0, font)
                second = oled_text(pixels, 16, font, wide=True)
                third = oled_text(pixels, 32, font)
                self.assertEqual(second, expected, r.report())
                self.assertEqual(first, third, r.report())

    def test_wide_then_plain_same_row(self):
        """A plain repeated row stays narrow after a wide one on 128x64."""
        for font, expected in (("7x8", "ABCDEFGHIJKL  0T03"),
                               ("8x8", "ABCDEFGHIJK 0T03")):
            with self.subTest(font=font):
                r = fr.run(
                    "ffemu", ["wait 10000 log Name:"] + steps(3)
                    + ["sleep 100", "dump", "flash"],
                    settings=["display = ssd1306-128x64"],
                    flash=["display-type = oled-128x64",
                           "display-order = Cw,C", "oled-font = " + font,
                           "show-tracks-short = no"],
                    files={"ABCDEFGHIJKL.IMG": bytes(737280)})
                self.assertWaits(r, 1)
                self.assertEqual(r.flash().get("display-order"), "Cw,C",
                                 r.report())
                pixels = [line for line in r.lines
                          if line and set(line) <= set(".#")]
                self.assertEqual(oled_text(pixels, 16, font), expected,
                                 r.report())


def glyph_columns(font, text):
    """The pixel columns of @text in @font, each a tuple of its 16 pixels, top
    down, True where lit."""
    glyphs = {c: g for g, c in oled_glyphs(font).items()}
    w = FONT_W[font]
    cols = []
    for ch in text:
        g = glyphs[ch]
        for j in range(w):
            cols.append(tuple(
                bool((g[j] if b < 8 else g[w + j]) >> (b % 8) & 1)
                for b in range(16)))
    return cols


def row_columns(pixels, top, x0, x1, large=False, wide=False):
    """The pixel columns @x0 to @x1 - 1, at the font's own scale, of the
    OLED's text row from pixel row @top of @pixels, rows of "." and "#": of
    double height if @large, of double width too if @wide."""
    sy, sx = (2 if large else 1), (2 if wide else 1)
    return [tuple(pixels[top + sy*b][sx*x] == "#" for b in range(16))
            for x in range(x0, x1)]


class PixelScroll(fr.Case, unittest.TestCase):
    """With display-scroll-by-pixel = yes, an OLED scrolls a long name a pixel
    column at a time, at the speed that display-scroll-rate, per character,
    gives: in a double-width row a column of the font, two of the display;
    in row 4 only the name, beside its track. An LCD goes on by character.
    The OLED is seen every 25 ms from 1.8 s after the image is in, at
    display-scroll-rate = 300: 50 ms per pixel column of the 6x16 font after
    the pause of 2 s; the names are two characters too long."""

    def frames(self, order, font, name,
               flash=("display-scroll-by-pixel = yes",), nr=70):
        """@nr frames of a 128x64 OLED's pixels, with display-order @order and
        the image @name."""
        r = fr.run(
            "ffemu", ["wait 10000 log Name:", "sleep 1800"]
            + ["sleep 25", "dump"] * nr,
            settings=["display = ssd1306-128x64"],
            flash=["display-type = oled-128x64", "display-order = " + order,
                   "oled-font = " + font, "display-scroll-rate = 300"]
            + list(flash),
            files={name + ".IMG": bytes(737280)})
        self.assertWaits(r, 1)
        pixels = [line for line in r.lines if line and set(line) <= set(".#")]
        self.assertEqual(len(pixels), 64 * nr, r.report())
        return [pixels[i:i+64] for i in range(0, len(pixels), 64)], r

    def shifts(self, frames, stream, x0, n, large=False, wide=False):
        """The name's shift in each frame: the pixel columns of @stream that
        the top row's @n columns from @x0 show, None where none fit."""
        out = []
        for f in frames:
            cols = row_columns(f, 0, x0, x0 + n, large, wide)
            out.append(next((s for s in range(len(stream) - n + 1)
                             if stream[s:s+n] == cols), None))
        return out

    def check_by_pixel(self, shifts, end, r):
        """That @shifts go up from 0 to @end, and rest there, a column at a
        time: two between two looks at most, the OLED showing a new frame
        every 25 ms or so, which may miss a step."""
        self.assertNotIn(None, shifts, r.report())
        self.assertEqual(shifts[0], 0, shifts)
        self.assertEqual(shifts[-1], end, shifts)
        self.assertLessEqual(
            {b - a for a, b in zip(shifts, shifts[1:])}, {0, 1, 2}, shifts)

    def check_speed(self, shifts, w):
        """That a character of @w pixel columns goes by in the 300 ms that
        display-scroll-rate gives."""
        self.assertAlmostEqual(
            (shifts.index(2 * w) - shifts.index(w)) * 25, 300, delta=25)

    def test_6x16(self):
        name = "ABCDEFGHIJKLMNOPQRSTUVW"
        frames, r = self.frames("0,1", "6x16", name)
        shifts = self.shifts(frames, glyph_columns("6x16", name), 1, 126)
        self.check_by_pixel(shifts, 12, r)
        self.check_speed(shifts, 6)

    def test_8x16(self):
        name = "ABCDEFGHIJKLMNOPQR"
        frames, r = self.frames("0,1", "8x16", name)
        shifts = self.shifts(frames, glyph_columns("8x16", name), 0, 128)
        self.check_by_pixel(shifts, 16, r)
        self.check_speed(shifts, 8)

    def test_by_character(self):
        """By default, a character at a time, at the same speed."""
        name = "ABCDEFGHIJKLMNOPQRSTUVW"
        frames, r = self.frames("0,1", "6x16", name, flash=())
        shifts = self.shifts(frames, glyph_columns("6x16", name), 1, 126)
        self.assertNotIn(None, shifts, r.report())
        self.assertEqual(sorted(set(shifts)), [0, 6, 12], shifts)
        self.check_speed(shifts, 6)

    def test_double_width(self):
        """A column of the font at a time, in the 10 columns that show."""
        name = "ABCDEFGHIJKL"
        frames, r = self.frames("0w,1", "6x16", name)
        shifts = self.shifts(
            frames, glyph_columns("6x16", name), 1, 60, True, True)
        self.check_by_pixel(shifts, 12, r)

    def test_name_status(self):
        """In row 4 the name scrolls within its 8 columns, after the image's
        number; the track stays."""
        name = "ABCDEFGHIJ"
        frames, r = self.frames("4,1", "6x16", name)
        shifts = self.shifts(frames, glyph_columns("6x16", name), 49, 48)
        self.check_by_pixel(shifts, 12, r)
        tracks = {tuple(row_columns(f, 0, 97, 127)) for f in frames}
        self.assertEqual(
            tracks, {tuple(glyph_columns("6x16", " 0T00"))}, r.report())

    def test_endless(self):
        """With display-scroll-pause = 0, on through the gap after the name
        and round to its start."""
        name = "ABCDEFGHIJKLMNOPQRSTUVW"
        frames, r = self.frames(
            "0,1", "6x16", name, nr=100,
            flash=("display-scroll-by-pixel = yes",
                   "display-scroll-pause = 0"))
        shifts = self.shifts(
            frames, glyph_columns("6x16", name + "    " + name), 1, 126)
        self.assertNotIn(None, shifts, r.report())
        period = 6 * (len(name) + 4)
        steps = {(b - a) % period for a, b in zip(shifts, shifts[1:])}
        self.assertEqual(steps, {0, 1}, shifts)

    def test_lcd(self):
        """An LCD scrolls by character as before."""
        r = fr.run(
            "ffemu", ["wait 10000 log Name:",
                      "wait 5000 display BCDEFGHIJKLMNOPQ"],
            settings=["display = hd44780-16x2"],
            flash=["display-type = lcd-16x02",
                   "display-scroll-by-pixel = yes"],
            files={"ABCDEFGHIJKLMNOPQRSTUVW.IMG": bytes(737280)})
        self.assertWaits(r, 2)


class DirSlash(Case, unittest.TestCase):
    """The image selector names folders in brackets or with a prefix slash.
    Selector rows N and C and current-directory rows D and Z keep the slash at
    the left outside the scrolling window with show-dir-slash. The selector
    starts on the folder, then Select enters it and Left reaches its parent
    entry."""

    FILES = {"GAMES/A.IMG": bytes(737280), "B.IMG": bytes(737280)}

    def check(self, names, flash=(), ff_cfg=""):
        files = dict(self.FILES)
        files["FF.CFG"] = "autoselect-folder-secs = 0\n" + ff_cfg
        # The firmware writes FF.CFG's options to flash and resets, which
        # ends a wait: slept.
        r = fr.run(
            "ffemu", ["sleep 6000", "wait 10000 display " + names[0],
                      "key select", "sleep 500", "key left",
                      "wait 10000 display " + names[1]],
            settings=["display = hd44780-16x2"], flash=flash, files=files)
        self.assertWaits(r, 2)

    def test_brackets(self):
        self.check(["[GAMES]", "[..]"])

    def test_slash(self):
        self.check(["/GAMES", "/.."],
                   ff_cfg="show-dir-slash = yes\n")

    def test_slash_from_flash(self):
        self.check(["/GAMES", "/.."],
                   flash=["show-dir-slash = yes"])

    def check_selector_scroll(self, order):
        r = fr.run(
            "ffemu", ["wait 10000 display /ABCDEFGHIJKLMNO",
                      "wait 10000 display /BCDEFGHIJKLMNOP"],
            settings=["display = hd44780-16x2"],
            flash=["display-type = lcd-16x02", "display-order = " + order,
                   "show-dir-slash = yes", "autoselect-folder-secs = 0"],
            files={"ABCDEFGHIJKLMNOPQRSTUVWXY/A.IMG": bytes(737280)})
        self.assertWaits(r, 2)

    def test_selector_name_scroll(self):
        self.check_selector_scroll("N,S")

    def test_selector_combined_scroll(self):
        self.check_selector_scroll("C,S")

    def check_current_dir(self, title, flash=()):
        rows, r = self.rows(
            "ffemu", [], "hd44780-16x2",
            flash=["display-order = D,Z"] + list(flash),
            files={"GAMES/A.IMG": bytes(737280)})
        self.assertEqual(rows[0], title.ljust(16), r.report())
        self.assertEqual(rows[1], title.ljust(12) + "0T00", r.report())

    def test_current_dir_plain(self):
        self.check_current_dir("GAMES")

    def test_current_dir_slash(self):
        self.check_current_dir(
            "/GAMES", ["show-dir-slash = yes"])


class Errors(fr.Case, unittest.TestCase):
    """An error's code, `E` for FlashFloppy's own and `F` for FatFS's, on an
    error screen of its own, whatever display-order says: a mount error with
    the image's name above the message, both rows
    double height on a 128x64 OLED and single height on an LCD, and on a
    128x32 OLED the name after the message in one double row; the end of
    the drive's session, here a drive without an image, with the message
    alone in the status row, double height on an OLED. With
    display-error-wide the double rows are double width too, the message
    scrolling from its code. The message is the code and whatever follows
    it, so that these hold with the code's meaning after it and without."""

    BAD = {"BAD.HFE": b"HXCPICFE" + bytes(600)}
    NONE = {"README.TXT": b"No image here.\n"}

    def run_error(self, files, display, flash=(), wait="log **Error",
                  after=()):
        """The run, once the error is shown and @after has run."""
        r = fr.run(
            "ffemu", ["wait 10000 " + wait, "sleep 500", "dump", "osd"]
            + list(after),
            settings=["display = " + display], flash=flash, files=files)
        self.assertWaits(r, 1)
        return r

    def lcd(self, files, display, flash=(), wait="log **Error"):
        """The LCD's rows once the error is shown."""
        r = self.run_error(files, display, flash, wait)
        rows = [line[1:-1] for line in r.stdout.split("\nosd: ")[0]
                .splitlines() if line.startswith("|") and line.endswith("|")]
        return rows, r

    def oled(self, files, height, flash=(), wait="log **Error"):
        """The OLED's pixel rows once the error is shown."""
        r = self.run_error(
            files, "ssd1306-128x%u" % height,
            ["display-type = oled-128x%u" % height] + list(flash), wait)
        return [line for line in r.lines
                if line and set(line) <= set(".#")], r

    def test_mount_error(self):
        rows, r = self.lcd(self.BAD, "hd44780-16x2", wait="log Name:")
        self.assertEqual(rows[0], "BAD".ljust(16), r.report())
        self.assertTrue(rows[1].startswith("E31"), r.report())

    def test_mount_error_20x4(self):
        """The other rows blank."""
        rows, r = self.lcd(self.BAD, "hd44780-20x4",
                           flash=["display-type = lcd-20x04"],
                           wait="log Name:")
        self.assertEqual(rows[0], "BAD".ljust(20), r.report())
        self.assertTrue(rows[1].startswith("E31"), r.report())
        self.assertEqual(rows[2:], [" " * 20] * 2, r.report())

    def test_mount_error_oled64(self):
        """Both rows double height."""
        pixels, r = self.oled(self.BAD, 64, wait="log Name:")
        self.assertEqual(oled_text(pixels, 0, "6x16", wide=False),
                         "BAD".ljust(21), r.report())
        self.assertTrue(oled_text(pixels, 32, "6x16", wide=False).startswith("E31"),
                        r.report())

    def frames(self, files, flash, wide, wait="log Name:"):
        """The texts of a 128x32 OLED's double row, seen every 250 ms for 7 s
        once the error is shown: at rest first."""
        r = fr.run(
            "ffemu", ["wait 10000 " + wait]
            + ["sleep 250", "dump", "osd"] * 28,
            settings=["display = ssd1306-128x32"],
            flash=["display-type = oled-128x32"] + list(flash), files=files)
        self.assertWaits(r, 1)
        pixels = [line for line in r.lines if line and set(line) <= set(".#")]
        return [oled_text(pixels[i:i+32], 0, "6x16", wide=wide)
                for i in range(0, len(pixels), 32)], r

    def test_mount_error_oled32(self):
        """The message and the name after it in one double row."""
        pixels, r = self.oled(self.BAD, 32, wait="log Name:")
        text = oled_text(pixels, 0, "6x16", wide=False)
        self.assertTrue(text.startswith("E31"), r.report())
        self.assertTrue(text.rstrip().endswith(": BAD"), r.report())

    def test_mount_error_oled32_scrolls(self):
        """A long name scrolls into view after the message, which the row
        rests on first, until its end is at the row's end."""
        texts, r = self.frames(
            {"AVERYLONGIMAGENAME.HFE": b"HXCPICFE" + bytes(600)}, (), False)
        self.assertTrue(texts[0].startswith("E31"), r.report())
        self.assertNotIn("NAME", texts[0], r.report())
        self.assertTrue(any(t.endswith(": AVERYLONGIMAGENAME"[-21:])
                            for t in texts), r.report())

    def test_mount_error_oled32_wide(self):
        """Double width with display-error-wide, the name in view or
        scrolling by."""
        texts, r = self.frames(self.BAD, ["display-error-wide = yes"], True)
        self.assertTrue(texts[0].startswith("E31"), r.report())
        self.assertTrue(any("BAD" in t for t in texts), r.report())

    def test_session_end(self):
        """In the status row, the first blank; the log line says what the
        error means too."""
        rows, r = self.lcd(self.NONE, "hd44780-16x2",
                           wait="log **Error 34")
        self.assertEqual(rows[0], " " * 16, r.report())
        self.assertTrue(rows[1].startswith("E34"), r.report())

    def test_session_end_20x4(self):
        rows, r = self.lcd(self.NONE, "hd44780-20x4",
                           flash=["display-type = lcd-20x04"])
        self.assertEqual(rows[0], " " * 20, r.report())
        self.assertTrue(rows[1].startswith("E34"), r.report())
        self.assertEqual(rows[2:], [" " * 20] * 2, r.report())

    def test_session_end_oled32(self):
        """Double height over the whole panel."""
        pixels, r = self.oled(self.NONE, 32)
        self.assertTrue(oled_text(pixels, 0, "6x16", wide=False).startswith("E34"),
                        r.report())

    def test_session_end_oled64(self):
        """Double height where the mount error has it, below a blank row."""
        pixels, r = self.oled(self.NONE, 64)
        self.assertEqual(oled_text(pixels, 0, "6x16", wide=False), " " * 21,
                         r.report())
        self.assertTrue(oled_text(pixels, 32, "6x16", wide=False).startswith("E34"),
                        r.report())

    def test_display_order_ignored(self):
        """The user's display-order, the folder's row alone here, does not
        change the error screen, and comes back with the next button."""
        r = self.run_error(
            {"DIR/BAD.HFE": b"HXCPICFE" + bytes(600)}, "hd44780-16x2",
            ["display-order = 3"], wait="log Name:",
            after=["key right", "sleep 500", "dump"])
        rows = [line[1:-1] for line in r.stdout.splitlines()
                if line.startswith("|") and line.endswith("|")]
        self.assertEqual(rows[0], "BAD".ljust(16), r.report())
        self.assertTrue(rows[1].startswith("E31"), r.report())
        self.assertEqual(rows[-2:], ["DIR             ", " " * 16],
                         r.report())

    def test_display_order_w_ignored(self):
        """A `w` row of display-order, here the only one, neither."""
        pixels, r = self.oled(self.BAD, 64, ["display-order = 4w"],
                              wait="log Name:")
        self.assertTrue(oled_text(pixels, 32, "6x16", wide=False).startswith("E31"),
                        r.report())

    def test_wide(self):
        """With display-error-wide the message scrolls, its code first; FF
        OSD gets the status row whole. Seen every 250 ms for 5 s."""
        r = fr.run(
            "ffemu", ["wait 10000 log **Error"]
            + ["sleep 250", "dump", "osd"] * 20,
            settings=["display = ssd1306-128x32"],
            flash=["display-type = oled-128x32", "display-error-wide = yes"],
            files=self.NONE)
        self.assertWaits(r, 1)
        pixels = [line for line in r.lines if line and set(line) <= set(".#")]
        wide = {oled_text(pixels[i:i+32], 0, "6x16", wide=True)
                for i in range(0, len(pixels), 32)}
        self.assertTrue(any(t.startswith("E34") for t in wide), r.report())
        osd = {line for part in r.stdout.split("\nosd: ")[1:]
               for line in part.splitlines() if "E34" in line}
        self.assertEqual(len(osd), 1, r.report())
        self.assertTrue(osd.pop().startswith("|E34"), r.report())

    def test_wide_mount_error_oled64(self):
        """Both rows double width on a 128x64."""
        pixels, r = self.oled(self.BAD, 64, ["display-error-wide = yes"],
                              wait="log Name:")
        self.assertEqual(oled_text(pixels, 0, "6x16", wide=True), "BAD".ljust(10),
                         r.report())
        self.assertTrue(oled_text(pixels, 32, "6x16", wide=True).startswith("E31"),
                        r.report())


def rom_cells(codes, rom="cyr"):
    """Codes @codes as ffemu's LCD of character ROM @rom shows them in a
    dump: the character that each code's glyph stands for, from ffemu's
    table, and a white square for one without, the user-defined codes below
    the ROM's first among them."""
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..",
                        "..", "ffemu", "lcd_font_%s.h" % rom)
    with open(path) as f:
        text = f.read()
    uni = {}
    for m in re.finditer(r"/\* 0x([0-9a-f]{2}) \*/((?:\s*0x[0-9a-f]{4},?)+)",
                         text):
        for i, u in enumerate(re.findall(r"0x([0-9a-f]{4})", m.group(2))):
            uni[int(m.group(1), 16) + i] = int(u, 16)
    return "".join(chr(uni.get(c, 0) or 0x25a1) for c in codes)


# The Main Menu, entered with no drive mounted, and its item Font Test, two
# steps back from the first, past Exit.
MAIN_MENU = ["key remove", "sleep 500", "key select", "sleep 500"]
FONT_TEST = MAIN_MENU + ["key left", "sleep 200", "key left", "sleep 200",
                         "key select", "sleep 500"]


class FontTest(Case, unittest.TestCase):
    """The Main Menu's Font Test: every code of the display with its glyph,
    16 to a row and their codes on the row below, a page of one or two such
    pairs; Left and Right page, Select goes back to the menu."""

    LCD20 = ["display-type = lcd-20x04"]
    OLED64 = ["display-type = oled-128x64"]

    def oled(self, name, keys, flash, files=PC, display="ssd1306-128x64"):
        """The OLED's pixel rows on the font test's page that @keys show."""
        r = fr.run(name, ["wait 10000 log Name:"] + FONT_TEST + list(keys)
                   + ["sleep 300", "dump"], settings=["display = " + display],
                   flash=flash, files=files)
        self.assertWaits(r, 1)
        return [line for line in r.lines if line and set(line) <= set(".#")]

    def test_oled_menu_rows(self):
        """Both menu rows are double height where the display has room."""
        for font in FONT_H:
            for size in (32, 64):
                with self.subTest(font=font, size=size):
                    tall = (size == 64) or (FONT_H[font] == 8)
                    r = fr.run(
                        "ffemu", MAIN_MENU + ["dump"],
                        settings=["display = ssd1306-128x%d" % size],
                        flash=["display-type = oled-128x%d" % size,
                               "oled-font = " + font], files=PC)
                    self.assertEqual(r.returncode, 0, r.report())
                    pixels = [line for line in r.lines
                              if line and set(line) <= set(".#")]
                    height = FONT_H[font] * (2 if tall else 1)
                    rows = [oled_text(pixels, top, font, tall=tall)
                            for top in (0, height)]
                    width = len(rows[0])
                    self.assertEqual(
                        rows, [row.ljust(width) for row in (
                            "**Main Menu**", "MCU Info")], r.report())
                    self.assertTrue(all(
                        c == "." for row in pixels[2 * height:] for c in row),
                        r.report())

    def test_lcd_16x2(self):
        """One pair a page, the codes from 0x00, to the ROM as they are:
        CGRAM's eight, then MELT's capital soft sign and the rest; only the
        code ranges on the label rows; FF OSD beside it with the same rows."""
        rows, r = self.rows("ffemu", FONT_TEST, "hd44780-16x2")
        self.assertEqual(rows, [rom_cells(range(0x00, 0x10)),
                                "00-0F" + " " * 11], r.report())
        osd = r.stdout.split("\nosd: ")[1].splitlines()
        self.assertEqual(osd[2], "|00-0F" + " " * 11 + "|", r.report())

    def test_paging(self):
        """Right to the next 16 codes, Left from the first to the last 16,
        Select back to the menu."""
        rows, r = self.rows("ffemu", FONT_TEST + ["key right"],
                            "hd44780-16x2")
        self.assertEqual(rows, [rom_cells(range(0x10, 0x20)),
                                "10-1F" + " " * 11], r.report())
        rows, r = self.rows("ffemu", FONT_TEST + ["key left"],
                            "hd44780-16x2")
        self.assertEqual(rows, [rom_cells(range(0xf0, 0x100)),
                                "F0-FF" + " " * 11], r.report())
        rows, r = self.rows("ffemu", FONT_TEST + ["key select"],
                            "hd44780-16x2")
        self.assertEqual(rows, ["**Main Menu**   ", "Font Test       "],
                         r.report())

    def test_lcd_20x4(self):
        """Two pairs a page, in the rows' own order, only their codes on the
        label rows."""
        rows, r = self.rows("ffemu", FONT_TEST + ["key right"],
                            "hd44780-20x4", self.LCD20)
        self.assertEqual(rows, [rom_cells(range(0x20, 0x30)) + "    ",
                                "20-2F" + " " * 15,
                                rom_cells(range(0x30, 0x40)) + "    ",
                                "30-3F" + " " * 15], r.report())

    def test_oled_128x64(self):
        """Four rows of single height, read by the firmware's glyphs, in each
        font: ASCII's at 0x40, only their codes on the label rows."""
        for font in ("6x16", "8x16"):
            with self.subTest(font=font):
                pixels = self.oled("ffemu", ["key right", "sleep 200",
                                             "key right"],
                                   self.OLED64 + ["oled-font = " + font])
                width = len(oled_text(pixels, 0, font, False, False))
                self.assertEqual(
                    [oled_text(pixels, top, font, False, False)
                     for top in (0, 16, 32, 48)],
                    [row.ljust(width) for row in (
                        "@ABCDEFGHIJKLMNO", "40-4F",
                        "PQRSTUVWXYZ[\\]^_", "50-5F")])

    def test_oled_small(self):
        """Small fonts show two glyph/label pairs on either OLED size."""
        for font in ("7x8", "8x8"):
            for size in (32, 64):
                with self.subTest(font=font, size=size):
                    display = "ssd1306-128x%d" % size
                    pixels = self.oled(
                        "ffemu", ["key right", "sleep 200", "key right"],
                        ["display-type = oled-128x%d" % size,
                         "oled-font = " + font], display=display)
                    width = len(oled_text(pixels, 0, font, tall=size == 64))
                    self.assertEqual(
                        [oled_text(pixels, top, font, tall=size == 64)
                         for top in range(0, size, size // 4)],
                        [row.ljust(width) for row in (
                            "@ABCDEFGHIJKLMNO", "40-4F",
                            "PQRSTUVWXYZ[\\]^_", "50-5F")])

    def test_oled_low_codes(self):
        """The low character cells show currency and Central European letters,
        not the former spinner's control codes; only NUL is unassigned there."""
        r = fr.run("ffemu-apple2", ["wait 10000 log Name:"] + FONT_TEST
                   + ["dump", "key right", "sleep 300", "dump"],
                   settings=["display = ssd1306-128x32"], files=DSK)
        self.assertWaits(r, 1)
        lines = [line for line in r.lines if line and set(line) <= set(".#")]
        pages = (lines[:32], lines[32:64])
        cells = [tuple(row[1 + 6*i:7 + 6*i] for row in page[:16])
                 for page in pages for i in range(16)]
        self.assertTrue(any("#" in row for row in cells[0]), r.report())
        for cell in cells[1:]:
            self.assertNotEqual(cell, cells[0], r.report())
        self.assertEqual(oled_text(pages[1], 16, "6x16", False, False),
                         "10-1F" + " " * 16)


if __name__ == "__main__":
    unittest.main()
