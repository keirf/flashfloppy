# ffemu

Runs the FlashFloppy user interface in a terminal, with no Gotek hardware.
Windows (Git Bash / Cygwin / MSYS2) and Linux are supported. The firmware's own
code (`src/main.c`, the display driver, FatFS, the image handlers) is compiled
for the host and draws on an emulated display, reads an emulated USB drive, and
takes the keyboard for its buttons and rotary encoder. It is intended to help
UI/UX development of FlashFloppy - working on menus, display layout and fonts
without flashing a device.

On the floppy interface, the keyboard also stands in for the host computer's
signals that select the drive and move its head, so that the track display can
be watched as a computer would drive it. An image can be selected and is
opened, so a bad image is reported as on the device, but no data flows.

Written with the help of Claude.

## Building

    make -C ffemu [O=<path>] [TARGET=shugart|apple2]

The plain `make` at the repo root builds all the ffemu flavors including the
minimal_ui one, along with the firmware and with the same `O=`, so that a
firmware change that breaks ffemu fails the regular build.

The minimal_ui flavor is `out/ffemu/minimal-ui/ffemu-minimal-ui`: it is the
apple2 firmware built with `MINIMAL_UI=1`. It is intended for testing the
features suppressed by minimal_ui, and is not included in release packs. Its
settings and logs go to `ffemu-minimal-ui/`.

The program is `out/ffemu/shugart/ffemu-shugart` under `<path>`, which defaults
to the top of the source tree. `TARGET=apple2` builds
`out/ffemu/apple2/ffemu-apple2` instead, which runs the Apple2 firmware: it
lists only HFE images, and its board code is that of the release, which keeps
the rotary encoder where the Apple2 debug build puts two stepper phases. The
two programs keep their settings and logs apart, in `ffemu-shugart/` and
`ffemu-apple2/` of the directories below. The build needs a C compiler,
`objcopy`, Python 3 (for the font and configuration generators of the firmware
build) and the wide-character "ncurses" library with its headers:
`ncurses-devel` on Cygwin/MSYS2, `libncurses-dev` on Debian and Ubuntu. On
Cygwin/MSYS2 everything but the runtime DLL is linked statically, so the
program built there also runs in any Git Bash.

For a Windows with no MSYS2, Cygwin or Git Bash, `ffemu/win/mk_dist.sh <out>
<folder>`, run in the MSYS2 shell after the build, makes `<folder>` from the
programs in `<out>`, the build's `out/`: the programs in `bin/`; the runtime
DLL, its console helper, without which a program in mintty shows a console
window, and MSYS2's mintty, the terminal of Git Bash and MSYS2, in
`runtime/usr/bin/`, so that `runtime/` is the runtime's root, with its mount
table in `runtime/etc/fstab`, which makes `/tmp` the Windows temporary folder,
the terminal types in `runtime/usr/share/terminfo/`, without which the
runtime's ncurses cannot start, and the licenses; and a `.cmd` launcher for
each program, named after it, onto which a folder or an image can be dropped;
each names its program and calls `bin/launch.cmd`, which runs it in that mintty
on the folder's runtime, the program finding the runtime's DLL on `PATH`,
`bin/` having none. The program keeps its settings and log in
`bin/<program>/`, and mintty its own in `bin/mintty/config`, so that nothing
goes into the user's profile folder. That file starts with `xterm-256color`,
120x50 and the VGA palette, mintty's theme `vga`, its themes
being in `runtime/usr/share/mintty/themes/`, and has mintty take Braille, which
its font lacks, from Segoe UI Symbol at the font's size, where Windows'
fallback takes the same font shrunk to three quarters.

## Running

    ffemu-shugart [<directory> | <image> | <disk>]

The USB drive holds the files and folders of `<directory>` as a FAT32 volume,
or as a FAT16 one, chosen in the Externals dialog, key `8`, for what the device
is connected to, or by `usb-fat = fat16` in the settings (see below): its
clusters of 4 KB doubled as far as 32 KB to fit, up to 2 GB, and a root folder
of 512 entries. File contents are read from the host when the firmware asks for
them; a change of the file system in the dialog inserts the drive again.
Alternatively, the drive is read from an image file of a whole drive (as `dd`
makes it, with or without a partition table, FAT12, FAT16 or FAT32), or from a
disk itself, such as a real USB drive: `/dev/sdb` on Linux, or `/dev/sdb` for
`\\.\PhysicalDrive1` on Cygwin/MSYS2. Reading a disk needs `sudo` on Linux,
which leaves the settings and the log in the home of the user who ran it, and a
terminal started as administrator on Windows; ffemu says so when it is denied.
On Windows, a partition of a USB drive, such as `/dev/sdf1`, can be read
without: the firmware finds the FAT volume at its start as on a drive without a
partition table. Without an argument, ffemu takes the first partition of the
USB drive attached, if there is just one; if there are more, it lists them,
each on a line that ends with that partition, such as
`Generic Flash Disk, 1.9 GB, J: is /dev/sdf1`, to give as the argument; if
there is none, it says so and asks for a directory, an image or a disk.

