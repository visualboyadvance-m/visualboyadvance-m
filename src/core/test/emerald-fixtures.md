# Emerald link-test fixtures

`emerald.sav` is the battery save `emerald_link_runner` boots both players
from in the `link.emerald.*` tests. The ROM itself is commercial and is
never bundled: the tests take its path from the `VBAM_TEST_EMERALD_ROM`
cache variable.

## Provenance

`emerald.sav` is the scrubbed fixture from the [rhome](https://github.com/rdennings/rhome)
repository (`fixtures/emerald.sav`, `fixtures/emerald.json`), used under
its **GPL-3.0** license. It is a real playthrough save whose personal
data was removed by the upstream project before publishing: the trainer
name is `TEST`, the TIDs/SIDs are randomized, and the backup slots are
overwritten. `emerald.json` is the upstream manifest of its contents:
a level-11 Treecko in the party and a level-20 Kirlia in box 1; story
progress and Pokédex state are whatever the original player had.

The file is exactly 131072 bytes (0x20000), the Emerald flash-save size
VBA-M loads (`CPUReadBatteryFile` in `gba.cpp`); it is loaded read-only —
the runner never writes it back, and `savewrite` sends battery dumps to
the dump directory instead.

If upstream ever replaces the fixture, re-copy both files and re-run the
`link.emerald.*` tests: the scripts navigate from this exact game state,
so a different save needs a new script pair.