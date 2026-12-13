# Private Windows review packages

`tools/package_cycle_windows.ps1 -PackagePurpose private-review -SkipBuild`
packages an already linked, optimized Release candidate with its existing TCP
or debug-ring options. The archive name must contain `-private-review`; its
README and `BUILD.json` identify the private purpose. These archives are for
local review and must not be published as player releases.

The default `player` purpose continues to reject TCP/rings and non-release
builds. Packaging reads the saved link-time source and compiler facts, not the
packager checkout's current identity. It resolves the configured executable
through CMake's target artifact or runtime output directory, including output
stored separately from compiler objects. Packaging never rebuilds with
`-SkipBuild`.

Ninja trees without a CMake File API reply use their exported target compile
commands. An older saved source snapshot with unavailable flags can recover
these flags only when the command manifest predates the linked executable;
the original source identity remains in the package record.

Whole ROM, disk, BIOS and player-data files remain forbidden in either package.
Compiled game code is expected; packaging does not compare executable byte
windows with original images.
