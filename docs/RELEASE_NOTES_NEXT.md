# Changes since 2.6.0-rc2

Collected here for the next release notes.

- The Windows and macOS downloads no longer contain the Dropbear SSH
  server, so antivirus products stop quarantining them. The computer needs
  internet once, during rooting or the first install: Melodious downloads
  Dropbear from the same release, checks it, and sends it to the hub without
  saving it on the PC. Offline, choose a local `dropbearmulti` file
  ([ANTIVIRUS.md](ANTIVIRUS.md)).
- Update the desktop app first: older apps can't install this hub zip because Dropbear is no longer inside it.
