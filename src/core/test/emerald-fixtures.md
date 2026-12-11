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
## Known limitation: the fixture's overworld is frozen

The fixture's overworld player controller does not respond to injected
input: direction holds and taps move nothing (menu cursors on the same
save do), while a fresh new game -- a state the game generated itself --
walks fine with the same input. The freeze is in the save's own state
(this fixture was edited by an external transfer tool, and saves of the
same era from flashcarts freeze the same way), not in the input path or
the core.

Navigation-based scenarios therefore cannot run on this fixture. A
walkable fixture has to be a battery the game wrote itself at one of its
own save points: grind a new game (scripted, text speed FAST) to a
Pokémon Center, save in-game there, and use that battery. Note that
`savewrite` alone cannot mint one: it dumps flash memory, and the game
only writes flash at its save points -- a battery written from an
un-saved state comes back byte-identical to an empty save, with no
CONTINUE slot.
