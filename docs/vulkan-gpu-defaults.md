# Vulkan per-GPU defaults

Some Vulkan settings are on by default only for certain GPUs or drivers, because they were measured or needed there.
Each default was tested on one driver, so other drivers with the same vendor get it untested. If a report comes from
one of these GPUs and looks like a rendering or speed bug, turn the default off with its switch (an environment
variable, `=0` off, `=1` on) and see if the problem goes away. The log names each choice and whether it came from the
switch or the default for that GPU (`[vk] ...` lines near the start).

The defaults are set in `runtime/nvn/vulkan/exec.c` (`vk_exec_init` and nearby) and `runtime/nvn/vulkan/device.c`.

Vendor IDs: 0x13B5 Arm (Mali), 0x5143 Qualcomm (Adreno), 0x8086 Intel, 0x1002 AMD, 0x10DE NVIDIA.

These defaults came from LAS Recomp: the numbers in the Added column are its pull requests and issues, and the
timings in Tested on were measured in Link's Awakening. Re-check a default on EoW before relying on its numbers.

| Default | Where it's on | Tested on | Added | Switch |
|---|---|---|---|---|
| Structured shaders (static branch stacks, no jump loop) | Mali, Adreno, NVIDIA, Intel, AMD | PanVK (RK3588), Turnip; RTX 5070 Ti driver 621.40/621.47 (PC-loop `Common.ptcl` particle vertex shaders lost the device with an invalid instruction pointer; all 7,899 branchy EoW shaders structure cleanly); Intel UHD Graphics (i3-1215U), Windows driver 101.7088: 20-45 ms GPU time per frame at half resolution with the jump loop (#210); Radeon Vega (Ryzen 7 5700U), RADV: 25-30 -> 30-40 fps; RX 9070 XT, RADV: GPU time per frame 1.49 -> 1.42 ms; RX 9070 XT, AMD's Windows driver: renders right (#137, #149) | #562, #210, #137 | `LARECOMP_VK_STRUCTURE` and `LARECOMP_VK_STATIC_STACKS` (both `=0` for the old jump loop: each follows this default) |
| Predicated forward skips as an `if` instead of a jump-loop pc assignment | NVIDIA | RTX 5070 Ti, driver 621.40 (32.0.16.2140): the Gerudo boss's spinning attack lost the device with an invalid instruction pointer | | `LARECOMP_VK_BRA_IF` |
| c1 inlined, hot constant buffer words as push constants | Mali, Adreno | PanVK; Turnip (Adreno 643) | #563, #579 | `LARECOMP_VK_PUSH_CB`, `LARECOMP_VK_INLINE_C1` |
| Fragment quad shuffles through derivatives (no subgroup operations in fragment shaders) | drivers that list subgroups for compute only (Turnip on Adreno 6xx) | Turnip 26.0 / 26.2, Adreno 650 (Retroid Pocket 5): a GPU hang in Marin and Tarin's house without it | | `LARECOMP_VK_QUAD_DERIV` |
| Fragment quad shuffles as subgroup quad swaps (helper invocations take part; general shuffles don't promise that). Other fragment shuffles are the lane's own value (the materials' warp-wide light mask) | drivers with quad operations in fragment shaders | RADV, Mesa 26.3.1, RX 9070 XT: white dots along triangle edges after the Ganondorf fight without both (quad swaps alone left them) | #147 | `LARECOMP_VK_QUAD_OPS` |
| One submission per command list (no 8-pass chunks) | Adreno | Turnip 26.0, Adreno 650: a GPU hang at 720p in the opening's bloom passes with chunks; house at 720p 19.5 -> 17.0 ms | | `LARECOMP_CHUNK_PASSES` |
| Early-exit fragment shaders' 2D samples take their LOD from the quad's live pixels (`qlod2`) | NVIDIA | RTX 3080 Ti, Windows driver 610.88: with `LARECOMP_QUAD_LOD_TINT=1` the fallback only on decal edges, no visible change, GPU time within noise. Off elsewhere until seen with the tint: Vulkan doesn't promise a ballot counts helper invocations (RADV leaves them out of non-quad subgroup operations, #147). Turnip 26.3.0, Adreno 740 (Retroid Pocket 6): right with the tint and no hang, but Hyrule Castle town 46 -> 41 fps (Field 51.5 -> 50.2), so off; the Adreno 650 has no fragment ballots. Intel UHD 770, Windows driver 101.7085: right with the tint, but the Field's GPU time 12.4 -> 13.2 ms (+6%), so off. EoW shows no outline it fixes, so it's on only where it costs nothing | #277 | `LARECOMP_VK_QUAD_LOD` |
| HSV recolour in pipeline variants (a specialization constant; draws with a Cosmetics colour use the variant) | Adreno, Mali | Turnip 26.2, Adreno 650: house lit pass at 720p 8.3 -> 5.1 ms with default Cosmetics | | `LARECOMP_VK_TINT_BRANCH` |
| 1x1x1 compute workgroups packed into 64-wide ones (when they share nothing) | Adreno, Mali | Turnip 26.2, Adreno 650: the field's 30x17 tile pass 1.01 -> 0.11 ms; Tail Cave at 720p 14.1 -> 12.4 ms | | `LARECOMP_VK_CS_FOLD` |
| Late depth in fragment shaders that can discard (`gl_FragDepth = gl_FragCoord.z`: the depth test after the discard) | Turnip on Adreno 7xx and later | Turnip, Adreno 740 (Retroid Pocket 6): black specks along alpha-tested edges without it; the 650 is fine. Untested in EoW | #836 | `LARECOMP_VK_LATE_DEPTH` |
| Split pass barriers | Mali | PanVK | | `LARECOMP_VK_SPLIT_BARRIER` |
| Command buffers release their memory at each begin (a memory leak without it) | Arm's driver (not PanVK) | libmali g29p1 (Mali-G610, RK3588) | | `LARECOMP_VK_CB_RELEASE` |
| Command buffers reset as soon as their submission completes (their shader scratch memory is otherwise kept per slot: out of memory on 4 GB) | PanVK | PanVK 25.2.7 (Mali-G610, RK3588), 26.2.4 (Indiedroid Nova 4 GB, RK3588S) | | `LARECOMP_VK_CB_EARLY_RESET` |
| Branch stacks as variables instead of arrays | Intel | | #462 | `LARECOMP_VK_STACK_ARRAYS=1` gives arrays |
| No fragment shader in depth-only draws (when the shader only writes colour) | AMD's Windows driver (not RADV) | Windows driver 25.8.1, RX 5700 XT: smoother, fewer GPU hangs (LAS #1014). Shaders that read the heap keep it while heap chunks are imported lazily. Untested on AMD in EoW. The first launch with it rebuilds the depth-only pipelines once | #1039, #1014 | `LARECOMP_VK_DEPTH_NO_FS` |
| Placeholder colour attachment for depth-only passes | Intel | UHD 630 on Windows (a driver crash without it, #8, #46) | | `LARECOMP_VK_PLACEHOLDER_COLOR` |
| `VK_EXT_extended_dynamic_state`'s feature enabled (RADV makes its PS epilog cache only with it: a driver crash at the first fragment shader that writes depth without it) | RADV | Mesa 26.3.1, RX 9070 XT and Radeon Vega (Ryzen 7 5700U): the crash after the Ganondorf fight (#137) | | `LARECOMP_VK_EDS_FEATURE` |
| Guest heap imported in 16 MB chunks (the driver takes storage offsets past 2 GB as negative) | AMD on Windows | Driver 26.11.2, RX 9070 XT: a GPU page fault writing past 2 GB after a warp, a dark picture before it; the integrated GPUs lost the device when a save loaded | #200, #149 | `LARECOMP_VK_GMEM_LAZY` |
| Guest heap as driver memory | RADV, PanVK | PanVK (Mali-G610), RADV | #564, #483 | `LARECOMP_VK_HEAP_DMABUF` |
| fmin / fmax / saturate as the GPU's min / max / clamp | Android (every GPU) | Turnip and Qualcomm's driver (Adreno 830), in LASRecompAndroid | | `LARECOMP_VK_FAST_MINMAX` |
| ASTC textures decoded on the CPU | Android emulator (MoltenVK driver) | API 35 image on an M3 Max | | `LARECOMP_VK_CPU_ASTC` |
| Shader memory through copies (no heap import) | drivers without `VK_EXT_external_memory_host` | PanVK | #556 | none (automatic) |

Notes:

- The Adreno defaults were measured on Turnip (Mesa) only. Qualcomm's own Windows and Android drivers are untested.
  Signs to watch for there: wrong lighting or colours, black or flickering objects, a crash while building
  pipelines. Try `LARECOMP_VK_PUSH_CB=0` first.
- The shader and pipeline caches key on the shader text, so switching a shader default rebuilds those shaders once.

## Adding a default

Key it by vendor ID (or driver ID when one vendor has several drivers), give it a `LARECOMP_VK_*` switch that works
both ways, log the choice, say in a comment which driver it was measured on, and add a row here.
