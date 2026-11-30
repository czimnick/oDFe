# oDFe

[![build](../../workflows/build/badge.svg)](../../actions?query=workflow%3Abuild) * <a href="https://discord.com/invite/ZG4dKNVQJu"><img src="https://img.shields.io/discord/751483934034100274?color=7289da&logo=discord&logoColor=white" alt="Discord server" /></a>

This is a modern Quake III Arena engine aimed to be fast, secure and specifically designed for the DeFRaG mod.
It is based on [Quake3e](https://github.com/ec-/Quake3e) with many additions.

Go to [Releases](../../releases) section to download latest binaries for your platform or follow [Build Instructions](#build-instructions)

*This repository does not contain any game content so in order to play you must copy the resulting binaries into your existing Quake III Arena installation*

**Key features**:

* optimized OpenGL renderer
* optimized Vulkan renderer
* raw mouse input support, enabled automatically instead of DirectInput(**\in_mouse 1**) if available
* **\in_minimize** - hotkey for minimize/restore main window (win32-only, direct replacement for Q3Minimizer)
* **\video-pipe** - to use external ffmpeg binary as an encoder for better quality and smaller output files
* significally reworked QVM (Quake Virtual Machine)
* improved server-side DoS protection, much reduced memory usage
* raised filesystem limits (up to 20,000 maps can be handled in a single directory)
* reworked Zone memory allocator, no more out-of-memory errors
* non-intrusive support for SDL2 backend (video, audio, input), selectable at compile time
* tons of bug fixes and other improvements

## Vulkan renderer

Based on [Quake-III-Arena-Kenny-Edition](https://github.com/kennyalive/Quake-III-Arena-Kenny-Edition) with many additions:

* high-quality per-pixel dynamic lighting
* very fast flares (**\r_flares 1**)
* anisotropic filtering (**\r_ext_texture_filter_anisotropic**)
* greatly reduced API overhead (call/dispatch ratio)
* flexible vertex buffer memory management to allow loading huge maps
* multiple command buffers to reduce processing bottlenecks
* [reversed depth buffer](https://developer.nvidia.com/content/depth-precision-visualized) to eliminate z-fighting on big maps
* merged lightmaps (atlases)
* multitexturing optimizations
* static world surfaces cached in VBO (**\r_vbo 1**)
* useful debug markers for tools like [RenderDoc](https://renderdoc.org/)
* fixed framebuffer corruption on some Intel iGPUs
* offscreen rendering, enabled with **\r_fbo 1**, all following requires it enabled:
* `screenMap` texture rendering - to create realistic environment reflections
* multisample anti-aliasing (**\r_ext_multisample**)
* supersample anti-aliasing (**\r_ext_supersample**)
* per-window gamma-correction which is important for screen-capture tools like OBS
* you can minimize game window any time during **\video**|**\video-pipe** recording
* high dynamic range render targets (**\r_hdr 1**) to avoid color banding
* bloom post-processing effect
* arbitrary resolution rendering
* greyscale mode

In general, not counting offscreen rendering features you might expect from 10% to 200%+ FPS increase comparing to KE's original version

Highly recommended to use on modern systems

## OpenGL renderer

Based on classic OpenGL renderers from [idq3](https://github.com/id-Software/Quake-III-Arena)/[ioquake3](https://github.com/ioquake/ioq3)/[cnq3](https://bitbucket.org/CPMADevs/cnq3)/[openarena](https://github.com/OpenArena/engine), features:

* OpenGL 1.1 compatible, uses features from newer versions whenever available
* high-quality per-pixel dynamic lighting, can be triggered by **\r_dlightMode** cvar
* merged lightmaps (atlases)
* static world surfaces cached in VBO (**\r_vbo 1**)
* all set of offscreen rendering features mentioned in Vulkan renderer, plus:
* bloom reflection post-processing effect

Performance is usually greater or equal to other opengl1 renderers

## OpenGL2 renderer

Original ioquake3 renderer, performance is very poor on non-nvidia systems, unmaintained

## [Build Instructions](BUILD.md)

## Contacts

Discord channel: https://discord.com/invite/ZG4dKNVQJu

## Links

* https://bitbucket.org/CPMADevs/cnq3
* https://github.com/ec-/Quake3e
* https://github.com/ioquake/ioq3
* https://github.com/kennyalive/Quake-III-Arena-Kenny-Edition
* https://github.com/OpenArena/engine

## Record system

The record system (`USE_RECORDSYSTEM=1`) runs the DeFRaG chat commands of the server
(`!time`, `!top`, `!rank`, `!compare`, `!popular`, the player profiles and the device
login) and records the finished runs. Its data lives on an API server and is
reached through the in-game API (`docs/ingame-api/openapi.yaml`), so the game server holds no database
credentials; it keeps only its own key file. It ships as a separate dedicated server,
`oDFe.rs.ded`, next to the plain `oDFe.ded`; see
[Record system server](BUILD.md#record-system-server-odfersded) in BUILD.md.
Setting up a local test server against an API server:
[docs/recordsystem-getting-started.md](docs/recordsystem-getting-started.md).
Developer overview and how to test changes:
[code/recordsystem/README.md](code/recordsystem/README.md).

### Known limits

* A request to the API server that is not answered in time (connect 2 s, total 5 s, see
  [docs/recordsystem-http.md](docs/recordsystem-http.md)) or that fails makes the
  command answer the "can't reach the record service" text. The command is not retried.
  While the circuit breaker is open (10 s, or the `Retry-After` of the API server), the calls
  fail at once without a request. Finished runs are not affected: they are queued and
  delivered when the API server answers again.
* The heavy commands (`!popular`, `!find`, `!random`, `!top countries`,
  `!top combined`, `!rankings` and the `stats`/`played`/`improved`/`beaten`
  lists of `!user`/`!my`) answer "Command system busy, try again." while
  another command of the same class is in flight, and for 5 s after a run that
  itself took 1 s or more.
* `!popular`, `mostplayed`, `mostimproved` and `timehistory` count hidden runs.
* The plain `!top` list counts rows: a run record stored as mode -1 and as
  mode 0 is listed twice (the `loggedin` and the player lists de-duplicate).
* A reply line is at most 1022 bytes (`SV_SendServerCommand` drops longer
  commands); a long listing is cut and answered with
  "Output truncated, please narrow the query.".
* `!admin getips` skips inactive slots and `!admin rename` applies the defrag
  name rules (16 visible characters, no characters the game cannot render).
