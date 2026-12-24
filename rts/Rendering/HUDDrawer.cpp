/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "HUDDrawer.h"

#include "Rendering/Fonts/glFont.h"
#include "Rendering/GlobalRendering.h"
#include "Rendering/GL/myGL.h"
#include "Rendering/GL/SubState.h"
#include "Rendering/Models/3DModelPiece.hpp"
#include "Game/Camera.h"
#include "Game/GlobalUnsynced.h"
#include "Game/Players/Player.h"
#include "Game/Players/PlayerHandler.h"
#include "Sim/MoveTypes/MoveType.h"
#include "Sim/Units/Unit.h"
#include "Sim/Weapons/Weapon.h"
#include "Sim/Weapons/WeaponDef.h"
#include "Sim/Weapons/WeaponFrames.h"
#include "Sim/Misc/GlobalSynced.h"
#include "System/SpringMath.h"
#include "System/SimRenderBridge.h"

#include <cmath>

using namespace GL::State;


HUDDrawer* HUDDrawer::GetInstance()
{
	static HUDDrawer hud;
	return &hud;
}

void HUDDrawer::PushMatrices()
{
	glPushMatrix();
		glMatrixMode(GL_PROJECTION);
		glPushMatrix();
		glLoadIdentity();

		glMatrixMode(GL_MODELVIEW);
		glPushMatrix();
		glLoadIdentity();
}
void HUDDrawer::PopMatrices()
{
		glMatrixMode(GL_PROJECTION);
		glPopMatrix();
		glMatrixMode(GL_MODELVIEW);
		glPopMatrix();
	glPopMatrix();
}

void HUDDrawer::DrawModel(const CUnit* unit)
{
	glPushMatrix();
		glMatrixMode(GL_PROJECTION);
			glTranslatef(-0.8f, -0.4f, 0.0f);
			glMultMatrixf(camera->GetProjectionMatrix());
		glMatrixMode(GL_MODELVIEW);

		glTranslatef(0.0f, 0.0f, -unit->radius);
		glScalef(1.0f / unit->radius, 1.0f / unit->radius, 1.0f / unit->radius);

		if (unit->moveType->UseHeading()) {
			glRotatef(-90.0f, 1.0f, 0.0f, 0.0f);
			glRotatef(180.0f, 0.0f, 0.0f, 1.0f);
		} else {
			CMatrix44f m(ZeroVector,
				float3(camera->GetRight().x, camera->GetUp().x, camera->GetDir().x),
				float3(camera->GetRight().y, camera->GetUp().y, camera->GetDir().y),
				float3(camera->GetRight().z, camera->GetUp().z, camera->GetDir().z));
			glMultMatrixf(m.m);
		}

		glColor4f(1.0f, 1.0f, 1.0f, 0.25f);
		unit->localModel.Draw();
	glPopMatrix();
}

void HUDDrawer::DrawUnitDirectionArrow(bool useHeading, int heading)
{
	glDisable(GL_TEXTURE_2D);

	if (useHeading) {
		glPushMatrix();
			glTranslatef(-0.8f, -0.4f, 0.0f);
			glScalef(0.33f, 0.33f * globalRendering->aspectRatio, 0.33f);
			glRotatef(heading * 180.0f / 32768 + 180, 0.0f, 0.0f, 1.0f);

			glColor4f(0.3f, 0.9f, 0.3f, 0.4f);
			glBegin(GL_TRIANGLE_FAN);
				glVertex2f(-0.2f, -0.3f);
				glVertex2f(-0.2f,  0.3f);
				glVertex2f( 0.0f,  0.4f);
				glVertex2f( 0.2f,  0.3f);
				glVertex2f( 0.2f, -0.3f);
				glVertex2f(-0.2f, -0.3f);
			glEnd();
		glPopMatrix();
	}
}
void HUDDrawer::DrawCameraDirectionArrow(bool useHeading)
{
	glDisable(GL_TEXTURE_2D);

	if (useHeading) {
		glPushMatrix();
			glTranslatef(-0.8f, -0.4f, 0.0f);
			glScalef(0.33f, 0.33f * globalRendering->aspectRatio, 0.33f);

			glRotatef(
				GetHeadingFromVector(camera->GetDir().x, camera->GetDir().z) * 180.0f / 32768 + 180,
				0.0f, 0.0f, 1.0f
			);
			glScalef(0.4f, 0.4f, 0.3f);

			glColor4f(0.4f, 0.4f, 1.0f, 0.6f);
			glBegin(GL_TRIANGLE_FAN);
				glVertex2f(-0.2f, -0.3f);
				glVertex2f(-0.2f,  0.3f);
				glVertex2f( 0.0f,  0.5f);
				glVertex2f( 0.2f,  0.3f);
				glVertex2f( 0.2f, -0.3f);
				glVertex2f(-0.2f, -0.3f);
			glEnd();
		glPopMatrix();
	}
}

