-- This file is part of the Spring engine (GPL v2 or later), see LICENSE.html
local stage, draws, failed, started = 1, 0, false, false
local function signature(ids)
	table.sort(ids)
	return table.concat(ids, ',')
end
local function check()
	local w,h = Spring.GetViewGeometry()
	local queries = {
		function() return Spring.GetVisibleUnits(-1, 0, true) end,
		function() return Spring.GetVisibleUnits(-1, 0, false) end,
		function() return Spring.GetVisibleUnits(-2, 0, true) end,
		function() return Spring.GetVisibleFeatures(-1, 0, true, true) end,
		function() return Spring.GetUnitsInScreenRectangle(0, 0, w, h, -1) end,
		function() return Spring.GetFeaturesInScreenRectangle(0, 0, w, h) end,
		function() return Spring.GetVisibleProjectiles(-1, true, true, true) end,
	}
	if stage == 3 then
		-- A level camera has no ground in view, only what flies.
		queries = {queries[1], queries[7]}
	end
	local nonempty = 0
	for _,query in ipairs(queries) do
		local reference
		for _,mode in ipairs({1, 2, 0}) do
			Spring.SetConfigInt('SparseMapVisibilityQuery', mode, true)
			local ids = query() or {}
			local actual = signature(ids)
			if reference then assert(actual == reference, 'query strategies returned different IDs') end
			reference = actual
			if #ids > 0 then nonempty = nonempty+1 end
		end
	end
	assert(nonempty >= (stage == 3 and 6 or 12), 'visibility comparisons were vacuous')
	local shots, edge = {}, 0
	for _,id in ipairs(Spring.GetVisibleProjectiles(-1, true, true, true) or {}) do
		shots[id] = true
		assert(Spring.GetProjectilePosition(id), 'a listed shot cannot be looked up')
	end
	assert(stage == 1 or next(shots), 'no shot in view')
	if stage == 2 and Spring.GetGameRulesParam('visibility_far_shell') then
		local x, z = Game.mapSizeX-60, Game.mapSizeZ/2
		assert(Spring.IsPosInAirLos(x, 200, z) and not Spring.IsPosInLos(x, 200, z), 'the far shell is not in air sight only')
		assert(shots[Spring.GetGameRulesParam('visibility_far_shell')], 'a shell in air sight only')
	end
	for i = 1,4 do
		if shots[Spring.GetGameRulesParam('visibility_edge_shot'..i)] then edge = edge+1 end
	end
	assert(stage ~= 3 or edge == 2, 'shots at the edge of the view: '..edge..' of the 2 ahead')
end
local function camera()
	draws = 0
	if stage == 3 then
		Spring.SetCameraState({name='free',mode=4,px=Game.mapSizeX/2,py=3000,pz=Game.mapSizeZ/2,
			rx=0,ry=math.pi,rz=0,fov=45},0)
		return
	end
	local dist = stage == 1 and 1500 or math.min(50000, Game.mapSizeX * 1.5)
	Spring.SetCameraState({name='spring',mode=2,px=Game.mapSizeX/2,py=0,pz=Game.mapSizeZ/2,
		dist=dist,rx=math.acos(-math.sin(math.rad(75))),ry=math.pi,fov=45},0)
end
function Update()
	if started or Spring.GetGameFrame() < 5 or Spring.GetGameRulesParam('visibility_ready') ~= 1 then return end
	started = true
	for _,id in ipairs(Spring.GetAllUnits()) do Spring.SetUnitEngineDrawMask(id, 0) end
	Spring.SendCommands('pause 1', 'maxviewrange 65536', 'shadows 0', 'mapborder 0')
	Spring.SetDrawGround(false)
	camera()
end
function DrawScreen()
	if not started or failed then return end
	draws = draws+1
	if draws < 5 then return end
	local ok,err = pcall(check)
	if not ok then
		failed = true
		Spring.Echo('VISIBLE_OBJECT_QUERIES_FAIL '..tostring(err))
		Spring.SendCommands('quitforce')
		return
	end
	if stage < 3 then stage=stage+1;camera();return end
	Spring.Echo('VISIBLE_OBJECT_QUERIES_PASS')
	failed=true
	Spring.SendCommands('quitforce')
end
