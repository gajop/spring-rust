-- This file is part of the Spring engine (GPL v2 or later), see LICENSE.html
-- Read by the module through VFS ReadLuaTable: each read runs this file, and its include, once.
Spring.Echo("[ScopedSdkProof] definition ran")
local part = VFS.Include("WasmMenu/definition_part.lua")
return {name = "scoped", part = part.value}
