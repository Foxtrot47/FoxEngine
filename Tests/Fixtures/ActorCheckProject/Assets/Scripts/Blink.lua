local Blink = fox.script {
    properties = {
        { name = "rate", type = "number", default = 2 },
    },
}

-- Comments are skipped: "Assets/scenes/placements.json"
-- Both must be reported: they only work on Windows.
Blink.wrong_case = "Assets/scenes/placements.json"
Blink.backslashes = "Assets\\Scenes\\placements.json"

return Blink
