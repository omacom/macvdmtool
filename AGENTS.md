# macvdmtool

Apple Silicon-to-Apple Silicon USB-C VDM utility (`main.cpp`, `AppleHPMLib.h`, `ssops.h`) for hardware reboot, DFU entry, and serial/debugusb setup over macOS IOKit/CoreFoundation. In Omarchy's Apple Silicon stack, this binary is invoked by `oobd` in [omacom/omarchy-maclab](https://github.com/omacom/omarchy-maclab). For the wider Mac repository map, see [omacom/omarchy-mac-pkgs CONTRIBUTING.md](https://github.com/omacom/omarchy-mac-pkgs/blob/main/CONTRIBUTING.md).

## Safety & Contract Invariants

- **Every command can mutate port controller state**: invoking `macvdmtool` (as root) — including `nop` — can enter and attempt to exit DBMa mode on the selected AppleHPM controller, and an unlock failure attempts a controller reset (`Gaid`). Never run live `macvdmtool` invocations during automated tests or against lab-cabled Macs outside `oobd` without explicit owner authorization and verified `--rid` cabling.
- **Avoid serial modes on lab-managed Macs**: both `serial` and `reboot serial` switch the link into serial mode; lab-managed Macs use plain `reboot` (and `nop` through `oobd`).
- **CLI & output compatibility with `oobd`**: preserve root execution, exactly one required `--rid VALUE` / `--rid=VALUE` (base-0 `strtol`, `0` through `INT32_MAX`), command names (`serial`, `debugusb`, `reboot` with optional `serial`/`debugusb` modifier, `dfu`, `nop`), non-zero failure exit codes, and the literal `No connection detected` error text that `omarchy-maclab`'s `oobd` parses.
- **Preserve upstream licensing & attribution**: keep Apache-2.0 headers and original copyright/attribution intact when editing `main.cpp`, `AppleHPMLib.h`, or `ssops.h`.

## Verification

Build-only verification on macOS with Xcode Command Line Tools (never execute against live USB-C hardware during routine verification). Use `make -B` because `Makefile` does not track header dependencies (`AppleHPMLib.h`, `ssops.h`):

```bash
make -B
```

Check C++ formatting against `.clang-format` when changing source files.

## Style & Git

- Follow `.clang-format` for C++ edits and write Markdown in full unwrapped lines.
- Keep commits atomic and describe what changed. Include no AI attribution anywhere in commits, PRs, code, or docs.
