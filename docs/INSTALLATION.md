# Installation (v0.1.0)

## Requirements

- Windows 10 or 11
- OBS Studio 33.0.3 (64-bit)
- Spotify desktop app
- Internet access for lyrics lookup

## Install (recommended)

The installer is `Spotify-Lyrics-for-OBS-Setup.msi` in the `Spotify Lyrics Installer` folder on your Desktop.

1. **Close OBS Studio**.
2. Double-click `Spotify-Lyrics-for-OBS-Setup.msi`.
3. If Windows asks for permission, click **Yes**.
4. Accept the license agreement.
5. Keep the folder the installer suggests, then click **Install**.
6. Leave **Launch OBS Studio** checked if you want OBS to open when setup finishes, then click **Finish**.

## Portable OBS

If you use OBS in portable mode, click **Change...** on the **Destination Folder** screen and choose the `plugins` folder inside your portable OBS folder.

## Verifying the installation

- Restart OBS after installing.
- In OBS, click **Sources → +** and look for **Spotify Lyrics**.

## Upgrading

1. Close OBS Studio.
2. Run `Spotify-Lyrics-for-OBS-Setup.msi` again.
3. Follow the installer screens. Your OBS scenes and source settings are kept.

## Uninstalling

1. Close OBS Studio.
2. Open **Settings → Apps → Installed apps**, find **Spotify Lyrics for OBS**, and choose **Uninstall**.
3. Optionally delete the debug log at `E:\Spotify OBS Plugin\lyrics_debug.txt` (or your custom debug log path).
4. Restart OBS.
