# Troubleshooting

## Source does not appear in OBS

1. Restart OBS after installing the plugin.
2. Make sure the installer finished successfully.
3. If OBS is in portable mode, run the installer again and use **Change...** to choose the `plugins` folder inside your portable OBS folder.
4. If it still does not appear, reinstall the plugin with OBS closed.

## Installer says OBS is running

Close OBS Studio completely (also check the taskbar tray and Task Manager), then continue the installation.

## Installer asks for permission or cannot install

- When Windows asks for permission, click **Yes**.
- If it still cannot install, close OBS and run the installer again.
- If needed, choose a different folder with **Change...** on the Destination Folder screen.

## No lyrics shown / "No Lyrics Found"

1. Make sure Spotify is playing (not paused) and the song is visible in Windows media controls.
2. Check your internet connection.
3. Some songs may not have lyrics available yet, especially obscure tracks, remixes, or unusual title/artist names.
4. "No Lyrics Found" is shown for 15 seconds and then the source becomes transparent by design.

## Instrumental shown on a song that has lyrics

The lyrics source may be missing usable lyrics for that exact version of the song. Try a different version/remix or wait for lyrics to become available.

## Lyrics are out of sync

- Adjust **Timing offset (ms)** in the source properties (positive shifts lyrics later, negative earlier).
- Pausing, seeking, or restarting the song can help re-sync.
- For songs without timed lyrics, timing is estimated and may not be perfect.

## Text is clipped or does not fit

- **Width:** increase `Source width (px)` if needed. Long lines shrink automatically to fit.
- **Height:** if the text is too tall, the source shows a warning with **Revert to last fitting configuration** and **Extend source height to fit text**.

## Source is completely transparent

This is expected when:
- No Spotify track is playing and **Hide text when no Spotify track is playing** is enabled.
- A playing track had no lyrics and the 15-second `No Lyrics Found` display finished.
- `Background transparency (%)` is `100` and there is no text to display.

## Debug log (advanced)

If you need to diagnose a problem, the debug log is saved to:

`E:\Spotify OBS Plugin\lyrics_debug.txt`

You can change this location in the source properties (`Debug log file`).
