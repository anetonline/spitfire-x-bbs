# Spitfire-X BBS

Spitfire-X is a bulletin board system for Windows, Linux, and FreeBSD, inspired by Mike Woltz’s original SPITFIRE BBS. It supports Telnet and SSH, messages, file transfers, FTN networking, QWK offline mail, and native Doors. DOS Doors are supported on Windows, Linux, and FreeBSD. Compatible terminals can display BIG and IGS artwork.

## Download the public beta

Get the Windows x86 ZIP, Linux x86-64 TAR, or FreeBSD 15.1 amd64 TAR and its SHA-256 checksum from the [v1.0.0b23 release](../../releases/tag/v1.0.0b23). Follow the README in your download to install or upgrade. Windows uses a desktop Control Panel and SFXConfig. Linux and FreeBSD offer browser-based Sysop controls and the `sfx-top` terminal console.

## Features

- **Caller graphics** — Use ANSI or ASCII, or choose BIG Graphics on a compatible terminal. BIG callers can also view IGS artwork on supported menus, welcomes, and bulletins. [Display formats and artwork](docs/sysop/customization-reference.html#big)
- **Library Vault** — Browse ANSI, ASCII, BIG, and IGS artwork. Use the arrow keys to move between files. [Library Vault guide](docs/sysop/customization-reference.html#library-vault)
- **Door games** — Run native and DOS Doors, and import setup settings for supported DOS games. The bundled SFX Guess r2 offers ANSI, BIG, and 256-color DDO F/X with sound, themes, and mouse controls on compatible terminals. [Door setup](docs/sysop/doors.html)
- **Finger** — Query who’s online, board statistics, and the SFX version from a Finger client. The service is off by default and supports a configurable TCP port. [Finger setup](docs/sysop/get-ready.html#finger)
- **Update checks** — Use **Help > Check for updates** in the desktop or browser Control Panel to look for public releases, including betas. [Update help](docs/sysop/updates-help.html)

Optional SFX Doors and their installation guides are listed in the [Door catalog](doors/README.md).

To build b23 from source on Windows or Linux, use the tagged source and the pinned inputs in the [build guide](distribution/BUILDING.txt). For FreeBSD, use the matching source TAR from the release and the [FreeBSD build guide](distribution/freebsd/BUILDING.txt). See the [third-party notices](distribution/ThirdParty/) and [MIT license](LICENSE).

![Spitfire-X BBS Windows Control Panel](screenshots/windows-control-panel-v1.0.0b1.png)

Maintained by [xbit ops](https://github.com/xbit44).
