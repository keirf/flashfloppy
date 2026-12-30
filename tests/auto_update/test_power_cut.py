"""Cut power in every Flash operation of an update, then power on again."""

import collections
import copy
import sys
from multiprocessing import Pool

from sim import Gotek, offer

V1 = ('v1', 'shugart')


def cut_power(at):
    g = Gotek('v1', V1, offer('v2'), cut_at=at)
    result = g.power_on()
    if result != 'POWER CUT':
        return result, None
    # With the update still on offer, and with nothing plugged in
    unplugged = copy.copy(g)
    unplugged.flash = bytearray(g.flash)
    unplugged.files, unplugged.drive_ready = {}, None
    return g.power_on(), unplugged.power_on()


if __name__ == '__main__':
    g = Gotek('v1', V1, offer('v2'))
    g.power_on()
    print('Flash operations in one update:', g.flash_ops)
    with Pool() as pool:
        # The last one is after the update: no power cut
        results = pool.map(cut_power, range(1, g.flash_ops + 2))
    for (offered, unplugged), n in collections.Counter(results).items():
        print(f'{n} x {offered}, unplugged: {unplugged}')
    sys.exit(any(offered != 'RUNNING v2/shugart' or
                 unplugged != 'WAITING FOR USB'
                 for offered, unplugged in results[:-1]) or
             results[-1] != ('RUNNING v2/shugart', None))
