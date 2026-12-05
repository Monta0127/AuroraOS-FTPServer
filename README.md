# FTP Server for AuroraOS

Turn your Nintendo 3DS into an FTP server: copy files to and from the SD card over Wi-Fi, from your PC or phone, with any FTP client.

English | [日本語](README.ja.md)

An app for [AuroraOS](https://github.com/TeamAuroraOS/AuroraOS), written in C with its C SDK.

## Features

- Browse, download, upload, rename, move and delete files and folders on the whole SD card
- Passive and active mode, resuming interrupted transfers, `LIST` / `NLST` / `MLSD`: works with FileZilla, WinSCP, Cyberduck, lftp, curl and others
- A user name and a random password (made on first run, easy to change); an optional read-only mode
- The top screen shows only what you need: the address to connect to, the login, the state, the transfer in progress, the clock and the battery
- The bottom screen lists what clients do: files downloaded and uploaded, folders made, things deleted, renamed or moved (**X** shows the raw log instead, scroll it with the D-pad)

## Requirements

- AuroraOS **Beta 8** or later (it uses the Wi-Fi core's second TCP connection and listening, core 127+)
- A Wi-Fi network saved in **Settings > Wi-Fi**

## Install

Copy `FTPServer.bin` to `SD:/Aurora/Apps/C/` (or install it from aShop). Start **FTPServer** from the Home Menu.

## Use

1. Start the app. The top screen shows `ftp://<address>:21`, the user and the password.
2. Connect from your PC or phone with that address, user and password. Use plain FTP (no TLS).
3. **B** stops the server. **HOME** goes back to the Home Menu.

**FileZilla:** register the console in the *Site Manager* and, in its *Transfer Settings* tab, tick **Limit number of simultaneous connections** and set it to **1**. FileZilla opens a second connection for transfers, which the console cannot accept (see Limits); without this, listing folders works but transfers time out.

`curl -u aurora:PASSWORD ftp://<address>/` and `curl -T file.bin -u aurora:PASSWORD ftp://<address>/file.bin` work as they are.

## Settings

The first run writes `SD:/Aurora/Apps/C/FTPServer/ftpd.ini`:

```ini
port=21
user=aurora
pass=123456      ; random on the first run
anonymous=0      ; 1: let anyone in without a password (only on a network you trust)
readonly=0       ; 1: downloads only
```

Edit it from the Files app or from a PC, then start the app again.

## Limits

- **One client at a time.** The console's Wi-Fi core accepts one control connection, and the second TCP connection is used for file data. A second client is turned away at once with `421`; FileZilla then falls back to its first connection (if transfers still time out, set the Site Manager's connection limit to 1).
- **About 50 KB/s.** The console's Wi-Fi code cannot send a TCP segment with more than 442 bytes of data (an SDIO byte-mode length field is 9 bits), so the app keeps at most 440 bytes unacknowledged. Details and a proposed fix for AuroraOS: [docs/wifi-large-segments.md](docs/wifi-large-segments.md).
- **No encryption** (no FTPS/SFTP): use it on a network you trust. It can read and write the whole card, including `/Aurora` and `AURORAOS.BIN`.
- `TYPE A` (ASCII) is treated as binary: bytes are never changed.
- Closing the lid pauses the app; connect again afterwards.

## Build

You need [devkitARM](https://devkitpro.org/wiki/Getting_Started) (`arm-none-eabi-gcc`) and a clone of AuroraOS next to this folder:

```sh
git clone https://github.com/TeamAuroraOS/AuroraOS ../AuroraOS
export DEVKITPRO=/opt/devkitpro
export PATH=$DEVKITPRO/devkitARM/bin:$PATH
./build.sh --release 1.0.0      # -> release/FTPServer.bin
```

## Development

- `./build.sh` (without `--release`) builds a development build and publishes it to `dist/` with a signed manifest; `tools/serve.sh` serves it, and the app on your console updates itself from your PC when it starts (HMAC-signed, `tools/update.key` is made on the first build and must not be shared). A release build has none of this.
- Tests run on a PC against real FTP clients (Python's `ftplib`, curl): `host/build_host.sh && python3 host/test_ftp.py`; the console's network layer runs over a simulated Wi-Fi core with `host/build_sim.sh`; the self-update has `host/test_update.py`.
- `host/probe_sizes.py` and `host/probe_device.py` check a real console from a PC.

Layout: `src/ftp.c` is the protocol (no console dependencies), `src/net_aurora.c` the two-channel TCP layer on the Wi-Fi core, `src/main.c` the screens.

## License and credits

This app is built with the AuroraOS C SDK and contains parts of AuroraOS (the runtime and the network code), so it is distributed under the **GNU GPL**: see [LICENSE](LICENSE) (GPL-3.0). The Wi-Fi network code from AuroraOS stays GPL-2.0, BearSSL is MIT; see the [AuroraOS license notes](https://github.com/TeamAuroraOS/AuroraOS#license). Thanks to the AuroraOS team.
