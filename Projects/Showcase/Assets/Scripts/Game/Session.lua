-- What the HUD and the menus look at: the car on camera and the level's race.
-- Looked up once per frame.
--
-- Also starts sessions: Session.start remembers what the player chose and loads
-- the level; Actors/CarSpawn.lua and Actors/RaceControl.lua read Session.launch
-- when they start, and Game/LoadingScreen.lua covers everything until the cars
-- stand ready.

local Levels = require("Game.Levels")

local Session = {}

-- { path, kind = "race"|"practice", vehicle, hour } of the session chosen in the menu,
-- nil in a level opened another way (editor Play mode, FoxPlayer --scene). hour: solar
-- time of day it starts at (Game/DayNightCycle.lua).
Session.launch = nil

Session.CAR_SPAWN = "Assets/Scripts/Actors/CarSpawn.lua"
Session.RACE_CONTROL = "Assets/Scripts/Actors/RaceControl.lua"

local frame, cars, current, race

local function refresh()
    if frame == fox.time.frame then return end
    frame = fox.time.frame
    cars, current, race = {}, nil, nil
    if fox.scene.is_loading() then return end
    cars = fox.world.actors(Session.CAR_SPAWN)
    for _, actor in ipairs(cars) do
        if actor.own_camera then
            current = actor
            break
        end
    end
    race = fox.world.actors(Session.RACE_CONTROL)[1]
end

-- Every CarSpawn of the level.
function Session.cars()
    refresh()
    return cars
end

-- The CarSpawn that owns the camera, or nil.
function Session.actor()
    refresh()
    return current
end

-- Its fox.Vehicle once it can be driven, or nil.
function Session.car()
    refresh()
    local car = current and current.car
    return car and car.ready and car or nil
end

-- The level's RaceControl, or nil.
function Session.race()
    refresh()
    return race
end

-- Loads a level for a session chosen in the menu.
function Session.start(launch)
    Session.launch = launch
    fox.scene.load(launch.path)
end

-- Back to the menu; false when the project has none.
function Session.open_menu()
    local menu = Levels.menu()
    if not menu then return false end
    Session.launch = nil
    fox.scene.load(menu)
    return true
end

function Session.in_menu()
    return Levels.get(fox.scene.path()).kind == "menu"
end

-- True while a menu, the results or the loading screen has the keyboard and gamepad:
-- the driving actions and the HUD's keys are not for the game then.
function Session.input_blocked()
    return Session.covered or fox.ui.wants_keyboard()
end

-- Whether the driving HUD has something to show: a car on camera, on a level whose
-- grid stands ready.
function Session.hud_ready()
    if not Session.actor() or Session.in_menu() then return false end
    local active = Session.race()
    return not (active and (active.phase == "track" or active.phase == "loading"))
end

-- Puts another car on camera (any CarSpawn, or the next one).
function Session.view(actor)
    refresh()
    if not actor then
        for i, candidate in ipairs(cars) do
            if candidate == current then actor = cars[i % #cars + 1] end
        end
    end
    if not actor or actor == current then return end
    if current then current.own_camera = false end
    actor.own_camera = true
    actor.view_changed_at = frame
    actor:ensure_camera():reset()
    current = actor
end

return Session
