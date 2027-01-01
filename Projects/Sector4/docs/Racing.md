# Racing: tracks, lines and AI drivers

Everything here works on a level whose `settings.ai.track` names a FoxTrack file. The code is in `Engine/AI/` (part of `FoxCore`); Lua sees it as `fox.track` and `fox.Vehicle`.

## Track corridor

```json
{ "format": "FoxTrack", "version": 1, "name": "Monza",
  "main": { "points": [[0, 0, 0]], "widths": [[6, 6, 9, 9, 12, 12]] },
  "pitLane": { "points": [[0, 0, 0]] },
  "lines": { "fast": { "lateral": [0.0], "speed": [70.0] } } }
```

`main` is the closed lap in driving order from the start line. Only its `points` are required; `widths` are hints (legal, drivable and wall distances, left and right).

`TrackNav` turns it into stations every 2 m with a frame: `s` along the lap, lateral positive to the right. At load it probes the level's colliders and surface table at every station for the legal, kerb, drivable and wall edges, then finds and classifies the corners.

- `Projects/Sector4/Tools/track_from_blocks.py <scene> <track.json>` writes the file for a level built from road blocks. The track importers write it too.
- Show > Physics > AI Track (MCP `show_track`) draws the corridor and the planned lines, also in play.

## Racing lines

Spawning a car on such a level plans its lines on a worker thread:

1. `MeasureVehicleEnvelope` drives the car's own physics on a flat floor for its acceleration, braking and cornering limits.
2. Every kind of kerb on the track is crossed once, and classed as ride, touch or avoid.
3. `RacingLine` solves three lines, `optimal`, `geometric` and `tight`, each with a speed profile and driving phases.

Up to half the cores plan at once; further cars wait. This takes seconds and is cached in `Cache/AI`, keyed by the car's files, the probed track and the solver's constants. `publish` ships the cache. `fox.track.racing_lines(vehicle_json)` starts or polls it; `racing_line(vehicle, name, s)` reads it.

`fox.Vehicle.line_assist` paints chevrons along the optimal line: green with speed to spare, yellow at the limit, red too fast.

## AI drivers

`fox.Vehicle:set_ai_driver(options?)` hands a car to an `AIDriver`, `clear_ai_driver()` takes it back, and `ai_state()` reports what it is doing. The driver runs inside the physics step and writes the same inputs a player does, with no extra grip.

`fox.AIDriverOptions` describes a personality, and can change while driving:

| Options | Effect |
|---|---|
| `line`, `grip`, `braking`, `corners`, `smoothness` | Pace: shares of what the car can do, overall and per corner type |
| `consistency`, `mistake_rate`, `mistakes`, `seed` | Variation; `ai_mistake(kind)` causes one now |
| `aggression`, `adherence`, `defence`, `divebomb`, `late_block`, `squeeze` | Racecraft: when to attack and how to defend |

- Drivers see every car, the player's too (`Traffic`): they follow, pass, defend, stay on their side when alongside, and wait before rejoining.
- After a slide or a spin they recover on their own. A car that cannot move is `stuck` and out; it is never teleported.
- Results repeat for one `seed` and the same physics steps.

`Actors/RaceControl.lua` runs a race: grid, start, order, flags and results. An AI car that does not load or gets no racing line is taken off the grid. `Actors/CarSpawn.lua` has `ai_driver` and the racecraft options as properties; the pause menu's Debug pages change them live.

## Tests

`TrackNavTests` covers the corridor, `RacingLineTests` the envelope, lines and drivers on built tracks. `RacingLineTests --tracks` runs them on two real corridors in `Tests/Fixtures/Assets/Tracks`; it is slow and not part of `ctest`.