The firmware does write to the drive (it keeps the last selected image in
`IMAGE_A.CFG`, which Status shows as the firmware wrote it, its line ends as
`\r` and `\n`; and the dump of its flash settings, `FLASH.DMP`, which Status
then marks as "virtual from fw", adding "masks drive's" when the drive's medium
holds a `FLASH.DMP` of its own; one only on the medium is marked "exists on
drive"). Either file's name is dark gray, with "absent", when the firmware sees
no such file, and alone while the drive is out. Such writes never reach the
host files, the image or the disk: they go to a temporary file and last until
the drive is removed. They survive a power cycle, as on a real drive, provided
that the files of the directory, or the image, have not changed in between.
The files that they change are also kept as files, in the folder `drive/`
beside the console log, at their paths on the drive, as `drive/IMAGE_A.CFG`
or `drive/FF/FLASH.DMP`: half a second after the firmware's last write, and
whenever the drive is removed, the device power-cycled or ffemu ended, a file
that the firmware deletes, or writes back as the medium has it, leaving it.
The folder goes on through a power cycle, as the writes do; when the writes
are dropped, it is renamed `drive.bak/`, the previous one removed. A name that
the host refuses gets a leading `_`, which the console says.
The Externals dialog's button below its choices saves the drive as the
firmware sees it, its writes included: "Save drive to image file" writes a
drive made from a directory or read from a disk as an image file,
`saved/drive-YYYYMMDD-HHMMSS.img` beside the console log; "Unpack drive image
to folder" writes the files and folders of a drive read from an image file
to the folder `saved/drive-YYYYMMDD-HHMMSS/`, long names in UTF-8 and a short
name without one read in the code page of `usb-drive-sfn`, as the folder
`drive/` has them; a second one within a second gets a count after the time,
so that nothing is overwritten. The dialog's last row names what was written;
the button is dimmed while the drive is out.
Status names the `FF.CFG` that the firmware reads: the one in folder `FF` if
the drive has that folder, even when that one is missing, else the one in the
root; names match in any letter case.

A drive made from a directory is meant to be what the firmware would find on a
real drive with those files copied to it, so the FAT structures follow a system
that copies them: Windows or Linux, as `usb-drive-sfn-writing` in the settings
or the Externals dialog says, by default the system that ffemu runs on (Windows
when built for Cygwin/MSYS2).

- Short (8.3) names: in the code page that `usb-drive-sfn` names, 866 by
  default, 437, 850, 852, MIK (the Bulgarian DOS code page) or UTF-8, each
  character as the system writes it, which was measured by having each write a
  file for every character of the Basic Multilingual Plane. CP850's and CP852's
  tables use the same conversion rules, the Windows model checked by
  reproducing the measured 437 and 866 tables. Windows (10, at OEM code pages 437, 866 and 65001) writes a
  stand-in for many characters the code page
  lacks, such as `A` for an umlauted a at 866, `_` where the stand-in may not
  be in a short name, and drops the rest, with the tails `~1` to `~4` and then
  a hash of the long name, as its FAT driver does. Linux (vfat, mounted with
  `codepage=437` or `866`) writes `_` for a character the code page lacks, with
  the tails `~1` to `~9` and then a random number, which ffemu replaces with a
  hash of the long name so that the volume is the same on every start. UTF-8
  short names, which only Windows writes, follow Windows' rules whatever the
  setting; MIK, which neither system has, keeps its alphabet and writes `_` for
  anything else. On insertion, the console lists each name whose short name
  loses a character, with the first such character's code point, up to a
  hundred names.
- Long names: Windows writes none for a name that is a valid short name in one
  letter case per part, such as `readme.txt` or `README.txt`, and keeps the
  case in the entry instead; Linux writes one for any such name that is not all
  in capitals. A firmware that cannot convert a long name to its code page
  falls back to the short name, so the short names matter for non-ASCII names.
  With `usb-drive-lfn = no` the drive has none, as MS-DOS leaves a drive: short
  names alone, in capitals, but for the numeric tails of names that 8.3 cannot
  hold, which no DOS wrote.
- Attributes: read-only from the host file (on Windows its R attribute, on
  Linux no write permission for anyone, which `cp -p` and copying file managers
  carry over to vfat, plain `cp` not), and on Windows also hidden and system.
  The firmware hides hidden files and does not write to read-only images.
- Left out, with a message in the console: names that the system would not copy
  (trailing spaces, and on Windows trailing dots, which Linux drops instead),
  names that differ from another one in the folder only in letter case (only
  possible on Linux; the first in byte order stays), special files, files of 4
  GB or larger, and anything beyond 50'000 entries or 12 levels of folders; and
  on FAT16, as copying would leave them out, an entry that finds too few of the
  root folder's 512 entries left, and a file that finds too little of the 2 GB
  left, the copying going on with the next.
- Not followed: the order of the entries in a folder, which on a real drive is
  the order of copying; ffemu sorts them by name, and copies in that order.

The emulated device is an SFRKC30.AT2 board (AT32F415, 32 KB RAM) with an OLED
display, an SSD1306 or an SH1106 controller on a panel of 128x32 or 128x64, a
character LCD, an HD44780 controller on an I2C backpack of 16x2, 20x2, 20x4 or
40x2 characters, or a 7-segment LED display, three digits on a TM1651 or two on
a pair of 74HC164 shift registers, chosen in the TUI. As on the device, the
firmware tells the controller by itself, and takes the height of the panel from
`display-type` in its settings, e.g. `display-type = oled-128x64`; when the
display is changed, ffemu offers to set that in the flash memory to match, and
changes it in `FF.CFG` on the drive as well when the file sets it, for a drive
made from a directory or a mounted disk (an image's `FF.CFG` cannot be changed,
and the dialog warns that it will override the flash on the next boot), and
when `display-type` is changed in the Flash mem dialog, it offers to fit the
display that suits it. Before the power cycle that brings in a display or flash
changed in those dialogs, ffemu checks that `display-order` fills the display
exactly, as the firmware lays it out by `display-type`: on an OLED its rows of
16 pixels, of which a double one, `d` or `w`, takes two, and on an LCD its
rows, which show the first entries alone; if it gives more, ffemu offers to
reset it to `default`, in `FF.CFG` on the drive as well when the file sets it,
warning as above for an image. If it gives fewer on an OLED, ffemu only warns,
naming the display size, font and row counts, and leaves the order unchanged.
When the firmware drives another
display than the one fitted, for instance because `FF.CFG` on the drive says
so, the display's frame shows "display type mismatch". The firmware finds an
LED display only when `display-type` is `auto`, so fitting one offers to set
that; the display is drawn with its unlit segments faint, in the same three
renderings as the OLED.
The firmware sizes an LCD by `display-type`, e.g. `display-type = lcd-20x04`,
and drives one that it finds with `auto` as a 16x2; the LCD is drawn dark on
its lit panel, in the color of the settings (white on blue, dark or bright),
the panel dark gray while the backlight is off. Its character ROM is chosen in
the same dialog, and kept as `lcd-rom`, by the values of the firmware's
`lcd-charset`: `lcd-rom` is the ROM that the emulated module has, `lcd-charset`
the one that the firmware is told of. They are `jap`, the default, Latin +
Japanese: A00, most common for generic modules; `eur`, Latin with Western
European accented letters: A02; `cyr-melt`, Cyrillic (Russian/Bulgarian): MELT;
or `cyr-sitronix`, Cyrillic (Russian, Bulgarian): Sitronix 0T, Winstar CT. The
firmware's `lcd-charset = cyr` serves both. The old names `a00` and `a02` remain
accepted as aliases of `jap` and `eur`, and `cyr` as an alias of `cyr-melt`.
Each is a header, `lcd_font_a00.h`, `lcd_font_a02.h`, `lcd_font_cyr.h` or
`lcd_font_cyr_sitronix.h`, holding the glyph of every code it defines, each
labeled, and the Unicode character it stands for. The braille and half block
renderings draw the glyphs, the half blocks on a terminal of 16 colors or more
with the unlit dots of each character faint, in the panel's color of the other
brightness, as a real panel shows them; the ASCII rendering prints the
characters, as `dump` does in UTF-8, a blank glyph as a space, and a magenta
white square for a code that stands for none (a glyph no single character
matches) or for a character wider than a cell; a code without a glyph is a
checkerboard in the other renderings. The user-defined characters of CGRAM are
drawn as the firmware sets them, which it does for `eur`, giving it the full
block that the ROM lacks; the text renderings show one of all dots set as a
full block. No ROM is ASCII throughout: the Cyrillic ROMs have a cent sign,
small numbers, a return arrow and a pencil at 0x5c and 0x7b to 0x7f, where
`\ { | } ~` are, `jap` a yen sign at 0x5c and arrows at 0x7e and 0x7f, where
`\` and `~` are, and `eur` a house at 0x7f.

The firmware of an AT32F435 board has a display driver of its own, for that
MCU's I2C, a newer kind than the AT32F415's, whose code is the STM32F105's. The
dialog's choice of the display driver's MCU, kept as
`mcu = 415 | 435`, makes the firmware run that driver in place of the
board's own, with a model of that I2C, on the same displays; the rest of the
device stays the AT32F415 board, and Status names the board with "AT32F435
display". A change restarts the device. Reading from that I2C leaves no trace
that the model could see, so every byte of a read is its last: the driver's one
read of more than a byte, its probe of an SH1106, takes the last.

The dialog's button `Save recommended FF.CFG` writes `FF.CFG` as the Flash mem
dialog's Save buttons do, asking first for a drive made from an image, with the
options recommended for the display chosen that differ from the defaults:
`display-type` where the default does not suit the display, `show-filename-ext
= auto`, `show-tracks-short = yes`, `show-slot-count = yes` and
`show-dir-slash = yes`, and on an OLED `display-scroll-by-pixel = yes`,
a `display-order` with the name double width, `Cw` on a 128x32 panel and
`D,Nw,S` on a 128x64, and `display-error-wide = yes` for the error screen's
rows; none of them applies to a 7-segment display.

FF OSD, the on-screen display that shares the I2C bus at 0x10 and shows the
display's text over the host computer's video, is fitted beside an OLED or an
LCD unless unticked in the Externals dialog (key `8`), kept as
`osd = yes | no`; a 7-segment display has no I2C bus. The firmware finds it at
boot, so a change in the dialog power-cycles the device, and then sends it its
text rows with each refresh, as many columns as the display has, in the order
of `osd-display-order`; ffemu takes them as FF OSD's own firmware does, which
shows three rows at most, and answers the firmware's reads as FF OSD 1.9 with
no button pressed. The OSD pane below Controls shows the text in light green on
black, its three rows and as many columns as the firmware sends: FF OSD draws a
code outside 0x20 to 0x7F as a blank, and 0x7F
as a checkerboard, which the pane shows as a medium shade, or as `?` in the
ASCII rendering. `` ` ``, the same key on a Russian layout, switches the pane
to braille: FF OSD's pixels, in its own 8x8 font, double-height rows included,
below Controls, Status and Flash mem, four cells a column: 86 for an OLED's 21
columns, 162 for 40. In a window too narrow for them the pane stays text, and
its frame says that the window is too small; in the ASCII rendering it stays
text, as plain ASCII. The choice is kept as `osd-style = text | braille`.

While a raw sector image is mounted, `.img`, `.ima`, `.out`, or `.dsk` when
the DSK format does not take it, and the drive has `IMG.CFG` where the
firmware reads it, the IMG.CFG pane shows the section of it that the firmware
applies to that image, chosen as the firmware chooses it, or that no section
applies: to the right of FF OSD's pane, or in its place when FF OSD is not
fitted; Alt+PgUp and Alt+PgDn page it. The pane's title gives the section's
header as parsed, with the size after `::` if it has one, the tag being the
part of the image's name after its last dot (`GAME.AKAI.IMG` is tagged
`akai`); among the sections that fit, by tag, by size or by being the empty
default, the first with the best score wins, a tag worth more than a size,
which is worth more than the default, and a mismatch on either ruling the
section out.

