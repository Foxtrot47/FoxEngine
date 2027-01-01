local Settings = require("Game.Settings")
local test = fox.test

test.case("settings fall back to defaults and persist changes", function()
    test.expect_eq(Settings.values.units, "kmh")
    Settings.values.units = "mph"
    test.expect_eq(Settings.values.units, "mph")
    test.expect_eq(fox.storage.get("settings").units, "mph")
    Settings.reset("units")
    test.expect_eq(Settings.values.units, "kmh")
end)

test.case("reset only touches its prefix", function()
    Settings.values.hud_map = false
    Settings.values.telemetry_window = 30
    Settings.reset("telemetry")
    test.expect_eq(Settings.values.telemetry_window, Settings.DEFAULTS.telemetry_window)
    test.expect_eq(Settings.values.hud_map, false)
    Settings.reset("hud")
end)

test.case("unknown settings are errors", function()
    test.expect(not pcall(function() return Settings.values.hud_mapp end))
    test.expect(not pcall(function() Settings.values.hud_mapp = true end))
end)
