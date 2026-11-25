// Frame-rate independent script steps (above the game's own 30 fps).
//
// Much of the game's UnrealScript moves things by a fixed amount per tick
// instead of per second: the button-mash and hold QTE gauges drain by a fixed
// amount each frame, and enemy charges, rushes and dashes step their pawn by
// direction * speed each frame (and turn by a fixed fraction). At 60 fps all of
// that runs twice as fast: mashing gets harder and rushes leave less time to
// counter. The game itself keeps running at the chosen frame rate; only those
// steps are scaled by the frame's length in 30 fps frames (never above 1, as at
// 30 fps a slow frame doesn't speed them up either).
//
// How: the script VM's operator natives (GNatives: float and int += / -=,
// vector * float) are replaced by wrappers. A wrapper checks whether the
// bytecode that calls it is one of the listed sites (script_frame_sites.inc,
// generated from BCGame.xxx: each site's function is recognised by its
// bytecode, the site by its offset), and if so scales the step. The script
// rotation natives (BCAIController InterpRotationY / YtoActor / YtoLocation,
// a per-tick blend towards a target) get their rate scaled for every script
// call.
#pragma once

namespace rex {
class Runtime;
}

namespace asura::game {

// Once the engine exists (frame_rate.cpp's installer thread).
void StartScriptFrameScale(rex::Runtime* runtime);

// Each frame (GetMaxTickRate): the frame's length in seconds; active is
// false at the game's own 30 fps (no scaling at all then).
void SetScriptFrameTime(double seconds, bool active);

}  // namespace asura::game
