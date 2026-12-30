# USB link: for USB devices that emulate a drive

FlashFloppy reads its disk images from a USB drive. That "drive" can also be a
small computer which only behaves like one: for example a touch screen with
Wi-Fi which offers one disk image at a time. This page describes how such a
device can

* show what the Gotek is doing: track, side, reading or writing, errors;
* show and change the settings of FlashFloppy;
* update FlashFloppy without anybody pressing buttons on the Gotek.

The link needs no extra wires, and no USB driver on either side. Everything
goes through a few small files on the emulated drive.

**Ordinary USB drives are not affected.** FlashFloppy looks for two files when a
drive is mounted. If they do not exist then nothing else happens, and nothing is
ever written.

Users can turn all of this off in `FF.CFG`:

    usb-link = no


## 1. Status and settings: `USBLINK.SYS`

### What the device provides

A file `USBLINK.SYS` in the root folder. It must

* be at least 4096 bytes (8 sectors of 512 bytes) in size;
* be stored in one piece, that is, in consecutive clusters;
* begin with the 8 characters `USBLINK2`.

If any of these is not the case then FlashFloppy ignores the file.

| Sector | Written by  | Content                                      |
|--------|-------------|----------------------------------------------|
| 0      | the device  | `USBLINK2`. The rest is reserved: write zeros |
| 1      | FlashFloppy | Status                                       |
| 2 to 7 | FlashFloppy | Settings                                     |

FlashFloppy writes to these sectors directly. It does not change the size, the
date or anything else about the file. The device sees ordinary write commands
for sectors that it knows, and need not understand the filesystem for that.

The device should not store these writes in flash memory: there is at least one
each second.

### Format

Status and settings are text (ASCII), one item per line:

    name = value

Lines end with a single newline character. The text ends with a NUL byte, and
the rest of its last sector is filled with NUL bytes. The text of the settings
continues from one sector to the next, also in the middle of a line.

To remain compatible with later versions, a device must ignore names that it
does not know, and must not rely on the order of lines, or on any one of them
being there.

### Status

FlashFloppy reports its status

* when any of `track`, `side`, `selected`, `writing`, `direct-access`,
  `ejected` or `error` has changed, but no sooner than 50 milliseconds after
  the last report;
* otherwise once each second.

If there is no report for a few seconds then the Gotek is busy with something
else, or has restarted, or is switched off.

| Name            | Value                                                      |
|-----------------|------------------------------------------------------------|
| `report`        | Number of this report. Counts from 1 when FlashFloppy starts |
| `version`       | Version of FlashFloppy                                     |
| `mcu`           | `stm32f105` (also for AT32F415) or `at32f435`: which firmware the Gotek needs |
| `uptime`        | Seconds since FlashFloppy started                          |
| `reset`         | Why it started: `power`, `software` or `other` (reset pin) |
| `track`         | Current track, from 0                                      |
| `side`          | Current side, `0` or `1`                                   |
| `selected`      | `yes` while the host selects the drive                     |
| `writing`       | `yes` while the host writes                                |
| `direct-access` | `yes` while the host uses Direct Access mode (HxC)         |
| `ejected`       | `yes` if the image is ejected on the Gotek                 |
| `error`         | `0`, or the number of the error that the Gotek displays    |
| `settings`      | Number of the report that came with the current settings   |

`selected` and `writing` are samples, taken when the report is made. A short
access can fall between two reports.

After an error FlashFloppy stops until a button is pressed or the USB device is
connected again. The report with the error is the last one until then.

Example:

    report = 42
    version = 3.44
    mcu = stm32f105
    uptime = 40
    reset = power
    track = 0
    side = 1
    selected = yes
    writing = no
    direct-access = no
    ejected = no
    error = 0
    settings = 1

### Settings

These are all options of FlashFloppy with their current values, in the way that
`FF.CFG` has them and in the same order: that is, the text is a valid `FF.CFG`.
See [`examples/FF.CFG`](../examples/FF.CFG) for what they mean.

FlashFloppy writes the settings before its first status report, and again
whenever they have changed. It always writes them completely before the status
report whose `settings` refers to them. So a device should read them when that
number has changed.


## 2. Changing settings: `FF.CFG`

There is no special mechanism. The device offers a file `FF.CFG` and then
disconnects from USB and connects again, as if the drive was pulled out and
plugged in. FlashFloppy reads the file when it mounts the drive. It remembers
the settings in its own flash memory.

* `FF.CFG` should contain **all** options: FlashFloppy applies the file on top of
  its factory defaults, not on top of the current settings. The easiest way is
  to take the reported settings, change some values, and write out all of them.
  Options which the device does not know are then kept too.
* Without an `FF.CFG` the settings remain as they are. A device that does not
  want to change any should not offer the file.
* A change of `display-type`, `oled-font` or `oled-contrast` restarts
  FlashFloppy.


## 3. Updates

The device can offer another version of FlashFloppy, which is then installed
without anybody pressing buttons on the Gotek. See
[`auto-update.md`](auto-update.md). When the status reports the new version, the
device should remove the files of the update.


## Differences between versions

`USBLINK1` was used during development, with a binary format. It was never part
of a release.
