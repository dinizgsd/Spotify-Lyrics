# Spotify Lyrics for OBS (Windows) — v0.1.0

A **Windows-only** plugin for **OBS Studio** that shows the lyrics of the song currently playing on Spotify.

**Version:** 0.1.0 (initial Windows release)

It reads the current song from Spotify on Windows and gets lyrics from [LRCLIB](https://lrclib.net/).

> **Platform:** Windows 10/11 (64-bit) + OBS Studio 33.0.3 (64-bit). This plugin does **not** support macOS or Linux.

## Features

- **Automatic track detection** from Spotify.
- **Synced lyrics** showing previous, current, and next lyric lines.
- **Plain-lyrics fallback** with estimated timing when synced lyrics are not available.
- **Instrumental** and **No Lyrics Found** status handling.
- **Auto-fitting width** that follows the current lyric width and keeps the source centered.
- **Tight background** with adjustable color and transparency.
- **Long-line handling** — lines shrink to fit instead of being cut off.
- **Hide when playback is lost** (with a short grace period).
- **Windows font picker**, plus layout buttons to fix text that doesn't fit.
- **Debug log** for troubleshooting.

## Requirements

- Windows 10 or 11
- OBS Studio 33.0.3 (64-bit)
- Spotify desktop app
- Internet access for lyrics lookup

## Download (End User)

Download the Windows installer (v0.1.0) from this repository:

- [`dist/Spotify-Lyrics-for-OBS-Setup.msi`](dist/Spotify-Lyrics-for-OBS-Setup.msi) (v0.1.0)

## Install

1. Close OBS Studio.
2. Double-click `Spotify-Lyrics-for-OBS-Setup.msi`.
3. If Windows asks for permission, click **Yes**.
4. Accept the license, keep the suggested folder, and click **Install**.
5. Leave **Launch OBS Studio** checked if you want OBS to open when setup finishes.
6. In OBS: **Sources → + → Spotify Lyrics**.

For more details, see [Installation](docs/INSTALLATION.md).

## Quick Start in OBS

1. Start Spotify and play a song.
2. In OBS, add a **Spotify Lyrics** source to your scene.
3. Adjust width, height, font, colors, and background to taste.
4. If the text does not fit the height, use **Revert to last fitting configuration** or **Extend source height to fit text** in the source properties.

The debug log is written to `E:\Spotify OBS Plugin\lyrics_debug.txt` by default (you can change this in the source properties).

## Documentation

| Document | Contents |
|----------|----------|
| [Installation](docs/INSTALLATION.md) | Install, portable OBS, upgrade, and uninstall |
| [Configuration](docs/CONFIGURATION.md) | Source properties and what they do |
| [Features & Behavior](docs/FEATURES.md) | How lyrics, timing, and status messages behave |
| [Troubleshooting](docs/TROUBLESHOOTING.md) | Common problems and fixes |
| [Installer Guide](docs/INSTALLER.md) | Simple installer steps |

## Version

- **Software version:** 0.1.0
- **OBS target:** 33.0.3 (Windows x64)

## License

GNU General Public License v2 (see [LICENSE](LICENSE)).
