# Configuration

Vex reads `%LOCALAPPDATA%\Vex\init.lua`, or the absolute file path in
`VEX_CONFIG`. A missing file uses defaults without creating anything.

```lua
vex.config.theme = "Vex Obsidian"
vex.config.appearance = "theme" -- infer from theme; or "dark" / "light"
vex.config.ui_density = "comfortable" -- "compact", "comfortable", "spacious"
vex.config.font_family = "Cascadia Mono"
vex.config.font_size = 14 -- integer, 9–32
vex.config.cursor_blink = true
vex.config.copy_on_select = true
vex.config.confirm_close = true
vex.config.active_pane_border = true -- accent ring around the focused pane
vex.config.show_tab_sidebar = true -- default sidebar visibility
vex.config.horizontal_tabs = false -- true restores the original top tab strip
vex.config.default_shell = "startup"
```

Use exact theme names from Theme Studio. Shell IDs are `startup`, `cmd`,
`powershell`, `pwsh`, `nu`, `gitbash`, `wsl`, or a saved `custom:<id>`.
`startup` respects the CLI launch choice; changes affect new tabs/splits only.
Explicit appearance overrides an incompatible theme with that mode's default.
Unknown keys and invalid values are errors.

Programming ligatures are rendered when the font provides them, for example in
JetBrains Mono or Cascadia Code. They preserve terminal cell positions and stop
at style/selection changes and the cursor cell. Font variants without ligatures
retain ordinary character rendering.

## Built-in themes

The twelve Vex palettes pair a tinted terminal background with coordinated window
chrome, selection, cursor and ANSI colors. Existing theme names remain valid.

| Dark | Character | Light | Character |
| --- | --- | --- | --- |
| Vex Obsidian (default) | Smoked quartz / iris | Vex Alabaster (default) | Warm porcelain / ink blue |
| Vex Tidal | Deep petrol / sea glass | Vex Linen | Natural linen / toasted amber |
| Vex Grove | Evergreen / soft jade | Vex Mist | Pearl grey / coastal blue |
| Vex Dusk | Aubergine / rose quartz | Vex Petal | Blush porcelain / wild rose |
| Vex Ember | Warm charcoal / burnished copper | Vex Apricot | Warm clay / terracotta ink |
| Vex Glacier | Blue graphite / glacial silver | Vex Sage | Celadon / eucalyptus ink |

Comfortable and Spacious pane headers and floating controls use a restrained
glass-like finish drawn by Vex's GPU renderer. Where supported, Windows 11
provides the Mica backdrop for the window frame.
Terminal backgrounds stay opaque so text and full-screen applications remain
readable. Theme Studio (`Ctrl+Shift+M`) previews changes; `Tab` switches between
the dark and light collections.

## Interface density

Interface density is available in **Settings → Appearance** and through the
**Interface Density** commands in the command palette. Compact uses flat tab
fills, a narrower sidebar without a section heading, and thin split separators.
The sidebar and its rows change without transitions; the active split keeps its
focus outline when enabled. The default Comfortable preset leaves a 6 DIP
margin around the workspace; Spacious uses 8 DIP and Compact stays flush.
Every preset reserves 12 DIP on the left and right of the terminal grid, 4 DIP
above it (including below any pane header), and at least 6 DIP below it when the
pane is large enough. Horizontal remainder from fitting whole cells is split
evenly between left and right, while any vertical sub-row remainder stays at the
bottom. In Compact or with vertical tabs, a single pane has no separate header.
Colored edge cells extend into the padding so status lines reach the pane edge.
The presets only differ in header, tab and workspace chrome. Changes apply
immediately and are saved with other preferences. They do not change terminal
font size or Windows caption-button sizes. Existing sessions and scrollback
remain open.

Compact opens, closes and zooms splits without a layout transition. Pointer
transfers keep their short settle, and status glyphs stay static without a
continuous repaint. Command, shell and path pickers open without motion in
every density. The split drop outline always shows the actual drop target.

## Save and reload

- **Configuration: Reload init.lua** in the command palette reloads preferences
  and profiles. Failed reloads retain the last valid values; startup errors use
  defaults and report diagnostics.
- Settings replaces `init.lua` atomically after saving its exact previous source
  to `init.backup.lua`. This single backup rotates on changed saves; identical
  saves preserve it. Keep a separate copy of hand-written Lua for longer history.
- Failed backup/save rolls live preferences back; running sessions remain open.
- Modules are untouched. There is no file polling or background Lua execution.

Custom profiles live in `init.shells.lua` beside preferences. Add them through
**Settings → General → Add custom shell…**; adding a profile never rewrites
`init.lua`. Settings regenerates the managed profile file, so its comments and
expressions are not preserved. Custom configuration paths use
`<name>.backup.lua` and `<name>.shells.lua` companions.

## Lua limits

Lua 5.4.8 supports expressions, functions and local `require` modules.
Evaluation is limited to 64 KiB per source file, 8 MiB VM memory and roughly
one million instructions. Process/IO/debug/coroutine, native-module,
dynamic-loader and protected-call APIs are unavailable. This is local user
configuration, not an untrusted-code sandbox.

See the [website guides](../web/README.md) for detailed settings and recovery
steps. Legacy JSON settings are not read; see [migration notes](releases/2.0.0.md).
