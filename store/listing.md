# aShop listing: what to put in each field

account.aurora3ds.xyz/developer > Publish a new app

| Field | Value |
|---|---|
| Name | `FTP Server` |
| Developer | `Monta0127` (shown with the app; the form says not your real name) |
| Category | `App` |
| Summary | `Copy files to and from your SD card over Wi-Fi with any FTP client.` |
| Store address | `ftp-server` (3-24 lowercase letters, digits, dashes; **cannot be changed later**; if taken: `ftp-server-3ds`) |
| File name on the SD card | `FTPServer.bin` (**cannot be changed later**; a C app goes to /Aurora/Apps/C) |
| Icon (48 x 48 PNG) | `store/icon.png` |
| Version | `1.0.0` (every release needs a new one) |
| What's new | `First release.` |
| App file (.bin) | `release/FTPServer.bin`, from `./build.sh --release 1.0.0` |
| GitHub repository | `<your-account>/<repository>` (optional): a new GitHub release with a `.bin` attached then becomes a new version here within the hour |

## Description

(The console shows the first few hundred characters: the important part comes first.)

```
Turns your 3DS into an FTP server. Start it, then connect from your PC or phone with FileZilla, WinSCP, curl or any FTP client to the address on the top screen (ftp://IP:21), using the user and password shown there. Browse, upload, download, rename, move and delete files on the SD card. The bottom screen lists what clients do.

Needs AuroraOS Beta 8 or later and a Wi-Fi network saved in Settings > Wi-Fi.

One client at a time: in FileZilla, set "Limit number of simultaneous connections" to 1 in the Site Manager. Speed is about 50 KB/s because of a limit in the console's Wi-Fi code. FTP is not encrypted, so use it on a network you trust. The password is random (six digits, made on the first run); edit SD:/Aurora/Apps/C/FTPServer/ftpd.ini to change it, to make the server read-only or to change the port.

Open source (GPL-3.0). Made for AuroraOS: thanks to the AuroraOS team.
```

## The checkbox

"I made this app or may share it, and it contains nothing copied from Nintendo or anyone else without permission": tick it yourself, after reading the Terms.
