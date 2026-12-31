-- fox.ui: building, bindings, lists, widgets and events (Engine/Scripts/fox/ui.lua).
local ui = fox.ui
local test = fox.test

local function mounted(description, fn)
    local root = ui.mount(description)
    test.ui_step()
    local ok, message = pcall(fn, root)
    root:remove()
    if not ok then error(message, 0) end
end

local function click(element)
    local x, y, w, h = element:rect()
    test.ui_step { x = x + w / 2, y = y + h / 2, press = true }
    test.ui_step { x = x + w / 2, y = y + h / 2, release = true }
end

local function texts(element)
    local list = {}
    for line in ui.dump():gmatch("[^\n]+") do
        list[#list + 1] = line:match('text.-"(.*)"$')
    end
    return list
end

test.case("bindings update only what changed and stop when hidden", function()
    local calls, state = 0, { text = "one", shown = true }
    mounted(ui.col { ui.col { visible = function() return state.shown end,
        ui.text { id = "label", text = function() calls = calls + 1 return state.text end } } }, function(root)
        state.text = "two"
        test.ui_step()
        test.expect_eq(texts(root), { "two" })
        state.shown = false
        test.ui_step()
        local before = calls
        test.ui_step()
        test.expect_eq(calls, before)
        test.expect(not root:find("label"):is_visible())
    end)
end)

test.case("update_rate limits how often bindings run", function()
    local calls = 0
    mounted(ui.col { update_rate = 0.001, ui.text { text = function() calls = calls + 1 return calls end } }, function()
        for _ = 1, 5 do test.ui_step() end
        test.expect_eq(calls, 1)
    end)
end)

test.case("each follows keys through moves, inserts and removals", function()
    local items, built = { "a", "b", "c" }, 0
    mounted(ui.each { items = function() return items end, key = function(item) return item end,
        render = function(row)
            built = built + 1
            return ui.text { text = function() return row.index .. row.item end }
        end }, function(root)
        test.expect_eq(texts(root), { "1a", "2b", "3c" })
        local function order()
            local rows = {}
            for _, row in ipairs(root.order) do
                local _, y = row.element:rect()
                rows[#rows + 1] = { row.item, y }
            end
            table.sort(rows, function(p, q) return p[2] < q[2] end)
            local names = {}
            for i, row in ipairs(rows) do names[i] = row[1] end
            return table.concat(names)
        end
        for _, case in ipairs({ { "c", "a", "b" }, { "x", "b", "c" }, { "c", "n", "x", "b" }, { "b" }, {}, { "z", "b" } }) do
            items = case
            test.ui_step()
            test.expect_eq(order(), table.concat(case))
        end
        test.expect_eq(built, 7)
    end)
end)

test.case("dynamic rebuilds when its key changes", function()
    local page, built = "one", 0
    mounted(ui.dynamic { key = function() return page end, render = function(key)
        built = built + 1
        return key and ui.text { text = key }
    end }, function(root)
        test.ui_step()
        test.expect_eq(built, 1)
        page = "two"
        test.ui_step()
        test.expect_eq(texts(root), { "two" })
        page = nil
        test.ui_step()
        test.ui_step()
        test.expect_eq(texts(root), {})
        test.expect_eq(built, 3)
    end)
end)

test.case("buttons click; disabled ones do not", function()
    local clicks, disabled = 0, false
    mounted(ui.col { ui.button { id = "go", text = "Go", disabled = function() return disabled end,
        on_click = function() clicks = clicks + 1 end } }, function(root)
        click(root:find("go"))
        test.expect_eq(clicks, 1)
        disabled = true
        test.ui_step()
        test.ui_step()
        click(root:find("go"))
        test.expect_eq(clicks, 1)
    end)
end)

test.case("widgets write through bind and follow keys and pointer", function()
    local settings, changed = { on = false, level = 5, mode = "low", name = "" }, {}
    mounted(ui.col { modal = true, width = 800,
        ui.toggle { id = "on", label = "On", bind = { settings, "on" } },
        ui.slider { id = "level", label = "Level", bind = { settings, "level" }, min = 0, max = 10, step = 1,
                    on_change = function(value) changed[#changed + 1] = value end },
        ui.select { id = "mode", label = "Mode", bind = { settings, "mode" },
                    options = { "low", { value = "mid", label = "Medium" }, "high" } },
        ui.input { id = "name", bind = { settings, "name" }, placeholder = "Name" },
    }, function(root)
        click(root:find("on"))
        test.expect_eq(settings.on, true)
        local function press(key) test.ui_step { key = key } test.ui_step() end
        press("down") -- shows the focus on the toggle
        press("down")
        press("right")
        test.expect_eq(settings.level, 6)
        test.expect_eq(math.type(settings.level), "integer")
        press("down")
        press("left")
        test.expect_eq(settings.mode, "high")
        press("right")
        press("right")
        test.expect_eq(settings.mode, "mid")

        local track = root:find("level").children[2].children[2]
        local x, y, w, h = track:rect()
        test.ui_step { x = x + w - 1, y = y + h / 2, press = true }
        test.expect_eq(settings.level, 10)
        test.ui_step { x = x - 50, y = y + h / 2, down = true }
        test.expect_eq(settings.level, 0)
        test.ui_step { x = x, y = y, release = true }
        test.expect_eq(changed, { 6, 10, 0 })

        click(root:find("name"))
        test.ui_step { text = "Fox" }
        test.ui_step { key = "backspace" }
        test.expect_eq(settings.name, "Fo")
    end)
end)

test.case("a disabled widget ignores the pointer on its parts", function()
    local values = { level = 5, mode = "a", tab = "a", name = "x" }
    local function off() return true end
    mounted(ui.col { width = 800,
        ui.slider { id = "level", bind = { values, "level" }, min = 0, max = 10, step = 1, disabled = off },
        ui.select { id = "mode", bind = { values, "mode" }, options = { "a", "b" }, disabled = off },
        ui.tabs { id = "tab", bind = { values, "tab" }, tabs = { { id = "a" }, { id = "b" } }, disabled = off },
        ui.input { id = "name", bind = { values, "name" }, disabled = off },
    }, function(root)
        test.ui_step()
        local x, y, w, h = root:find("level").children[2].children[2]:rect()
        test.ui_step { x = x + w - 1, y = y + h / 2, press = true }
        test.ui_step { x = x + w - 1, y = y + h / 2, release = true }
        click(root:find("level").children[2].children[3])
        click(root:find("mode").children[2].children[3])
        click(root:find("tab").children[2])
        click(root:find("name"))
        test.ui_step { text = "y" }
        test.expect_eq(values, { level = 5, mode = "a", tab = "a", name = "x" })
    end)
end)

test.case("the arrows of a slider move it one step and stop at its ends", function()
    local values, changes = { level = 8 }, 0
    mounted(ui.col { width = 800, ui.slider { id = "level", bind = { values, "level" }, min = 0, max = 10, step = 1,
        on_change = function() changes = changes + 1 end } }, function(root)
        local slider = root:find("level").children[2]
        click(slider.children[1])
        test.expect_eq(values.level, 7)
        for _ = 1, 5 do
            click(slider.children[3])
            test.ui_step()
        end
        test.expect_eq(values.level, 10)
        test.expect_eq(changes, 4)
    end)
end)

test.case("an input shows what its owner made of the typing", function()
    local value = "AB"
    mounted(ui.col { width = 300, ui.input { id = "code", value = function() return value end,
        on_change = function(text) if #text <= 3 then value = text:upper() end end } }, function(root)
        root:find("code"):focus()
        test.ui_step { text = "c" }
        test.expect_eq(value, "ABC")
        test.ui_step { text = "d" }
        test.ui_step()
        test.expect_eq(value, "ABC")
        test.expect(ui.dump():find('"ABC"', 1, true) and not ui.dump():find("ABCd", 1, true), ui.dump())
        test.ui_step { key = "backspace" }
        test.expect_eq(value, "AB")
    end)
end)

test.case("focusing from a script reports focus and blur, also through ui.input", function()
    local events = {}
    local function note(name) return function(el) events[#events + 1] = name .. " " .. el.id end end
    mounted(ui.col { width = 300,
        ui.button { id = "go", text = "Go", on_focus = note("focus"), on_blur = note("blur") },
        ui.input { id = "name", on_focus = note("focus"), on_blur = note("blur") },
    }, function(root)
        root:find("name"):focus()
        test.ui_step()
        root:find("go"):focus()
        test.ui_step()
        test.expect_eq(events, { "focus name", "blur name", "focus go" })
    end)
end)

test.case("a failed build leaves nothing behind", function()
    local function count()
        local _, lines = ui.dump():gsub("\n", "\n")
        return lines
    end
    mounted(ui.col { id = "host" }, function(root)
        local before = count()
        test.expect(not pcall(ui.mount, ui.col { ui.text { "a" }, ui.row { ui.text { "b" }, "stray" } }))
        test.expect(not pcall(root.add, root, ui.col { ui.text { "a" }, "stray" }))
        test.ui_step()
        test.expect_eq(#root.children, 0)
        test.expect_eq(count(), before)
        test.expect_eq(ui.find("host"), root)
    end)
end)

test.case("elements may be removed by their own callbacks", function()
    for _, props in ipairs({
        { text = function(el) el:remove() return "gone" end },
        { visible = function(el) el:remove() return true end },
        { on_update = function(el) el:remove() end, text = "x" },
    }) do
        mounted(ui.col { ui.text(props), ui.text { "after" } }, function(root)
            test.ui_step()
            test.expect_eq(#root.children, 1)
        end)
    end
    mounted(ui.col { ui.each { items = function(el) el:remove() return { 1 } end,
                               render = function() return ui.text { "x" } end } }, function(root)
        test.expect_eq(#root.children, 0)
    end)
end)

test.case("series ignores ranges it cannot draw", function()
    local series = ui.series(100)
    for i = 1, 100 do series:push(i) end
    mounted(ui.col { ui.canvas { width = 100, height = 50, draw = function(c, w, h)
        local nan = 0 / 0
        for _, case in ipairs({ { nan, 0, 1 }, { w, nan, 1 }, { w, 0, nan }, { math.huge, 0, 1 }, { w, 0, math.huge },
                                { 1e-300, 0, 100 }, { w, 0, 100 } }) do
            c:series(series, 0, 0, case[1], h, case[2], case[3], "white")
        end
    end } }, function() test.ui_step() end)
end)

test.case("tabs switch the checked tab", function()
    local page = { id = "a" }
    mounted(ui.tabs { bind = { page, "id" }, tabs = { { id = "a", label = "A" }, { id = "b", label = "B", icon = "flag" } } },
        function(root)
            click(root.children[2])
            test.expect_eq(page.id, "b")
        end)
end)

test.case("canvas draws with its size; manual ones only when asked", function()
    local draws, size = 0, nil
    local series = ui.series(50)
    for i = 1, 80 do series:push(i) end
    test.expect_eq(series.count, 50)
    test.expect_eq(series:get(1), 31)
    test.expect_eq({ series:range() }, { 31, 80 })
    mounted(ui.col { ui.canvas { id = "plot", width = 200, height = 100, redraw = "manual", draw = function(c, w, h)
        draws, size = draws + 1, { w, h }
        c:rect(0, 0, w, h, "$panel", 4)
        c:series(series, 0, 0, w, h, 0, 100, "#ff0000")
        c:polyline({ 0, 0, 10, 10, 20, 0 }, "$accent", 2, true)
        c:arc(50, 50, 20, 4, 0, 90, "white")
        c:text(10, 10, "text", "white", { size = 14, align = "right", font = "bold" })
    end } }, function(root)
        test.ui_step()
        test.expect_eq(draws, 1)
        test.expect_eq(size, { 200, 100 })
        root:find("plot"):invalidate()
        test.ui_step()
        test.expect_eq(draws, 2)
    end)
end)

test.case("mistakes name the property and the calling line", function()
    local ok, message = pcall(ui.mount, ui.col { ui.text { text = "x", colour = "red" } })
    test.expect(not ok and message:find("Ui_test.lua:", 1, true) and message:find("unknown property 'colour'", 1, true),
                message)
    ok, message = pcall(ui.mount, ui.col { width = "wide" })
    test.expect(not ok and message:find("width expects", 1, true), message)
    ok, message = pcall(ui.mount, ui.col { "stray text" })
    test.expect(not ok and message:find("a child must be an element", 1, true), message)
end)

test.case("storage keeps plain values by copy", function()
    local value = { volume = 0.5, names = { "a", "b" } }
    fox.storage.set("test", value)
    value.volume = 1
    test.expect_eq(fox.storage.get("test").volume, 0.5)
    test.expect_eq(fox.storage.get("test").names, { "a", "b" })
    test.expect_eq(fox.storage.get("missing", 3), 3)
    fox.storage.set("test", nil)
    test.expect_eq(fox.storage.get("test"), nil)
    test.expect(not pcall(fox.storage.set, "test", function() end))
end)

test.case("storage refuses what it could not give back", function()
    for _, value in ipairs({ 0 / 0, math.huge, { x = 0 / 0 }, { a = { b = print } }, { [2] = "b", foo = "bar" },
                             { "a", foo = "bar" }, { [1.5] = 1 }, { [0] = 1 } }) do
        test.expect(not pcall(fox.storage.set, "odd", value))
        test.expect_eq(fox.storage.get("odd", "default"), "default")
    end
end)
