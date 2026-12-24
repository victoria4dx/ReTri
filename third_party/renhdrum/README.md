# RenHDrum

HD Rumble for the controllers players have: Switch Pro Controller, DualSense, Xbox, DualShock 4, Steam Controller (2026)
and Flydigi Apex 5. By Three-Dola, https://github.com/trzz1214/RenHDrum, MIT license (`LICENSE-MIT`, `NOTICE`).

These files are the recomp C bridge and header of [victoria4dx/RenHDrum](https://github.com/victoria4dx/RenHDrum),
branch `flydigi-apex5` (commit `18a043b`: RenHDrum 0.8.1 plus Flydigi Apex 5 support), unchanged:
`integrations/recomp-c/bridge/renhdrum_recomp_bridge.c` / `.h` and `include/renhdrum.h`. The bridge loads
`renhdrum.dll` from the program's folder at run time; without it the controllers rumble through SDL as before.

- ReTri's side: `runtime/hle/hd_rumble.c` (docs/rumble.md).
- The DLL: `cargo build --release` in that repository, then `target/release/renhdrum.dll` next to `eowrecomp.exe`
  (`make dist RENHDRUM_DLL=<path>` puts it in the release folder).
- Updating: copy the files again and bump the commit above.
