-- This file is part of the Spring engine (GPL v2 or later), see LICENSE.html

local frames = 0

function Initialize()
	Spring.Echo("[RmlUiMenuTransitionGame] game LuaUI initialized")
end

-- Back after 30 updates once the simulation has run ten frames: a fast machine draws 30 frames
-- before the second simulation frame, and a game's modules may wait for their first frames.
function Update()
	frames = frames + 1
	if frames >= 30 and Spring.GetGameFrame() >= 10 then
		frames = -math.huge
		Spring.Echo("[RmlUiMenuTransitionGame] returning to menu")
		Spring.Reload("")
	end
end
