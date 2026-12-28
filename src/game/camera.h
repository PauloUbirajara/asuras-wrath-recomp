// Camera options: widescreen projection, field of view, camera shake.
//
// Widescreen (Settings > Display > Aspect ratio: Widescreen). The game keeps
// rendering its 1280x720 picture; the presenter stretches it over the window
// and the projection is made to match ("anamorphic"): ULocalPlayer's view
// setup (sub_825B36B0, UE3 CalcSceneView) builds the projection with
// FPerspectiveMatrix (sub_825B7730: half FOVs and axis multipliers; or
// sub_825B7830: FOV and aspect ratio, for aspect-constrained cameras). Inside
// that call the matrix's X scale (M[0][0]) is narrowed by 16:9 / window aspect,
// so the picture shows more on the sides once stretched (Hor+); a window
// narrower than 16:9 (16:10, 4:3, portrait) keeps the height and loses
// some of the sides (X scale grown: Hor-), as more height (Vert+) shows
// what the game never draws (missing floors, holes in the sky).
// The culling frustum comes from the same matrix, so nothing pops at the edges.
// The HUD is laid out again by Scaleform (scaleform_layout.h).
//
// Field of view: both scales divided by percent / 100 (the tangent of the
// half angle grows by that much), in every view.
//
// Camera shake: the engine's shakes (CameraModifier_CameraShake::
// UpdateCameraShake, a C++ virtual its exec 0x824A5530 calls) have their
// change to the camera (TPOV) scaled; the game's own (BCCameraModifierShake.
// CalcShake, script) has its strength (fShakePow = 1 - time / duration, which
// every offset there is proportional to) scaled at its `-` (GNatives 175).
#pragma once

namespace rex {
class Runtime;
}

namespace asura::game {

// Once the engine exists (frame_rate.cpp's installer thread).
void StartCameraHooks(rex::Runtime* runtime);

// The window's width / height while widescreen is on, 0 when off. Any time.
void SetWidescreenAspect(double aspect);
// Percent of the game's field of view (100 = unchanged), 50..200.
void SetCameraFov(int percent);
// Percent of the game's camera shake (100 = unchanged, 0 = none).
void SetCameraShake(int percent);

// A rail shooter in play (the player's controller a
// BCPlayerController_ShootingBase). Any thread.
bool ShootingMode();

}  // namespace asura::game
