# Ocarina of Time (0400486024DEC000): game data notes for the mod menu

Found on 2026-11-17 with the debug server (`scan_memory`, `read_memory`, `write_memory`) and a
gdbstub write watchpoint. Game build: main NSO `E0F3CCFAF50065AE4EA01EB5AEB13B1A45DA3348`, loaded
at `0x8078f000` in that session (offsets below are from main's start).

## Game data table
- `main+0x4e842a8` holds a pointer to OoT's game data table (the same in every session).
- Table: buckets at `[T+224]` (8 bytes each: u32 key hash, u32 entry index), bucket count at
  `[T+236]`; entries at `[T+216]` (40 bytes each), entry count at `[T+208]`.
- Lookup (as main+0x5883a8 does): start at `hash % bucket count`, probe forward until the hash
  matches (0 = absent).
- Entry: `+0` pointer, `+8` u32 8, `+12` u32 1, `+24` u32 type (0xc), `+28` value, `+32` value.

| Key hash | Value |
|---|---|
| `0x31ab5580` | current health, in quarter hearts (8 hearts = 32) |
| `0xfbe01da1` | max health, in quarter hearts (9 containers = 36) |
| `0x76b18200`, `0x12d63a97` | 240 each (probably magic and max magic) |

**The table is a mirror.** A routine called every frame (main+0x3b500c8 → main+0xb99980) refreshes
it from the real values, so writing an entry doesn't last. Writing all 9 health copies at once did
work (9 full hearts that stayed), which means the real value is one of the copies outside the table,
most likely in Link's player object.

## Health copies (heap, they move every session)
Found by tracking 24 → 20 → 18 → 16 → 14 → 10 → 8 → 6 quarter hearts: two u32 slots in the table
entry, a `u16 health, u16 max, u16 0xf0, u16 0xf0` block (search `20 00 24 00 f0 00 f0 00` at 8 of 9
hearts; it ends in `...dc88` in both sessions seen), two `u32 health, u32 max` blocks and three
more.

The routine at main+0x588600..0x5889a0 reads health and max from the table, compares them with the
block at `[x24+264]` and, if they differ, logs an event (type 0x27) and stores the new values.

## Next steps for "invincibility"
1. Set write watchpoints on the remaining copies to find the one damage writes first (the real
   health), then walk up to the code that subtracts the damage.
2. Patch that instruction as a built-in NSO patch ("Invincibility", off by default, listed in
   Add-Ons), like Texture Pool x2 in `src/core/file_sys/patch_manager.cpp`.
3. Rupees and ammo are very likely in the same table: find their keys the same way.

Don't write blind to scan candidates while the game runs: one wrong write crashed the guest
(jump to 0).
