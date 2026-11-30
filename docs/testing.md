# Testing

## Application

From `app/` (using `pixi` or the pinned Zig toolchain):

```powershell
zig fmt --check build.zig src
zig build test-portable
zig build
zig build test-build
zig build test
python -m unittest discover -s tests -p 'test_*.py' -v
python tools/package.py
python tools/package.py --verify
```

Repeat application/test builds with `-Doptimize=Debug` when changing application
code. Zig tests live beside implementations and are collected by
`src/zig/main.zig`; Python tests cover packaging. `test-portable` runs host-side
snapshot/feed regressions without Windows DLLs.

On Windows, run `zig build test` from `app/`, in both Debug and ReleaseSafe.
Alternatively, copy `app/zig-out/bin/` to a local Windows filesystem and run
`vex-native-tests.exe` with adjacent `ghostty-vt.dll`, `conpty.dll`,
`OpenConsole.exe` and `vex-conpty-fixture.exe`. UNC-backed temporary directories
can fail Windows file-locking tests. A Linux cross-build is **not** a Windows test pass.

When cross-building in WSL, copy the binaries **and change the working directory**
to a local Windows directory before running them. Tests that start Windows shells
in the current directory correctly reject a WSL share with
`WslDirectoryRequiresShell` (reported as `ShellStartFailed` by the application).
A UNC working directory also leaves test temporary files on the share, where
Windows file locks may be unavailable. From PowerShell in `app/`:

```powershell
$testDirectory = Join-Path $env:TEMP ('Vex-tests-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $testDirectory | Out-Null
Copy-Item .\zig-out\bin\* $testDirectory
Push-Location $testDirectory
try {
    & .\vex-native-tests.exe
    if ($LASTEXITCODE -ne 0) { throw "Native tests failed: $LASTEXITCODE" }
} finally {
    Pop-Location
}
```

Clipboard tests use hidden Win32 owner windows for actual writes and verify
that a competing owner fails at `OpenClipboard`. Diagnostics are recorded
only on failure; successful writes need no extra window validation call.
PowerShell 7 integration tests report discovery, workspace startup, tab launch
and split failures separately. Settings tests isolate GUI saves, Lua reload
and rollback when the backup cannot be replaced.

Native font regressions check DirectWrite ink bounds and software-rasterized
pixels for all four styles, combining marks and private-use icons at 100–200%
DPI. They exercise system fonts and additionally check Cascadia Mono, Ioskeley
Mono/Nerd Font and JetBrains Mono when installed. WARP readback verifies that
glyph overhangs survive atlas uploads and cache reuse. These are offscreen checks;
they do not establish interactive desktop appearance for every installed font.
Missing-family regressions require an explicitly resolved monospace fallback
and check actual Latin advances in all four styles.
Programming-font samples compare segmented ligatures against DirectWrite's
shaped reference; synthetic faces with nonuniform advances compare operator
spans on the terminal grid. A hidden WARP test covers long-run tiling and exact
pixel reuse on subsequent frames, including Windows images without an installed
programming ligature font.
The WARP text-blending regression compares linear-atlas compositing against
native opaque grayscale DirectWrite text for Cascadia Mono (or its fallback)
and Consolas, all four styles, light/dark/colored samples and 100–200% DPI.
It checks pixel error and exact cache reuse, not subjective desktop smoothness
or parity with Ghostty screenshots.
The OpenCode surface regression parses explicit RGB input-panel backgrounds
and half-block borders through the real terminal DLL. It checks that matching
surface colors remain equal across text, blanks, block ink and edge padding
in every theme, without treating neutral application backgrounds as selections.
Contrast regressions preserve foreground RGB exactly on dark and midtone cell
backgrounds and require WCAG AA on light backgrounds, including both sides of
the relative-luminance threshold. Intentionally hidden text remains hidden.

## Desktop validation

Use a real Windows desktop for rendering, mixed DPI, clipboard/TUI behavior,
tabs/splits, shell selection, overlays and disabled animations. Check both themes.
Opening tab overview must not resize PTYs. Copy checks should include Unicode,
blank/wrapped lines, repeated copies, cuts/deletes and background applications.
See [terminal rendering](terminal-rendering.md) for the remaining rasterization,
resize-ordering and compatibility work; source-level risks are not desktop passes.

