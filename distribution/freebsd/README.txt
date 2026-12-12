Spitfire-X BBS @VERSION@ for FreeBSD amd64

This README covers the prebuilt FreeBSD package. For a source build or a
package staging install, see distribution/freebsd/BUILDING.txt in the SFX
source tree.

Requirements
Use FreeBSD 15.1 amd64, Python 3, and a private directory owned by your
normal account on local UFS or a local ZFS dataset. SFX uses base OpenSSL.

Fresh install
Extract this TAR outside the board directory. From the extracted folder run:

    python3 install.py --prefix "$HOME/sfx-freebsd"

Open the one-time Control Panel link printed by the installer. Complete
Set Up Your BBS, then choose Start BBS. To get a new link, run:

    "$HOME/sfx-freebsd/spitfire-x" --print-url

Use 127.0.0.1 for local callers. Use the LAN address or 0.0.0.0 for callers
on the LAN. Caller SSH uses a separate port.

Open the Control Panel from another computer
Forward the port from the printed URL through SSH. Replace PORT, ACCOUNT,
and HOST. Then paste the complete one-time URL into the browser.

    ssh -N -L 127.0.0.1:PORT:127.0.0.1:PORT ACCOUNT@HOST

Upgrade an existing FreeBSD board
Stop the BBS and close management. From the extracted newer package run:

    "$HOME/sfx-freebsd/spitfire-x" --stop-management
    python3 install.py --prefix "$HOME/sfx-freebsd" --check
    python3 install.py --prefix "$HOME/sfx-freebsd" --upgrade

The installer prints the path to the verified pre-upgrade snapshot under
backup/installer. Use the launcher to reopen management. To undo an
upgrade, stop management and run install.py with --prefix and
--restore-snapshot SNAPSHOT_FILENAME.

Sysop Console
From the installed board folder, run ./sfx-top in a terminal or SSH session.
Use B for BBS Controls, C for caller chat, M for a notice, L for Events,
and Q to return to the shell. The console uses Python with curses.
Complete first-time board setup in the Control Panel.

Files and offline mail
Use File Menu for transfers. Use Message Menu > QWK / Offline Mail for QWK
downloads and REP uploads over ZMODEM. Match your reader's board ID to SFX.

Starter doors
Fresh boards include SFX Guess a Number, NewsWire-X RSS, and X-Gate Game
Server. Upgrades preserve the existing doors and menu. Local starters use
Socket I/O and DOORDROP.INI in the node directory. X-Gate uses RLogin.
DOS doors use the optional libDOSBox component in bin/tools. See the
FreeBSD Sysop Wiki for COM1 setup, drop-file paths, and the current ANSI
speed. For held caller uploads, open File Manager and choose Held Uploads.

See docs/sysop/freebsd-controls.html for the FreeBSD guide. The matching
source archive includes the native transfer helpers and starter door
sources. Third-party notices are under docs/thirdparty.
