# Per-title registry seeds

[English](STEAM_REGISTRY_SEEDS.md) | [Español](STEAM_REGISTRY_SEEDS-es.md)

Steam-installed games share OrbisDesk's Wine prefix. Some games need title-specific registry values to complete their
first start. A clean install can carry an optional seed at:

```text
<game install folder>/registry.seed
```

Create the file before starting the install. The installer preserves the sidecar and arms it for that title's first
launch. For example, if the selected install folder will be `/data/orbisdesk/steam-games/70`, the seed belongs at
`/data/orbisdesk/steam-games/70/registry.seed`. Keep this file visible to file-transfer tools; OrbisDesk reports
when a seed is armed.

## Format

The seed is UTF-8 text. Each section selects a registry hive and key. Each following line writes one string or DWORD
value. Blank lines and lines starting with `;` or `#` are ignored.

```ini
[HKCU\Software\Valve\Half-Life\Settings]
"Key"=string:"replace locally with your own CD key"

[HKLM32\Software\Example\Game]
"Example number"=dword:42
```

The Half-Life section and value name above match the existing Wine prefix. The value shown is only a placeholder; do
not commit or share a real key.

Supported sections are `HKCU`, `HKLM`, `HKCU32`, and `HKLM32`. The unsuffixed hives use the 64-bit registry view;
the `32` suffix selects the 32-bit view. String values are quoted; `\\`, `\"`, `\n`, `\r`, and `\t` are the supported
escapes. DWORD values are decimal or hexadecimal (`dword:0x2a`). The whole file is parsed before any value is written;
unsupported syntax and malformed files are rejected with a line number. The importer only creates keys and sets
values; it does not delete registry data or execute commands.

## When it runs

- A new install starts in `pending` only when the seed file exists at the install folder. An install without a seed is
  recorded as `none`.
- An update preserves the existing seed state. It never re-applies a seed that was already applied.
- An install record that predates this feature is treated as `legacy` and is not modified automatically.
- On the first launch of an armed title, `steam-open.exe` applies the entries through Wine's Win32 registry API, flushes
  the affected hives, and records `applied`. Launches then use the normal route.
- A parse or registry-write failure blocks that launch and records `failed`. Fix the seed, then write `pending` to
  `registry.seed.state` in the game folder to retry. Logs include the failing line or value index and the Windows
  error, never registry value contents.
- Uninstall removes the seed and its state with the game's folder. A later clean install can seed again.

This is per-title install bookkeeping, not registry isolation. The titles still share one prefix, so a seed can affect
another title if both use the same registry key. Treat seeds as private input: they may contain CD keys or other
account-specific data. Do not commit real values, include them in screenshots, or send them in diagnostic reports.

For Half-Life GOTY, use the exact registry entry from a known-good Windows installation or prefix; do not guess the
key name or value. Validate with a clean install and seed, then relaunch the game and update it once. The CD-key prompt
should remain gone, and the update must not restore an older value over a user's later registry edit.
