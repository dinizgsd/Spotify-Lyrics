# Configuration

Open the source properties in OBS (double-click the **Spotify Lyrics** source, or right-click it and choose **Properties**).

All settings are saved with your OBS scene collection.

## Layout

| Property | Default | Description |
|----------|---------|-------------|
| `Source width (px)` | `1200` | Maximum source width. The visible lyrics area automatically fits the widest current line and stays centered. |
| `Source height (px)` | `200` | Source height. Make this large enough for your font sizes, row count, and line spacing. |
| `Line spacing (px)` | `4` | Extra vertical space between rows. |
| `Visible rows` | `2` | Number of lyric rows shown (1–10). |
| `Preferred current-row position (0 = top)` | `0` | Which row position the active lyric line should use. |

## Font and colors

| Property | Default | Description |
|----------|---------|-------------|
| `Font` | `Arial` | Font used for the lyrics. |
| `Font size (normal)` | `48` | Font size for non-active rows. |
| `Active row font size (default larger)` | `64` | Font size for the current lyric row. |
| `Font color` | `#FFFFFF` | Color of non-active rows. |
| `Active row font color` | `#FFFFFF` | Color of the active lyric row. |
| `Background color` | `#000000` | Background color behind the lyrics. |
| `Background transparency (%)` | `50` | `0` = solid background, `100` = no background. |

### Long lines

If a line is too wide, the plugin automatically shrinks it to fit instead of cutting it off. Shrunk lines may appear bold to stay readable.

### If text does not fit the height

If the selected rows and font sizes are taller than the source height, the properties panel shows a warning with:

- **Revert to last fitting configuration** — goes back to the last layout that fit.
- **Extend source height to fit text** — increases the source height automatically.

## Display and timing

| Property | Default | Description |
|----------|---------|-------------|
| `Text while playing when no lyrics are available` | `No Lyrics Found` | Message shown for 15 seconds when a playing track has no lyrics, then the source becomes transparent. |
| `Timing offset (ms)` | `0` | Adjusts lyric timing. Use a positive value if lyrics appear too early, or a negative value if they appear too late. |
| `Synced lyrics mode` | `true` | Shows previous/current/next lyric lines when timed lyrics are available. |
| `Estimate timing for unsynced lyrics` | `true` | Estimates timing when only plain lyrics are available. |
| `Hide text when no Spotify track is playing` | `false` | Hides the text 5 seconds after playback is lost. |
| `Enabled` | `true` | Turns the source on or off. |

## Diagnostics

| Property | Default | Description |
|----------|---------|-------------|
| `Debug log file` | `E:\Spotify OBS Plugin\lyrics_debug.txt` | File where diagnostic information is saved. |
| `Poll interval (ms)` | `1000` | How often the plugin checks the current Spotify track. |
