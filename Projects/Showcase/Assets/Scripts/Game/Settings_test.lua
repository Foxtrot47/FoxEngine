local Settings = require("Game.Settings")
local test = fox.test

test.case("settings fall back to defaults and persist changes", function()
    test.expect_eq(Settings.values.show_fps, false)
    Settings.values.show_fps = true
    test.expect_eq(Settings.values.show_fps, true)
    test.expect_eq(fox.storage.get("settings").show_fps, true)
    Settings.reset("show_fps")
    test.expect_eq(Settings.values.show_fps, false)
end)

test.case("reset only touches its prefix", function()
    Settings.values.show_fps = true
    Settings.values.ui_scale = 1.3
    Settings.reset("ui")
    test.expect_eq(Settings.values.ui_scale, Settings.DEFAULTS.ui_scale)
    test.expect_eq(Settings.values.show_fps, true)
    Settings.reset("show")
end)

test.case("unknown settings are errors", function()
    test.expect(not pcall(function() return Settings.values.show_fpss end))
    test.expect(not pcall(function() Settings.values.show_fpss = true end))
end)
