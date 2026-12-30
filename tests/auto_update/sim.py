"""A Gotek (STM32F105) and its USB drive, to test auto update.

The real bootloader and main firmware run in a CPU emulator, Unicorn. Their
functions that access hardware, Flash and the filesystem are replaced by
Python code: do_<function> below. The rest runs unmodified.
"""

import fnmatch
import os
import random
import struct

from elftools.elf.elffile import ELFFile
from unicorn import (Uc, UC_ARCH_ARM, UC_HOOK_CODE, UC_HOOK_INTR,
                     UC_HOOK_MEM_INVALID, UC_MODE_MCLASS, UC_MODE_THUMB)
from unicorn.arm_const import (UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0,
                               UC_ARM_REG_SP, UC_CPU_ARM_CORTEX_M3)

WORK = os.environ['WORK']

FLASH, FLASH_SIZE = 0x08000000, 0x20000
MAIN = 0x08008000               # main firmware; the bootloader is before it
RAM, RAM_SIZE = 0x20000000, 0x10000
PERIPHERALS = ((0x40000000, 0x40000), (0x50000000, 0x40000),
               (0xe0000000, 0x100000))
SCB_CPUID, CORTEX_M3 = 0xe000ed00, 0x412fc231
PAGE = 2048

CFG_USB_LINK = 78               # offset in struct ff_cfg

# Offsets in structures of FatFS
FIL_SIZE, FIL_OBJSIZE = 544, 12
FILINFO_FNAME = 30
FR_OK, FR_DISK_ERR, FR_NOT_READY, FR_NO_FILE = 0, 1, 3, 4

BUTTON_SELECT = 4

# Functions which do nothing here
IGNORED = '''
    stm32_init time_init console_init board_init console_crash_on_input
    display_init speaker_init floppy_init usbh_msc_buffer_set
    board_get_rotary set_rotary_exti timer_init timer_set banner
    floppy_ribbon_is_reversed fpec_init maybe_show_version check_buttons
    lcd_write lcd_sync lcd_clear lcd_backlight display_setting canary_init
    canary_check link_init led_7seg_write_string led_7seg_display_setting floppy_cancel
    floppy_arena_teardown
    '''.split()


class Image:
    """One program for the Gotek, as built by run.sh."""

    def __init__(self, build, target):
        path = f'{WORK}/{build}/out/stm32f105/prod/{target}/target'
        self.name = f'{build}/{target}'
        self.target = target
        with open(path + '.bin', 'rb') as f:
            self.data = f.read()
        self.symbols = {}
        with open(path + '.elf', 'rb') as f:
            table = ELFFile(f).get_section_by_name('.symtab')
            for s in table.iter_symbols():
                if not s.name or s['st_shndx'] == 'SHN_UNDEF':
                    continue
                addr = s['st_value']
                if s['st_info']['type'] == 'STT_FUNC':
                    addr &= ~1  # Thumb
                self.symbols.setdefault(s.name, addr)


IMAGES = {(build, target): Image(build, target)
          for build in ('stock', 'v1', 'v2')
          for target in ('bootloader', 'shugart', 'bl_update')}


def update_file(build, target='shugart'):
    with open(f'{WORK}/{build}-{target}.upd', 'rb') as f:
        return f.read()


def offer(build):
    """The files with which a device offers an update."""
    return {'AUTOUPDT.CFG': build.encode() + b'\r\n',
            f'flashfloppy-{build}.upd': update_file(build)}


