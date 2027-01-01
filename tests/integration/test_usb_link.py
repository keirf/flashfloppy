"""USB link: status and settings which the firmware reports to a USB device
that emulates a drive, by writing to USBLINK.SYS (see docs/usb-link.md)."""

import concurrent.futures
import os
import re
import tempfile
import threading
import unittest

import ffemu_run as fr

LINK = "USBLINK.SYS"
OFFER = b"USBLINK2".ljust(4096, b"\0")

with open(os.path.join(fr.ROOT, "examples", "FF.CFG")) as f:
    DEFAULTS = dict(re.findall(r"^([a-z0-9-]+) = (.+?)\s*$", f.read(), re.M))

# Together these use every keyword, and numbers at their limits.
VARIANTS = [
    {"interface": "amiga", "pin02": "nchg", "pin34": "rdy",
     "write-protect": "yes", "max-cyl": "82", "track-change": "realtime",
     "write-drain": "eot", "motor-delay": "120", "chgrst": "pa14",
     "display-type": "oled-128x64-rotate-narrower-inverse-hflip",
     "oled-font": "8x16", "display-order": "3,0d,1",
     "rotary": "quarter,v2,reverse",
     "twobutton-action": "rotary-fast,reverse", "notify-volume": "7,slotnr",
     "da-report-version": '"v3.0.0.0"', "indexed-prefix": '"AB"',
     "nav-scroll-rate": "65535", "image-on-startup": "static",
     "nav-mode": "indexed", "usb-link": "yes"},
    {"interface": "ibmpc-hdout", "host": "pc98", "pin02": "low",
     "pin34": "ndens", "display-type": "lcd-20x04", "chgrst": "delay-3",
     "write-drain": "realtime", "folder-sort": "small",
     "sort-priority": "none", "rotary": "trackball",
     "twobutton-action": "htu", "display-on-activity": "sel",
     "show-filename-ext": "auto", "display-off-secs": "255",
     "display-scroll-rate": "1234", "extend-image": "no", "nav-loop": "no",
     "hfe-rpm": "1023", "hfe-step": "2", "step-volume": "0",
     "osd-display-order": "7,2", "side-select-glitch-filter": "9",
     "image-on-startup": "init", "nav-mode": "native"},
    {"interface": "shugart", "host": "ibm-3174", "pin02": "high",
     "pin34": "nrdy", "display-type": "oled-128x32-narrow-ztech-slow",
     "rotary": "none", "index-suppression": "no", "folder-sort": "never",
     "sort-priority": "files", "twobutton-action": "eject",
     "display-on-activity": "no", "show-filename-ext": "yes",
     "display-order": "0,1,2,3", "oled-contrast": "0",
     "head-settle-ms": "255", "display-probe-ms": "0", "osd-columns": "16",
     # The longest text that the settings can come to, or near it
     "da-report-version": '"0123456789abcde"',
     "indexed-prefix": '"ABCDEFG"'},
    {"interface": "jppc-hdout", "pin02": "dens", "pin34": "chg",
     "rotary": "half,v2", "twobutton-action": "rotary",
     "display-type": "lcd"},
    {"interface": "jppc", "rotary": "buttons,reverse"},
    {"interface": "ibmpc"},
] + [{"host": h} for h in (
    "acorn akai casio dec ensoniq fluke gem memotech msx nascom pc-dos "
    "tandy-coco ti99 uknc unspecified").split()]


def items(sectors):
    text = sectors.split(b"\0", 1)[0].decode()
    assert text.endswith("\n"), text
    return dict(line.split(" = ", 1) for line in text.splitlines())


