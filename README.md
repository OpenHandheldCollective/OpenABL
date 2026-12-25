<picture>
  <source media="(prefers-color-scheme: dark)" srcset="Docs/logo-dark.png">
  <img alt="OpenABL" src="Docs/logo-light.png" width="320">
</picture>

A graphical boot menu and standard Linux boot for Qualcomm handhelds,
built into Qualcomm's Android bootloader (ABL). OpenABL is Qualcomm's ABL
with one patch and a few added files (`Abl/`). It carries the menu program
in its firmware volume and starts it instead of its own fastboot menu.

<p>
  <img alt="The main menu" src="Docs/main-menu.png" width="49%">
  <img alt="Choosing a boot entry" src="Docs/boot-entries.png" width="49%">
</p>

The main menu and the boot entries, rendered by the simulator (`make sim`).

Supported chipsets: Q7790, SDM845, SM4450, SM6115, SM6450, SM7675, SM8250,
SM8475, SM8550, SM8650 and SM8750.

## Using it

Flash the image for your chipset to the ABL partition (both slots on A/B
devices):

```bash
fastboot flash abl_a abl_signed-SM8550.elf
```

```bash
fastboot flash abl_b abl_signed-SM8550.elf
```

At power-on:

| Held | What happens |
|---|---|
| Nothing | Boots the selected *Boot mode* (Linux or Android) from the *Boot source*. If nothing boots, the menu opens and shows why. |
| Volume Down | Opens the menu. Fastboot still works over USB while it is open. `fastboot reboot bootloader` also opens it. |
| Volume Up | Boots Android when the boot mode is Linux, or Android recovery when it is Android. With *Volume up at boot* set to *Linux (external)*, boots Linux from the SD card or a USB drive instead. |

In the menu, Volume Up and Down move the selection (swapped by *Reverse
volume buttons*) and Power selects.

| Item | What it does |
|---|---|
| Start | Boots the current boot mode (*Start Linux* or *Start Android*). |
| Boot entries | Lists everything *Start* would try, in order: on each disk, its partitions' `\EFI\BOOT\BOOTAA64.EFI`, then its boot entries. Picking one boots only that entry. Shown only when there is more than one. |
| Restart bootloader | Restarts into the menu. |
| Recovery mode | Restarts into Android recovery. |
| Emergency download mode | Restarts into Qualcomm EDL mode, after a confirmation. |
| Boot other slot | Switches to the other A/B slot. Shown on A/B devices. |
| Language | Opens the list of the menu's languages, each named in itself. |
| Boot mode | Linux or Android. |
| ABL mode | Silent, or Verbose to show the ABL's log on screen while booting. |
| Volume up at boot | Sets what holding Volume Up at power-on does. |
| Reverse volume buttons | Swaps what Volume Up and Down do in the menu, for devices whose buttons point the other way from the screen. Off by default. It doesn't change the keys held at power-on. |
| Boot source | Auto (internal storage first), Internal, SD card or USB. |
| Off-mode charging | Shows the charger screen when plugged in while powered off. |
| Display rotation | Auto (from the device model) or fixed at 0, 90, 180 or 270 degrees. |
| Device model | Selects the devicetree Linux boots with, from the `.dtb` files in `\boot\grub`, `\dtbs`, `\dtbs\qcom`, `\dtb` or `\dtb\qcom`, or the `.dtb` and `.dtbauto` sections of UKIs in `\EFI\Linux`, on the boot source's drives. A boot entry's own devicetree takes precedence. *Firmware default* uses the firmware's own. The list has the devicetrees for the device's chip; *Show all device trees*, there when others were left out, lists those too. |
| Developer options | Hidden until unlocked by selecting *Bootloader* in *Device info* seven times. Opens a list of developer switches, all off by default: *Live USB host* (start USB host without a restart, where supported), *Park display* and *Panel lines off* (switch the display, or also its backlight and supplies, off at hand-over), *Boot log on screen* (show the boot's steps on screen and leave them there when the image starts), *SD card diagnostics* (log the SD slot's state around the SD card fixes), and *Reset OpenABL settings*, which deletes every setting OpenABL saved in misc, the device model too, and restarts into the bootloader with the defaults, without asking. |
| USB storage | Shares internal storage's userdata partition, or the whole SD card, with a computer over USB, as a drive, until a key is pressed. With both there, a list asks which. With the developer options on, the list also offers each LUN of internal storage, whole: writing to one can leave the device unable to boot. Fastboot is off meanwhile. Eject the drive on the computer before stopping; a key pressed before that only warns, and a second one stops anyway. When userdata holds a disk image with a 512-byte GPT, the computer sees 512-byte sectors and finds the image's partitions; otherwise it sees userdata's file system as it is. Windows can't read Linux's or Android's file systems and offers to format the drive, which would erase it. Shown when fastboot runs and userdata or an SD card is found. |
| Log | Shows the ABL's and the menu's log. `fastboot oem log` prints the same log on the computer. |
| Device info | Shows the chip, platform, PMICs, memory, storage, panel and firmware versions. |
| Uninstall CFW | Removes a Linux install from internal storage, after a confirmation. Shown only when one is installed. |
| Power off | Shuts down. |