void HUDDrawer::DrawWeaponStates(const CUnit* unit)
{
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glMatrixMode(GL_MODELVIEW);

	glEnable(GL_TEXTURE_2D);
	glColor4f(0.2f, 0.8f, 0.2f, 0.8f);
	font->glFormat(-0.9f, 0.35f, 1.0f, FONT_SCALE | FONT_NORM, "Health: %.0f / %.0f", (float) unit->health, (float) unit->maxHealth);

	if (playerHandler.Player(gu->myPlayerNum)->fpsController.mouse2)
		font->glPrint(-0.9f, 0.30f, 1.0f, FONT_SCALE | FONT_NORM, "Free-Fire Mode");

	int numWeaponsToPrint = 0;

	for (unsigned int a = 0; a < unit->weapons.size(); ++a) {
		const WeaponDef* wd = unit->weapons[a]->weaponDef;
		if (!wd->isShield) {
			++numWeaponsToPrint;
		}
	}

	if (numWeaponsToPrint > 0) {
		// we have limited space to draw whole list of weapons
		const float yMax = 0.25f;
		const float yMin = 0.00f;
		const float maxLineHeight = 0.045f;
		const float lineHeight = std::min((yMax - yMin) / numWeaponsToPrint, maxLineHeight);
		const float fontSize = 1.2f * (lineHeight / maxLineHeight);
		float yPos = yMax;

		for (unsigned int a = 0; a < unit->weapons.size(); ++a) {
			const CWeapon* w = unit->weapons[a];
			const WeaponDef* wd = w->weaponDef;

			if (!wd->isShield) {
				yPos -= lineHeight;

				if (wd->stockpile && !w->numStockpiled) {
					if (w->numStockpileQued) {
						glColor4f(0.8f, 0.2f, 0.2f, 0.8f);
						font->glFormat(-0.9f, yPos, fontSize, FONT_SCALE | FONT_NORM, "%s: Stockpiling (%i%%)", wd->description.c_str(), int(100.0f * w->buildPercent + 0.5f));
					}
					else {
						glColor4f(0.8f, 0.2f, 0.2f, 0.8f);
						font->glFormat(-0.9f, yPos, fontSize, FONT_SCALE | FONT_NORM, "%s: No ammo", wd->description.c_str());
					}
				} else if (w->reloadStatus > gs->frameNum) {
					glColor4f(0.8f, 0.2f, 0.2f, 0.8f);
					font->glFormat(-0.9f, yPos, fontSize, FONT_SCALE | FONT_NORM, "%s: Reloading (%i%%)", wd->description.c_str(), WeaponFrames::ReloadPercent(w->reloadStatus, gs->frameNum, w->reloadTime / unit->reloadSpeed));
				} else if (!w->angleGood) {
					glColor4f(0.6f, 0.6f, 0.2f, 0.8f);
					font->glFormat(-0.9f, yPos, fontSize, FONT_SCALE | FONT_NORM, "%s: Aiming", wd->description.c_str());
				} else {
					glColor4f(0.2f, 0.8f, 0.2f, 0.8f);
					font->glFormat(-0.9f, yPos, fontSize, FONT_SCALE | FONT_NORM, "%s: Ready", wd->description.c_str());
				}
			}
		}
	}
}