class Gotek:
    """boot: build of the bootloader.  main: build and target of the main
    firmware, or None.  files: on the USB drive, names and contents.

    Options:
    drive_ready: seconds until the drive can be mounted, None = no drive
    presses: the user presses the buttons when asked to
    held: a button is held all the time
    cut_at: lose power in this Flash operation
    read_error_at: this read of a file fails, if it is of the update file
    on_reset: called at each reset
    usb_link: that option of FF.CFG
    later: files at each new connection of the drive after the first
    """

    def __init__(self, boot, main, files, *, drive_ready=1.0, presses=False,
                 held=False, cut_at=None, read_error_at=None, on_reset=None,
                 usb_link=True, later=()):
        self.flash = bytearray(b'\xff' * FLASH_SIZE)
        self.put(FLASH, IMAGES[boot, 'bootloader'].data)
        if main:
            self.put(MAIN, IMAGES[main].data)
        self.files = files
        self.drive_ready = drive_ready
        self.presses = presses
        self.held = held
        self.cut_at = cut_at
        self.read_error_at = read_error_at
        self.on_reset = on_reset
        self.usb_link = usb_link
        self.later = list(later)
        self.log = []           # resets, and what is on the display
        self.flash_ops = 0
        self.flash_writes = 0
        self.file_reads = 0
        self.last = None        # the last image that ran

    def put(self, addr, data):
        self.flash[addr-FLASH:addr-FLASH+len(data)] = data

    def installed(self, addr):
        """The intact image at FLASH or MAIN, if any."""
        for i in IMAGES.values():
            here = self.flash[addr-FLASH:addr-FLASH+len(i.data)]
            if (i.target == 'bootloader') == (addr == FLASH) and here == i.data:
                return i
        return None

    def power_on(self, max_starts=12):
        """Returns what the Gotek is doing in the end."""
        self.ram = bytearray(random.Random(1).randbytes(RAM_SIZE))
        self.time = 0.0
        for _ in range(max_starts):
            image = self.installed(FLASH)
            if not image:
                return 'BRICKED'
            result = self.run(image, FLASH)
            if result == 'main':
                image = self.installed(MAIN)
                if not image:
                    return 'CORRUPT MAIN FIRMWARE EXECUTED'
                result = self.run(image, MAIN)
            if result != 'reset':
                return result
            if self.on_reset:
                self.on_reset(self)
        return 'RESET LOOP'

    def run(self, image, base):
        """Run a program until it stops for one of the reasons in stop()."""
        self.last = image.name
        self.image = image
        self.result = None
        self.open_files = {}    # address of FIL: [name, position]
        cancelled = False

        uc = self.uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M3)
        uc.mem_map(FLASH, FLASH_SIZE)
        uc.mem_write(FLASH, bytes(self.flash))
        uc.mem_map(RAM, RAM_SIZE)
        uc.mem_write(RAM, bytes(self.ram))
        for addr, size in PERIPHERALS:
            uc.mem_map(addr, size)
        self.write32(SCB_CPUID, CORTEX_M3)

        def replace(name, function):
            addr = image.symbols.get(name)
            if addr is not None:
                uc.hook_add(UC_HOOK_CODE, lambda *_: function(), None,
                            addr, addr)
        for name in IGNORED:
            replace(name, lambda: self.ret(0))
        for name in dir(self):
            if name.startswith('do_'):
                replace(name[3:], getattr(self, name))
        if base == FLASH:
            uc.hook_add(UC_HOOK_CODE, lambda *_: self.stop('main'), None,
                        MAIN, FLASH + FLASH_SIZE - 1)

        def on_interrupt(*_):
            nonlocal cancelled
            cancelled = True
            uc.emu_stop()
        uc.hook_add(UC_HOOK_INTR, on_interrupt)

        def on_bad_access(uc, access, addr, *_):
            pc = uc.reg_read(UC_ARM_REG_PC)
            self.log.append(f'bad access to {addr:x} at {pc:x}')
            return False
        uc.hook_add(UC_HOOK_MEM_INVALID, on_bad_access)

        sp, pc = struct.unpack_from('<II', self.flash, base - FLASH)
        uc.reg_write(UC_ARM_REG_SP, sp)
        for _ in range(9):
            uc.emu_start(pc | 1, 0, timeout=20_000_000)
            if self.result or not cancelled:
                break
            # The exception which cancel_call() raises: see cancellation.c
            cancelled = False
            exc_cancel = image.symbols['exc_cancel']
            self.unwind(self.read32(exc_cancel))
            self.write32(exc_cancel, 0)
            pc = image.symbols['do_cancel']

        self.ram = bytearray(uc.mem_read(RAM, RAM_SIZE))
        return self.result or f'HUNG at {uc.reg_read(UC_ARM_REG_PC):x}'

    # Helpers for the functions below

    def stop(self, result):
        self.result = result
        self.uc.emu_stop()

    def arg(self, n):
        return self.uc.reg_read(UC_ARM_REG_R0 + n)

    def ret(self, value=None):
        if value is not None:
            self.uc.reg_write(UC_ARM_REG_R0, value & 0xffffffff)
        self.uc.reg_write(UC_ARM_REG_PC, self.uc.reg_read(UC_ARM_REG_LR) | 1)

    def read32(self, addr):
        return struct.unpack('<I', self.uc.mem_read(addr, 4))[0]

    def write32(self, addr, value):
        self.uc.mem_write(addr, struct.pack('<I', value))

    def string(self, addr):
        s = b''
        while (c := bytes(self.uc.mem_read(addr, 1))) != b'\0':
            s += c
            addr += 1
        return s.decode('latin1')

    def unwind(self, cancellation):
        """To where call_cancellable_fn() was called."""
        sp = self.read32(cancellation)
        assert sp
        self.write32(cancellation, 0)
        self.uc.reg_write(UC_ARM_REG_SP, sp)
        self.uc.reg_write(UC_ARM_REG_R0, 0xffffffff)

    def power_lost(self):
        self.flash_ops += 1
        if self.flash_ops != self.cut_at:
            return False
        self.cut_at = None
        self.stop('POWER CUT')
        return True

    # Functions of the firmware

    def do_usbh_msc_init(self):
        # The settings have been read by now
        if 'ff_cfg' in self.image.symbols and not self.usb_link:
            self.uc.mem_write(self.image.symbols['ff_cfg'] + CFG_USB_LINK,
                              b'\0')
        self.ret()

    def do_system_reset(self):
        self.log.append('reset')
        self.stop('reset')

    def do_floppy_main(self):
        if self.later:
            self.files = self.later.pop(0)
            return self.ret(0)
        self.stop('RUNNING ' + self.image.name)

    def do_wait_buttons(self):
        if self.presses:
            return self.ret()
        self.stop('WAITING FOR BUTTONS')

    def do_board_get_buttons(self):
        self.ret(BUTTON_SELECT if self.held else 0)

    def do_delay_ms(self):
        self.time += self.arg(0) / 1e3
        self.ret()

    def do_time_now(self):
        self.time += 1e-5
        self.ret(int(self.time * 9e6))

    def do_usbh_msc_process(self):
        self.time += 5e-3
        self.ret()

    def do_msg_display(self):
        self.log.append(self.string(self.arg(0)))
        self.ret()

    def do_cancel_call(self):
        self.log.append('cancel')
        self.unwind(self.arg(0))
        self.uc.reg_write(UC_ARM_REG_PC, self.image.symbols['do_cancel'] | 1)

    def do_fpec_page_erase(self):
        if self.power_lost():
            return
        addr, data = self.arg(0) & ~(PAGE-1), b'\xff' * PAGE
        self.put(addr, data)
        self.uc.mem_write(addr, data)
        self.ret()

    def do_fpec_write(self):
        data = bytes(self.uc.mem_read(self.arg(0), self.arg(1)))
        addr = self.arg(2)
        old = self.flash[addr-FLASH:addr-FLASH+len(data)]
        assert old == b'\xff' * len(data), 'write to Flash that is not erased'
        self.flash_writes += 1
        if self.power_lost():
            data = data[:len(data)//2]
        self.put(addr, data)
        self.uc.mem_write(addr, data)
        if not self.result:
            self.ret()

    # FatFS

    def do_f_mount(self):
        self.time += 1e-3
        if self.time > 600:
            return self.stop('WAITING FOR USB')
        ready = self.drive_ready is not None and self.time >= self.drive_ready
        self.ret(FR_OK if ready else FR_DISK_ERR)

    def do_f_open(self):
        if self.drive_ready is None:
            return self.ret(FR_NOT_READY)
        fil, wanted = self.arg(0), self.string(self.arg(1)).lower()
        for name, data in self.files.items():
            if name.lower() == wanted:
                self.uc.mem_write(fil, bytes(FIL_SIZE))
                self.write32(fil + FIL_OBJSIZE, len(data))
                self.open_files[fil] = [name, 0]
                return self.ret(FR_OK)
        self.ret(FR_NO_FILE)

    def do_f_close(self):
        self.ret(FR_OK)

    def do_f_lseek(self):
        self.open_files[self.arg(0)][1] = self.arg(1)
        self.ret(FR_OK)

    def do_f_read(self):
        file, nr = self.open_files[self.arg(0)], self.arg(3)
        name, pos = file
        self.file_reads += 1
        if (self.read_error_at and name.endswith('.upd')
                and self.file_reads >= self.read_error_at):
            self.read_error_at = None
            self.write32(nr, 0)
            return self.ret(FR_DISK_ERR)
        data = self.files[name][pos:pos+self.arg(2)]
        self.uc.mem_write(self.arg(1), data)
        self.write32(nr, len(data))
        file[1] += len(data)
        self.ret(FR_OK)

    def do_f_findfirst(self):
        pattern = self.string(self.arg(3)).lower()
        self.found = sorted(name for name in self.files
                            if fnmatch.fnmatch(name.lower(), pattern))
        self.do_f_findnext()

    def do_f_findnext(self):
        name = self.found.pop(0) if self.found else ''
        self.uc.mem_write(self.arg(1) + FILINFO_FNAME, name.encode() + b'\0')
        self.ret(FR_OK)

    def do_f_closedir(self):
        self.ret(FR_OK)
