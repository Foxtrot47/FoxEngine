---@meta
-- Sector4 Lua API reference.
-- GENERATED from the module's bindings by `FoxProject api`; do not edit.
-- Script components, lifecycle and conventions: see docs/Scripting.md.

---Root of Sector4's own scripting API. Strict, like fox.
---@class sector4
sector4 = {}

---A world position in track coordinates.
---@class sector4.TrackPosition
---@field s number Metres along the centreline from the start/finish line.
---@field lateral number Metres right of the centreline (negative = left).
---@field height number Metres above the centreline.
---@field distance number Metres from the centreline.

---The band at one s, in metres from the centreline on each side (positive outward),
---measured from the level's colliders and their surfaces.
---@class sector4.TrackEdges
---@field legal_left number Track limits: end of the legal surface.
---@field legal_right number
---@field drivable_left number End of the drivable ground (kerbs, runoff, grass, gravel).
---@field drivable_right number
---@field wall_left number? First barrier; nil when none is in range.
---@field wall_right number?
---@field kerb_left sector4.TrackKerb? Kerb band at the legal edge.
---@field kerb_right sector4.TrackKerb?

---A kerb band beside the legal edge.
---@class sector4.TrackKerb
---@field inner number Metres from the centreline where it starts.
---@field outer number Where it ends.
---@field height number Highest point above the road at the legal edge, metres.
---@field surface string Its surface table entry.

---A corner found from the centreline's curvature (its radii are the centreline's).
---@class sector4.TrackCorner
---@field number integer 1-based in lap order.
---@field type "hairpin"|"slow"|"medium"|"fast" hairpin: over 120 deg under 40 m radius; otherwise by tightest radius: slow under 60 m, medium under 130, fast above.
---@field direction "left"|"right"
---@field start_s number
---@field apex_s number Curvature-weighted middle.
---@field end_s number
---@field radius number Tightest radius, metres.
---@field angle number Total direction change, degrees.
---@field chicane boolean Opposite-direction neighbour within 30 m.

---A racing line at one s.
---@class sector4.RacingLinePoint
---@field lateral number Metres right of the centreline.
---@field speed number m/s the car can carry there: the speed profile under its measured envelope.

---A source reference line at one s.
---@class sector4.TrackReference
---@field lateral number Metres right of the centreline.
---@field speed number? m/s, when the source gave speeds.

---The level's track corridor (settings.game.track): (s, lateral) coordinates along
---the circuit's centreline, its edges, kerbs and corners. Functions raise when the
---level has no track; check `available` first.
---@class sector4.track
---@field available boolean The level has a track.
---@field name string
---@field length number Lap length of the centreline, metres.
---@field pit_leave_s number? s where the pit lane branches off; nil without one.
---@field pit_join_s number? s where the pit lane rejoins; nil without one.
sector4.track = {}

---Nearest centreline point of a world position.
---@param position fox.Vec3
---@return sector4.TrackPosition
function sector4.track.project(position) end

---World position at s, lateral metres right of the centreline (default 0).
---@param s number
---@param lateral? number
---@return fox.Vec3
function sector4.track.point(s, lateral) end

---Unit forward of the centreline at s.
---@param s number
---@return fox.Vec3
function sector4.track.direction(s) end

---Unit right of the centreline at s (lateral axis).
---@param s number
---@return fox.Vec3
function sector4.track.right(s) end

---Centreline curvature at s, 1/m; positive turns right.
---@param s number
---@return number
function sector4.track.curvature(s) end

---The band at s.
---@param s number
---@return sector4.TrackEdges
function sector4.track.edges(s) end

---The corner containing s; nil on a straight.
---@param s number
---@return sector4.TrackCorner?
function sector4.track.corner_at(s) end

---The corner containing s, else the next one (wrapping to turn 1); nil without corners.
---@param s number
---@return sector4.TrackCorner?
function sector4.track.next_corner(s) end

---Every corner in lap order.
---@return sector4.TrackCorner[]
function sector4.track.corners() end

---On the pit lane rather than the circuit (false when the track has none).
---@param position fox.Vec3
---@return boolean
function sector4.track.in_pit_lane(position) end