Use isolated settings for desktop validation. Verify tab churn, pane-local
transport failures, stale events, notifications, renderer recovery and delayed
teardown. With Git Bash installed, check idle-shell closure and active-command
protection, including MSYS commands whose fork parent has already exited.

Machine-specific desktop automation, captures and performance measurements are
maintained outside this repository. They are not hosted CI coverage or a guarantee
for every driver/WSL version. Do not commit local measurement reports or captures.

### Path picker acceptance cases

Use an isolated Vex window and configuration on Windows, with a real WSL
session. These are local desktop checks, not hosted CI coverage:

- Open from a reported WSL cwd. Without OSC 7, verify the picker's initial
  directory follows the shell's `/proc` cwd, including after `cd`, and uses the
  correct distribution. Until either source is available, the fallback is the
  distribution root, never the Windows user's profile directory.
- Compare empty/missing/unreadable roots with a readable directory containing
  unreadable children. Children must not erase readable results. Skipped paths
  and index limits must have distinct notices.
- Navigate drive, UNC-share and distribution roots: Parent/empty Backspace are
  no-ops at the root. Test absolute Linux paths, relative paths, typed/pasted UNC
  paths, and pasted directory prefixes longer than the search field.
- Check long paths, Polish characters, emoji, spaces, apostrophes and WSL's
  escaped Windows-reserved filename characters (`:`, `?`, `*`, `"`, `<`, `>`, `|`).
  Labels/search use Linux spelling; insertion must decode and quote that spelling,
  including Nushell/PowerShell in WSL when process metadata identifies the shell.
  In cmd, `%`/`!` paths require an explicit raw override instead of unsafe quoting.
  Control-character names and Linux backslash names are intentionally omitted;
  literal private-use names colliding with WSL's escapes are not representable.
- Include directory symlink/junction cycles: indexing must not recurse through
  links. Explicitly opening a supported directory link may index its target.
  If Windows cannot follow a Linux link over the WSL share, Open resolves it in
  that distribution and browses the canonical directory target. File links and
  unresolvable links must not open as directories; link resolution must not launch a
  process per entry during indexing.
- Exercise Home/End, paging, filtering to zero results, Backspace, Enter on an
  empty result, Escape, outside clicks, and rapid navigation while indexing.
  Neither stale results nor old hover positions may replace the current search.

Zig regressions cover roots, escaping, Unicode boundaries, stale revisions,
allocation rollback, symlink cycles and bounded indexing. Limits are 16,384
entries, 8 MiB of indexed names (including display spelling), and 50 matches.
A directory exactly at a limit must not claim that paths were omitted.

## Performance

Performance tooling and machine-specific results are kept outside the application
repository. Compare matching baseline/candidate builds on the same Windows machine,
alternating runs after warmup. Distinguish CPU microbenchmarks, renderer timings and
end-to-end measurements; one does not establish the others.

For load acceptance, leave several tabs and splits streaming output, with a
separate interactive pane. Use actual keyboard input or Win32 `SendInput`, not
posted `WM_CHAR`, which bypasses Win32's hardware-input queue. Check that typed
input is acknowledged while output is still running, that background panes retain
ordered output when revisited, and that closing a busy pane leaves the others
running. Compare input-to-response percentiles, CPU time and output throughput
separately; input-to-response is not input-to-present latency.

## Packaging

See [app/README.md](../app/README.md#package) for ZIP/MSI commands. MSI validation
compares real cabinet extraction with staging; it does not replace installation,
Windows runtime or desktop checks.

## Website

```sh
pnpm --dir web install --frozen-lockfile
pnpm --dir web run check
pnpm --dir web run test
pnpm --dir web run build
```

Manually check navigation/search, code copying, mobile layout, both themes,
keyboard access, reduced motion and pages without JavaScript.

## CI scope

- [`app.yml`](../.github/workflows/app.yml): formatting, Python/portable Zig tests,
  Debug/ReleaseSafe cross-builds and compiled Windows tests.
- [`web.yml`](../.github/workflows/web.yml): formatting, lint, types, unit tests
  and prerendered production build.
- [`release.yml`](../.github/workflows/release.yml): application checks followed
  by verified ZIP/MSI packaging. Preview runs create artifacts only; stable
  tags must match `app/VERSION`.

Review reports record individual runs, not ongoing CI coverage.
