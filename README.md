# Macro Bot (Geode 6.x, Geometry Dash 2.2091) — V1

Macro recorder/replayer with TPS, speedhack, substep input, frame stepping (forward/backward), macro editor,
live hitboxes and offline video render. Practice/showcase tool: **Safe mode** (on by default) stops level
completions from being saved while the bot is active. Do not submit botted runs to leaderboards or lists.

## Getting a .geode file
Installing the source zip in Geode fails with "package is missing mod.json": a `.geode` is a compiled package.
Build it with the included GitHub Action: put the *contents* of this folder (mod.json at the repo root) in a GitHub repo,
Actions -> "Build Geode mod" (single Windows job, no combine step) -> Run workflow -> download "Build Output" -> put the `.geode` in `geode/mods`.
Or locally: Geode CLI + SDK (`GEODE_SDK`), then `geode build`. Targets Geode 6.1 (C++23); mod.json "geode" must equal the SDK version exactly.

## What is verified and what is not
| Part | Status |
|---|---|
| `src/core/*` (clock, TPS/speed math, substep, macro format, editor ops + undo, snapshots, engine state machine, hitbox geometry/window/cache, ffmpeg pipe) | **Compiled and unit-tested** (`sh tests/run.sh`, 270 checks) against a deterministic toy game |
| `src/gd/*` (hooks, adapter, hitbox reading, capture, UI) | **Written against the Geode 6 migration guide but NOT compiled or run.** `VERIFY` comments mark every binding/signature/field taken from memory. Expect compile errors on the first build; send the log. |

## Controls (rebindable in the mod's settings, keybind category "gameplay")
F6 menu · F7 record/stop · F8 replay/stop · F9 pause · Shift+Z / Shift+X step back / forward while paused ·
F10 hitboxes · Shift+R offline render · Shift+E / Shift+Q / Shift+C speed x1.25 / /1.25 / reset.
Macros are saved per level in the mod's save folder (`macros/<levelId>.mbot`).

## Design in one paragraph
`TPS` is the tick size (`1/TPS`); `speed` only changes how many ticks run per real second (`TPS x speed`).
TPS and substep settings are locked while recording/replaying and stored in the macro header (replay overrides them).
Substep: each input is `(tick, sub)` with `sub < N`, `N = round(rate / TPS)`; a tick containing sub-tick inputs is split
(step to the input, apply, step the remainder). Substep off = tick resolution. Recording and replay use the same scheduler:
a live click is taken from the game's own `handleButton`, written to the macro for the next tick boundary and applied from
there, so what you recorded is exactly what replays. Backward stepping = restore nearest keyframe + turbo re-simulation.
Video render is offline: the engine advances fixed game time per output frame, pixels are read after each draw and piped to
ffmpeg (no live capture).

## Geode 6 / GD 2.2091 notes
- Filesystem: `Mod::getSaveDir()` is an `asp::fs::Path`; file IO converts with `toStdPath()` (`<asp/fs/std.hpp>`). Path settings are plain strings (ffmpeg path, output folder).
- Keybinds use the native `keybind` setting type and `listenForKeybindSettingPresses` (no keyboard hook).
- `gd::string` is gone (plain `std::string`); `Popup::init(w, h)`; `geode::Label` replaces `CCLabelBMFont` inside Geode UI (own labels here still use `CCLabelBMFont`).
- Game side: `processCommands(float dt, bool isHalfTick, bool isLastTick)` — half ticks pass through, full steps are engine ticks. Verify this signature against the 2.2091 bindings.

## VERIFY checklist (src/gd)
- `GJBaseGameLayer::getModifiedDelta`, `processCommands`, `handleButton(bool,int,bool)`, `update`, field `m_extraDelta`: that one `processCommands` full call = one physics step and the game derives its step count from `getModifiedDelta`. If TPS != 240 has no effect, compare with the open-source TPS bypass in Eclipse Menu.
- `PlayLayer::createCheckpoint/loadFromCheckpoint/storeCheckpoint/removeLastCheckpoint/resetLevel/levelComplete/postUpdate`, `m_isTestMode` (safe mode), `m_objectLayer`, `m_objects`, `m_level->m_levelID`.
- Hitbox reads in `HitboxView.cpp`: `m_objectType` enumerators, `m_objectRadius`, `m_orientedBox->m_p1..m_p4`, `m_uniqueID`, `PlayerObject::getObjectRect()`, inner-hitbox scale (setting, default 0.3), circle radius, `m_isGoingLeft`.
- Capture: framebuffer size on HiDPI, `MusicDownloadManager::pathForSong`, `LevelTools::getAudioFileName`.

## Known gaps (V1)
- **Live sub-tick capture is not wired**: clicks recorded in play land on tick boundaries (the game already assigns clicks to physics steps). Substep macros replay correctly and sub-tick inputs can be created in the editor, but real raw-input timestamps (like the CBF mod's raw input thread) are the next feature.
- Audio: music is muxed under the video; sound effects are not rendered offline; game audio is not muted during render.
- Render resolution = window size (no FBO supersampling); synchronous `glReadPixels`; desktop only (needs an ffmpeg binary).
- Rewind snapshots use GD's checkpoint object (+ held buttons); uncovered state can desync after a rewind. The desync detector and the rewind-vs-forward hash test (`tests/`) are how to find it.
- Hitboxes: all objects in the window are rebuilt each frame (the lazy cache in `HitboxGeom.hpp` is tested but not wired to the game side); iterate the game's sections instead of `m_objects` for huge levels.