void HUDDrawer::DrawTargetReticle(const CUnit* unit)
{
	glDisable(GL_TEXTURE_2D);

	// draw the reticle in world coordinates
	glMatrixMode(GL_PROJECTION);
		glLoadIdentity();
		glMultMatrixf(camera->GetProjectionMatrix());
	glMatrixMode(GL_MODELVIEW);
		glLoadIdentity();
		glMultMatrixf(camera->GetViewMatrix());

	glPushMatrix();

		for (unsigned int a = 0; a < unit->weapons.size(); ++a) {
			const CWeapon* w = unit->weapons[a];

			if (!w) {
				continue;
			}
			switch (a) {
				case 0:
					glColor4f(0.0f, 1.0f, 0.0f, 0.7f);
					break;
				case 1:
					glColor4f(1.0f, 0.0f, 0.0f, 0.7f);
					break;
				default:
					glColor4f(0.0f, 0.0f, 1.0f, 0.7f);
			}

			if (w->HaveTarget()) {
				float3 pos = w->GetCurrentTargetPos();
				float3 v1 = (pos - camera->GetPos()).ANormalize();
				float3 v2 = (v1.cross(UpVector)).ANormalize();
				float3 v3 = (v2.cross(v1)).Normalize();
				float radius = 10.0f;

				if (w->GetCurrentTarget().type == Target_Unit)
					radius = w->GetCurrentTarget().unit->radius;

				// draw the reticle
				glBegin(GL_LINE_STRIP);
				for (int b = 0; b <= 80; ++b) {
					glVertexf3(pos + (v2 * fastmath::sin(b * math::TWOPI / 80) + v3 * fastmath::cos(b * math::TWOPI / 80)) * radius);
				}
				glEnd();

				if (!w->onlyForward) {
					const CPlayer* p = w->owner->fpsControlPlayer;
					const FPSUnitController& c = p->fpsController;
					const float dist = std::min(c.targetDist, w->range * 0.9f);

					pos = w->aimFromPos + w->wantedDir * dist;
					v1 = (pos - camera->GetPos()).ANormalize();
					v2 = (v1.cross(UpVector)).ANormalize();
					v3 = (v2.cross(v1)).ANormalize();
					radius = dist / 100.0f;

					glBegin(GL_LINE_STRIP);
					for (int b = 0; b <= 80; ++b) {
						glVertexf3(pos + (v2 * fastmath::sin(b * math::TWOPI / 80) + v3 * fastmath::cos(b *math::TWOPI / 80)) * radius);
					}
					glEnd();
				}

				glBegin(GL_LINES);
				if (!w->onlyForward) {
					glVertexf3(pos);
					glVertexf3(w->GetCurrentTargetPos());

					glVertexf3(pos + (v2 * fastmath::sin(math::PI * 0.25f) + v3 * fastmath::cos(math::PI * 0.25f)) * radius);
					glVertexf3(pos + (v2 * fastmath::sin(math::PI * 1.25f) + v3 * fastmath::cos(math::PI * 1.25f)) * radius);

					glVertexf3(pos + (v2 * fastmath::sin(math::PI * -0.25f) + v3 * fastmath::cos(math::PI * -0.25f)) * radius);
					glVertexf3(pos + (v2 * fastmath::sin(math::PI * -1.25f) + v3 * fastmath::cos(math::PI * -1.25f)) * radius);
				}
				if ((w->GetCurrentTargetPos() - camera->GetPos()).ANormalize().dot(camera->GetDir()) < 0.7f) {
					glVertexf3(w->GetCurrentTargetPos());
					glVertexf3(camera->GetPos() + camera->GetDir() * 100.0f);
				}
				glEnd();
			}
		}

	glPopMatrix();
}

void HUDDrawer::Draw(const CUnit* unit)
{
	if (unit == nullptr || !draw)
		return;

	PushMatrices();

	auto state = GL::SubState(
		DepthTest(GL_FALSE),
		Blending(GL_TRUE),
		BlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));

	glPushMatrix();
		DrawUnitDirectionArrow(unit->moveType->UseHeading(), unit->heading);
		DrawCameraDirectionArrow(unit->moveType->UseHeading());
	glPopMatrix();

	state << DepthTest(GL_TRUE);
		DrawModel(unit);
		DrawWeaponStates(unit);

	state << DepthTest(GL_FALSE);
		DrawTargetReticle(unit);

	PopMatrices();
}

