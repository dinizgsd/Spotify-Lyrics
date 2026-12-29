Spotify Lyrics for OBS v0.1.0 - MSI Installer (Windows x64, OBS Studio 33.0.3)
======================================================================

HOW TO INSTALL
1. Close OBS Studio completely.
2. Double-click "Spotify-Lyrics-for-OBS-Setup.msi" and approve the Windows/UAC prompt.
3. Accept the license agreement.
4. On "Destination Folder", confirm the auto-detected OBS plugins folder (usually
   C:\ProgramData\obs-studio\plugins) or click "Change..." to browse to another one
   (e.g. a portable OBS installation's "plugins" folder).
5. Click Install. Leave "Launch OBS Studio" checked on the final screen to start OBS
   automatically, then click Finish.
6. In OBS, add a "Spotify Lyrics" source from the Sources (+) menu.

INSTALLED STRUCTURE
  <chosen plugins folder>\spotify-lyrics-obs\spotify-lyrics-obs.dll
  <chosen plugins folder>\spotify-lyrics-obs\data\locale\en-US.ini
  <chosen plugins folder>\spotify-lyrics-obs\LICENSE

UNINSTALLING
  Settings -> Apps -> Installed apps -> "Spotify Lyrics for OBS" -> Uninstall

TROUBLESHOOTING
- OBS is running: the installer asks you to close obs64.exe before continuing.
- Access denied: approve the UAC prompt (administrator rights are required to write
  to C:\ProgramData), or choose a writable folder via "Change...".
- Source not listed in OBS: restart OBS and verify the path above exists.
- If the plugin still does not load, confirm the files above exist in the chosen
  plugins folder and restart OBS.

