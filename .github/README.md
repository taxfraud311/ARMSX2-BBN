# ARMSX2-BBN

ARMSX2-BBN is a fork of [ARMSX2](https://github.com/ARMSX2/ARMSX2), the ARM64 PS2 emulator for
Android. It replaces PS2 Mode's main menu with a re-implementation of the **PlayStation BB Navigator**
(PSBBN) interface, as kept alive by the
[PSBBN Definitive Project](https://github.com/CosmicScale/PSBBN-Definitive-Project).

The emulator itself is ARMSX2's, kept up to date with its latest releases. Everything else about
ARMSX2 (its own README is [here](../README.md)) applies.

## What it does

- PS2 Mode opens with PSBBN's start-up: the header on black, the nebula, the ring logo, the flash.
- Then the **Game Collection**: your ARMSX2 library as PSBBN's cover flow, with square covers,
  PSBBN's sounds and music, inertia on long scrolls, and a widescreen layout. It opens on the last
  game you had selected.
- **Browser** opens PS2 Mode's memory card manager; **Triangle** opens its System Configuration.
- It installs as `com.armsx2.psbbn`, beside an official ARMSX2.

## PSBBN's files are not included

The app ships **no Sony files**. PSBBN's interface is driven by its own scripts, layouts, textures
and sounds, which you import from your own copy of PSBBN: in PS2 Mode's System Configuration (Triangle),
**Import PSBBN files**.
The engine that runs them (`platforms/android/app/src/main/cpp/psbbn`) is new code. Without the
import, PS2 Mode is ARMSX2's own.

As with ARMSX2, you need your own PS2 BIOS and games.

## Building

See ARMSX2's Android build instructions. The PSBBN build adds nothing to install:

```bash
cd platforms/android
./gradlew :app:assembleGithubDebug -Parmsx2.applicationId=com.armsx2.psbbn
```

## Keeping up with ARMSX2

This fork is rebuilt regularly on ARMSX2's latest backend. The `bbn` branch is ARMSX2's master plus
the BBN changes, which stay inside `platforms/android`, so merges are usually clean.

The [auto-update workflow](workflows/bbn-auto-update.yml) does this every day: it merges ARMSX2's
master, builds the legacy and Android 13 APKs and publishes a release, which the app's updater then
offers. Versions read `<ARMSX2 version>.<YYMMDDHH>`. If a merge conflicts, or changes ARMSX2's own
workflow files, the run fails without publishing; merge by hand, push, and run the workflow:

```bash
platforms/android/tools/update-from-armsx2.sh   # merge ARMSX2's master, then build the APK
git push origin HEAD
```

## License

GPL-3.0 ([COPYING.GPLv3](../COPYING.GPLv3)), as ARMSX2 and PCSX2. PlayStation and PlayStation BB Navigator are trademarks of Sony
Interactive Entertainment; this project is not affiliated with or endorsed by Sony.
