# Sector4

A racing game: 26 cars, 7 circuits, practice and races against AI drivers.

```powershell
python Tools/content.py --project Projects/Sector4 pull          # cars and tracks, which are not in Git
build/bin/Debug/FoxPlayer.exe --project Projects/Sector4         # the game, from its menu
build/bin/Debug/FoxEditor.exe --project Projects/Sector4         # the editor; --scene monza.json opens a track
```

Pulling needs access to the project's Google Drive: see Content storage in [Assets.md](../../docs/Assets.md). Monza is built from road blocks and needs only the cars.

| Document | Covers |
|---|---|
| [docs/Racing.md](docs/Racing.md) | AI tracks, racing lines, AI drivers, races |
| [docs/Importing.md](docs/Importing.md) | Importers of cars and tracks |

## Screens

`Assets/Scenes/menu.json` is the startup scene. `Game/MainMenu.lua` picks track, car and session; `Session.start` loads them behind `Game/LoadingScreen.lua` until the cars and racing lines are ready.

- `Game/CarHud.lua` places the widgets of `UI/Hud/`; `Game/Settings.lua` holds every toggle, saved with `fox.storage`; `UI/SettingsPages.lua` is shared by both menus.
- A new level needs an entry in `Game/Levels.lua` and its pictures: `python Projects/Sector4/Tools/track_pictures.py [scene ...]`.
- The HarmonyOS Sans licence asks for a notice in the game: keep the line on the credits page.