class UsbLink(fr.Case, unittest.TestCase):

    def link(self, files, commands=("sleep 9000",)):
        """The status and settings reported, after @commands."""
        r = fr.run("ffemu", list(commands) + ["flash"], files={
            LINK: OFFER, "DISK.ADF": bytes(901120), **files})
        self.assertEqual(r.returncode, 0, r.report())
        got = r.files.get(LINK)
        if got is None:
            return r, None, None
        self.assertEqual(len(got), 4096)
        self.assertEqual(got[:512], OFFER[:512], "device's own sector")
        return r, items(got[512:1024]), items(got[1024:])

    def test_factory_defaults(self):
        r, status, settings = self.link({})
        self.assertEqual(settings, DEFAULTS, r.report())
        # In the order of FF.CFG, too: so FF.CFG can be made from it.
        self.assertEqual(list(settings), list(DEFAULTS))

    def test_settings(self):
        """What FF.CFG says is what is reported back, in the same words."""
        for v in VARIANTS:
            with self.subTest(v):
                want = {**DEFAULTS, **v}
                r, status, settings = self.link({"FF.CFG": "".join(
                    "%s = %s\n" % i for i in want.items())})
                self.assertEqual(settings, want)

    def test_status(self):
        r, status, _ = self.link({"DISK2.ADF": bytes(901120)})
        self.assertEqual(status["version"], fr.version("ffemu"))
        self.assertEqual(status["mcu"], "stm32f105")
        self.assertEqual(status["chip"], "AT32F415")
        self.assertEqual(status["error"], "0")
        self.assertEqual(status["ejected"], "no")
        self.assertEqual(status["writing"], "no")
        self.assertIn(int(status["uptime"]), range(6, 11))
        # Once a second while nothing changes, more often when it does
        self.assertGreaterEqual(int(status["report"]), 5)
        self.assertLessEqual(int(status["report"]), 40)
        self.assertLessEqual(int(status["settings"]), int(status["report"]))

    def test_eject_button(self):
        """An image ejected with the button is reported, until it is back."""
        eject = ["sleep 4000", "key select", "sleep 2500"]
        r, status, _ = self.link({}, eject)
        self.assertEqual(status["ejected"], "yes", r.report())
        r, status, _ = self.link({}, eject + ["key select", "sleep 2500"])
        self.assertEqual(status["ejected"], "no", r.report())

    def requests(self, *requests, selected=False):
        """The final request and state, and whether the volume was mounted
        again (then the settings are reported again, too), when the device makes @requests, one
        every two seconds from the fourth on, while the host has the drive
        @selected or not. In real time, as the device's writes are not part
        of the script."""
        with tempfile.TemporaryDirectory(prefix="ffemu-test-") as tmp:
            image = os.path.join(tmp, "drive.img")
            r = fr.run("ffemu", ["save " + image], files={
                LINK: OFFER, "DISK.ADF": bytes(901120)})
            self.assertEqual(r.returncode, 0, r.report())
            with open(image, "rb") as f:
                at = f.read().index(OFFER[:512])

            def ask(request):
                with open(image, "r+b") as f:
                    f.seek(at)
                    f.write((b"USBLINK2\n" + request).ljust(512, b"\0"))

            timers = [threading.Timer(4 + 2 * i, ask, [request])
                      for i, request in enumerate(requests)]
            for t in timers:
                t.start()
            # The host selects the drive from the start
            r = fr.run("ffemu", ([] if selected else ["key sel"]) + [
                "sleep %u" % (6000 + 2000 * len(requests))],
                       drive_image=image, clock="host")
            for t in timers:
                t.join()
            self.assertEqual(r.returncode, 0, r.report())
            status = items(r.files[LINK][512:1024])
            self.assertEqual(status["reload"], "no", r.report())
            return (status["request"], status["ejected"],
                    status["settings"] != "1")

    def test_requests(self):
        cases = (
            (("7", "yes", False), b"request = 7 eject\n"),
            (("8", "no", False), b"request = 7 eject\n", b"request = 8 insert\n"),
            (("7", "yes", False), b"request = 7 eject\n", b"request = 7 insert\n"),
            (("4294967295", "no", False), b"request = 4294967295 dance\n"),
            (("0", "no", False), b"request = eject\n"),
            # Still ejected, as the volume says so
            (("8", "yes", True), b"request = 7 eject\n", b"request = 8 reload\n"),
            # Only if it is ejected
            (("7", "no", False), b"request = 7 reload\n"))
        with concurrent.futures.ThreadPoolExecutor() as pool:
            got = [pool.submit(self.requests, *c[1:]) for c in cases]
            for (want, *requests), g in zip(cases, got):
                with self.subTest(requests):
                    self.assertEqual(g.result(), want)

    def test_request_waits(self):
        """The host is not disturbed while it uses the drive."""
        self.assertEqual(
            self.requests(b"request = 7 eject\n", selected=True),
            ("0", "no", False))

    def test_off(self):
        """No reports if switched off, or if the device does not ask."""
        for files in ({"FF.CFG": "usb-link = no\n"},
                      {LINK: b"other".ljust(4096, b"\0")},
                      {LINK: OFFER[:2048]}):
            with self.subTest(files):
                r, status, _ = self.link(files, ["sleep 6000"])
                if files.get("FF.CFG"):
                    # Switched off once FF.CFG has been read
                    first = int(status["report"]) if status else 0
                    self.assertLessEqual(first, 1)
                else:
                    self.assertIsNone(status)


if __name__ == "__main__":
    unittest.main()
