# Features and Behavior

## Track detection

- The plugin reads the currently playing song from Windows media controls (Spotify).
- If that is not available, it can fall back to the Spotify window title.
- When a song changes, the lyrics are refreshed automatically.

## Lyrics

- Lyrics are fetched from [LRCLIB](https://lrclib.net/).
- Timed (synced) lyrics are used when available.
- If only plain lyrics are available, the plugin can estimate timing so the lines still advance during the song.
- If a track is marked as instrumental but lyrics are actually available, the lyrics are shown.

## What you see on screen

| Situation | Display |
|-----------|---------|
| Playing song with lyrics | The current lyrics (and nearby lines in synced mode) |
| Playing song marked as instrumental | `Instrumental` |
| Playing song with no lyrics found | `No Lyrics Found` (or your custom text) for 15 seconds, then transparent |
| No song playing and hide option enabled | The last text stays for 5 seconds, then becomes transparent |
| Nothing to show | Fully transparent (no background, no text) |

## Layout behavior

- The width adjusts to the widest visible lyric line and stays centered.
- Long lines shrink to fit instead of being cut off.
- The background is rounded and can be made more or less transparent.
- If the text is too tall for the source height, OBS shows buttons to revert or extend the height.
