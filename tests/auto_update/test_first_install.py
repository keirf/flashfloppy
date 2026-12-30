"""From a release without auto update: with buttons once, never again."""

from sim import FLASH, Gotek, MAIN, offer, update_file


def next_files(g):
    if g.installed(FLASH).name == 'v1/bootloader':
        g.files = offer('v1')
        g.held = g.presses = False
    elif g.installed(MAIN) and g.installed(MAIN).target == 'bl_update':
        g.held = False


g = Gotek('stock', ('stock', 'shugart'),
          {'flashfloppy-bootloader-v1.upd': update_file('v1', 'bl_update')},
          held=True, presses=True, on_reset=next_files)
assert g.power_on() == 'RUNNING v1/shugart'
assert g.installed(FLASH).name == 'v1/bootloader'

g.files, g.on_reset = offer('v2'), None
assert g.power_on() == 'RUNNING v2/shugart'
print('ok')
