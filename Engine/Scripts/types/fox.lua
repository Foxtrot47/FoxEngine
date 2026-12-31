---@meta
-- FoxEngine Lua API reference.
-- GENERATED from Engine/src/Scripting/Bindings by `FoxProject api`; do not edit.
-- Script components, lifecycle and conventions: see docs/Scripting.md.

---Root of the FoxEngine scripting API. Module tables are strict: reading or
---writing an unknown field raises an error instead of returning nil.
---@class fox
fox = {}

---Declares a script class. Return it from the module:
---```lua
---local Spinner = fox.script { properties = {
---    { name = "speed", type = "number", default = 90 },
---} }
---function Spinner:on_update(dt) self.transform:rotate(vec3(0, self.speed * dt, 0)) end
---return Spinner
---```
---@param definition? fox.ScriptDefinition
---@return fox.Script
function fox.script(definition) end

---Declares an actor class: a placeable, spawnable object built from components.
---Each component becomes self.<name> (a fox.ActorComponent). Return it from the module:
---```lua
---local Lamp = fox.actor {
---    components = {
---        { name = "mesh", type = "mesh", mesh = "Assets/Props/Lamp.fbx" },
---        { name = "light", type = "point_light", color = vec3(1, 0.8, 0.6), position = vec3(0, 2, 0) },
---    },
---    properties = { { name = "flicker", type = "boolean", default = false } },
---}
---function Lamp:on_update(dt) self.light.intensity = 1 + math.sin(fox.time.time * 9) * 0.2 end
---return Lamp
---```
---@param definition? fox.ActorDefinition
---@return fox.Actor
function fox.actor(definition) end

---Pretty-prints a value (tables sorted by key, cycles marked; default depth 3).
---@param value any
---@param depth? integer
---@return string
function fox.inspect(value, depth) end

---Inside a coroutine: suspends for the given scaled seconds.
---@param seconds number
---@return nil
function fox.wait(seconds) end

---Inside a coroutine: suspends for the given number of frames.
---@param frames integer
---@return nil
function fox.wait_frames(frames) end

---Engine log output (FoxEngine.log, the Debug-build console window and the editor Console).
---Lines are tagged with the calling script's file(line). The global print logs at info level.
---@class fox.log
fox.log = {}

---Logs the arguments, tab-separated, at info level.
---@param ... any
---@return nil
function fox.log.info(...) end

---Logs at warning level.
---@param ... any
---@return nil
function fox.log.warn(...) end

---Logs at error level without raising (use the Lua error() to abort).
---@param ... any
---@return nil
function fox.log.error(...) end

---Frame timing. Scaled values follow fox.time.scale; unscaled ones do not.
---@class fox.time
---@field dt number Scaled seconds since the previous frame (0 while paused).
---@field unscaled_dt number Real seconds since the previous frame.
---@field time number Scaled seconds since the session started.
---@field real_time number Real seconds since the session started.
---@field frame integer Frames simulated since the session started.
---@field fps number Frames per second from the last frame time.
---@field scale number Time scale (read/write). 0 pauses physics, particles, scaled time and fox.wait timers; on_update still runs with dt = 0 and the UI is unaffected.
fox.time = {}

---Application state.
---@class fox.app
fox.app = {}

---Closes the game (the player exits; the editor stops Play mode).
---@return nil
function fox.app.quit() end

---True while playing inside the editor.
---@return boolean
function fox.app.is_editor() end

---True in a published build (no console, no hot reload).
---@return boolean
function fox.app.is_published() end

---The name from project.json.
---@return string
function fox.app.project_name() end

---The OS window hosting the game.
---@class fox.window
---@field fullscreen boolean Borderless fullscreen (read/write; F11 toggles it too).
fox.window = {}

---Client area width and height in pixels.
---@return integer
---@return integer
function fox.window.size() end

---Sets the window title (the player appends fps in development builds).
---@param title string
---@return nil
function fox.window.set_title(title) end

---Base of every script class. Instances are tables: store state on self
---(module-level locals reset on hot reload). Callbacks are optional methods.
---Order: on_enable, on_start, then every frame coroutines, on_update, physics
---steps (on_fixed_update), on_hit, on_late_update, then the UI's event callbacks and
---bindings. A callback that raises an error stops the instance (and hides its UI)
---until its file is saved again (hot reload).
---@class fox.Script
---@field entity fox.Entity? Owning entity (nil for autoloads).
---@field transform fox.Transform? Shortcut for self.entity.transform.
---@field enabled boolean Disabled scripts receive no updates; toggling calls on_enable/on_disable.
---@field on_start fun(self)? Once, before the first on_update (after the first on_enable).
---@field on_update fun(self, dt: number)? Every frame with scaled dt.
---@field on_fixed_update fun(self, dt: number)? Before every physics step (dt = fox.physics.fixed_dt).
---@field on_late_update fun(self, dt: number)? After physics and every on_update.
---@field on_hit fun(self, hit: fox.Hit)? When a body of the entity starts touching another body, after the physics steps (before on_late_update). Once per pair until they separate; a resting pair reports again when it wakes, so filter on hit.speed. Needs a dynamic body on either side: kinematic actor colliders touching level geometry, and the fox.character, report nothing.
---@field on_ui fun(self): fox.UiDescription|fox.UiDescription[]|nil? Returns the script's UI (see fox.ui), or a list of trees. Called after on_start and again after any script reloads; the trees live, hide and go with the script.
---@field on_enable fun(self)? When the script becomes active: on its first frame and after re-enabling.
---@field on_disable fun(self)? When the script or its entity becomes inactive, and before on_destroy.
---@field on_destroy fun(self)? When the entity is destroyed, the scene unloads or the session ends (after on_start ran).
---@field on_reload fun(self)? After hot reload patched the class (new properties got their defaults).
---@field on_scene_loaded fun(self, scene: fox.SceneInfo)? Autoloads only: after each scene becomes ready (after on_start).
fox.Script = {}

---Runs fn as a coroutine owned by this script: it starts immediately and is
---resumed every frame (use fox.wait/fox.wait_frames). Stops on destroy.
---@param fn fun(...)
---@param ... any
---@return thread
function fox.Script:start_coroutine(fn, ...) end

---Stops every coroutine started by this script.
---@return nil
function fox.Script:stop_coroutines() end

---Shows another tree owned by this script (on_ui covers the usual case). It stays until
---removed or the script goes; rebuild_ui and hot reloads leave it alone.
---@param description fox.UiDescription
---@return fox.UiElement
function fox.Script:mount_ui(description) end

---Removes the trees of on_ui and calls it again.
---@return nil
function fox.Script:rebuild_ui() end

---Another script instance on the same entity (autoloads: another autoload).
---@param path string
---@return fox.Script?
function fox.Script:get_script(path) end

---Base of every actor class (fox.actor). An actor is a root entity (self.entity,
---self.transform) whose components are child entities. Actors get every fox.Script
---callback; on_destroy runs when the actor is destroyed or its scene unloads.
---@class fox.Actor : fox.Script
fox.Actor = {}

---Destroys the actor at the end of this frame (fox.world.destroy).
---@return nil
function fox.Actor:destroy() end

---True if the actor's class is class or derives from it.
---@param class fox.Actor
---@return boolean
function fox.Actor:is_a(class) end

---Argument of fox.actor.
---@class fox.ActorDefinition
---@field base fox.Actor? Base class: its components and properties come first; same-named entries override them.
---@field components fox.ComponentSpec[]? The actor's parts.
---@field properties fox.PropertySpec[]? Editable properties in editor order.

