-- This file is part of the Spring engine (GPL v2 or later), see LICENSE.html
function gadget:GetInfo()
	return {name = 'Visibility query fixture', layer = 0, enabled = true}
end
if not gadgetHandler:IsSyncedCode() then return end
function gadget:Initialize()
	for i = 0, 319 do
		local x = i == 0 and Game.mapSizeX/2 or (.1 + (i%18)/22) * Game.mapSizeX
		local z = i == 0 and Game.mapSizeZ/2 or (.1 + math.floor(i/18)/22) * Game.mapSizeZ
		local unit = assert(Spring.CreateUnit('native_api_test_unit', x, 0, z, 0, 0))
		Spring.MoveCtrl.Enable(unit)
		Spring.MoveCtrl.SetPosition(unit, x, 0, z)
		Spring.SetUnitSensorRadius(unit, 'los', 500)
		Spring.SetUnitSensorRadius(unit, 'airLos', 3000)
		assert(Spring.CreateFeature('native_api_test_feature', x+20, 0, z+20))
	end
	-- Around the level camera of checks.lua, high above the ground: a ship and a shot each way.
	for _,way in ipairs({{600,0},{-600,0},{0,600},{0,-600}}) do
		local x, z = Game.mapSizeX/2 + way[1], Game.mapSizeZ/2 + way[2]
		local unit = assert(Spring.CreateUnit('native_api_test_unit', x, 0, z, 0, 0))
		Spring.MoveCtrl.Enable(unit)
		Spring.MoveCtrl.SetPosition(unit, x, 3000, z)
		local shot = assert(Spring.SpawnProjectile(WeaponDefNames.noweapon.id,
			{pos={x,3040,z}, speed={.01,0,0}, gravity=0, ttl=100000}))
		Spring.SetProjectileAlwaysVisible(shot, true)
	end
	-- Just outside the sides of its view, near enough for a big shot's draw radius to reach in.
	for i,way in ipairs({{385,390},{-385,390},{385,-390},{-385,-390}}) do
		local shot = assert(Spring.SpawnProjectile(WeaponDefNames.big.id,
			{pos={Game.mapSizeX/2+way[1],3000,Game.mapSizeZ/2+way[2]}, speed={.01,0,0}, gravity=0, ttl=100000}))
		Spring.SetProjectileAlwaysVisible(shot, true)
		Spring.SetGameRulesParam('visibility_edge_shot'..i, shot, {public=true})
	end
	-- At the edge of the map, which the units see only in the air, a shell of another side.
	-- On larger maps the edge is beyond their air sight.
	if Game.mapSizeX <= 8192 then
		local shell = assert(Spring.SpawnProjectile(WeaponDefNames.noweapon.id,
			{pos={Game.mapSizeX-60,200,Game.mapSizeZ/2}, speed={.01,0,0}, gravity=0, ttl=100000, team=Spring.GetGaiaTeamID()}))
		Spring.SetGameRulesParam('visibility_far_shell', shell, {public=true})
	end
	Spring.SetGameRulesParam('visibility_ready', 1, {public=true})
end
