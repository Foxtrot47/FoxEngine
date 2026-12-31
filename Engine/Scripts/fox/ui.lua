-- fox.ui: the declarative layer over the engine's UI tree (Engine/UI).
-- Documented in Engine/Scripts/types/fox.lua; game scripts never require this file.
--
-- Constructors (ui.row, ui.text, ui.button, ...) return descriptions: plain
-- tables naming a node kind, its properties and children. Mounting one creates
-- the live elements. Properties given as functions are bindings: update() calls
-- them every frame and forwards only changed results to C++, and skips
-- everything below an element that is not visible.
local host, rt = ...

local ui = fox.ui
local elements = {}  -- node id -> live element with callbacks
local orphans = {}   -- roots mounted without a script
local updating_orphan
local loading = false -- a scene loads: only during_loading trees show

local Description = {}
local Element = {}
Element.__index = Element
Element.__name = "fox.UiElement"

-- Interaction flags (UiInteraction in Engine/UI/UiContext.h).
local CLICK, DRAG, HOVER, FOCUS, ADJUST = 1, 2, 4, 8, 16

local STATE_STYLES = { hover = true, focus = true, pressed = true, checked = true, disabled = true }
local EVENTS = {
    on_click = CLICK | FOCUS, on_drag = DRAG, on_release = DRAG, on_enter = HOVER, on_leave = HOVER,
    on_focus = FOCUS, on_blur = FOCUS, on_adjust = ADJUST | FOCUS, on_change = 0, on_submit = 0, on_cancel = 0,
}
-- Keys read while building; everything else is a style property.
local STRUCTURE = {
    id = true, ref = true, update_rate = true, focusable = true, layer = true, modal = true, on_update = true,
    draw = true, redraw = true, during_loading = true, items = true, key = true, render = true, children = true,
}

---------------------------------------------------------------------------
-- Descriptions

-- "file:line: " of the script that called the constructor, for errors found
-- when the tree is built.
local function call_site()
    for level = 4, 7 do
        local _, where = pcall(error, "", level)
        if where ~= "" and not where:find("fox/ui.lua", 1, true) then return where end
    end
    return ""
end

local function describe(kind, props, defaults)
    if type(props) == "string" then props = { props } end
    if props == nil then props = {} end
    if type(props) ~= "table" or getmetatable(props) == Description then
        error("fox.ui: expected a table of properties and children", 3)
    end
    local d = setmetatable({ kind = kind, props = props, defaults = defaults, where = call_site() }, Description)
    return d
end

local function is_description(value)
    return type(value) == "table" and getmetatable(value) == Description
end

---------------------------------------------------------------------------
-- Applying properties

