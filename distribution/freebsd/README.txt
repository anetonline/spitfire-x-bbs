Spitfire-X BBS @VERSION@ for FreeBSD amd64

Requirements
Use FreeBSD 15.1 amd64, Python 3, and a private directory on local UFS
owned by your normal account. SFX uses base OpenSSL.

Fresh install
Extract this TAR outside the board directory. From the extracted folder run:

    python3 install.py --prefix "$HOME/sfx-freebsd"
    "$HOME/sfx-freebsd/spitfire-x" --print-url

Open the one-time Control Panel link, complete Set Up Your BBS, then
choose Start BBS. Use 127.0.0.1 for local callers. Use the LAN address or
0.0.0.0 for callers on the LAN. Caller SSH uses a separate port.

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

Files and offline mail
Use File Menu for transfers. Use Message Menu > QWK / Offline Mail for QWK
downloads and REP uploads over ZMODEM. Match your reader's board ID to SFX.

Starter doors
Fresh boards include SFX Guess a Number, NewsWire-X RSS, and X-Gate Game
Server. Upgrades preserve the existing doors and menu. Local starters use
Socket I/O and DOORDROP.INI in the node directory. X-Gate uses RLogin.
DOS door support and OS service integration are in development.

See docs/sysop/freebsd-controls.html for the FreeBSD guide. The matching
source archive includes the native transfer helpers and starter door
sources. Third-party notices are under docs/thirdparty.
