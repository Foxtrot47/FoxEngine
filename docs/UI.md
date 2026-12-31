# Game UI

HUDs, menus and loading screens are Lua, built with `fox.ui`. Dear ImGui is the editor's: nothing in `Player/` or a game may use it.

```lua
local ui = fox.ui

function MyHud:on_ui()
    return ui.screen {
        ui.text { class = "title", text = function() return string.format("%d km/h", self.speed) end },
        ui.toggle { label = "Map", bind = { settings, "map" } },
    }
end
```

`on_ui` returns the script's tree once; it is not called per frame. The tree hides while the script is disabled or has failed, and goes with it. A hot reload builds it again, so keep state on `self`. `self:mount_ui` adds more trees.

| Kind | Elements |
|---|---|
| Containers | `screen`, `row`, `col`, `stack`, `scroll` |
| Leaves | `text`, `icon`, `image`, `canvas` |
| Generated | `each` (a keyed list), `dynamic` (rebuilt when its key changes) |
| Widgets | `button`, `toggle`, `slider`, `select`, `tabs`, `progress`, `input` |

- **Bindings.** A property given as a function is evaluated every frame, but not below an invisible element. `update_rate = 10` limits a subtree to 10 times a second: use it for tables. Widgets take `bind = { table, key }`.
- **Style.** Classes (`ui.styles`) and theme tokens (`ui.theme`, written `"$accent"` or `"$accent/0.5"`), with `hover`, `focus`, `checked`, `pressed` and `disabled` tables and `transition` seconds. The built-in look ends `Engine/Scripts/fox/ui.lua`; a game overrides it, as `UI/Theme.lua` does.
- **Lengths** are points: 1080 span the view's height, times the player's `fox.ui.scale`.
- **Modal roots** (`modal = true`) block the UI below and get `on_cancel` (Escape, gamepad B). Arrows, D-pad or stick move the focus; Enter, Space or A activate.
- **Steam Input** hides the gamepad from the UI. Declare the actions `ui_up`, `ui_down`, `ui_left`, `ui_right`, `ui_accept` and `ui_cancel` in no set, and they move the focus in every set.
- **Gameplay** asks `fox.ui.wants_mouse()` and `fox.ui.wants_keyboard()` before reading input.
- **Canvas.** `ui.canvas { draw = function(c, w, h) end }` draws rectangles, lines, arcs, text and `fox.Series` graphs; `redraw = "manual"` or a rate in Hz saves work.
- **Loading screens.** `during_loading = true` on an autoload's root keeps it up while a scene loads. `fox.scene.load_progress()` and `load_error()` feed it. The player draws its own for the startup scene and for games without one.

Test trees headless with `fox.ui.mount` and `fox.test.ui_step` (`Tests/Fixtures/UiProject`). `fox.ui.dump()` lists what is on screen. The editor's statistics show what the UI costs.

## Inside

| Class | Job |
|---|---|
| `UiContext` | The tree: layout, styles, transitions, input. No GPU and no Lua |
| `UiDrawList`, `UiRenderer` | One instanced draw per image change; every primitive is a signed distance field (`UI.hlsl`) |
| `UiFontLibrary` | FreeType glyphs in one atlas; fonts are in `ThirdParty/fonts` |

The player draws the UI after `SceneRuntime::GenerateFrame`, straight into the back buffer.

## The sample game

`Assets/Scenes/menu.json` is the startup scene. `Game/MainMenu.lua` picks track, car and session; `Session.start` loads them behind `Game/LoadingScreen.lua` until the cars and racing lines are ready.

- `Game/CarHud.lua` places the widgets of `UI/Hud/`; `Game/Settings.lua` holds every toggle, saved with `fox.storage`; `UI/SettingsPages.lua` is shared by both menus.
- `project.json` publishes circuits only. The other scenes test the engine: open them in the editor or with `--scene`.
- A new level needs an entry in `Game/Levels.lua` and its pictures: `python Tools/track_pictures.py [scene ...]`.
- The HarmonyOS Sans licence asks for a notice in the game: keep the line on the credits page.
