"""What can happen with an update on offer, and without one."""

import sys

from sim import Gotek, MAIN, offer, update_file

V1 = ('v1', 'shugart')
OLD, NEW = 'RUNNING v1/shugart', 'RUNNING v2/shugart'
PLAIN = {'flashfloppy-v2.upd': update_file('v2')}    # without AUTOUPDT.CFG

failures = 0


def check(name, gotek, expected, condition=lambda g: True, max_starts=12):
    global failures
    result = gotek.power_on(max_starts)
    ok = result == expected and condition(gotek)
    failures += not ok
    print('ok  ' if ok else 'FAIL', name, '->', result,
          '' if ok else f'(expected {expected}) {" ".join(gotek.log)[:150]}')
    return gotek


def untouched(g):
    return g.flash_writes == 0


def installs(n):
    return lambda g: g.log.count('PRG') == n


# Normal use
check('nothing on offer', Gotek('v1', V1, {}), OLD, untouched)
check('same version on offer',
      Gotek('v1', V1, {'AUTOUPDT.CFG': b'v1\n'}), OLD, untouched)
check('update file only', Gotek('v1', V1, PLAIN), OLD, untouched)
g = check('update', Gotek('v1', V1, offer('v2')), NEW, installs(1))
check('  next power-on', g, NEW, installs(1))
check('second update without power-off',
      Gotek('v1', V1, offer('v2'), later=[offer('v2'), offer('v1')]), OLD,
      installs(2))

check('usb-link = no', Gotek('v1', V1, offer('v2'), usb_link=False), OLD,
      untouched)

# Bad offers
check('version never matches: no loop',
      Gotek('v1', V1, {**PLAIN, 'AUTOUPDT.CFG': b'v9'}), NEW, installs(1))
damaged = bytearray(update_file('v2'))
damaged[40000] ^= 1
check('damaged file',
      Gotek('v1', V1, {**offer('v2'), 'flashfloppy-v2.upd': bytes(damaged)}),
      OLD, untouched)
check('no update file', Gotek('v1', V1, {'AUTOUPDT.CFG': b'v2'}), OLD,
      untouched)
check('two update files',
      Gotek('v1', V1, {**offer('v2'), 'flashfloppy-x.upd': b'x' * 2000}), OLD,
      untouched)

# One half of the firmware does not know about auto update
check('old bootloader: no loop', Gotek('stock', V1, offer('v2')), OLD,
      untouched)
check('old bootloader, same version before: no loop',
      Gotek('stock', V1, {'AUTOUPDT.CFG': b'v1'},
            later=[offer('v2'), offer('v2')]),
      OLD, lambda g: untouched(g) and g.log.count('reset') <= 3)
check('old main firmware', Gotek('v1', ('stock', 'shugart'), offer('v2')),
      'RUNNING stock/shugart', untouched)

# Update with buttons
g = check('no main firmware, ordinary drive', Gotek('v1', None, PLAIN),
          'WAITING FOR BUTTONS', untouched)
check('  then buttons pressed', Gotek('v1', None, PLAIN, presses=True), NEW)
check('button held all the time',
      Gotek('v1', V1, PLAIN, held=True, presses=True), 'RESET LOOP',
      lambda g: g.installed(MAIN).name == 'v2/shugart', max_starts=3)

# Trouble with USB


def unplug(g):
    if g.log.count('reset') == 2:
        g.drive_ready = None


check('unplugged before the update',
      Gotek('v1', V1, offer('v2'), on_reset=unplug), 'WAITING FOR USB',
      lambda g: untouched(g) and g.last == 'v1/shugart')
check('no main firmware, no drive', Gotek('v1', None, {}, drive_ready=None),
      'WAITING FOR USB')
g = check('read error while writing',
          Gotek('v1', V1, offer('v2'), read_error_at=60),
          'WAITING FOR BUTTONS')
check('  next power-on', g, NEW)

sys.exit(failures > 0)