---One actor component. Levels override any key except name and type per
---placement. Transforms are relative to the actor.
---@class fox.ComponentSpec
---@field name string Becomes self.<name> (an identifier; not a property name).
---@field type "mesh"|"point_light"|"particle_emitter"|"box"|"sphere"
---@field position fox.Vec3?
---@field rotation fox.Vec3? Euler degrees.
---@field scale fox.Vec3?
---@field mesh string? mesh: model path (FBX, glTF, OBJ).
---@field cast_shadows boolean? mesh, box, sphere (default true).
---@field receive_shadows boolean? mesh (default true).
---@field alpha_cutoff number? mesh: alpha-test threshold for textures with alpha (0 = off).
---@field collision boolean? mesh: kinematic triangle collider that follows the component (default false); box/sphere: the shape's collider (default true; false = rendered only, e.g. view models).
---@field color fox.Vec3? point_light: linear RGB (default white); box/sphere: albedo 0..1 (default 0.8 grey).
---@field emissive fox.Vec3? box/sphere: linear HDR glow (default 0, 0, 0); above 1 blooms.
---@field intensity number? point_light (default 1).
---@field radius number? point_light range (default 10); sphere radius (default 0.5).
---@field preset string? particle_emitter: Assets/Particles/Presets/*.json.
---@field size fox.Vec3? box: full extents (default 1, 1, 1).
---@field visible boolean? box/sphere: render the shape (default true); false = collider only.
---@field body "kinematic"|"dynamic"? box/sphere: kinematic follows the actor (default); dynamic is simulated and moves the actor (one per actor; it is then the actor's only collision).
---@field mass number? Dynamic body mass in kg (default 1).
---@field friction number? Default 0.5.
---@field restitution number? Bounciness 0..1 (default 0.2).
---@field surface string? box/sphere: kinematic collider's ground surface, an entry of the level's settings.physics.surfaces table (wheel grip, bumps, track limits; default none).

---Argument of fox.script.
---@class fox.ScriptDefinition
---@field properties fox.PropertySpec[]? Editable properties in editor order.

---One editable property. Scenes store only overrides; the default comes from
---the script, so changing it updates every instance without an override.
---@class fox.PropertySpec
---@field name string Field name on self (not entity/transform/enabled, _* or on_*).
---@field type fox.PropertyType
---@field default any? Defaults: 0, false, "", vec3(0,0,0), color vec3(1,1,1), first option, nil entity.
---@field min number? Editor slider minimum.
---@field max number? Editor slider maximum.
---@field step number? Editor drag speed.
---@field tooltip string?
---@field options string[]? Allowed values of an enum property.
---@field extensions string[]? Optional filename suffixes for the editor file picker (file properties only).

---Script property types and their Lua values.
---@alias fox.PropertyType
---| "number"
---| "integer"
---| "boolean"
---| "string"
---| "vec3"
---| "color" # fox.Vec3 with rgb in 0..1
---| "enum" # string from options
---| "entity" # fox.Entity or nil
---| "scene" # scene path string
---| "file" # project-relative file path string

---Input of fox.test.ui_step.
---@class fox.UiTestInput
---@field x number? Pointer in points.
---@field y number?
---@field press boolean? The left button goes down.
---@field release boolean? It goes up.
---@field down boolean? It is held.
---@field wheel number?
---@field key "up"|"down"|"left"|"right"|"enter"|"escape"|"tab"|"backspace"?
---@field text string? Typed characters.
---@field dt number? Seconds (default 1/60).

---Unit tests for *_test.lua files, run headless by `FoxProject test`.
---```lua
---fox.test.case("clamps pitch", function()
---    fox.test.expect_eq(Look.clamp_pitch(120), 89)
---end)
---```
---@class fox.test
fox.test = {}

---Registers a test case.
---@param name string
---@param fn fun()
---@return nil
function fox.test.case(name, fn) end

---Fails the case when condition is falsy.
---@param condition any
---@param message? string
---@return nil
function fox.test.expect(condition, message) end

---Fails unless the values are equal (tables compared deeply).
---@param actual any
---@param expected any
---@return nil
function fox.test.expect_eq(actual, expected) end

---Runs one UI frame (events, bindings, layout) in a 1920 x 1080 point view, so tests can
---mount a tree with fox.ui.mount, click it and read it back.
---@param input? fox.UiTestInput
---@return nil
function fox.test.ui_step(input) end

---Fails unless the values differ by at most epsilon (default 1e-6).
---@param actual number|fox.Vec3
---@param expected number|fox.Vec3
---@param epsilon? number
---@return nil
function fox.test.expect_near(actual, expected, epsilon) end

---Creates a fox.Vec3; missing components are 0.
---@param x? number
---@param y? number
---@param z? number
---@return fox.Vec3
function vec3(x, y, z) end

---3D vector value. Operators return new vectors. Engine properties such as
---transform.position return copies: modify the copy, then assign it back
---(`local p = t.position; p.y = 2; t.position = p`).
---@class fox.Vec3
---@field x number
---@field y number
---@field z number
---@operator add(fox.Vec3): fox.Vec3
---@operator sub(fox.Vec3): fox.Vec3
---@operator mul(number): fox.Vec3
---@operator mul(fox.Vec3): fox.Vec3
---@operator div(number): fox.Vec3
---@operator unm: fox.Vec3
fox.Vec3 = {}

---Euclidean length.
---@return number
function fox.Vec3:length() end

---Unit-length copy; the zero vector stays zero.
---@return fox.Vec3
function fox.Vec3:normalized() end

---Dot product.
---@param other fox.Vec3
---@return number
function fox.Vec3:dot(other) end

---Cross product (left-handed engine axes).
---@param other fox.Vec3
---@return fox.Vec3
function fox.Vec3:cross(other) end

---Linear interpolation; t = 0 gives self.
---@param other fox.Vec3
---@param t number
---@return fox.Vec3
function fox.Vec3:lerp(other, t) end

---Distance between two points.
---@param other fox.Vec3
---@return number
function fox.Vec3:distance(other) end

---True if value is a fox.Vec3.
---@param value any
---@return boolean
function fox.Vec3.is(value) end

---Key, mouse button or gamepad button name (matching ignores case).
---Gamepad.* names match any connected pad.
---@alias fox.Key
---| "A"
---| "B"
---| "C"
---| "D"
---| "E"
---| "F"
---| "G"
---| "H"
---| "I"
---| "J"
---| "K"
---| "L"
---| "M"
---| "N"
---| "O"
---| "P"
---| "Q"
---| "R"
---| "S"
---| "T"
---| "U"
---| "V"
---| "W"
---| "X"
---| "Y"
---| "Z"
---| "0"
---| "1"
---| "2"
---| "3"
---| "4"
---| "5"
---| "6"
---| "7"
---| "8"
---| "9"
---| "F1"
---| "F2"
---| "F3"
---| "F4"
---| "F5"
---| "F6"
---| "F7"
---| "F8"
---| "F9"
---| "F10"
---| "F11"
---| "F12"
---| "Space"
---| "Enter"
---| "Escape"
---| "Tab"
---| "Backspace"
---| "Insert"
---| "Delete"
---| "Home"
---| "End"
---| "PageUp"
---| "PageDown"
---| "Up"
---| "Down"
---| "Left"
---| "Right"
---| "Shift"
---| "Ctrl"
---| "Alt"
---| "CapsLock"
---| "Backquote"
---| "Minus"
---| "Equals"
---| "LeftBracket"
---| "RightBracket"
---| "Backslash"
---| "Semicolon"
---| "Quote"
---| "Comma"
---| "Period"
---| "Slash"
---| "Numpad0"
---| "Numpad1"
---| "Numpad2"
---| "Numpad3"
---| "Numpad4"
---| "Numpad5"
---| "Numpad6"
---| "Numpad7"
---| "Numpad8"
---| "Numpad9"
---| "NumpadAdd"
---| "NumpadSubtract"
---| "NumpadMultiply"
---| "NumpadDivide"
---| "NumpadDecimal"
---| "MouseLeft"
---| "MouseRight"
---| "MouseMiddle"
---| "Gamepad.A"
---| "Gamepad.B"
---| "Gamepad.X"
---| "Gamepad.Y"
---| "Gamepad.LeftShoulder"
---| "Gamepad.RightShoulder"
---| "Gamepad.LeftThumb"
---| "Gamepad.RightThumb"
---| "Gamepad.Start"
---| "Gamepad.Back"
---| "Gamepad.DpadUp"
---| "Gamepad.DpadDown"
---| "Gamepad.DpadLeft"
---| "Gamepad.DpadRight"

---Stick or trigger name for project.json "input" bindings: sticks -1..1 (up and
---right positive), triggers 0..1, read from the active pad.
---@alias fox.InputAxis
---| "Gamepad.LeftX"
---| "Gamepad.LeftY"
---| "Gamepad.RightX"
---| "Gamepad.RightY"
---| "Gamepad.LeftTrigger"
---| "Gamepad.RightTrigger"

---Gamepad button name for fox.input.gamepad_down/pressed.
---@alias fox.GamepadButton
---| "A"
---| "B"
---| "X"
---| "Y"
---| "LeftShoulder"
---| "RightShoulder"
---| "LeftThumb"
---| "RightThumb"
---| "Start"
---| "Back"
---| "DpadUp"
---| "DpadDown"
---| "DpadLeft"
---| "DpadRight"

---Snapshot returned by fox.input.gamepad.
---@class fox.Gamepad
---@field connected boolean
---@field is_wheel boolean True for a steering wheel; left_x is then its rotation.
---@field left_x number Left stick, -1..1 with dead zone.
---@field left_y number
---@field right_x number
---@field right_y number
---@field left_trigger number 0..1
---@field right_trigger number 0..1

---Keyboard, mouse and gamepad state for this frame. Everything reads as
---neutral (nothing held, zero deltas) while the game has no input focus.
---@class fox.input
fox.input = {}

---True while the key is held.
---@param key fox.Key
---@return boolean
function fox.input.key_down(key) end

---True on the frame the key went down.
---@param key fox.Key
---@return boolean
function fox.input.key_pressed(key) end

---True on the frame the key went up.
---@param key fox.Key
---@return boolean
function fox.input.key_released(key) end

---True while any input bound to the project.json action is held; sticks and
---triggers count from half way.
---@param action string
---@return boolean
function fox.input.action_down(action) end

---True on the frame the action started.
---@param action string
---@return boolean
function fox.input.action_pressed(action) end

---True on the frame the action ended.
---@param action string
---@return boolean
function fox.input.action_released(action) end

---The action's value: 0 or 1 for keys, -1..1 with a "negative" direction or a
---stick. The second result is true when a stick or trigger set it.
---@param action string
---@return number
---@return boolean
function fox.input.action_value(action) end

---Both axes of an action declared with "x" and "y", each -1..1.
---@param action string
---@return number
---@return number
function fox.input.action_vector(action) end

---Activates one of project.json's "inputSets". Actions that belong to other sets
---read as neutral until their set is active; actions in no set always work. nil
---(the start of a session) activates every action.
---@param name? string
---@return nil
function fox.input.set_action_set(name) end

---The active action set, nil when every action is active.
---@return string?
function fox.input.action_set() end

---Mouse movement in pixels this frame (x right, y down).
---@return number
---@return number
function fox.input.mouse_delta() end

---Cursor position relative to the game view; the view's centre while the cursor is captured.
---@return number
---@return number
function fox.input.mouse_position() end

---Wheel notches this frame (positive = away from the user).
---@return number
function fox.input.mouse_wheel() end

---Stick and trigger state of pad 0..3 (defaults to the active pad).
---@param index? integer
---@return fox.Gamepad
function fox.input.gamepad(index) end

---True while the button is held on pad index (defaults to the active pad).
---@param button fox.GamepadButton
---@param index? integer
---@return boolean
function fox.input.gamepad_down(button, index) end

---True on the frame the button went down on pad index (defaults to the active pad).
---@param button fox.GamepadButton
---@param index? integer
---@return boolean
function fox.input.gamepad_pressed(button, index) end

---Sets the pad's motor speeds (0..1).
---@param index integer
---@param left number
---@param right number
---@return nil
function fox.input.set_rumble(index, left, right) end

---Hides and locks the cursor for mouse-look (mouse_delta keeps working).
---Ignored without input focus; released automatically when focus is lost.
---@param capture boolean
---@return nil
function fox.input.capture_cursor(capture) end

---True while the cursor is captured.
---@return boolean
function fox.input.cursor_captured() end

---Handle to an entity of the loaded scene. Handles stay valid until the
---scene changes; using one afterwards raises an error (check is_valid).
---@class fox.Entity
---@field id integer Runtime id, unique within the loaded scene.
---@field source_id integer Id in the scene file (0 for entities created at runtime).
---@field name string
---@field kind string actor, actor_component, mesh, primitive, point_light, particle_emitter, camera, sun, rigid_body or empty.
---@field actor fox.Actor? The actor this entity is the root or a component of (its class instance), if any.
---@field active boolean Inactive entities are hidden and their scripts receive no updates (on_disable/on_enable run on the transitions). Not inherited by children.
---@field transform fox.Transform
---@field parent fox.Entity? Parent entity, if any.
fox.Entity = {}

---Direct children in scene order.
---@return fox.Entity[]
function fox.Entity:children() end

---False once the entity or its scene is gone.
---@return boolean
function fox.Entity:is_valid() end

---The instance of the script at path on this entity ("Assets/Scripts/Door.lua").
---@param path string
---@return fox.Script?
function fox.Entity:get_script(path) end

---Attaches a script component at runtime (not saved). Its on_start runs next frame.
---@param path string
---@param properties? table
---@return fox.Script
function fox.Entity:add_script(path, properties) end

---One component of an actor (self.<name> on the actor), declared in its
---fox.actor class. Each is a child entity of the actor: its transform is
---relative to the actor, and moving it moves what it renders and its
---kinematic collider. Type-specific fields raise on other types.
---@class fox.ActorComponent
---@field name string Component name from the class.
---@field type string mesh, point_light, particle_emitter, box or sphere.
---@field entity fox.Entity The component's child entity.
---@field transform fox.Transform Transform relative to the actor.
---@field actor fox.Actor The owning actor.
---@field enabled boolean Disabled components render nothing, emit nothing and have no collision.
---@field color fox.Vec3 point_light: linear RGB. box/sphere: albedo, 0..1 per channel.
---@field visible boolean box/sphere: false keeps the collider but renders nothing.
---@field emissive fox.Vec3 box/sphere: linear HDR glow added to the shading (above 1 blooms).
---@field intensity number point_light: multiplier on color.
---@field radius number point_light: range in m.
---@field velocity fox.Vec3 box/sphere with body = "dynamic": linear velocity of the actor in m/s.
fox.ActorComponent = {}

---particle_emitter: emits a burst of particles next frame.
---@param count integer
---@return nil
function fox.ActorComponent:emit(count) end

---Position, rotation and scale of an entity, relative to its parent.
---Rotation is euler degrees: x = pitch (positive looks down), y = yaw
---(positive turns +Z towards +X), z = roll. Values are copies: assign
---the modified vector back. Moving a light, emitter or primitive entity
---moves what it renders; the scene camera is driven by fox.camera.
---@class fox.Transform
---@field position fox.Vec3 Local position.
---@field rotation fox.Vec3 Local euler angles in degrees.
---@field scale fox.Vec3 Local scale.
---@field world_position fox.Vec3 World-space position.
---@field forward fox.Vec3 World-space +Z axis.
---@field right fox.Vec3 World-space +X axis.
---@field up fox.Vec3 World-space +Y axis.
---@field entity fox.Entity The owning entity.
fox.Transform = {}

---Moves by delta in parent space.
---@param delta fox.Vec3
---@return nil
function fox.Transform:translate(delta) end

---Adds euler degrees to the rotation.
---@param degrees fox.Vec3
---@return nil
function fox.Transform:rotate(degrees) end

---Turns +Z towards a world-space point (roll 0).
---@param target fox.Vec3
---@return nil
function fox.Transform:look_at(target) end

---Argument of on_scene_loaded.
---@class fox.SceneInfo
---@field name string Scene name from the level file.
---@field path string Project-relative scene path.

---The loaded scene. Loading is asynchronous: load() starts it, scripts keep
---running until the new scene is ready, then entity scripts of the old scene
---get on_destroy, the new scene's scripts are created, and autoloads receive
---on_scene_loaded. Scene loads reset per-scene settings (sun, fog, bloom,
---exposure), so re-apply player preferences in on_scene_loaded.
---@class fox.scene
fox.scene = {}

---Name of the loaded scene.
---@return string
function fox.scene.name() end

---Project-relative path of the loaded scene.
---@return string
function fox.scene.path() end

---Scenes of the project: project.json "scenes", or every scene in Assets/Scenes.
---@return string[]
function fox.scene.list() end

---Starts loading a scene ("Assets/Scenes/sponza.json").
---@param path string
---@return nil
function fox.scene.load(path) end

---Reloads the current scene from its start state.
---@return nil
function fox.scene.reload() end

---True while a scene load is in progress.
---@return boolean
function fox.scene.is_loading() end

---Progress of the load under way (0..1) and what it is doing: "reading", "preparing",
---"uploading" or "done". For trees marked during_loading.
---@return number
---@return string
function fox.scene.load_progress() end

---Why the last load failed (the previous scene keeps running); nil once another load starts.
---@return string?
function fox.scene.load_error() end

---First entity with this name, in scene order.
---@param name string
---@return fox.Entity?
function fox.scene.find(name) end

---Every entity with this name (all entities without one).
---@param name? string
---@return fox.Entity[]
function fox.scene.find_all(name) end

---The entity with this id in the scene file.
---@param source_id integer
---@return fox.Entity?
function fox.scene.get(source_id) end

---Options of fox.world.spawn.
---@class fox.SpawnOptions
---@field position fox.Vec3? World position (default origin).
---@field rotation fox.Vec3? Euler degrees.
---@field scale fox.Vec3?
---@field name string? Entity name (default: the class file name).
---@field properties table? Property overrides, like a level placement's.
---@field components table<string, table>? Component overrides keyed by component name: { mesh = { mesh = "Assets/Props/Crate2.fbx" } }.

---Actors of the loaded scene: instances of fox.actor classes, placed in the
---level or spawned at runtime. Spawned actors are not saved and end with the scene.
---@class fox.world
fox.world = {}

---Creates an actor from its class (or script path) and returns its instance;
---on_start runs next frame. Meshes the level did not load are imported now
---(a hitch): place one instance in the level to preload a class's assets.
---@param class fox.Actor|string
---@param options? fox.SpawnOptions
---@return fox.Actor
function fox.world.spawn(class, options) end

---Destroys an actor at the end of this frame's update (its scripts get
---on_disable/on_destroy then). Same as actor:destroy().
---@param actor fox.Actor|fox.Entity
---@return nil
function fox.world.destroy(actor) end

---Every actor in creation order, or those of a class (or its script path) and its subclasses.
---@param class? fox.Actor|string
---@return fox.Actor[]
function fox.world.actors(class) end

---The first actor whose entity has this name.
---@param name string
---@return fox.Actor?
function fox.world.find(name) end

---Options of fox.decal.spawn.
---@class fox.DecalOptions
---@field size number|fox.Vec3? Box size in metres: width, depth along the normal, length; a number s is (s, s / 2, s). Default 1.
---@field rotation number? Degrees about the normal (default 0).
---@field normal_map string? Tangent-space normal map ("Assets/...").
---@field color fox.Vec3? Linear tint of the texture (default white).
---@field opacity number? 0..1 (default 1).
---@field roughness number? 0..1 (default 0.5).
---@field metallic number? 0..1 (default 0).
---@field normal_strength number? 0..1 (default 1).
---@field angle_fade_start number? Degrees from the normal where the decal starts to fade (default 60).
---@field angle_fade_end number? Degrees where it is gone (default 80, at most 90).
---@field sort_order integer? Higher draws over lower (default 0; later spawns win ties).
---@field lifetime number? Seconds before it is removed (default 0 = until removed).
---@field fade_time number? Seconds of fade-out at the end of its lifetime (default 1).

---Projected decals spawned at runtime (impacts, scorch marks, tyre marks): a box
---projecting a texture onto every static surface inside it. Not saved; the next
---scene load removes them. At most 256 exist (the oldest goes first) and the 64
---nearest the camera are drawn, together with the level's decal entities.
---@class fox.decal
---@field count integer Spawned decals alive.
fox.decal = {}

---Projects texture (colour, alpha = coverage) onto the surface at position, facing
---normal (e.g. a fox.physics.raycast hit). Returns the decal's id.
---@param texture string
---@param position fox.Vec3
---@param normal fox.Vec3
---@param options? fox.DecalOptions
---@return integer
function fox.decal.spawn(texture, position, normal, options) end

---Removes a spawned decal; false when it is already gone (expired or replaced).
---@param id integer
---@return boolean
function fox.decal.remove(id) end

---Removes every spawned decal (level decals stay).
---@return nil
function fox.decal.clear() end

---The scene camera that renders the game view. Yaw turns clockwise from +Z
---seen from above; pitch is degrees above the horizon (clamped to +-89.9).
---@class fox.camera
---@field position fox.Vec3 Eye position; moving keeps the look direction.
---@field forward fox.Vec3 Unit look direction.
---@field right fox.Vec3 Unit right direction (horizontal unless look_at was given an up).
---@field yaw number Degrees.
---@field pitch number Degrees above the horizon.
---@field fov number Vertical field of view in degrees (1..170).
---@field near number Near clip distance.
---@field far number Far clip distance.
fox.camera = {}

---Sets the look direction in degrees.
---@param yaw number
---@param pitch number
---@return nil
function fox.camera.set_rotation(yaw, pitch) end

---Turns the camera towards a world-space point. With `up` the camera rolls
---so that direction is its up (a camera riding a banked or pitched body);
---without it the horizon stays level.
---@param target fox.Vec3
---@param up? fox.Vec3
---@return nil
function fox.camera.look_at(target, up) end

---World-space ray (origin, unit direction) through a game-view pixel, for picking.
---@param x number
---@param y number
---@return fox.Vec3
---@return fox.Vec3
function fox.camera.screen_ray(x, y) end

---Game-view pixel of a world-space point, and whether it is on screen.
---@param point fox.Vec3
---@return number
---@return number
---@return boolean
function fox.camera.world_to_screen(point) end

---The scene's walking capsule (feet at position): gravity, stair stepping and
---collision against every body; pushes dynamic bodies. Call move once per frame.
---@class fox.character
---@field position fox.Vec3 Feet position; assigning teleports.
---@field eye_position fox.Vec3 position + eye_height.
---@field grounded boolean Touching ground after the last move.
---@field vertical_velocity number Upward speed in m/s.
---@field move_speed number Suggested walking speed in m/s (scripts scale input by it).
---@field jump_speed number Take-off speed of jump() in m/s.
---@field eye_height number Eye height above the feet in m.
---@field gravity boolean Whether gravity pulls the character down.
---@field radius number Capsule radius in m.
---@field height number Capsule height in m, including the end caps.
---@field spawn_point fox.Vec3 The scene's character spawn position.
fox.character = {}

---Moves for dt seconds (default fox.time.dt) at the horizontal velocity in m/s;
---velocity.y is ignored (gravity and jumps drive vertical motion).
---@param velocity fox.Vec3
---@param dt? number
---@return nil
function fox.character.move(velocity, dt) end

---Jumps off the ground; false (no jump) while airborne.
---@return boolean
function fox.character.jump() end

---Result of fox.physics.raycast.
---@class fox.RaycastHit
---@field position fox.Vec3 World-space hit point.
---@field normal fox.Vec3 Surface normal at the hit.
---@field distance number Distance from the ray origin.
---@field dynamic boolean True for simulated bodies.
---@field entity fox.Entity? The hit entity, for simulated bodies.

---Argument of on_hit, seen from the script's entity.
---@class fox.Hit
---@field entity fox.Entity? The other body's entity (actor root or ball); nil for level geometry.
---@field actor fox.Actor? The other actor's class instance, if the other body belongs to an actor.
---@field part fox.ActorComponent? This actor's box/sphere/mesh component that was touched.
---@field other_part fox.ActorComponent? The other actor's component that touched it.
---@field position fox.Vec3 World-space contact point.
---@field normal fox.Vec3 The other body's surface normal, pointing at this entity.
---@field relative_velocity fox.Vec3 This body's velocity minus the other's at the contact, before the impact.
---@field speed number Closing speed along the normal in m/s (>= 0); small for resting contacts.

---Rigid-body world (Jolt). Simulation runs at a fixed rate; scripts get on_fixed_update per step.
---@class fox.physics
---@field gravity fox.Vec3 Gravity acceleration in m/s^2.
---@field fixed_dt number Seconds per physics step (the dt of on_fixed_update).
fox.physics = {}

---Closest hit along the ray (ignores the character), or nil. ignore_vehicles looks
---through cars, to find the ground under them.
---@param origin fox.Vec3
---@param direction fox.Vec3
---@param max_distance? number
---@param ignore_vehicles? boolean
---@return fox.RaycastHit?
function fox.physics.raycast(origin, direction, max_distance, ignore_vehicles) end

---Spawns a simulated sphere (default radius 0.5 m) that lives until remove_balls
---or the next scene load. Returns nil when the physics world is full.
---@param position fox.Vec3
---@param radius? number
---@param velocity? fox.Vec3
---@return fox.Entity?
function fox.physics.spawn_ball(position, radius, velocity) end

---Removes every ball spawned with spawn_ball.
---@return nil
function fox.physics.remove_balls() end

---Anti-aliasing / upscaling path (mutually exclusive).
---@alias fox.AAMode
---| "off"
---| "fxaa"
---| "taa"
---| "fsr_native" # FSR 3.1 native-resolution AA
---| "fsr_quality"
---| "fsr_balanced"
---| "fsr_performance"

---Rendering settings of the scene runtime (readable and writable).
---@class fox.graphics
---@field aa_mode fox.AAMode Anti-aliasing / upscaling mode.
---@field fsr_machine_learning boolean FSR 4 where the GPU runs it (Vulkan, Radeon RX 7000 and later), else FSR 3.1; false always uses FSR 3.1, which is cheaper.
---@field frame_generation boolean Shows a generated frame between every two rendered ones (Windows, FoxPlayer only): smoother, but input takes longer to show; wants at least 60 rendered frames per second. fox.time.fps counts rendered frames.
---@field fsr_sharpening boolean FSR sharpening pass.
---@field fsr_sharpness number FSR sharpening strength (0..1).
---@field bloom boolean Bloom (reset by scene loads).
---@field motion_blur boolean Camera and per-object motion blur (reset by scene loads).
---@field ambient_occlusion boolean Ambient occlusion: ray-traced with ray_traced_ambient_occlusion, else GTAO or SSAO as the project settings choose.
---@field occlusion_culling boolean Skip drawing what is hidden behind other geometry (on by default).
---@field ray_tracing boolean Master switch of ray tracing: false turns off ray_traced_ambient_occlusion, ray_traced_reflections and global_illumination, which keep their values. GPUs that cannot trace rays ignore all four (reset by scene loads).
---@field ray_traced_ambient_occlusion boolean Ray-traced ambient occlusion, while ray_tracing and ambient_occlusion are on (reset by scene loads).
---@field ray_traced_reflections boolean Ray-traced reflections on smooth surfaces, while ray_tracing is on (reset by scene loads).
---@field global_illumination boolean Ray-traced indirect light, while ray_tracing is on (reset by scene loads).
---@field contact_shadows boolean Screen-space contact shadows (reset by scene loads).
---@field volumetric_fog boolean Volumetric fog and light shafts (reset by scene loads).
---@field fog_density number Volumetric fog density (reset by scene loads).
---@field exposure number Tone-mapping exposure multiplier (or bias when auto_exposure is on; reset by scene loads).
---@field auto_exposure boolean GPU histogram eye adaptation (reset by scene loads).
---@field purkinje number Low-light scotopic blue-shift strength (0..1; reset by scene loads).
---@field saturation number Colour saturation (1 = neutral; reset by scene loads).
---@field vignette number Vignette strength (0..1; reset by scene loads).
fox.graphics = {}

---Sun and ambient light of the scene (reset by scene loads).
---@class fox.lighting
---@field sun_enabled boolean
---@field sun_elevation number Degrees above the horizon.
---@field sun_azimuth number Compass direction in degrees.
---@field sun_intensity number Multiplier on sun_color.
---@field sun_color fox.Vec3 Linear RGB.
---@field ambient_intensity number Image-based ambient light multiplier.
---@field sky_intensity number Linear radiance multiplier on the skybox and its IBL.
---@field sky_rotation number Yaw of the skybox and its IBL in degrees.
---@field sky_mode string Sky source: 'panorama' or 'procedural' (driven by sun elevation/azimuth).
---@field sky_turbidity number Atmospheric haze multiplier for procedural sky (0.2..5.0).
fox.lighting = {}

---Options of fox.Vehicle.set_ai_driver.
---@class fox.AIDriverOptions
---@field line string? Racing line followed: "optimal" (default), "geometric" or "tight".
---@field grip number? Share of the car's measured cornering grip used, 0.5..1.05 (default 1; the lines are planned at 1).
---@field braking number? Share of the car's measured braking its braking points are planned with, 0.5..1 (default 1).
---@field corners fox.AIDriverCorners? Share of the cornering grip used per corner type (weaker corners), 0.5..1.05 each (default 1).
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

---Share of the cornering grip an AI driver uses per corner type (fox.track corner types).
---@class fox.AIDriverCorners
---@field hairpin number? Over 120 degrees under 40 m radius.
---@field slow number? Under 60 m.
---@field medium number? Under 130 m.
---@field fast number? 130 m and over.
---@field chicane number? Corners in a chicane, on top of their type.

---Facts of a vehicle definition.
---@class fox.VehicleInfo
---@field name string The definition's name.
---@field mass number kg.
---@field power number Peak engine power in W.
---@field limiter_rpm number Rev limiter.
---@field gear_count integer Forward gears.
---@field drive "front"|"rear"|"all" Driven axles.

---What an AI driver is doing.
---@class fox.AIDriverState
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

---Physics state of a car (fox.Vehicle:telemetry).
---@class fox.VehicleTelemetry
---@field speed number m/s, signed.
---@field rpm number
---@field gear integer -1 reverse, 0 neutral, 1.. forward.
---@field throttle_input number Pedal as driven, 0..1 (the player's or the AI driver's).
---@field brake_input number 0..1
---@field steer_input number -1..1, right positive.
---@field handbrake_input number 0..1
---@field throttle number Effective throttle after limiter and traction control.
---@field clutch number Engagement 0..1.
---@field tc_active boolean
---@field abs_active boolean
---@field accel_lateral number m/s^2, right positive.
---@field accel_vertical number m/s^2
---@field accel_longitudinal number m/s^2, forward positive.
---@field downforce_front number N
---@field downforce_rear number N
---@field drag number N
---@field ride_height_front number m
---@field ride_height_rear number m
---@field wake number Slipstream strength 0..1.
---@field wheels fox.WheelTelemetry[] Front left, front right, rear left, rear right.

---One wheel of fox.VehicleTelemetry.
---@class fox.WheelTelemetry
---@field contact boolean Touching the ground.
---@field load number N
---@field compression number Suspension travel from full droop, m.
---@field slip_ratio number Negative under braking, positive under power.
---@field slip_angle number Degrees.
---@field longitudinal_force number N
---@field lateral_force number N
---@field available_force number Peak lateral force at the present load, N.
---@field angular_velocity number rad/s
---@field steer_angle number Degrees.
---@field slide_speed number Speed of the tread over the road, m/s.
---@field grip number Surface grip under the tread (1 = dry asphalt).

---A wheeled vehicle spawned at runtime (meshes load asynchronously; `ready`
---turns true once it can be driven). Vehicles are not saved with the level
---and are removed by the next scene load.
---@class fox.Vehicle
---@field ready boolean True once the meshes are loaded and the chassis exists.
---@field error string? Why the car will never be ready (a mesh that does not load), else nil.
---@field position fox.Vec3 Chassis origin in world space.
---@field forward fox.Vec3 Unit forward direction on the ground plane.
---@field yaw number Heading in degrees (yaw turns +Z toward +X).
---@field pitch number Chassis pitch in degrees, positive nose up (the slope under the car, plus suspension dive and squat).
---@field speed number Signed speed along the chassis forward axis, m/s.
---@field name string The definition's name ("Porsche 911 GT3 R").
---@field wake number Slipstream strength, 0 clean air to 1 maximum drag and downforce reduction.
---@field rpm number Engine speed.
---@field limiter_rpm number Rev limiter engine speed from the definition.
---@field gear integer -1 reverse, 0 neutral, 1..gear_count forward.
---@field gear_count integer Forward gears.
---@field shifting boolean True while the gearbox interrupts drive.
---@field clutch number Clutch engagement 0..1.
---@field throttle number Effective throttle after limiter and traction control.
---@field traction_control_active boolean Traction control is cutting torque.
---@field abs_active boolean ABS is releasing brake pressure.
---@field acceleration fox.Vec3 Chassis-space acceleration in m/s^2 (x right, y up, z forward).
---@field automatic boolean Automatic gearbox (on by default).
---@field traction_control boolean Traction control on/off (on by default; true restores the last non-zero level).
---@field traction_control_level integer GT3 traction control level, 0..10 (0 off, 1 minimal race slip control, 5 default balanced, 10 maximum wet/beginner intervention at the cost of exit speed).
---@field abs boolean Anti-lock brakes (on by default).
---@field listener_view "cockpit"|"bonnet"|"bumper"|"chase"|"trackside"|"free" The camera that hears the car. Setting it makes this the focused car, the one the camera follows (one at a time): in the cockpit, bonnet and bumper views it plays its inside sounds, everywhere else and for every other car the outside ones.
---@field line_assist boolean Driving line assist: arrows on the ground along the car's optimal racing line ahead of it, coloured by the car's speed now against the highest it could have there: green with speed to spare, yellow at the limit, red too fast (default false). Needs a level with an AI track; the arrows appear once its lines are planned (they start when the car spawns) and follow the first vehicle that has it on.
---@field headlights boolean True while the car's headlights are on: their beams (spot lights) and lamp glow, and the tail lights at idle brightness (defaults to true when the vehicle definition has headlights or lamps). Brake lights follow the brake pedal either way.
---@field steering_wheel number Visual steering wheel turn in -1..1 (+ = right/clockwise). Updated by set_input, or set directly by the car script.
---@field ai_driving boolean True while an AI driver drives the car (set_ai_driver).
fox.Vehicle = {}

---The car's physics state of the last step. Pass the table of an earlier call to
---refill it instead of allocating a new one every frame.
---@param into? fox.VehicleTelemetry
---@return fox.VehicleTelemetry
function fox.Vehicle:telemetry(into) end

---Driver controls for the next physics step: pedals 0..1, steer -1..1
---(+ = right). Held until changed. With gamepad_steering, steer is a raw
---thumbstick (or -1, 0, 1 from keys) rather than the lock: the car limits the
---front tires' slip, smooths it and countersteers a slide, and steering_wheel
---follows the result.
---@param throttle number
---@param brake number
---@param steer number
---@param handbrake? number
---@param gamepad_steering? boolean
---@return nil
function fox.Vehicle:set_input(throttle, brake, steer, handbrake, gamepad_steering) end

---Hands the car to an AI driver that follows its racing line on the level's
---AI track, through the same controls as set_input (which it overrides) and
---the same physics. It waits on the brakes until the car's lines are planned.
---Calling it again changes the driver's options and keeps its lap times.
---Raises when the level has no AI track.
---@param options? fox.AIDriverOptions
---@return nil
function fox.Vehicle:set_ai_driver(options) end

---Takes the car back from its AI driver: set_input drives it again (the
---controls are released).
---@return nil
function fox.Vehicle:clear_ai_driver() end

---The AI driver's state, or nil when none drives the car.
---@return fox.AIDriverState?
function fox.Vehicle:ai_state() end

---Queues a driver mistake from script at `corner` (1-based fox.track corner
---number) or at the very next upcoming corner when omitted/0:
---Time-loss (clean): "early_brake", "missed_apex", "hesitant_exit";
---Limit-handling: "late_brake", "wide", "over_trail_brake", "lift_off",
---"power_oversteer" (gated by TC), "off_line" (kerb/verge);
---severity 0..1 (default 0.5); "none" cancels one not yet begun. Physics
---decides the outcome. Returns false while a mistake is under way. Raises
---when no AI driver drives the car.
---@param kind string
---@param severity? number
---@param corner? integer
---@return boolean
function fox.Vehicle:ai_mistake(kind, severity, corner) end

---Ground surface under a wheel's tread centre (1 front left, 2 front right,
---3 rear left, 4 rear right): its name in the level's surface table, ""
---for unnamed ground or a wheel in the air.
---@param wheel integer
---@return string
function fox.Vehicle:wheel_surface(wheel) end

---Queues the next higher gear (forces manual).
---@return nil
function fox.Vehicle:shift_up() end

---Queues the next lower gear (forces manual).
---@return nil
function fox.Vehicle:shift_down() end

----1 reverse, 0 neutral, 1..gear_count.
---@param gear integer
---@return nil
function fox.Vehicle:select_gear(gear) end

---Teleports upright to the position and heading (default: current) and
---clears all dynamic state (recovery after a crash or flip).
---@param position? fox.Vec3
---@param yaw? number
---@return nil
function fox.Vehicle:reset(position, yaw) end

---Removes the car from the scene (or cancels its spawn). The handle is of no use
---afterwards. Does nothing when it is already gone.
---@return nil
function fox.Vehicle:remove() end

---World-space eye position, forward and up of the definition's camera mount
---("driver" or "bumper") and its vertical field of view in degrees, nil when
---the definition leaves it open. Forward and up follow the chassis pitch and
---roll and include the mount's own pitch. Raises when the definition has no
---such mount.
---@param name string
---@return fox.Vec3
---@return fox.Vec3
---@return fox.Vec3
---@return number?
function fox.Vehicle:camera_mount(name) end

---Runtime-spawned wheeled vehicles. The definition JSON holds the physics
---(chassis, axles, engine, gearbox) and a "visual" block with the body and
---wheel meshes. Spawning imports meshes asynchronously; check `ready` before
---driving. Vehicles are not saved and are removed by the next scene load.
---@class fox.vehicle
fox.vehicle = {}

---Starts spawning a vehicle definition ("Assets/Vehicles/Car/vehicle.json")
---with its wheels on the position (default origin). Spawns load one after
---another in call order; the returned handle is usable once `ready` is true.
---@param path string
---@param position? fox.Vec3
---@param yaw? number
---@return fox.Vehicle
function fox.vehicle.spawn(path, position, yaw) end

---Removes every spawned vehicle.
---@return nil
function fox.vehicle.remove_all() end

---Vehicles that finished loading.
---@return integer
function fox.vehicle.count() end

---Reads a definition without spawning it (car selection screens).
---@param path string
---@return fox.VehicleInfo
function fox.vehicle.info(path) end

---Vehicle definitions installed in the project: every <directory>/<Car>/vehicle.json
---(default directory "Assets/Vehicles"), sorted by path. Publish ships every
---definition in Assets/Vehicles when a script calls this.
---@param directory? string
---@return string[]
function fox.vehicle.definitions(directory) end

---A world position in track coordinates.
---@class fox.TrackPosition
---@field s number Metres along the centreline from the start/finish line.
---@field lateral number Metres right of the centreline (negative = left).
---@field height number Metres above the centreline.
---@field distance number Metres from the centreline.

---The band at one s, in metres from the centreline on each side (positive outward),
---measured from the level's colliders and their surfaces.
---@class fox.TrackEdges
---@field legal_left number Track limits: end of the legal surface.
---@field legal_right number
---@field drivable_left number End of the drivable ground (kerbs, runoff, grass, gravel).
---@field drivable_right number
---@field wall_left number? First barrier; nil when none is in range.
---@field wall_right number?
---@field kerb_left fox.TrackKerb? Kerb band at the legal edge.
---@field kerb_right fox.TrackKerb?

---A kerb band beside the legal edge.
---@class fox.TrackKerb
---@field inner number Metres from the centreline where it starts.
---@field outer number Where it ends.
---@field height number Highest point above the road at the legal edge, metres.
---@field surface string Its surface table entry.

---A corner found from the centreline's curvature (its radii are the centreline's).
---@class fox.TrackCorner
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
---@class fox.RacingLinePoint
---@field lateral number Metres right of the centreline.
---@field speed number m/s the car can carry there: the speed profile under its measured envelope.

---A source reference line at one s.
---@class fox.TrackReference
---@field lateral number Metres right of the centreline.
---@field speed number? m/s, when the source gave speeds.

---The level's track corridor (settings.ai.track): (s, lateral) coordinates along
---the circuit's centreline, its edges, kerbs and corners. Functions raise when the
---level has no track; check `available` first.
---@class fox.track
---@field available boolean The level has a track.
---@field name string
---@field length number Lap length of the centreline, metres.
---@field pit_leave_s number? s where the pit lane branches off; nil without one.
---@field pit_join_s number? s where the pit lane rejoins; nil without one.
fox.track = {}

---Nearest centreline point of a world position.
---@param position fox.Vec3
---@return fox.TrackPosition
function fox.track.project(position) end

---World position at s, lateral metres right of the centreline (default 0).
---@param s number
---@param lateral? number
---@return fox.Vec3
function fox.track.point(s, lateral) end

---Unit forward of the centreline at s.
---@param s number
---@return fox.Vec3
function fox.track.direction(s) end

---Unit right of the centreline at s (lateral axis).
---@param s number
---@return fox.Vec3
function fox.track.right(s) end

---Centreline curvature at s, 1/m; positive turns right.
---@param s number
---@return number
function fox.track.curvature(s) end

---The band at s.
---@param s number
---@return fox.TrackEdges
function fox.track.edges(s) end

---The corner containing s; nil on a straight.
---@param s number
---@return fox.TrackCorner?
function fox.track.corner_at(s) end

---The corner containing s, else the next one (wrapping to turn 1); nil without corners.
---@param s number
---@return fox.TrackCorner?
function fox.track.next_corner(s) end

---Every corner in lap order.
---@return fox.TrackCorner[]
function fox.track.corners() end

---On the pit lane rather than the circuit (false when the track has none).
---@param position fox.Vec3
---@return boolean
function fox.track.in_pit_lane(position) end

---Starts planning the racing lines of a vehicle definition (vehicle.json path) on
---this track, or reports how far it got: "computing" while the car's envelope is
---measured and the lines are solved (seconds; cached in Cache/AI for the next run),
---"failed" with the reason as a second value.
---@param vehicle string
---@return "computing"|"ready"|"failed"
---@return string?
function fox.track.racing_lines(vehicle) end

---A planned line at s: "optimal" (minimum lap time), "geometric" (minimum
---curvature) or "tight" (curvature traded against distance). nil until
---racing_lines(vehicle) is "ready" or for an unknown name.
---@param vehicle string
---@param name string
---@param s number
---@return fox.RacingLinePoint?
function fox.track.racing_line(vehicle, name, s) end

---Lap time of a planned line's speed profile, seconds; nil until ready.
---@param vehicle string
---@param name string
---@return number?
function fox.track.racing_line_lap_time(vehicle, name) end

---A reference line from the track file (imported tracks have "fastest", "fast",
---"block", "left" and "right"); nil when the file has no such line.
---@param name string
---@param s number
---@return fox.TrackReference?
function fox.track.reference(name, s) end

---Options of fox.Canvas:text.
---@class fox.CanvasTextOptions
---@field font string? Font name (default "default").
---@field size number? Default 20.
---@field align "left"|"center"|"right"? Which side of the text sits on x (default left).
---@field valign "top"|"center"|"bottom"? Which side sits on y (default top).
---@field tabular boolean? Digits share one width.

---A fixed-size history of numbers (telemetry traces): the oldest sample drops out
---when it is full. Create it with fox.ui.series, draw it with fox.Canvas:series.
---@class fox.Series
---@field count integer Samples held.
---@field capacity integer Samples it can hold.
---@field last number? The newest sample; nil when empty.
fox.Series = {}

---Adds the newest sample.
---@param value number
---@return nil
function fox.Series:push(value) end

---Sample by age: 1 is the oldest held.
---@param index integer
---@return number?
function fox.Series:get(index) end

---Smallest and largest sample (0, 0 when empty).
---@return number
---@return number
function fox.Series:range() end

---Drops every sample.
---@return nil
function fox.Series:clear() end

---Drawing surface of a fox.ui.canvas element, passed to its draw callback and valid
---only inside it. Coordinates are points from the element's top-left corner;
---drawing is clipped to the element. Angles are degrees clockwise from 12 o'clock.
---Colours are anything a style colour accepts.
---@class fox.Canvas
fox.Canvas = {}

---A filled rectangle.
---@param x number
---@param y number
---@param width number
---@param height number
---@param color fox.UiColor
---@param radius? number
---@return nil
function fox.Canvas:rect(x, y, width, height, color, radius) end

---A rectangle outline, drawn inside the edges.
---@param x number
---@param y number
---@param width number
---@param height number
---@param color fox.UiColor
---@param thickness? number
---@param radius? number
---@return nil
function fox.Canvas:border(x, y, width, height, color, thickness, radius) end

---A rectangle filled with a linear gradient (angle 0 left to right, 90 top to bottom; default 90).
---@param x number
---@param y number
---@param width number
---@param height number
---@param from fox.UiColor
---@param to fox.UiColor
---@param angle? number
---@param radius? number
---@return nil
function fox.Canvas:gradient(x, y, width, height, from, to, angle, radius) end

---A line with round ends.
---@param x1 number
---@param y1 number
---@param x2 number
---@param y2 number
---@param color fox.UiColor
---@param thickness? number
---@return nil
function fox.Canvas:line(x1, y1, x2, y2, color, thickness) end

---Connected lines through { x1, y1, x2, y2, ... }.
---@param points number[]
---@param color fox.UiColor
---@param thickness? number
---@param closed? boolean
---@return nil
function fox.Canvas:polyline(points, color, thickness, closed) end

---A filled circle.
---@param x number
---@param y number
---@param radius number
---@param color fox.UiColor
---@return nil
function fox.Canvas:circle(x, y, radius, color) end

---A ring segment inside radius (gauges); 0 to 360 is a full ring, thickness = radius a pie.
---@param x number
---@param y number
---@param radius number
---@param thickness number
---@param from number
---@param to number
---@param color fox.UiColor
---@return nil
function fox.Canvas:arc(x, y, radius, thickness, from, to, color) end

---A filled triangle.
---@param x1 number
---@param y1 number
---@param x2 number
---@param y2 number
---@param x3 number
---@param y3 number
---@param color fox.UiColor
---@return nil
function fox.Canvas:triangle(x1, y1, x2, y2, x3, y3, color) end

---One line of text.
---@param x number
---@param y number
---@param text string
---@param color? fox.UiColor
---@param options? fox.CanvasTextOptions
---@return nil
function fox.Canvas:text(x, y, text, color, options) end

---An image stretched over the rectangle.
---@param path string
---@param x number
---@param y number
---@param width number
---@param height number
---@param tint? fox.UiColor
---@param radius? number
---@return nil
function fox.Canvas:image(path, x, y, width, height, tint, radius) end

---A line graph of a history, newest at the right edge. width spans the full
---capacity; min maps to the bottom and max to the top (samples are clamped).
---@param series fox.Series
---@param x number
---@param y number
---@param width number
---@param height number
---@param min number
---@param max number
---@param color fox.UiColor
---@param thickness? number
---@return nil
function fox.Canvas:series(series, x, y, width, height, min, max, color, thickness) end

---A colour: "#rgb", "#rrggbb", "#rrggbbaa", "$token" from fox.ui.theme, "white",
---"black", "transparent", an integer from fox.ui.rgba or a fox.Vec3 (rgb 0..1). A
---"/0.5" suffix on a string scales its alpha.
---@alias fox.UiColor
---| string
---| integer
---| fox.Vec3

---Points, a percentage of the parent ("50%") or "auto".
---@alias fox.UiLength
---| number
---| string

---One number for all sides, { vertical, horizontal } or { top, right, bottom, left }.
---@alias fox.UiSides
---| number
---| number[]

---Reference point inside the parent.
---@alias fox.UiAnchor
---| "top_left"
---| "top"
---| "top_right"
---| "left"
---| "center"
---| "right"
---| "bottom_left"
---| "bottom"
---| "bottom_right"

---Style properties, usable on elements, in fox.ui.styles classes and in state tables.
---Any value may be a "$token" from fox.ui.theme. On an element a function is a
---binding: it is called every frame and its result applied when it changes.
---@class fox.UiStyle
---@field direction "column"|"row"|"stack"? Children below, beside or on top of each other (default column).
---@field wrap boolean? Rows continue on the next line.
---@field width fox.UiLength? Default "auto": the content, or the space the parent stretches it to.
---@field height fox.UiLength?
---@field min_width fox.UiLength?
---@field max_width fox.UiLength?
---@field min_height fox.UiLength?
---@field max_height fox.UiLength?
---@field grow number? Share of the parent's free space along its direction.
---@field shrink number? Share of an overflow taken (default 1 with grow, else 0).
---@field padding fox.UiSides?
---@field margin fox.UiSides?
---@field gap number? Space between children.
---@field align "stretch"|"start"|"center"|"end"? Children across the direction (default stretch).
---@field align_self "stretch"|"start"|"center"|"end"? Overrides the parent's align.
---@field justify "start"|"center"|"end"|"between"|"around"? Children along the direction.
---@field absolute boolean? Out of the flow: placed by anchor, x and y in the parent.
---@field anchor fox.UiAnchor? For roots, absolute elements and children of a stack (default top_left).
---@field x fox.UiLength? Offset from the anchor, right positive.
---@field y fox.UiLength? Offset from the anchor, down positive.
---@field overflow "visible"|"hidden"|"scroll"? hidden clips children; scroll also scrolls them vertically.
---@field text_wrap boolean? Break lines at the element's width.
---@field ellipsis boolean? Shorten text that does not fit with an ellipsis.
---@field font string? Inherited. default (medium), regular, semibold, bold, black, italic, condensed, condensed_semibold, condensed_bold, icons, or a fox.ui.font name.
---@field font_size number? Inherited; default 20.
---@field line_height number? Inherited; multiple of the font's line.
---@field letter_spacing number? Inherited; points.
---@field tabular boolean? Inherited; digits share one width, so changing numbers do not jitter.
---@field text_align "left"|"center"|"right"? Inherited.
---@field color fox.UiColor? Inherited text colour.
---@field text_shadow fox.UiColor? Inherited; a drop shadow that keeps HUD text legible.
---@field transition number? Inherited; seconds colours, opacity, translate and scale take to change.
---@field background fox.UiColor? On elements and in classes also { from, to, angle = degrees } for a gradient.
---@field background_end fox.UiColor? Gradient end.
---@field gradient_angle number? 0 left to right, 90 top to bottom (default).
---@field border { [1]: number, [2]: fox.UiColor }? Shorthand for border_width and border_color.
---@field border_color fox.UiColor?
---@field border_width number?
---@field radius fox.UiSides? Corner radius, or { top_left, top_right, bottom_right, bottom_left }.
---@field shadow { [1]: fox.UiColor, [2]: number, [3]: number?, [4]: number? }? Shorthand: colour, blur, x and y offset.
---@field shadow_color fox.UiColor?
---@field shadow_blur number?
---@field shadow_x number?
---@field shadow_y number?
---@field opacity number? 0..1, for the element and its children.
---@field translate_x number? Moves the drawing without affecting layout.
---@field translate_y number?
---@field scale number? Scales the drawing around its centre.
---@field skew number? Slants the box: horizontal shift per unit of height (0.2 leans right).
---@field image string? Image path drawn over the background.
---@field image_tint fox.UiColor?
---@field image_fit "stretch"|"contain"|"cover"?

---What an element constructor takes: style properties, the keys below and its children
---as array items. visible, text, class, checked, disabled and style properties may be
---functions (bindings).
---@class fox.UiProps : fox.UiStyle
---@field id string? Name for fox.UiElement:find and fox.ui.find.
---@field ref fun(element: fox.UiElement)? Receives the element once it exists.
---@field class string? fox.ui.styles names, space-separated; later ones win.
---@field visible boolean|fun(): boolean? Hidden elements take no space and their bindings do not run.
---@field checked boolean|fun(): boolean? The checked state; a table is that state's style.
---@field disabled boolean|fun(): boolean? Ignores input; a table is that state's style.
---@field hover fox.UiStyle? Style while the pointer is over it.
---@field focus fox.UiStyle? Style while selected by keyboard or gamepad.
---@field pressed fox.UiStyle? Style while pressed.
---@field update_rate number? Runs the bindings below it at most this many times a second.
---@field focusable boolean? Reachable by keyboard and gamepad (default: when it has on_click or on_adjust).
---@field layer integer? Roots: higher layers draw above and take input first (default 0).
---@field during_loading boolean? Roots of autoloads: stays up, updates and draws while a scene loads (a loading screen).
---@field modal boolean? Roots: while visible, takes all input and keyboard/gamepad navigation.
---@field on_click fun(element: fox.UiElement)? Clicked, or activated with Enter, Space or gamepad A.
---@field on_drag fun(element: fox.UiElement, x: number, y: number)? Pressed or dragged; the pointer in the element, 0..1 (beyond outside).
---@field on_release fun(element: fox.UiElement)? A drag ended.
---@field on_enter fun(element: fox.UiElement)? The pointer entered.
---@field on_leave fun(element: fox.UiElement)?
---@field on_focus fun(element: fox.UiElement)?
---@field on_blur fun(element: fox.UiElement)?
---@field on_adjust fun(element: fox.UiElement, direction: integer)? Left (-1) or right (1) while focused.
---@field on_cancel fun(element: fox.UiElement)? Modal roots: Escape or gamepad B.
---@field on_update fun(element: fox.UiElement, dt: number)? Every frame while visible (real seconds).

---A live element of a mounted tree.
---@class fox.UiElement

---Changes a style property, text, class, visible, checked or disabled. nil unsets a style property.
---@param key string
---@param value any
---@return nil
function fox.UiElement:set(key, value) end

---Removes the element and its children.
---@return nil
function fox.UiElement:remove() end

---The first descendant with that id.
---@param id string
---@return fox.UiElement?
function fox.UiElement:find(id) end

---Builds a tree as the last child.
---@param description fox.UiDescription
---@return fox.UiElement
function fox.UiElement:add(description) end

---x, y, width and height in points, relative to the view.
---@return number
---@return number
---@return number
---@return number
function fox.UiElement:rect() end

---Gives it keyboard and gamepad focus.
---@return nil
function fox.UiElement:focus() end

---Runs its on_click.
---@return nil
function fox.UiElement:click() end

---Scrolls an overflow = "scroll" element, in points from the top.
---@param offset number
---@return nil
function fox.UiElement:scroll_to(offset) end

---Redraws a canvas with redraw = "manual".
---@return nil
function fox.UiElement:invalidate() end

---Visible, with all its parents.
---@return boolean
function fox.UiElement:is_visible() end

---What element constructors return: a description of a tree, not live yet. Return one from
---on_ui, nest it as a child or pass it to mount_ui.
---@class fox.UiDescription

---The game UI. A script's on_ui returns a tree of elements; bindings (functions as
---values) keep it current, event callbacks react to it, and styles come from classes
---and theme tokens that any script can replace:
---```lua
---local ui = fox.ui
---function Hud:on_ui()
---    return ui.row { anchor = "bottom", y = -24, gap = 8, class = "panel",
---        ui.text { class = "title", text = function() return string.format("%d", self.score) end },
---        ui.button { text = "Reset", on_click = function() self.score = 0 end },
---    }
---end
---```
---Lengths are points: 1080 of them span the view's height (times fox.ui.scale), so
---layouts keep their proportions at any resolution. Mouse, keyboard and gamepad all
---work: arrows/D-pad move the focus in a modal root, Enter/A activates, Escape/B
---cancels.
---@class fox.ui
---@field scale number User scale of the whole interface, 0.5..2 (default 1).
fox.ui = {}

---Packs a colour from 0..1 components (alpha defaults to 1).
---@param r number
---@param g number
---@param b number
---@param a? number
---@return integer
function fox.ui.rgba(r, g, b, a) end

---Width and height of the game view in points.
---@return number
---@return number
function fox.ui.screen_size() end

---True while the pointer is over an interactive element, dragging one, or a modal
---root is open (skip mouse-look clicks).
---@return boolean
function fox.ui.wants_mouse() end

---True while a text field has the focus or a modal root is open.
---@return boolean
function fox.ui.wants_keyboard() end

---Registers a TrueType/OpenType font ("Assets/Fonts/Race.ttf") for the font property.
---An existing name is replaced, so a game can swap "default" everywhere.
---@param name string
---@param path string
---@return nil
function fox.ui.font(name, path) end

---Width of a line of text in points.
---@param text string
---@param size? number
---@param font? string
---@return number
function fox.ui.text_width(text, size, font) end

---A history of that many samples (2..100000).
---@param capacity integer
---@return fox.Series
function fox.ui.series(capacity) end

---Sets theme tokens (colours, numbers, font names) used as "$name"; every element follows.
---The built-in styles use: text, text_dim, accent, on_accent, panel, panel_strong, line, control,
---control_hover, danger, warning, success, backdrop, radius, font_body, font_heading, font_numbers.
---@param tokens table<string, any>
---@return nil
function fox.ui.theme(tokens) end

---Defines or replaces style classes. A class may hold hover, focus, checked, pressed and
---disabled tables, applied in that order.
---@param classes table<string, fox.UiStyle>
---@return nil
function fox.ui.styles(classes) end

---A container (direction from the props, default column).
---@param props fox.UiProps
---@return fox.UiDescription
function fox.ui.box(props) end

---Children from top to bottom.
---@param props fox.UiProps
---@return fox.UiDescription
function fox.ui.col(props) end

---Children from left to right, centred vertically.
---@param props fox.UiProps
---@return fox.UiDescription
function fox.ui.row(props) end

---Children on top of each other, each placed by its anchor.
---@param props fox.UiProps
---@return fox.UiDescription
function fox.ui.stack(props) end

---A stack covering the view: the usual root.
---@param props fox.UiProps
---@return fox.UiDescription
function fox.ui.screen(props) end

---A column that scrolls when its content is taller.
---@param props fox.UiProps
---@return fox.UiDescription
function fox.ui.scroll(props) end

---Text: a string, { "string", ... } or { text = ... }.
---@param props string|fox.UiProps
---@return fox.UiDescription
function fox.ui.text(props) end

---A Material icon by name ({ "play", font_size = 24 }); fox.ui.icons maps names to characters.
---@param props string|fox.UiProps
---@return fox.UiDescription
function fox.ui.icon(props) end

---An image: a path or { "path", width = ..., ... }.
---@param props string|fox.UiProps
---@return fox.UiDescription
function fox.ui.image(props) end

---Custom drawing: draw = function(canvas, width, height, element). redraw is "always"
---(default), a number of times per second, or "manual" (on resize and invalidate()).
---@param props fox.UiProps
---@return fox.UiDescription
function fox.ui.canvas(props) end

---Fixed space, or all the free space without a size.
---@param size? number
---@return fox.UiDescription
function fox.ui.spacer(size) end

---A thin line (class "divider").
---@param props? fox.UiProps
---@return fox.UiDescription
function fox.ui.divider(props) end

---A container with one child per item: items (a list or function), render =
---function(row) returning the child, and key = function(item, index) identifying an item
---across frames (default: its index). Bindings read row.item and row.index, which
---follow the list; children move with their key.
---@param props fox.UiProps
---@return fox.UiDescription
function fox.ui.each(props) end

---A container rebuilt whenever key() returns something else: render = function(key)
---returns its child, or nil for none.
---@param props fox.UiProps
---@return fox.UiDescription
function fox.ui.dynamic(props) end

---text, icon and on_click; class "button" (add "primary", "danger", "ghost" or your own). Children replace the label.
---@param props fox.UiProps
---@return fox.UiDescription
function fox.ui.button(props) end

---A labelled switch: label, hint, on_change = function(value), and its value from
---bind = { table, key } or value (a boolean or function).
---@param props fox.UiProps
---@return fox.UiDescription
function fox.ui.toggle(props) end

---A labelled slider: label, hint, min, max, step, format ("%.2f" or function), on_change,
---and bind or value like toggle.
---@param props fox.UiProps
---@return fox.UiDescription
function fox.ui.slider(props) end

---A labelled choice stepped with its arrows: label, hint, options (strings or { value =, label = }),
---on_change, and bind or value.
---@param props fox.UiProps
---@return fox.UiDescription
function fox.ui.select(props) end

---A row of tab buttons: tabs = { { id =, label =, icon = }, ... }, on_change, and bind or value (the id).
---@param props fox.UiProps
---@return fox.UiDescription
function fox.ui.tabs(props) end

---A bar filled to value (0..1, number or function); fill sets its colour.
---@param props fox.UiProps
---@return fox.UiDescription
function fox.ui.progress(props) end

---A single-line text field: placeholder, on_change = function(text), on_submit, and bind or value.
---@param props fox.UiProps
---@return fox.UiDescription
function fox.ui.input(props) end

---Shows a tree that belongs to no script (it stays until removed). Scripts use on_ui or
---self:mount_ui, whose trees follow the script.
---@param description fox.UiDescription
---@return fox.UiElement
function fox.ui.mount(description) end

---The first element with that id in any mounted tree.
---@param id string
---@return fox.UiElement?
function fox.ui.find(id) end

---Every visible element with its id, class, text and rectangle (debugging, agents).
---@return string
function fox.ui.dump() end

---Material icon characters by name, for text and fox.Canvas:text (font = "icons").
---@class fox.ui.icons
fox.ui.icons = {}

---The player's saved data: settings, records, progress. Values are numbers,
---booleans, strings and plain tables (lists, or string keys; no NaN or infinity),
---kept per project in the user's profile
---(FoxEngine/<project>/storage.json) and written shortly after a
---change and when the session ends. Headless sessions (tests) start empty and
---write nothing.
---@class fox.storage
fox.storage = {}

---A copy of the stored value, or default.
---@param key string
---@param default? any
---@return any
function fox.storage.get(key, default) end

---Stores a value; nil removes the key.
---@param key string
---@param value any
---@return nil
function fox.storage.set(key, value) end

---Sound output.
---@class fox.audio
---@field master_volume number Volume of everything, 0..1 (default 1; reset when the session ends).
fox.audio = {}