void HUDDrawer::Draw(const SimRenderBridge::RenderSnapshot& snapshot, const SimRenderBridge::PlayerSnap& player)
{
	const auto* unit = snapshot.FindUnit(player.controlledUnitId);
	if (unit == nullptr || !draw || unit->radius <= 0.0f)
		return;
	PushMatrices();
	auto state = GL::SubState(DepthTest(GL_FALSE), Blending(GL_TRUE), BlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));
	const bool useHeading = snapshot.directControlUsesHeading;
	DrawUnitDirectionArrow(useHeading, unit->heading);
	DrawCameraDirectionArrow(useHeading);

	state << DepthTest(GL_TRUE);
	glMatrixMode(GL_PROJECTION);
	glTranslatef(-0.8f, -0.4f, 0.0f);
	glMultMatrixf(camera->GetProjectionMatrix());
	glMatrixMode(GL_MODELVIEW);
	glPushMatrix();
	glTranslatef(0.0f, 0.0f, -unit->radius);
	glScalef(1.0f / unit->radius, 1.0f / unit->radius, 1.0f / unit->radius);
	if (useHeading) {
		glRotatef(-90.0f, 1.0f, 0.0f, 0.0f);
		glRotatef(180.0f, 0.0f, 0.0f, 1.0f);
	} else {
		const auto& right = camera->GetRight();
		const auto& up = camera->GetUp();
		const auto& dir = camera->GetDir();
		const CMatrix44f view(ZeroVector, {right.x, up.x, dir.x}, {right.y, up.y, dir.y}, {right.z, up.z, dir.z});
		glMultMatrixf(view.m);
	}
	glColor4f(1.0f, 1.0f, 1.0f, 0.25f);
	for (const auto& piece : std::span(snapshot.pieces).subspan(unit->pieceOffset, unit->pieceCount)) {
		if (piece.original == nullptr || !piece.scriptVisible)
			continue;
		glPushMatrix();
		glMultMatrixf(piece.GetModelSpaceMatrix().m);
		piece.original->DrawStaticLegacy(true, false);
		glPopMatrix();
	}
	glPopMatrix();

	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glMatrixMode(GL_MODELVIEW);
	glEnable(GL_TEXTURE_2D);
	glColor4f(0.2f, 0.8f, 0.2f, 0.8f);
	font->glFormat(-0.9f, 0.35f, 1.0f, FONT_SCALE | FONT_NORM, "Health: %.0f / %.0f", unit->health, unit->maxHealth);
	if (player.directControlFreeFire)
		font->glPrint(-0.9f, 0.30f, 1.0f, FONT_SCALE | FONT_NORM, "Free-Fire Mode");
	const auto& states = snapshot.directControlWeapons;
	const auto weaponCount = std::ranges::count_if(states, [](const auto& weapon) { return weapon.definition != nullptr && !weapon.definition->isShield; });
	if (weaponCount > 0) {
		const float lineHeight = std::min(0.25f / weaponCount, 0.045f);
		const float fontSize = 1.2f * lineHeight / 0.045f;
		float y = 0.25f;
		for (const auto& weapon : states) {
			const auto* definition = weapon.definition;
			if (definition == nullptr || definition->isShield)
				continue;
			y -= lineHeight;
			const char* name = definition->description.c_str();
			if (definition->stockpile && weapon.stockpiled == 0) {
				glColor4f(0.8f, 0.2f, 0.2f, 0.8f);
				if (weapon.queued > 0)
					font->glFormat(-0.9f, y, fontSize, FONT_SCALE | FONT_NORM, "%s: Stockpiling (%i%%)", name, int(100.0f * weapon.stockpileProgress + 0.5f));
				else
					font->glFormat(-0.9f, y, fontSize, FONT_SCALE | FONT_NORM, "%s: No ammo", name);
			} else if (weapon.reloadStatus > snapshot.frameNum) {
				glColor4f(0.8f, 0.2f, 0.2f, 0.8f);
				const int percent = WeaponFrames::ReloadPercent(weapon.reloadStatus, snapshot.frameNum, weapon.reloadTime);
				font->glFormat(-0.9f, y, fontSize, FONT_SCALE | FONT_NORM, "%s: Reloading (%i%%)", name, percent);
			} else {
				if (weapon.angleGood)
					glColor4f(0.2f, 0.8f, 0.2f, 0.8f);
				else
					glColor4f(0.6f, 0.6f, 0.2f, 0.8f);
				font->glFormat(-0.9f, y, fontSize, FONT_SCALE | FONT_NORM, "%s: %s", name, weapon.angleGood ? "Ready" : "Aiming");
			}
		}
	}

	state << DepthTest(GL_FALSE);
	glDisable(GL_TEXTURE_2D);
	glMatrixMode(GL_PROJECTION);
	glLoadMatrixf(camera->GetProjectionMatrix());
	glMatrixMode(GL_MODELVIEW);
	glLoadMatrixf(camera->GetViewMatrix());
	const auto drawReticle = [](const float3& pos, float radius) {
		const float3 normal = (pos - camera->GetPos()).ANormalize();
		const float3 right = normal.cross(UpVector).ANormalize();
		const float3 up = right.cross(normal).Normalize();
		glBegin(GL_LINE_STRIP);
		for (int i = 0; i <= 80; ++i) {
			const float angle = i * math::TWOPI / 80;
			glVertexf3(pos + (right * fastmath::sin(angle) + up * fastmath::cos(angle)) * radius);
		}
		glEnd();
	};
	for (std::uint32_t i = 0; i < unit->weaponCount; ++i) {
		const auto& target = snapshot.unitWeapons[unit->weaponOffset + i];
		const auto& weapon = states[i];
		if (target.targetType == 0 || weapon.definition == nullptr)
			continue;
		glColor4f(i == 1, i == 0, i >= 2, 0.7f);
		const auto* targetUnit = target.targetType == 1 ? snapshot.FindUnit(target.targetId) : nullptr;
		drawReticle(target.targetPos, targetUnit == nullptr ? 10.0f : targetUnit->radius);
		if (!weapon.onlyForward) {
			const float distance = std::min(player.directControlTargetDistance, weapon.range * 0.9f);
			const float3 aim = weapon.aimFrom + weapon.wantedDirection * distance;
			drawReticle(aim, distance / 100.0f);
			glBegin(GL_LINES);
			glVertexf3(aim);
			glVertexf3(target.targetPos);
			glEnd();
		}
	}
	PopMatrices();
}