Settings are stored in the last 4 KiB of the `misc` partition and kept across restarts.

## Boot methods

**Linux** is booted from the drives allowed by the boot source, in this
order:

1. `BootNext`, which is deleted before it's used.
2. `LoaderEntryOneShot`.
3. `LoaderEntryDefault`.
4. The active `BootOrder` options. An option that names a whole drive
   stands for all of that drive's targets.
5. Each disk, in the boot source's drive order. On each disk, each
   partition's default boot file comes first, then its Boot Loader
   Specification entries and unified kernel images, ranked together the
   way systemd-boot sorts them, with the `loader.conf` default at the front.

| Method | Where it looks |
|---|---|
| Boot Loader Specification Type #1 entries | `\loader\entries\*.conf` |
| Unified kernel images (Type #2 entries) | `\EFI\Linux\*.efi` |
| The default boot file (GRUB, systemd-boot or any EFI loader) | `\EFI\BOOT\BOOTAA64.EFI` |

The `timeout` key of `\loader\loader.conf` (read from the first allowed
drive whose `loader.conf` has one) decides whether *Boot entries* shows
before Linux boots:

| `timeout` | At boot |
|---|---|
| Not set, `0`, `menu-hidden` or `menu-disabled` | Boots the default entry at once. |
| A number of seconds | Shows *Boot entries* and counts down to the default. Any key stops the countdown; Back opens the menu. |
| `menu-force` | Shows *Boot entries* until an entry is picked. |

As in systemd-boot, the `LoaderConfigTimeout` variable (`bootctl
set-timeout`) overrides it, and `LoaderConfigTimeoutOneShot` (`systemctl
reboot --boot-loader-menu=`) overrides both for one boot and always shows
the entries. A `LoaderEntryOneShot` entry boots at once, and so does a
default boot file that comes first in the order above: none of the
timeouts apply, and `LoaderConfigTimeoutOneShot` is left for it.

- Kernels are started through their EFI stub (gzip-compressed kernels are
  decompressed first), with their initrds and either the entry's devicetree
  or the selected device model's.
- Before the OS starts, memory XBL no longer needs is handed to it: DRAM
  outside the SoC's carveouts, XBL's unused regions, the plain reserved
  parts of `UEFI_FD` and `FV_Region`, and the display region except the
  framebuffer still on screen.
- Boot counting (`name+3.conf`) follows
  [Automatic Boot Assessment](https://systemd.io/AUTOMATIC_BOOT_ASSESSMENT/),
  and the [Boot Loader Interface](https://systemd.io/BOOT_LOADER_INTERFACE/)
  variables are set.
- Linux gets the UEFI variables from the start, the initrd included (see
  [EFI variables in Linux](#efi-variables-in-linux)).
- Linux finds the ABL's version in the ESRT:
  `/sys/firmware/efi/esrt/entries/entry0/fw_version` (major << 16 | minor),
  and the last update's result in `last_attempt_version` and
  `last_attempt_status`.
- An `EFI_RT_PROPERTIES_TABLE` tells Linux which runtime services are
  missing on chips whose XBL lacks some.
- The display: a `splash_region` (or `cont_splash_region`) in the kernel's
  devicetree keeps XBL's splash on screen and is pointed at its
  framebuffer, as Qualcomm's ABL does for Android. Without one the display
  is switched off before Linux, which brings it up from cold. Loaders that
  call `EFI_DT_FIXUP_PROTOCOL` (systemd-boot, GRUB 2.12 and later) get the
  same for the devicetree they load.
- Boot sources are internal storage (UFS or eMMC), the SD card and USB
  drives. For USB the port is switched to host mode.
- A disk image written to `userdata` boots too: its ESP is found
  automatically. Linux doesn't read a partition table inside a partition,
  so the initramfs must map the image's root itself (for example
  `losetup -P`, with `--sector-size 4096` for a 4096-byte image on UFS).

**Android** boots from the device's own boot partitions, the same way as
with Qualcomm's ABL, including verified boot and recovery. A restart into
recovery (*Recovery mode*, `fastboot reboot recovery`, or `reboot recovery`
from an OS) boots Android recovery in either boot mode.

## Building

Requires git and Docker. The build runs in an amd64 container, so on Apple
Silicon use Docker Desktop or OrbStack.

```bash
./build.sh sm8550
```

Give one or more chipsets, or `all`. Images are written to
`build/out/abl_signed-<CHIPSET>.elf` with a `.sha256` file next to each. The
build also writes `build/out/openabl-recovery-flashable-<chipset>.zip`: a
recovery-flashable Android addon that writes ABL to both slots and sets up a
persistence addon.d script to re-flash the opposite slot after an OTA update.

The full log is in `build/abl-build.log`. The version, MAJOR.MINOR, is in
`VERSION`; the menu, fastboot's `version-bootloader` and Linux's ESRT report
it.

| Option | |
|---|---|
| `--clean` | Build each chipset from scratch |

The first build downloads Qualcomm's ABL source (tianocore edk2 from
CodeLinaro, tag `KERNEL.PLATFORM.3.0.r23-02400-kernel.0`), applies
`Abl/openabl.patch` and adds the files under `Abl/QcomModulePkg`, and
downloads microui and qtestsign, all into `build/`. The first build of a
chipset takes about ten minutes; later builds only recompile what changed.

To build only the menu program (`build/menu/openabl-menu.efi`) with your own
clang and lld-link, fetch the sources with `Scripts/fetch.sh` and run make.
The same program serves every chipset: what differs between SoCs is picked
at run time from `Core/Soc.c`, which also gives `build.sh` each chipset's
ABL settings.

```bash
make
```

**Languages:** the menu's strings live in `Ui/Lang/`, one file per language
(`En.c`, `Es.c`, `Fr.c`, `Ru.c`, `Uk.c`, `Ja.c`, `ZhHans.c`, `Ko.c`), and the
*Language* setting picks one at run time. `Ui/Lang/Languages.h` sets their
order, with Korean last. To add a language, copy `Ui/Lang/En.c` to a new file,
translate it, and add its symbol to that list. Strings left out show in English.
The simulator's `--lang` accepts a symbol (`En`, `Es`, `Fr`, `Ru`, `Uk`, `Ja`,
`ZhHans`, `Ko`).

**Tests:** `make test` builds and runs host tests for the firmware update
checks (`Core/Sha2`, `Core/AblImage`, `Core/FwUpdate`) on synthetic signed
images. It needs only a C compiler.

GitHub Actions (`.github/workflows/build.yml`) builds every chipset when a
`v*` tag is pushed and uploads the images to that tag's release, with
`openabl-<TAG>-source.tar.xz`: this repository and the sources it fetches,
which `./build.sh` builds without fetching them again. Run it by hand to
build a tag. Each build also uploads `openabl-<TAG>.tar.gz` with a folder per
chipset holding its image and `.sha256`; the Package workflow makes that
archive for an existing release. CI keeps the sources it fetches in the
`sources` pre-release and fetches them again only after a pin in
`Scripts/fetch.sh` changes.

## Firmware updates

OpenABL can update itself, without fastboot. From Linux:

```bash
openabl-update abl_signed-SM8550.elf
```

`Linux/openabl-update` copies the image and its `.sha256` to
`\openabl\update\` on the ESP. Without Linux, copy them there yourself,
on any drive the boot source allows, such as the SD card. The image can
have any name ending in `.elf`; its checksum file is the same name plus
`.sha256`, holding a `sha256sum` line.

OpenABL looks for an update on every boot into Linux or Android, but not
on a boot into recovery or the charger screen. It checks
it against the ABL in the active slot. XBL won't fall back to the other
slot, so the image is only written if:

- its SHA-256 matches the `.sha256`
- its segment hashes check out and it fits in `abl`
- the ELF type, MBN version, software id and kind of signature match the
  installed ABL. Any version or chipset's build can be installed, older
  ones too.
- the battery is charged enough to flash. `openabl-update` also wants
  30% (15% while charging) before it stages an image. On chips whose
  firmware can't read the battery (SM6115) that's the only check.

While it writes, the screen says which version is being installed and not
to turn the device off. The inactive slot is written first, then the active
one, each read back and retried up to three times, then the device
restarts. A slot that still fails gets the old image back. If the battery
is too low the update stays staged for the next boot.

If the update is refused or a write fails, the staged files are removed and
the screen says the update failed and that the files need to be copied
again (run `openabl-update` again) to retry. Linux then boots as usual.

To see how it went:

```bash
openabl-update --status
```

This reads the ESRT's `last_attempt_status`: 0 success, 2 too large, 4
wrong image, 5 bad SHA-256, 7 battery low, 1 anything else (see the log).

Only images with the image tag can be installed this way, so the first one
has to be flashed with fastboot.

## EFI variables in Linux

XBL's variable services stop once the OS has the machine. Without help,
Linux only gets its variables (`/sys/firmware/efi/efivars`) when its
QSEECOM driver loads: late, after the initrd has needed them, and only on
SoCs on `qcom_scm`'s allowlist. So before a boot OpenABL starts its own
variable services in XBL's place:

- Until the OS takes over they pass every call on to XBL, keeping a copy
  in RAM of the variables with runtime access.
- After that they answer from the copy, so Linux registers its variables
  at boot as on a PC and the initrd has them.
- What Linux changes is published as `VarToFile`, for the file
  `RTStorageVolatile` names on the ESP, `openabl/efivars.bin`: the
  file-backed store EBBR describes, as U-Boot uses. OpenABL makes the file
  on the drive it boots from, and at the next boot, before it reads any
  variable, writes the changes into XBL's store.

Only these are taken from the file, non-volatile with boot and runtime
access: `Boot####`, `BootOrder` and `BootNext`; the Boot Loader
Interface's `LoaderEntryOneShot`, `LoaderEntryDefault`,
`LoaderConfigTimeout` and `LoaderConfigTimeoutOneShot`; and systemd's
`FactoryResetRequest`. Each file carries an id and a generation kept in
`misc`, so a file from another device, or one already applied, is ignored.

efivar 40 and later (`efibootmgr`) saves the file after each change. For
everything else (`bootctl`, `systemctl reboot --boot-loader-entry=`),
install `Linux/openabl-efivars` and its units, which save it when a
variable changes and at shutdown:

```bash
install -m 755 Linux/openabl-efivars /usr/bin/
install -m 644 Linux/systemd/openabl-efivars* /etc/systemd/system/
systemctl enable openabl-efivars.path openabl-efivars.service openabl-efivars-shutdown.service
```

`openabl-efivars --status` says how many changes wait for the next boot
and whether they're saved. If OpenABL couldn't start its services, the
OS gets XBL's, and where it can read those (with the kernel patch),
`OpenABLVarRtError-b2ac5fc9-92b7-4acd-aeac-11e818c3130c` says why. With
*Boot log on screen* the reason shows on screen too.

- The copy holds 256 KiB of variables. One variable may be as large as
  XBL allows.
- Not on chips where none of XBL's runtime services work. Linux would
  still map XBL's runtime code for every call.
- The kernel patch in `Linux/` isn't needed for this. With it,
  `qcom_qseecom_uefisecapp` finds the variables taken and doesn't load.

## Future direction

**fwupd.** fwupd's capsule path needs `UpdateCapsule` or a persistent
`OsIndications`, which XBL doesn't have, so it needs a small plugin that
stages images the way `openabl-update` does.

**Test boot.** Boot the new ABL from memory first and only write it once its
menu comes up. A bad ABL can still be restored through EDL (9008) with the
device's flat build.

## Licence

GPL-3.0-or-later (`LICENSE`), Copyright (C) 2026-present Open Handheld
Collective. `Abl/` adds a permission to link with Qualcomm's ABL and the
kernel patch in `Linux/` is GPL-2.0-only; `LICENSES.md` says why and lists
the third-party components, whose licence texts are in `LICENSES/`.
