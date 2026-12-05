/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Rendering/Env/Particles/ProjectileDrawSnapshot.h"

#include <typeindex>
#include <type_traits>
#include <unordered_map>

#include "Rendering/Env/Particles/Classes/BitmapMuzzleFlame.h"
#include "Rendering/Env/Particles/Classes/BubbleProjectile.h"
#include "Rendering/Env/Particles/Classes/DirtProjectile.h"
#include "Rendering/Env/Particles/Classes/ExploSpikeProjectile.h"
#include "Rendering/Env/Particles/Classes/GeoSquareProjectile.h"
#include "Rendering/Env/Particles/Classes/GeoThermSmokeProjectile.h"
#include "Rendering/Env/Particles/Classes/HeatCloudProjectile.h"
#include "Rendering/Env/Particles/Classes/MuzzleFlame.h"
#include "Rendering/Env/Particles/Classes/NanoProjectile.h"
#include "Rendering/Env/Particles/Classes/RepulseGfx.h"
#include "Rendering/Env/Particles/Classes/ShieldSegmentProjectile.h"
#include "Rendering/Env/Particles/Classes/SimpleParticleSystem.h"
#include "Rendering/Env/Particles/Classes/SmokeProjectile.h"
#include "Rendering/Env/Particles/Classes/SmokeProjectile2.h"
#include "Rendering/Env/Particles/Classes/SmokeTrailProjectile.h"
#include "Rendering/Env/Particles/Classes/SpherePartProjectile.h"
#include "Rendering/Env/Particles/Classes/TracerProjectile.h"
#include "Rendering/Env/Particles/Classes/WakeProjectile.h"
#include "Rendering/Env/Particles/Classes/WreckProjectile.h"
#include "Sim/Projectiles/ExpGenSpawner.h"
#include "Sim/Projectiles/FireProjectile.h"
#include "Sim/Projectiles/FlareProjectile.h"
#include "Sim/Projectiles/PieceProjectile.h"
#include "Sim/Projectiles/WeaponProjectiles/BeamLaserProjectile.h"
#include "Sim/Projectiles/WeaponProjectiles/EmgProjectile.h"
#include "Sim/Projectiles/WeaponProjectiles/ExplosiveProjectile.h"
#include "Sim/Projectiles/WeaponProjectiles/FireBallProjectile.h"
#include "Sim/Projectiles/WeaponProjectiles/FlameProjectile.h"
#include "Sim/Projectiles/WeaponProjectiles/LargeBeamLaserProjectile.h"
#include "Sim/Projectiles/WeaponProjectiles/LaserProjectile.h"
#include "Sim/Projectiles/WeaponProjectiles/LightningProjectile.h"
#include "Sim/Projectiles/WeaponProjectiles/MissileProjectile.h"
#include "Sim/Projectiles/WeaponProjectiles/StarburstProjectile.h"
#include "Sim/Projectiles/WeaponProjectiles/TorpedoProjectile.h"
#include "System/Exceptions.h"

namespace {
	template<typename Derived, typename Base>
	std::unique_ptr<Base> Copy(const Base& source, int frame)
	{
		auto copy = std::make_unique<Derived>(static_cast<const Derived&>(source));
		copy->SetDrawCopyFrame(frame);
		if constexpr (std::is_same_v<Derived, CRepulseGfx>)
			copy->CaptureDrawEndpoints();
		if constexpr (std::is_same_v<Derived, ShieldSegmentProjectile>)
			copy->CaptureDrawState();
		return copy;
	}
}

std::unique_ptr<CProjectile> ProjectileDrawSnapshot::CopyProjectile(const CProjectile& source, int frame)
{
	using CopyFunction = std::unique_ptr<CProjectile> (*)(const CProjectile&, int);
	static const std::unordered_map<std::type_index, CopyFunction> copyFunctions = {
		{typeid(CBeamLaserProjectile), &Copy<CBeamLaserProjectile>},
		{typeid(CBitmapMuzzleFlame), &Copy<CBitmapMuzzleFlame>},
		{typeid(CBubbleProjectile), &Copy<CBubbleProjectile>},
		{typeid(CDirtProjectile), &Copy<CDirtProjectile>},
		{typeid(CEmgProjectile), &Copy<CEmgProjectile>},
		{typeid(CExpGenSpawner), &Copy<CExpGenSpawner>},
		{typeid(CExploSpikeProjectile), &Copy<CExploSpikeProjectile>},
		{typeid(CExplosiveProjectile), &Copy<CExplosiveProjectile>},
		{typeid(CFireBallProjectile), &Copy<CFireBallProjectile>},
		{typeid(CFireProjectile), &Copy<CFireProjectile>},
		{typeid(CFlameProjectile), &Copy<CFlameProjectile>},
		{typeid(CFlareProjectile), &Copy<CFlareProjectile>},
		{typeid(CGeoSquareProjectile), &Copy<CGeoSquareProjectile>},
		{typeid(CGeoThermSmokeProjectile), &Copy<CGeoThermSmokeProjectile>},
		{typeid(CHeatCloudProjectile), &Copy<CHeatCloudProjectile>},
		{typeid(CLargeBeamLaserProjectile), &Copy<CLargeBeamLaserProjectile>},
		{typeid(CLaserProjectile), &Copy<CLaserProjectile>},
		{typeid(CLightningProjectile), &Copy<CLightningProjectile>},
		{typeid(CMissileProjectile), &Copy<CMissileProjectile>},
		{typeid(CMuzzleFlame), &Copy<CMuzzleFlame>},
		{typeid(CNanoProjectile), &Copy<CNanoProjectile>},
		{typeid(CPieceProjectile), &Copy<CPieceProjectile>},
		{typeid(CRepulseGfx), &Copy<CRepulseGfx>},
		{typeid(CSimpleParticleSystem), &Copy<CSimpleParticleSystem>},
		{typeid(CSmokeProjectile), &Copy<CSmokeProjectile>},
		{typeid(CSmokeProjectile2), &Copy<CSmokeProjectile2>},
		{typeid(CSmokeTrailProjectile), &Copy<CSmokeTrailProjectile>},
		{typeid(CSpherePartProjectile), &Copy<CSpherePartProjectile>},
		{typeid(CSpherePartSpawner), &Copy<CSpherePartSpawner>},
		{typeid(CStarburstProjectile), &Copy<CStarburstProjectile>},
		{typeid(CTorpedoProjectile), &Copy<CTorpedoProjectile>},
		{typeid(CTracerProjectile), &Copy<CTracerProjectile>},
		{typeid(CWakeProjectile), &Copy<CWakeProjectile>},
		{typeid(CWreckProjectile), &Copy<CWreckProjectile>},
		{typeid(ShieldSegmentProjectile), &Copy<ShieldSegmentProjectile>},
	};

	const auto it = copyFunctions.find(typeid(source));
	if (it == copyFunctions.end())
		throw content_error("Missing draw snapshot copy for projectile type " + std::string(typeid(source).name()));
	return it->second(source, frame);
}

std::unique_ptr<CGroundFlash> ProjectileDrawSnapshot::CopyFlash(const CGroundFlash& source, int frame)
{
	if (typeid(source) == typeid(CStandardGroundFlash))
		return Copy<CStandardGroundFlash>(source, frame);
	if (typeid(source) == typeid(CSimpleGroundFlash))
		return Copy<CSimpleGroundFlash>(source, frame);
	if (typeid(source) == typeid(CSeismicGroundFlash))
		return Copy<CSeismicGroundFlash>(source, frame);
	throw content_error("Missing draw snapshot copy for ground-flash type " + std::string(typeid(source).name()));
}
