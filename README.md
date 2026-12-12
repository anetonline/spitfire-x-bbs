# Spitfire-X BBS

Spitfire-X is a bulletin board system for Windows, Linux, and FreeBSD, inspired by Mike Woltzâ€™s original SPITFIRE BBS. It supports Telnet and SSH, messages, file transfers, FTN networking, QWK offline mail, and native Doors. DOS Doors are supported on Windows, Linux, and FreeBSD. Compatible terminals can display BIG and IGS artwork.

## Download the public beta

### Install or upgrade

Download your platform package from [GitHub Releases](../../releases) and open
the **README.txt** at the top of the extracted folder. Pick the guide below
for the install or upgrade commands.

- [Windows install](docs/sysop/get-ready.html#windows-first-run) and [upgrade](docs/sysop/updates-help.html#windows-update)
- [Linux install](docs/sysop/linux-controls.html#first-run) and [upgrade](docs/sysop/linux-controls.html#update)
- [FreeBSD install](docs/sysop/freebsd-controls.html#install) and [upgrade](docs/sysop/freebsd-controls.html#upgrade)

### Build from source

Use the matching source archive and the pinned inputs in the [Windows and Linux build guide](distribution/BUILDING.txt) or the [FreeBSD build and staging guide](distribution/freebsd/BUILDING.txt). See the [third-party notices](distribution/ThirdParty/) and [MIT license](LICENSE).

## Features

- **Caller graphics** â€” Choose ANSI, ASCII, IGS, BIG, or APC. Enter at login selects ANSI. On all three platforms, use the number shown for your format. [Display formats and artwork](docs/sysop/customization-reference.html#files)
- **Library Vault** â€” Browse text, BIG, IGS, and image artwork. Compatible terminals can open JPEG XL directly. [Library Vault guide](docs/sysop/customization-reference.html#library-vault)
- **Door games** â€” Run native and DOS Doors, and import setup settings for supported DOS games. The bundled SFX Guess r2 offers ANSI, BIG, and 256-color DDO F/X with sound, themes, and mouse controls on compatible terminals. [Door setup](docs/sysop/doors.html)
- **Finger** â€” Query whoâ€™s online, board statistics, and the SFX version from a Finger client. The service is off by default and supports a configurable TCP port. [Finger setup](docs/sysop/get-ready.html#finger)
- **Update checks** â€” Use **Help > Check for updates** in the desktop or browser Control Panel to look for public releases, including betas. [Update help](docs/sysop/updates-help.html)

Optional SFX Doors and their installation guides are listed in the [Door catalog](doors/README.md).

![Spitfire-X BBS Windows Control Panel](screenshots/windows-control-panel-v1.0.0b1.png)

Maintained by [xbit ops](https://github.com/xbit44).
