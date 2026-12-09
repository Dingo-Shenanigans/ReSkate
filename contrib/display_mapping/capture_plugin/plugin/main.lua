-- Draws the display mapping's grid into the world's picture, one set at a time, for capture.py to read back off the
-- screen (contrib/display_mapping/README.md). The sets: 1 to 61 the 27^3 grid, then the greys 902 to 998 (every 8th:
-- 2^((set - 950) / 4), from 1/4096 to 4096 in steps of two stops).
--   dmgrid <set>   draw that set
--   dmgrid next    the next set in that order (the first when none is up)
--   dmgrid off     nothing drawn, the HUD back
local order = {}
for set = 1, 61 do order[#order + 1] = set end
for set = 902, 998, 8 do order[#order + 1] = set end
local at = 0 -- the set up: its place in `order`, 0 for none

local function say(text)
    reskate.log(text)
    reskate.console.print(text)
end

local function show(place)
    if place == 0 then
        reskate.world.shader(nil)
        reskate.hud.hide(false)
        at = 0
        say("display grid off")
        return
    end
    local set = order[place]
    local ok, why = reskate.world.shader("shaders/grid.hlsl", {values = {set}, depth = false})
    if not ok then
        say("display grid: set " .. set .. " is not drawn: " .. tostring(why))
        return
    end
    -- The game's HUD would cover blocks; the ReSkate overlay and the console must be closed by hand before capturing.
    reskate.hud.hide(true)
    at = place
    say("display grid: set " .. set .. " is up")
end

reskate.console.command("dmgrid", "Draw the display mapping's grid: a set (1-61, 902-998 every 8th), next or off", function(args)
    local word = args[1]
    if word == "off" then return show(0) end
    if word == "next" then
        if at >= #order then return say("display grid: set " .. order[#order] .. " was the last") end
        return show(at + 1)
    end
    local set = tonumber(word)
    for place, s in order do
        if s == set then return show(place) end
    end
    say("dmgrid <set>|next|off: a set is 1 to 61, or 902 to 998 every 8th")
end, {{name = "next", help = "the next set"}, {name = "off", help = "nothing drawn"}})

reskate.on("unload", function()
    reskate.hud.hide(false)
end)