local function set_style(el, state, key, value)
    local node = el.node
    if key == "background" then
        local gradient = type(value) == "table" and (value.angle or #value == 2)
        if el.gradients and el.gradients[state] then -- what the last gradient set
            host.unset(node, state, "background_end")
            host.unset(node, state, "gradient_angle")
            el.gradients[state] = nil
        end
        host.set(node, state, "background", gradient and value[1] or value)
        if gradient then
            host.set(node, state, "background_end", value[2])
            if value.angle then host.set(node, state, "gradient_angle", value.angle) end
            el.gradients = el.gradients or {}
            el.gradients[state] = true
        end
    elseif key == "border" then
        host.set(node, state, "border_width", value[1])
        host.set(node, state, "border_color", value[2])
    elseif key == "shadow" then
        host.set(node, state, "shadow_color", value[1])
        host.set(node, state, "shadow_blur", value[2])
        host.set(node, state, "shadow_x", value[3] or 0)
        host.set(node, state, "shadow_y", value[4] or 0)
    else
        host.set(node, state, key, value)
    end
end

local SHORTHANDS = {
    background = { "background", "background_end", "gradient_angle" },
    border = { "border_width", "border_color" },
    shadow = { "shadow_color", "shadow_blur", "shadow_x", "shadow_y" },
}

local function apply(el, key, value)
    local node = el.node
    if key == "text" then
        host.text(node, value == nil and "" or tostring(value))
    elseif key == "class" then
        host.classes(node, el.base_class and (el.base_class .. " " .. (value or "")) or value or "")
    elseif key == "visible" then
        value = value and true or false
        if el.visible ~= value then
            el.visible = value
            host.visible(node, value and not el.suspended and not el.veiled)
        end
    elseif STATE_STYLES[key] then
        if type(value) == "table" then
            for name, item in pairs(value) do set_style(el, key, name, item) end
        elseif key == "checked" or key == "disabled" then
            host.state(node, key, value and true or false)
        else
            error(string.format("fox.ui: %s expects a table of style properties", key), 0)
        end
    elseif value == nil then
        for _, name in ipairs(SHORTHANDS[key] or { key }) do host.unset(node, "base", name) end
    else
        set_style(el, "base", key, value)
    end
end

---------------------------------------------------------------------------
-- Building

local build

local function interaction_flags(el)
    local flags = 0
    for name in pairs(el.handlers) do flags = flags | EVENTS[name] end
    if el.kind == "input" then flags = flags | CLICK | FOCUS end
    if el.focusable == true then flags = flags | FOCUS end
    if el.focusable == false then flags = flags & ~FOCUS end
    return flags
end

-- Elements update() must visit are listed in their parent's `live`.
local function enliven(el)
    while el and not el.is_live do
        el.is_live = true
        local parent = el.parent
        if not parent then return end
        parent.live = parent.live or {}
        parent.live[#parent.live + 1] = el
        el = parent
    end
end

local function add_child(parent, description, index)
    if not is_description(description) then
        error(string.format("fox.ui: a child must be an element (ui.text, ui.row, ...), got %s", type(description)), 0)
    end
    return build(description, parent, index)
end

local building           -- innermost description, for error positions
local under_construction -- the element construct() is building, once it exists

-- Attaches the element to its parent first, so an error on the way leaves one tree
-- that construct() can remove.
build = function(d, parent, index)
    building = d
    local props = d.props
    local el = setmetatable({
        kind = d.kind, node = host.create(d.kind), parent = parent, root = nil, children = {}, visible = true,
        base_class = d.class, handlers = {},
    }, Element)
    el.root = parent and parent.root or el
    local node = el.node
    elements[node] = el
    under_construction = under_construction or el
    if parent then
        host.add(parent.node, node, index)
        parent.children[#parent.children + 1] = el
    end
    if d.class then host.classes(node, d.class) end
    if d.defaults then
        for key, value in pairs(d.defaults) do set_style(el, "base", key, value) end
    end

    local live, count = false, 0
    for key, value in pairs(props) do
        if type(key) == "number" then
            count = math.max(count, key) -- children, below; `condition and ui.text(...)` may leave holes
        elseif EVENTS[key] then
            if type(value) ~= "function" then error(string.format("fox.ui: %s expects a function", key), 0) end
            el.handlers[key] = value
        elseif STRUCTURE[key] then
            el[key == "key" and "key_of" or key] = value
        elseif type(value) == "function" then
            el.bindings = el.bindings or {}
            if key == "visible" then
                el.visible_of = value
            else
                el.bindings[#el.bindings + 1] = { key, value }
            end
            live = true
        elseif type(key) ~= "string" then
            error("fox.ui: property names are strings", 0)
        else
            apply(el, key, value)
        end
    end
    if el.update_rate then
        el.period, el.next_update = 1 / el.update_rate, -math.huge
    end
    local flags = interaction_flags(el)
    if flags ~= 0 then host.interaction(node, flags) end

    if d.kind == "text" and type(props[1]) == "string" then
        host.text(node, props[1])
    elseif not d.reconcile then
        for i = 1, count do
            if props[i] then add_child(el, props[i]) end
        end
        for _, child in ipairs(props.children or {}) do add_child(el, child) end
    end
    el.reconcile = d.reconcile
    if el.draw then
        local root = el.root
        root.canvases = root.canvases or {}
        root.canvases[#root.canvases + 1] = el
        el.dirty = true
        if type(el.redraw) == "number" then
            el.draw_period, el.next_draw = 1 / el.redraw, -math.huge
        end
    end
    if live or el.on_update or el.reconcile then enliven(el) end
    if el.ref then el.ref(el) end
    building = d
    return el
end

local function unregister(el)
    elements[el.node] = nil
    el.removed = true
    for _, child in ipairs(el.children) do unregister(child) end
end

local function drop(list, item)
    if not list then return end
    for i, value in ipairs(list) do
        if value == item then
            table.remove(list, i)
            return
        end
    end
end

---------------------------------------------------------------------------
-- Elements

local function require_live(el)
    if el.removed then error("fox.ui: the element was removed", 3) end
end

function Element:set(key, value)
    require_live(self)
    if type(value) == "function" then
        error("fox.ui: set takes a value; bindings belong in the description", 2)
    end
    apply(self, key, value)
end

function Element:remove()
    if self.removed then return end
    if self.parent then
        drop(self.parent.children, self)
        drop(self.parent.live, self)
    else
        drop(orphans, self)
        if self.owner then drop(rawget(self.owner, "_ui"), self) end
    end
    unregister(self)
    host.remove(self.node)
end

-- Builds a description in one piece: an error removes what was built of it and
-- names the line of the constructor.
local function construct(description, parent, index)
    local outer, outer_building = under_construction, building -- a ref callback may add elements
    under_construction, building = nil, nil
    local ok, result = pcall(add_child, parent, description, index)
    local unfinished, at = under_construction, building
    under_construction, building = outer, outer_building
    if ok then return result end
    if unfinished then unfinished:remove() end
    if at and type(result) == "string" and result:sub(1, 7) == "fox.ui:" then result = at.where .. result end
    error(result, 0)
end

function Element:find(id)
    for _, child in ipairs(self.children) do
        if child.id == id then return child end
        local found = child:find(id)
        if found then return found end
    end
    return nil
end

function Element:add(description)
    require_live(self)
    return construct(description, self)
end

function Element:rect()
    return host.rect(self.node)
end

function Element:focus()
    require_live(self)
    host.focus((self.focus_target or self).node)
end

function Element:click()
    require_live(self)
    if self.handlers.on_click then self.handlers.on_click(self) end
end

function Element:scroll_to(offset)
    host.scroll(self.node, offset)
end

function Element:invalidate()
    self.dirty = true
end

function Element:is_visible()
    return not self.removed and host.is_visible(self.node)
end

---------------------------------------------------------------------------
-- Frame

-- Every callback may remove the element.
local function update(el, now, dt)
    if el.removed then return end
    local visible_of = el.visible_of
    if visible_of then
        local value = visible_of(el)
        if el.removed then return end
        apply(el, "visible", value)
    end
    if not el.visible then return end
    if el.period then
        if now < el.next_update then return end
        el.next_update = now + el.period
    end
    local bindings = el.bindings
    if bindings then
        for i = 1, #bindings do
            local binding = bindings[i]
            local value = binding[2](el)
            if el.removed then return end
            if value ~= binding[3] or not binding.ran then
                binding[3], binding.ran = value, true
                apply(el, binding[1], value)
            end
        end
    end
    if el.on_update then
        el.on_update(el, dt)
        if el.removed then return end
    end
    if el.reconcile then el.reconcile(el) end
    local live = el.live
    if live then
        local i = 1
        while i <= #live do
            local child = live[i]
            update(child, now, dt)
            if live[i] == child then i = i + 1 end -- a callback may have removed it
        end
    end
end

local function draw_canvases(root, now)
    local canvases = root.canvases
    if not canvases then return end
    local i = 1
    while i <= #canvases do
        local el = canvases[i]
        if el.removed then
            table.remove(canvases, i)
        else
            i = i + 1
            if host.is_visible(el.node) then
                local _, _, width, height = host.rect(el.node)
                local resized = width ~= el.drawn_width or height ~= el.drawn_height
                local due = el.dirty or resized
                if el.draw_period then
                    due = due or now >= el.next_draw
                elseif el.redraw ~= "manual" then
                    due = true
                end
                if due and width > 0 and height > 0 then
                    el.dirty, el.drawn_width, el.drawn_height = false, width, height
                    if el.draw_period then el.next_draw = now + el.draw_period end
                    el.draw(host.canvas(el.node), width, height, el)
                end
            end
        end
    end
end

function rt.ui_mount(owner, description)
    if not is_description(description) then
        error("fox.ui: expected an element (ui.screen, ui.row, ...)", 3)
    end
    local el = construct(description)
    el.owner = owner
    el.veiled = loading and not el.during_loading
    local list = orphans
    if owner then
        list = rawget(owner, "_ui")
        if not list then
            list = {}
            rawset(owner, "_ui", list)
        end
        el.suspended = not host.own(owner)
    end
    list[#list + 1] = el
    host.add_root(el.node, el.layer or 0, el.modal and true or false)
    if el.veiled or el.suspended then
        host.visible(el.node, false)
    else
        update(el, fox.time.real_time, 0) -- the first frame shows bound values
    end
    return el
end

function rt.ui_destroy(owner)
    local list = rawget(owner, "_ui")
    while list and #list > 0 do list[#list]:remove() end
end

-- Replaces the trees of on_ui; those of mount_ui are the script's own to manage.
function rt.ui_build(owner)
    local mounted = rawget(owner, "_ui")
    for i = mounted and #mounted or 0, 1, -1 do
        if mounted[i].from_on_ui then mounted[i]:remove() end
    end
    local on_ui = owner.on_ui
    if not on_ui then return end
    local trees = on_ui(owner)
    if trees == nil then return end
    if is_description(trees) then trees = { trees } end
    for _, tree in ipairs(trees) do rt.ui_mount(owner, tree).from_on_ui = true end
end

function rt.ui_show(owner, shown)
    for _, root in ipairs(rawget(owner, "_ui") or {}) do
        root.suspended = not shown
        host.visible(root.node, shown and root.visible and not root.veiled)
    end
end

-- C++: a scene load began or ended. Only during_loading trees show in between.
function rt.ui_loading(on)
    loading = on
    for _, root in pairs(elements) do
        if not root.parent then
            root.veiled = on and not root.during_loading
            host.visible(root.node, root.visible and not root.suspended and not root.veiled)
        end
    end
end

local function each_root(owner, fn, ...)
    local list = owner and rawget(owner, "_ui") or not owner and orphans
    if not list then return end
    local i = 1
    while i <= #list do
        local root = list[i]
        if not owner then updating_orphan = root end
        if not (loading and root.veiled) then fn(root, ...) end
        if list[i] == root then i = i + 1 end
    end
end

function rt.ui_update(owner, dt)
    each_root(owner, update, fox.time.real_time, dt)
end

function rt.ui_draw(owner)
    each_root(owner, draw_canvases, fox.time.real_time)
end

-- C++: the tree without a script whose binding just raised.
function rt.ui_drop_failed()
    if updating_orphan then updating_orphan:remove() end
    updating_orphan = nil
end

function rt.ui_owner(node)
    local el = elements[node]
    return el and el.root.owner
end

function rt.ui_event(node, name, x, y)
    local el = elements[node]
    local handler = el and el.handlers[name]
    if not handler then return end
    if name == "on_drag" then
        handler(el, x, y)
    elseif name == "on_adjust" then
        handler(el, math.tointeger(x) or 0)
    elseif name == "on_change" or name == "on_submit" then
        handler(el, host.get_text(node))
    else
        handler(el)
    end
end

---------------------------------------------------------------------------
-- Themes and styles

function ui.theme(tokens)
    for name, value in pairs(tokens) do host.token(name, value) end
end

function ui.styles(classes)
    for name, style in pairs(classes) do
        local rules = { base = {} }
        local function put(state, key, value)
            local target = rules[state]
            if key == "background" and type(value) == "table" and (value.angle or #value == 2) then
                target.background, target.background_end, target.gradient_angle = value[1], value[2], value.angle
            elseif key == "border" then
                target.border_width, target.border_color = value[1], value[2]
            elseif key == "shadow" then
                target.shadow_color, target.shadow_blur = value[1], value[2]
                target.shadow_x, target.shadow_y = value[3] or 0, value[4] or 0
            else
                target[key] = value
            end
        end
        for key, value in pairs(style) do
            if STATE_STYLES[key] then
                rules[key] = {}
                for name_, item in pairs(value) do put(key, name_, item) end
            else
                put("base", key, value)
            end
        end
        host.define(name, rules)
    end
end

---------------------------------------------------------------------------
-- Containers and leaves

local function container(defaults, class)
    return function(props)
        local d = describe("box", props, defaults)
        d.class = class
        return d
    end
end

ui.box = container(nil)
ui.col = container({ direction = "column" })
ui.row = container({ direction = "row", align = "center" })
ui.stack = container({ direction = "stack" })
ui.screen = container({ direction = "stack", width = "100%", height = "100%" })
ui.scroll = container({ direction = "column", overflow = "scroll", grow = 1, shrink = 1 })
ui.divider = container(nil, "divider")

function ui.text(props)
    local d = describe("text", props)
    return d
end

for name, code in pairs({
    play = 0xE037, pause = 0xE034, stop = 0xE047, close = 0xE5CD, check = 0xE5CA, add = 0xE145, remove = 0xE15B,
    settings = 0xE8B8, tune = 0xE429, refresh = 0xE5D5, save = 0xE161, delete = 0xE872, search = 0xE8B6,
    chevron_left = 0xE5CB, chevron_right = 0xE5CC, expand_more = 0xE5CF, expand_less = 0xE5CE,
    arrow_back = 0xE5C4, arrow_forward = 0xE5C8, arrow_up = 0xE5D8, arrow_down = 0xE5DB,
    arrow_drop_up = 0xE5C7, arrow_drop_down = 0xE5C5, arrow_left = 0xE5DE, arrow_right = 0xE5DF, unfold_more = 0xE5D7, menu = 0xE5D2, home = 0xE88A, power = 0xE8AC,
    info = 0xE88E, warning = 0xE002, error = 0xE000, flag = 0xE153, timer = 0xE425, speed = 0xE9E4,
    car = 0xE531, trophy = 0xEA23, map = 0xE55B, place = 0xE55F, image = 0xE3F4, videocam = 0xE04B,
    keyboard = 0xE312, gamepad = 0xE30F, mouse = 0xE323, volume = 0xE050, mute = 0xE04F,
    visibility = 0xE8F4, visibility_off = 0xE8F5, star = 0xE838, person = 0xE7FD, group = 0xE7EF,
    lock = 0xE897, sun = 0xE430, moon = 0xE3A9, bulb = 0xE0F0, chart = 0xE6E1, timeline = 0xE922,
    layers = 0xE53B, gauge = 0xE9E4, monitor = 0xE30C, list = 0xE896, bolt = 0xEA0B, build = 0xE869,
}) do
    ui.icons[name] = utf8.char(code)
end

function ui.icon(props)
    local d = describe("text", props, { font = "icons", font_size = 22 })
    local name = d.props[1]
    local rest = {}
    for key, value in pairs(d.props) do
        if key ~= 1 then rest[key] = value end
    end
    if type(name) == "string" then rest[1] = ui.icons[name] end
    d.props = rest
    return d
end

function ui.image(props)
    local d = describe("box", props)
    local path = d.props[1]
    if type(path) == "string" then
        local rest = {}
        for key, value in pairs(d.props) do
            if key ~= 1 then rest[key] = value end
        end
        rest.image = path
        d.props = rest
    end
    return d
end

function ui.canvas(props)
    local d = describe("canvas", props)
    if type(d.props.draw) ~= "function" then error("fox.ui.canvas needs draw = function(canvas, width, height)", 2) end
    return d
end

function ui.spacer(size)
    local d = describe("box", {}, size and { width = size, height = size } or { grow = 1 })
    return d
end

---------------------------------------------------------------------------
-- Lists

-- Matches the children to the items by key: rows that left are removed, new
-- ones built, and the others keep their element and move.
local function reconcile_each(el)
    local items = el.items
    if type(items) == "function" then
        items = items(el)
        if el.removed then return end
    end
    items = items or {}
    local rows, order = el.rows or {}, el.order or {} -- order mirrors the nodes' order
    el.rows, el.order = rows, order
    el.generation = (el.generation or 0) + 1
    local generation, key_of = el.generation, el.key_of

    local keys = {}
    for i, item in ipairs(items) do
        local key = key_of and key_of(item, i) or i
        local row = rows[key]
        if not row then
            row = { key = key }
            rows[key] = row
        elseif row.generation == generation then
            error(string.format("fox.ui.each: two items have the key %s", tostring(key)), 0)
        end
        row.item, row.index, row.generation = item, i, generation
        keys[i] = key
    end
    for i = #order, 1, -1 do
        local row = order[i]
        if row.generation ~= generation then
            table.remove(order, i)
            rows[row.key] = nil
            row.element:remove()
        end
    end
    for i, key in ipairs(keys) do
        local row = rows[key]
        if not row.element then
            local description = el.render(row)
            if el.removed then return end
            row.element = construct(description, el, i - 1)
            table.insert(order, i, row)
        elseif order[i] ~= row then
            drop(order, row)
            table.insert(order, i, row)
            host.move(row.element.node, i - 1)
        end
    end
end

function ui.each(props)
    local d = describe("box", props)
    if type(d.props.render) ~= "function" then error("fox.ui.each needs render = function(row)", 2) end
    d.reconcile = reconcile_each
    return d
end

local NOTHING = {}

local function reconcile_dynamic(el)
    local key = el.key_of(el)
    local current = key == nil and NOTHING or key
    if el.removed or current == el.current then return end
    el.current = current
    if el.content then
        el.content:remove()
        el.content = nil
    end
    local description = el.render(key)
    if description and not el.removed then el.content = construct(description, el) end
end

function ui.dynamic(props)
    local d = describe("box", props)
    if type(d.props.render) ~= "function" or type(d.props.key) ~= "function" then
        error("fox.ui.dynamic needs key = function() and render = function(key)", 2)
    end
    d.reconcile = reconcile_dynamic
    return d
end

---------------------------------------------------------------------------
-- Widgets: compositions of the elements above, styled by classes

-- Splits a widget's own keys from the ones its outer element takes.
local function split(props, own)
    local mine, outer = {}, {}
    for key, value in pairs(props or {}) do
        if own[key] then mine[key] = value else outer[key] = value end
    end
    return mine, outer
end

-- The widget's value: bind = { table, key }, a function, or kept by the widget.
local function value_source(props, fallback)
    local on_change = props.on_change
    if props.bind then
        local target, key = props.bind[1], props.bind[2]
        return function() return target[key] end, function(value)
            target[key] = value
            if on_change then on_change(value) end
        end
    end
    if type(props.value) == "function" then
        return props.value, function(value) if on_change then on_change(value) end end
    end
    local current = props.value
    if current == nil then current = fallback end
    return function() return current end, function(value)
        current = value
        if on_change then on_change(value) end
    end
end

local function with_class(outer, class)
    if type(outer.class) == "function" then
        local own = outer.class
        outer.class = function(el) return class .. " " .. (own(el) or "") end
    else
        outer.class = outer.class and (class .. " " .. outer.class) or class
    end
    return outer
end

local function append(list, ...)
    for _, item in ipairs({ ... }) do list[#list + 1] = item end
    return list
end

-- Label (and hint) column shared by the setting rows.
local function label_of(props)
    return ui.col { grow = 1, gap = 2, shrink = props.hint and 1 or 0, -- the control gives way before the label
        ui.text { class = "field_label", text = props.label or "" },
        props.hint and ui.text { class = "field_hint", text = props.hint, text_wrap = true },
    }
end

function ui.button(props)
    if type(props) == "string" then props = { text = props } end
    local mine, outer = split(props, { text = true, icon = true })
    with_class(outer, "button")
    if #outer == 0 then
        if mine.icon then append(outer, ui.icon { mine.icon, class = "button_icon" }) end
        if mine.text then append(outer, ui.text { text = mine.text }) end
    end
    return ui.row(outer)
end

function ui.toggle(props)
    local mine, outer = split(props, { label = true, hint = true, value = true, bind = true, on_change = true })
    local get, set = value_source(mine, false)
    local function checked() return get() and true or false end
    outer.on_click = function() set(not checked()) end
    outer.on_adjust = function(_, direction) if checked() ~= (direction > 0) then set(direction > 0) end end
    append(with_class(outer, "field"), label_of(mine),
        ui.row { class = "switch",
            ui.text { "Off", class = "switch_cell", checked = function() return not checked() end },
            ui.text { "On", class = "switch_cell", checked = checked },
        })
    return ui.row(outer)
end

-- The arrow at either side of a slider or a select.
local function arrow(icon, disabled, on_click)
    return ui.row { class = "stepper_arrow", focusable = false, disabled = disabled, on_click = on_click, ui.icon { icon } }
end

local function format_value(format, value)
    if type(format) == "function" then return format(value) end
    return string.format(format, value)
end

function ui.slider(props)
    local mine, outer = split(props, { label = true, hint = true, value = true, bind = true, on_change = true,
                                       min = true, max = true, step = true, format = true })
    local min, max = mine.min or 0, mine.max or 1
    local step = mine.step or (max - min) / 100
    local integer = math.type(min) == "integer" and math.type(step) == "integer"
    local format = mine.format or (integer and "%d" or "%.2f")
    local get, set = value_source(mine, min)
    local function put(value)
        value = min + math.floor((value - min) / step + 0.5) * step
        value = math.max(min, math.min(max, value))
        if integer then value = math.tointeger(value) or math.floor(value) end
        if value ~= get() then set(value) end
    end
    local function share() return max > min and math.max(0, math.min(1, (get() - min) / (max - min))) or 0 end
    local function percent() return string.format("%.2f%%", share() * 100) end
    outer.on_adjust = function(_, direction) put(get() + direction * step) end
    append(with_class(outer, "field"), label_of(mine),
        ui.row { class = "slider",
            arrow("chevron_left", function() return get() <= min end, function() put(get() - step) end),
            ui.row { height = "100%", grow = 1, on_drag = function(_, x) put(min + x * (max - min)) end,
                ui.stack { class = "slider_track", grow = 1,
                    ui.box { class = "slider_fill", width = percent },
                },
            },
            arrow("chevron_right", function() return get() >= max end, function() put(get() + step) end),
        },
        ui.text { class = "field_value", text = function() return format_value(format, get()) end })
    return ui.row(outer)
end

function ui.select(props)
    local mine, outer = split(props, { label = true, hint = true, value = true, bind = true, on_change = true,
                                       options = true })
    local options = mine.options or {}
    local get, set = value_source(mine)
    local function option_value(option)
        if type(option) == "table" then return option.value end
        return option
    end
    local function index()
        local value = get()
        for i, option in ipairs(options) do
            if option_value(option) == value then return i end
        end
        return 0
    end
    local function move(direction)
        if #options == 0 then return end
        local at = index()
        local to = at == 0 and 1 or (at - 1 + direction) % #options + 1
        if to ~= at then set(option_value(options[to])) end
    end
    outer.on_adjust = function(_, direction) move(direction) end
    append(with_class(outer, "field"), label_of(mine),
        ui.row { class = "stepper",
            arrow("chevron_left", false, function() move(-1) end),
            ui.text { class = "stepper_value", grow = 1, text = function()
                local option = options[index()]
                if type(option) == "table" then return option.label or tostring(option.value) end
                return option == nil and "-" or tostring(option)
            end },
            arrow("chevron_right", false, function() move(1) end),
        })
    return ui.row(outer)
end

function ui.tabs(props)
    local mine, outer = split(props, { tabs = true, value = true, bind = true, on_change = true })
    local list = mine.tabs or {}
    local get, set = value_source(mine, list[1] and list[1].id)
    with_class(outer, "tabs")
    for _, tab in ipairs(list) do
        append(outer, ui.row { class = "tab", checked = function() return get() == tab.id end,
            on_click = function() if get() ~= tab.id then set(tab.id) end end,
            tab.icon and ui.icon { tab.icon, class = "button_icon" } or false,
            ui.text { text = tab.label or tostring(tab.id) },
        })
    end
    return ui.row(outer)
end

function ui.progress(props)
    local mine, outer = split(props, { value = true, fill = true })
    local value = mine.value or 0
    local function percent(v) return string.format("%.2f%%", math.max(0, math.min(1, v)) * 100) end
    append(with_class(outer, "progress"), ui.box { class = "progress_fill", height = "100%", background = mine.fill,
        width = type(value) == "function" and function() return percent(value()) end or percent(value) })
    return ui.stack(outer)
end

-- The outer box is the element callers hold; the field inside takes the focus and
-- the typing, and answers for it.
function ui.input(props)
    local mine, outer = split(props, { placeholder = true, value = true, bind = true, on_change = true,
                                       on_submit = true, on_focus = true, on_blur = true, focusable = true })
    local get, set = value_source(mine, "")
    local function shown() return tostring(get() or "") end
    local function forward(handler) return handler and function(el) handler(el.parent) end or nil end
    append(with_class(outer, "input"),
        ui.text { class = "input_placeholder", text = mine.placeholder or "", anchor = "left",
            visible = function() return shown() == "" end },
        (function()
            local d = describe("input", {
                width = "100%", height = "100%", text = shown, focusable = mine.focusable,
                ref = function(el) el.parent.focus_target = el end,
                on_focus = forward(mine.on_focus), on_blur = forward(mine.on_blur),
                on_change = function(el, text)
                    set(text)
                    -- The owner may have refused or changed it.
                    if not el.removed then host.text(el.node, shown()) end
                end,
                on_submit = mine.on_submit and function(_, text) mine.on_submit(text) end or nil,
            })
            return d
        end)())
    return ui.stack(outer)
end

---------------------------------------------------------------------------
-- Mounting and lookup

function ui.mount(description)
    return rt.ui_mount(nil, description)
end

local function every_root()
    local roots = {}
    for _, el in pairs(elements) do
        if not el.parent then roots[#roots + 1] = el end
    end
    table.sort(roots, function(a, b) return (a.layer or 0) > (b.layer or 0) end)
    return roots
end

function ui.find(id)
    for _, root in ipairs(every_root()) do
        if root.id == id then return root end
        local found = root:find(id)
        if found then return found end
    end
    return nil
end

function ui.dump()
    local lines = {}
    local function walk(el, depth)
        if not host.is_visible(el.node) then return end
        local x, y, w, h = host.rect(el.node)
        local text = host.get_text(el.node)
        lines[#lines + 1] = string.format("%s%s%s%s  [%.0f, %.0f, %.0f x %.0f]%s", string.rep("  ", depth), el.kind,
            el.id and ("#" .. el.id) or "", el.base_class and ("." .. el.base_class) or "", x, y, w, h,
            text ~= "" and string.format(" %q", text) or "")
        for _, child in ipairs(el.children) do walk(child, depth + 1) end
    end
    for _, root in ipairs(every_root()) do walk(root, 0) end
    return table.concat(lines, "\n")
end

---------------------------------------------------------------------------
-- Built-in look

ui.theme {
    text = "#eef0f3", text_dim = "#9ca1ab", accent = "#eef0f3", on_accent = "#101114",
    panel = "#0a0b0dc4", panel_strong = "#0d0e11f4", line = "#ffffff1c", control = "#ffffff12",
    control_hover = "#ffffff24", danger = "#d8303a", warning = "#f2c230", success = "#2fbf4f",
    backdrop = "#000000a0", radius = 0,
    font_body = "default", font_heading = "semibold", font_numbers = "semibold",
}

ui.styles {
    panel = { background = "$panel", radius = "$radius", padding = 16 },
    title = { font = "$font_heading", font_size = 30, color = "$text" },
    heading = { font = "$font_heading", font_size = 22, color = "$text" },
    caption = { font = "$font_body", font_size = 16, color = "$text_dim" },
    divider = { height = 1, background = "$line" },

    button = {
        height = 42, padding = { 0, 18 }, gap = 10, radius = "$radius", background = "$control", color = "$text",
        font = "$font_body", font_size = 18, justify = "center",
        hover = { background = "$control_hover" },
        focus = { background = "$control_hover", border = { 1, "$text" } },
        pressed = { background = "$text/0.3" },
        disabled = { opacity = 0.35 },
    },
    button_icon = { font_size = 20 },
    primary = {
        background = "$accent", color = "$on_accent", font = "$font_heading",
        hover = { background = "white" }, focus = { background = "white", border = { 2, "$text_dim" } },
        pressed = { background = "$accent/0.7" },
    },
    danger = { hover = { background = "$danger" }, focus = { background = "$danger", border = { 1, "$text" } } },
    ghost = { background = "transparent" },

    -- Setting rows: label, control, value.
    field = {
        min_height = 42, padding = { 5, 14 }, gap = 16, border = { 0, "$text" },
        hover = { background = "$control/0.6" },
        focus = { background = "$control", border = { 1, "$text/0.7" } },
        disabled = { opacity = 0.35 },
    },
    field_label = { font_size = 18, color = "$text" },
    field_hint = { font_size = 14, color = "$text_dim", font = "regular" },
    field_value = { width = 66, text_align = "right", tabular = true, color = "$text", font = "$font_numbers", font_size = 18 },

    switch = { gap = 1 },
    switch_cell = { width = 52, line_height = 1.4, text_align = "center", font_size = 16, color = "$text_dim",
                    background = "$control", checked = { background = "$accent", color = "$on_accent" } },

    slider = { width = 260, min_width = 120, shrink = 1, height = 30, gap = 4 },
    slider_track = { height = 10, background = "$control_hover" },
    slider_fill = { height = 10, background = "$accent" },

    stepper = { width = 260, height = 30, background = "$control" },
    stepper_arrow = { width = 32, height = 30, justify = "center", color = "$text_dim",
                      hover = { background = "$control_hover", color = "$text" }, disabled = { opacity = 0.35 } },
    stepper_value = { text_align = "center", ellipsis = true, font_size = 17 },

    tabs = { gap = 1 },
    tab = {
        height = 38, padding = { 0, 18 }, gap = 8, color = "$text_dim", font_size = 18, border = { 0, "$text" },
        hover = { background = "$control", color = "$text" },
        focus = { border = { 1, "$text/0.7" }, color = "$text" },
        checked = { background = "$control_hover", color = "$text" },
    },

    progress = { height = 4, background = "$control_hover", overflow = "hidden" },
    progress_fill = { background = "$accent" },

    input = { height = 36, padding = { 0, 12 }, background = "$control", font_size = 18 },
    input_placeholder = { color = "$text_dim" },
}