---Starts planning the racing lines of a vehicle definition (vehicle.json path) on
---this track, or reports how far it got: "computing" while the car's envelope is
---measured and the lines are solved (seconds; cached in Cache/AI for the next run),
---"failed" with the reason as a second value.
---@param vehicle string
---@return "computing"|"ready"|"failed"
---@return string?
function sector4.track.racing_lines(vehicle) end

---A planned line at s: "optimal" (minimum lap time), "geometric" (minimum
---curvature) or "tight" (curvature traded against distance). nil until
---racing_lines(vehicle) is "ready" or for an unknown name.
---@param vehicle string
---@param name string
---@param s number
---@return sector4.RacingLinePoint?
function sector4.track.racing_line(vehicle, name, s) end

---Lap time of a planned line's speed profile, seconds; nil until ready.
---@param vehicle string
---@param name string
---@return number?
function sector4.track.racing_line_lap_time(vehicle, name) end

---A reference line from the track file (imported tracks have "fastest", "fast",
---"block", "left" and "right"); nil when the file has no such line.
---@param name string
---@param s number
---@return sector4.TrackReference?
function sector4.track.reference(name, s) end

---Options of sector4.ai.set_driver.
---@class sector4.AIDriverOptions
---@field line string? Racing line followed: "optimal" (default), "geometric" or "tight".
---@field grip number? Share of the car's measured cornering grip used, 0.5..1.05 (default 1; the lines are planned at 1).
---@field braking number? Share of the car's measured braking its braking points are planned with, 0.5..1 (default 1).
---@field corners sector4.AIDriverCorners? Share of the cornering grip used per corner type (weaker corners), 0.5..1.05 each (default 1).
---@field smoothness number? 0 aggressive (snappy steering and pedals) .. 1 smooth (slow, progressive inputs); default 0.5.
---@field consistency number? 1 (default) drives every lap the same; lower gives up a random share of grip and braking per corner and lap (about 4% at 0).
---@field aggression number? 0 keeps following without racing, 1 takes small openings (default 0.55).
---@field adherence number? 0..1 respect for one defensive move, no moving under braking and room alongside (default 1). Unsporting moves require high aggression and low adherence.
---@field defence number? 0 concedes, 1 covers the inside against more distant challengers (default 0.5).
---@field divebomb number? Willingness to dive down the inside from far back, 0..1 (default 1, gated by aggression and adherence).
---@field late_block number? Willingness to block late, even under braking, 0..1 (default 1, gated by aggression and adherence).
---@field squeeze number? Willingness to squeeze a rival off track, 0..1 (default 1, gated by aggression and adherence).
---@field mistake_rate number? Mistakes per lap on average at random corners, 0..20 (default 0).
---@field mistakes string[]? Kinds made at random when mistake_rate > 0: "early_brake", "missed_apex", "hesitant_exit", "late_brake", "wide", "over_trail_brake", "lift_off", "power_oversteer", "off_line" (default all).
---@field traction_control integer? GT3 traction control level applied to the car, 0..10 (0 off, higher = safer/slower exits; omit to keep the car's level).
---@field seed integer? Random sequence for consistency and mistakes (default: a fresh one per driver).

---Share of the cornering grip an AI driver uses per corner type (sector4.track corner types).
---@class sector4.AIDriverCorners
---@field hairpin number? Over 120 degrees under 40 m radius.
---@field slow number? Under 60 m.
---@field medium number? Under 130 m.
---@field fast number? 130 m and over.
---@field chicane number? Corners in a chicane, on top of their type.

---What an AI driver is doing.
---@class sector4.AIDriverState
---@field status string "waiting" (for the car's racing lines, on the brakes), "driving", "recovering" (spun or facing the wrong way: stopping, then turning back toward its line) or "stuck" (stopped or on its side for too long: out, no recovery).
---@field s number Metres along the track from the start/finish line.
---@field lateral number Metres right of the centreline.
---@field line_error number Metres right of its racing line.
---@field target_speed number m/s it aims for.
---@field laps integer Timed laps completed (the first crossing of the start line starts timing).
---@field lap_time number Seconds into the current timed lap (0 before timing starts).
---@field last_lap number Seconds of the last timed lap (0 before one).
---@field best_lap number Seconds of the best timed lap (0 before one).
---@field mistake string? Mistake queued or under way ("early_brake", "missed_apex", "hesitant_exit", "late_brake", "wide", "over_trail_brake", "lift_off", "power_oversteer", "off_line"), nil without one.
---@field mistake_corner integer Number of the corner it is planned at (0 until one is chosen).
---@field mistakes integer Mistakes made so far.
---@field recovery string? While recovering: "stopping" (both feet in), "forward" (turning toward its line) or "reverse" (backing up); nil otherwise.
---@field traffic string What other cars make it do: "clear", "following" (speed held behind a car in its path), "passing" (going round a much slower or stopped car), "alongside" (keeping to its side of a car beside it) or "yielding" (off the track, waiting for cars to go by).
---@field gap number? Metres of clear road to the car ahead in its path, nil without one.
---@field move string Tactic: none, follow, attack, inside, outside, cutback, divebomb, cover, late_block or concede.
---@field move_corner integer Corner being contested, 0 without one.
---@field chance number Current overtaking opportunity 0..1, not a random roll.
---@field lane number? Requested lateral at the steering aim point, before traffic avoidance, metres right of centre.
---@field brake_offset number Tactical braking shift in metres, positive later.
---@field squeezing boolean Trying to deny an overlapping car racing room.
---@field line string Racing line followed: its own ("optimal", ...), a side-by-side lane ("lane2_1": lane 1 of 2, 0 = leftmost) or a corner's cover ("cover3").
---@field side_by_side integer Cars running side by side with it, itself included (2 or 3), 0 when none.
---@field lane_index integer? Its lane among them (0 = leftmost), nil when not side by side.
---@field pass_lead number Metres it is predicted to lead the car it attacks by at the corner's exit (+ ahead), 0 when not attacking.

---AI drivers. They follow a car's racing line on the level's AI track through the same
---controls as fox.Vehicle:set_input and the same physics.
---@class sector4.ai
sector4.ai = {}

---Hands the car to an AI driver, which overrides its set_input. It waits on the
---brakes until the car's lines are planned. Calling it again changes the driver's
---options and keeps its lap times. Raises when the level has no AI track.
---@param car fox.Vehicle
---@param options? sector4.AIDriverOptions
---@return nil
function sector4.ai.set_driver(car, options) end

---Takes the car back from its AI driver: set_input drives it again (the
---controls are released).
---@param car fox.Vehicle
---@return nil
function sector4.ai.clear_driver(car) end

---True while an AI driver drives the car.
---@param car fox.Vehicle
---@return boolean
function sector4.ai.is_driving(car) end

---The AI driver's state, or nil when none drives the car.
---@param car fox.Vehicle
---@return sector4.AIDriverState?
function sector4.ai.state(car) end

---Queues a driver mistake from script at `corner` (1-based sector4.track corner
---number) or at the very next upcoming corner when omitted/0:
---Time-loss (clean): "early_brake", "missed_apex", "hesitant_exit";
---Limit-handling: "late_brake", "wide", "over_trail_brake", "lift_off",
---"power_oversteer" (gated by TC), "off_line" (kerb/verge);
---severity 0..1 (default 0.5); "none" cancels one not yet begun. Physics
---decides the outcome. Returns false while a mistake is under way. Raises
---when no AI driver drives the car.
---@param car fox.Vehicle
---@param kind string
---@param severity? number
---@param corner? integer
---@return boolean
function sector4.ai.mistake(car, kind, severity, corner) end

---Driving line assist: arrows on the ground along a car's optimal racing line ahead of
---it, coloured by the car's speed now against the highest it could have there: green
---with speed to spare, yellow at the limit, red too fast. Needs a level with an AI
---track; the arrows appear once the car's lines are planned (they start when it spawns)
---and follow the first car that has it on.
---@class sector4.line_assist
sector4.line_assist = {}

---Off for a new car.
---@param car fox.Vehicle
---@param on boolean
---@return nil
function sector4.line_assist.set(car, on) end

---Whether the car has it on.
---@param car fox.Vehicle
---@return boolean
function sector4.line_assist.get(car) end