The app presents a TUI similar in look to Turbo Vision, mostly self-documented.
The keys that act like Gotek controls or its state changers are shown in the
Controls pane, each lit for a moment when pressed, other keys are shown in the
bottom line of the terminal, which ends in a green `>` when the window is too
narrow for all of it. Ctrl+L sends the whole screen anew, leaving the
terminal's alternate screen and entering it again, for a terminal that has lost
part of it, say after the window was maximized; a change of the rendering
repaints it too. Esc acts after 25 ms, the time ncurses waits for the rest of a
key sequence that starts with it, or after 200 ms in an ssh session, which
delivers a sequence in pieces now and then; the environment variable
`ESCDELAY`, in milliseconds, overrides either. The Gotek display is rendered
via different pseudo-graphical characters - choose the rendering which looks
right for your terminal and font. There is also a fallback ASCII-only mode for
the whole app. Braille shows the display's dots evenly only where its glyphs
fill the cell. Many monospace fonts have no Braille (Lucida Console, Consolas,
DejaVu Sans Mono), and the terminal then takes it from another font; mintty on
Windows gets Segoe UI Symbol shrunk to three quarters, with wide gaps between
the cells. DejaVu Sans, which GNOME Terminal on Ubuntu falls back to for
Braille, gives a nearly even grid: in mintty, `FontChoice=|Braille Patterns:1`
with `Font1=DejaVu Sans` takes the Braille block from it, and in Windows
Terminal a font list such as `"face": "Consolas, DejaVu Sans"` falls back to
it. Beside the display, the `FF.CFG` that the firmware reads is
shown, its comments in light gray and each setting with its name in bright
yellow, its `=` in cyan and its value in bright cyan; while the USB drive is
ejected, it stays there, all in light gray: for a drive made from a directory,
as the file is on the host now, looked for and read again on every Del, so
that an edit shows what the next insertion will give the firmware; for an
image or a disk, as last read from it. The dash in
the museum's name at the top right turns every half second, which shows that
ffemu runs; ffemu ends when two of its turns in a row cannot be written, as
happens when the window of the terminal is killed and no hangup signal comes.
With each turn ffemu also reads the terminal's size, since on Windows the
signal of a resize can get lost; in Windows Terminal, or another terminal
behind a Windows pseudo console, the screen is sent anew as by Ctrl+L once a
resize has settled, as the pseudo console passes on only the changes of its
own copy of the screen and a resize can leave the terminal's copy broken.

