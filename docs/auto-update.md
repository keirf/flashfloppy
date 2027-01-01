# Update without buttons: `AUTOUPDT.CFG`

An update usually starts with both buttons being held at power-on. But the USB
"drive" can also be a small computer that only behaves like one, for example a
touch screen with Wi-Fi. Often the Gotek then has no buttons, or is inside of a
computer. So such a device can offer an update instead.

Ordinary USB drives are not affected. Without a file `AUTOUPDT.CFG` nothing
changes, and the update with buttons works as before. Users can turn auto update
off in `FF.CFG`, together with the [USB link](usb-link.md):

    usb-link = no

## What the device provides

Two files in the root folder:

* The update file of the FlashFloppy release, with its usual name, for example
  `flashfloppy-3.45.upd`. There must be no other update file.
* `AUTOUPDT.CFG`, which contains the version in that file, for example `3.45`.
  This must be exactly what the new firmware reports as its version, and at most
  15 characters. White space at the end does not matter.

Then the device disconnects from USB and connects again.

## What happens

1. When the drive is mounted, FlashFloppy compares `AUTOUPDT.CFG` with its own
   version. If they are the same then it continues as usual.
2. Otherwise it restarts into its bootloader. The bootloader finds
   `AUTOUPDT.CFG` as well, and installs the update file without waiting for
   buttons. The USB connection is reset by this. Progress is on the display of
   the Gotek as with any update.
3. The new firmware starts. Both files can remain: the versions are now the
   same. The [USB link](usb-link.md) tells the device which version is running.

The device should not offer an update while the host uses the drive.

## If something goes wrong

* **There is only one attempt.** If the version is still a different one after
  the update, for example because the content of `AUTOUPDT.CFG` was wrong, then
  FlashFloppy carries on without another try until it is started again. After a
  successful update it takes another one at any time.
* **Loss of power during the update** leaves the bootloader, which is not
  touched, and no valid main firmware. The first word of the firmware is written
  last, so an incomplete one is never started. At the next power-on the
  bootloader looks for `AUTOUPDT.CFG` itself and starts over. A device should
  hence offer the update until it knows that it has succeeded.
* **The update file is damaged:** this is detected before the old firmware is
  erased, which then continues to be used.
* **Buttons** still start an update, also with these files present.

This needs a bootloader that knows about `AUTOUPDT.CFG`. An older one
does not tell FlashFloppy at each start that it does, so that FlashFloppy does
not try. (At most it restarts once, without any other effect.) The bootloader is
part of the `.hex` and `.dfu` files, and of the `.upd` file in the folder
`alt/bootloader` of a release.