A terminal reports key presses but not releases, so a key press holds its
virtual button down for a fixed time (150 ms by default), and then auto-repeat
kicks in. To simulate long presses, or pressing/holding several keys at once,
which is used by the fw to trigger certain functions, use the "latching mode":
press Space, then press each key to toggle the virtual button state; Space
again to release all the latched virtual buttons. Latched buttons stay down
through a power cycle of the device, as fingers on real buttons would, so a
function that the firmware checks at power-on can be reached: latch the
buttons, then press Home.

Home power-cycles the device, as the firmware's own resets do: the host
computer's signals on the floppy interface, the latched buttons and the
firmware's writes to the USB drive stay. Ctrl+Home resets ffemu and the device
together, as starting ffemu again with the same arguments would: the signals
are back at their defaults, latching is off, and the firmware's writes to the
USB drive are dropped; the settings file, the configuration flash mirrored in
it included, stays.

## The floppy interface

The FDD rows of the Controls pane show the kind of controller on the other side
of the cable, `Shugart` or `Apple2`, and the signals that it sends to the
drive, each lit in dark yellow while it is active as on the schematics,
whatever its voltage, with the key that changes it below:

- Shugart: `[` toggles DS (drive select), `]` MO (motor on), `;` WRG (write
  gate), `-` DIR (step direction: active, as at the start, steps inward to
  higher tracks), `+` sends a STP (step) pulse, which stays lit for a moment,
  and `\` toggles SID (side select).
- Apple2: `[` toggles DE (drive enable), `;` WRQ (write request), and `+` and
  `-` move the stepper phases PH0 to PH3 to their next or previous state in the
  cycle a computer goes through: phase 0 alone, phases 0 and 1, phase 1 alone,
  and so on. The firmware steps the head when one phase alone is on next to the
  present one, so two presses make one step. `\` releases all phases, as a
  computer does between seeks; the state they were in is kept, and the next
  press goes on from it.

The write signal comes with no data, which ffemu does not emulate: the firmware
shows a write in progress on its display as the device does, and the write
brings nothing to the image.

`=` also works as `+`, and `/` as `\`, which is the key that types it on a
Russian layout, as do the keys of `[`, `]` and `;`. The drive selected or
enabled is the default. The signals survive a power cycle of the device (Home),
as the computer's would; Ctrl+Home puts them back to the defaults. The Status
pane shows the cylinder and the side as the firmware sees them, and, as Floppy,
the image mounted; the firmware's display shows them as on the device, and the
beeper sounds each step, unless `step-volume` is 0.

The firmware's own floppy code, `src/floppy.c` with what it includes, runs in
ffemu against models of the pins, of their EXTI interrupts and of the timer
that captures STEP, so that the firmware itself decides what the signals do: no
steps unless selected, none beyond `max-cyl`, the side only for a double-sided
image, the motor as `motor-delay` says. No data flows, though: the timers and
DMA channels of the read and write data are mere registers.

## Timing and the console

The firmware needs its timers on time to within a millisecond while it reads
buttons and the encoder. Where the host sleeps only in coarser steps, as a
virtual machine on a Windows host may (4 to 16 ms), ffemu keeps time by
spinning, which keeps one CPU core busy, for 3 seconds after each input and
while the encoder's steps go on, and says so in the console window; the rest of
the time it sleeps, the firmware's timers then running late by up to a step.

With `FFEMU_CLOCK=virtual`, a script's emulated clock moves on only as
the firmware reads it and waits, and only as far as the script lets it run, so
that it does not depend on the host's speed: a script gives the same output on
every run, as fast as the host can run it. Where the firmware spins on a
register or a variable, which neither reads the clock nor calls ffemu, ffemu
notices by the basic blocks of the firmware's code: after 1000 of them it runs
the emulated peripherals, which ends a wait on a register, and after 100'000,
which only a spin or the sort of a large folder reaches, it moves the clock on
to the peripherals' next deadline. An idle firmware runs some 100 times as
fast as real time in MSYS2 and 400 times on Linux, a loop that waits for a
button some 60 and 100 times. The TUI always runs on the host's clock.

The firmware's console output (normally available in debug builds on the
Gotek's UART pins) is shown in the Console pane at the bottom, among ffemu's
own lines, which start with `ffemu:`, and also written to
`${XDG_STATE_HOME:-~/.local/state}/ffemu-shugart/console.log`, in
`ffemu-apple2/` for `ffemu-apple2` (all file paths are shown at the bottom of
the respective panes). The file is recreated on every start and power cycle;
the previous one is kept as `console.bak`, replacing the one before it. A reset
that the firmware does by itself is no power cycle: the file and the pane go on
after a green line `======= Firmware reset =======`.

A fault, such as a write through a bad pointer, ends ffemu with a report on
standard error and at the end of the console log: the signal, the thread
(`firmware`, `bus`, `script`, `TUI` or `main`), the registers `rip`, `rsp` and
`eflags`, and the stack, which `addr2line -f -e <program>` turns into functions
and lines: each frame's address, ffemu's image being loaded where it was
linked, or on Linux in a position-independent build the offset in parentheses
after the program's name, the first frames being the report's own, and each
frame after the first a return address, which names the line after its call.
The report takes the place of the `.stackdump` file that Cygwin would write. On
Windows, under heavy load, ffemu may end with the status 0x80000004 and no
report: the MSYS2 runtime delivers a signal by setting a thread's single-step
trap flag, and when the thread gets no time slice within 10 ms, leaves the flag
set with its own handler gone, and the trap reaches no handler of ffemu's. The
virtual clock has no tick signal, so a script on it does not meet that death.
The script command `crash` makes a fault, a write through a null pointer, to
test the report.

## Settings

The ffemu app settings (not to be confused with the Gotek settings in the flash
memory or on the USB drive's `FF.CFG`) are stored in a file:
`${XDG_CONFIG_HOME:-~/.config}/ffemu-shugart/ffemurc`, in `ffemu-apple2/` for
`ffemu-apple2`, holds `name = value` lines; a `#` starts a comment line. ffemu
writes it with the defaults, and a comment on each setting, when it does not
exist, and writes a setting changed from the keyboard back into it, keeping the
other lines as they are.

When ffemu has written the file anew and runs in a terminal, it first says
where it runs, which file it wrote, where the console log goes and which folder
takes its temporary files, the paths in Windows notation when it runs on
Windows without MSYS2, Cygwin or Git Bash, and waits for a key before it
starts, a dash turning after the question as at the top right of the TUI. It
stops with an error when it cannot write the file or the log.

The settings file also holds the state of the Gotek flash memory, where the
firmware stores its settings. Those lines are rewritten every time the firmware
writes to flash memory. Also there is a TUI dialog to edit those values right
in the emulated flash memory; in it, a dark gray `=` at the left of a radio
button marks the factory default, the value the firmware has when its flash
memory holds no settings, and at the left of a check box, that it is checked by
default. The dialog offers every option, on two tabs: `Emulated features`, the
options whose effect ffemu shows, and `Non-ffemu features`, the others, there
to prepare `FF.CFG` with; PgUp and PgDn, shown at the frame's top right, switch
tabs. Each option with names for its values is a cluster of radio buttons, in
which Up and Down choose; Tab and Shift+Tab go from one control to the next,
Left and Right between OK and Cancel; Up and Down also move within a block of
check boxes and input lines that belong together, which blank rows set apart,
and among the buttons; Space switches a check box; a value in flash that
`FF.CFG` cannot give shows as its number with `(raw)`. The dialog's last row
explains the control or the value under the cursor, and F1 shows the comment on
the option in the firmware's example `FF.CFG`, as the file has it, below the
explanation of the flag under the cursor if that is one of the option's flags,
such as `slotnr` of `notify-volume`. Note that if
the USB drive contains `FF.CFG`, settings in it will be read by the firmware on
start or restart, and will immediately be written to the flash memory over what
was there before. So OK, which writes the dialog's values to flash and
power-cycles the device, first checks `FF.CFG` on the drive: if the file sets
some of them otherwise, ffemu asks whether to change them in `FF.CFG` as well,
or, for a drive made from an image, which it never writes, whether to write
flash anyway.

The buttons on its third tab, `Actions`, `Save all to FF.CFG`,
`Save diff-from-defaults to FF.CFG`
and `Save diff-from-flash to FF.CFG` write `FF.CFG` on the USB drive, into its
`FF` folder if it has one, in the directory a drive was made from, or on a real
drive where the system has it mounted; for a drive made from an image file,
which ffemu never writes, they ask first and write a file beside the image
instead, named as the image with `.FF.CFG` appended, which the firmware does
not see: the firmware's example `FF.CFG` with the values as the dialog shows
them, edits included, each below its comments: every option; those that differ
from the defaults or from what flash holds, which once OK has written flash are
the options set otherwise than by default; or only those that differ from what
flash holds, since the firmware keeps the flash value of an option a file does
not name. The previous file is kept as `FF.CFG.BAK`. Nothing else happens: the
dialog stays open, flash changes only on OK, and the firmware reads the file
when the drive is next inserted or the device restarts; the bottom line says
what was written.
The fourth, `Unpack FLASH.DMP to ffemurc`, is enabled while the drive holds
`FLASH.DMP` beside `FF.CFG`: the settings area of a Gotek's flash memory, which
the firmware writes there, before it reads `FF.CFG`, at the first insertion of
a drive after "Save FLASH.DMP" in its main menu (a short press of both buttons,
or of the select button, while no drive is in). If the drive's medium holds a
`FLASH.DMP` of its own, say one from a real Gotek, choosing that item brings a
warning: the button will load the firmware's dump, which ffemu keeps with the
firmware's other writes, not the medium's file. The button asks first, naming
the file it takes and the settings file it writes, with a warning if `FF.CFG`
on the drive sets some of the dump's options otherwise, which it would then
override after the restart; then it puts the settings of the slot that the
firmware would take from it, or no settings if it holds none, into the emulated
flash memory, and so into the settings file, as OK puts the dialog's: the
dialog's edits are dropped, `FF.CFG` is checked for options that it would undo,
and the device is power-cycled. The fifth, `Unpack FLASH.DMP to FF.CFG`,
enabled likewise, writes every option of the dump into `FF.CFG`, where the Save
buttons write it, the old file kept as `.BAK`, after asking in the same way,
naming the file it takes and the one it writes; flash stays as it is, and the
firmware reads the file at the next insertion. The sixth,
`Load FF.CFG over defaults`, enabled while the drive holds `FF.CFG`, sets each
option that the file names as it has it and every other to its default, which
flash then takes on OK; the firmware itself keeps the flash value of an option
that `FF.CFG` does not name. The emulated flash memory's
lines in the settings file are the `[Flash mem]` section at its end: `hex`
holds the bytes of the flash memory, and the options follow in `FF.CFG` syntax,
so that lines can be copied between the two; a number after `0x` stands for
bytes that no `FF.CFG` value gives. On loading, the hex applies first and the
options on top, with a warning in the console for an option that differs from
the hex, is not in this firmware, or has a value that does not fit. The Flash
mem pane shows the same options: those at their defaults in light gray, the
others colored as the settings of `FF.CFG` beside the display, with a raw
number in magenta.

## Scripting

When standard input is not a terminal, ffemu reads commands from it and prints
to standard output, which is how it can be tested without a terminal:

    printf 'sleep 2500\nkey right\nsleep 500\ndump\nlog\n' \
        | ffemu-shugart <directory>

The commands are `key <action>`, the action being `select`, `left`, `right`,
`cw`, `ccw`, `remove`, `insert`, `reset` (Home), `relaunch` (Ctrl+Home), `quit`
or `latch`, or on the floppy interface `sel`, `write`, `motor`, `dir`, `step`
or `side` for Shugart, and `sel`, `write`, `phase-in`, `phase-out` or `release`
for Apple2, `usb-fat <fat32|fat16>`, which sets the file system of a drive made
from a directory and inserts such a drive again as the Externals dialog does,
likewise `usb-drive-sfn <866|437|850|852|mik|utf8>`, `usb-drive-lfn <yes|no>` and
`usb-drive-sfn-writing <windows|linux>` for its names,
`sleep <ms>`, `dump` (the display as text: an LCD as its rows of characters
between bars, a 7-segment display as its digits drawn with `_` and `|` in
three rows, a lit point as `.`), `log` (the firmware's console output so far),
`status`, `flash` (the `[Flash mem]` section as the flash memory is now),
`options` (what each option of the Flash mem dialog takes: its name, its kind,
`number`, `string`, `yes-no`, `named` or `text`, and its names and flags, the
flags after `+`), `check-dialogs` (every dialog drawn on a screen of 120 by 50
that goes nowhere, each part drawn over another or cut at its width named, and
Flash mem checked to be at most 97 columns wide and 49 rows high),
`osd` (FF OSD's text, its rows between bars), `imgcfg` (the section of
`IMG.CFG` that the firmware applies to the image mounted, as the IMG.CFG pane
shows it, its lines between bars), `save <file>`, which writes the
USB drive as the firmware sees it, its writes included, to an image file,
`unpack <folder>`, which writes its files and folders under a folder, and
`crash`, a write through a null pointer, which tests the crash report.
When the commands end with `key quit`, or the input ends, ffemu prints `quit`
as its last line, so that a caller can tell that end from a death, which a
parent in the MSYS2 runtime sees as an exit with 0.

`wait <ms> <log|display|segments> <text>` lets the firmware run until a
condition holds, checked every 10 ms, or `<ms>` pass, and prints which, as
`wait log Intf Shugart: ok after 1250 ms` or `... timed out after 5000 ms`:
`log` waits for `<text>` in the console output since the last match of such a
wait, so that a second wait for the same text waits for its next line;
`display` for `<text>` in the display's text, the LED's digits as `dump` prints
them or a row of the LCD; `segments` for the LED's segments, such as
`71 40 71` for `F-F`. A wait ends with the power cycle of a firmware reset,
printing nothing, so a reset to come, such as the one after reading a new
`FF.CFG`, is slept through.

The integration tests in `tests/integration/` drive the ffemu programs by these
commands, from Python 3 and its standard library alone. `make` runs them after
building the programs, as it runs the unit tests, once the programs or the
tests have changed since the tests last passed, a failing test stopping the
build; `make integration-tests` does that alone, and
`make -C tests/integration` runs every test. To run some of them, run
`python3 -m unittest -v` in `tests/integration/` with the names of modules,
classes or tests, such as `test_version` or
`test_flash.Flash.test_unknown_interface`, and `FFEMU_OUT=<dir>/out` for
programs built with `O=<dir>`. They run the programs on the virtual clock, or
with `FFEMU_CLOCK=host` set on the host's.

## How it works

- `decls.h`, `regs.h`, `hooks.h`: the host counterparts of `inc/decls.h` and
  `inc/intrinsics.h`. The MCU register blocks become ordinary memory, and
  interrupt control is routed to the emulated interrupt controller.
- `hw.c`: models of the peripherals behind those registers that the user
  interface needs: GPIO inputs for the buttons, the rotary encoder and the
  floppy interface, with their EXTI interrupts as AFIO routes them, the two
  GPIO lines of the LED display, TIM2 capturing STEP, the one-shot timer of
  `src/timer.c`, and the I2C master with its DMA channel. The I2C bus also runs
  on a thread of its own, beside the firmware, as the hardware does, so that an
  interrupt handler that waits for the bus is released whatever the firmware's
  thread is doing.
- `stubs.c`: stand-ins for MCU bring-up, the serial console, the configuration
  flash page, the heap and the USB host stack, and wrappers of three functions
  of the firmware's floppy code: an idle in the loop that runs while an image
  is mounted, and the image's name for the Status window.
- `cpu.c`: the interrupt controller, a 1 ms tick delivered as a signal to the
  thread that runs the firmware on the host's clock, cancellable calls, and
  reset, which re-executes the program.
- `ssd1306.c`: the OLED's controller, an SSD1306 or an SH1106, as an I2C slave.
- `hd44780.c`: the LCD, an HD44780 controller behind a PCF8574 port expander as
  an I2C slave, and its characters as pixels from the font of the character ROM
  chosen, `lcd_font_a00.h`, `lcd_font_a02.h`, `lcd_font_cyr.h` or
  `lcd_font_cyr_sitronix.h`.
- `led_7seg.c`: the 7-segment LED display, a TM1651 or a pair of 74HC164 shift
  registers on two GPIO lines, and its digits as pixels.
- `osd.c`: FF OSD as an I2C slave, and its text as pixels in its font,
  `osd_font.h`, a copy of FF OSD's own.
- `imgcfg.c`: the section of `IMG.CFG` that the firmware applies to the image
  mounted, chosen as the firmware's `img.c` chooses it.
- `fatimg.c`: the USB drive: the FAT32 or FAT16 volume built from a directory,
  or an image or a disk read as it is, with the firmware's writes kept aside.
- `crash.c`: the report of a crash, on Linux by glibc's `backtrace()`, on
  Windows by unwinding the fault's own context.
- `tui.c`, `script.c`, `rc.c`, `ffemu.c`: the terminal user interface, the
  script driver, the preferences and the main program.

The firmware half is built with the firmware's headers and its own subset of
the C library, renamed out of the way of the host's; the host half is built
with the host C library. Only `emu.h` is shared between the two.

## Not emulated [yet]

- Data flow on the floppy interface, either way: the write signal comes with no
  data; the drive's outputs to the computer (INDEX, TRK0, WRPROT, RDY, DSKCHG)
  are set by the firmware but not shown.
- AT32F435 boards but for their display driver.
- The LCD's cursor, and a PCF8574A backpack, at 0x3f, which the firmware would
  find just as well.
- The firmware's writes reaching the host files, the image or the disk:
  `IMAGE_A.CFG`, `FLASH.DMP` and the like are kept aside until the drive is
  removed.
