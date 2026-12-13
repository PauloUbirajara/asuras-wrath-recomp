// Cutscene black bars (Settings > Enhancements > Cutscenes): with them
// removed, the realtime (in-engine) cutscenes fill the 16:9 screen.
//
// The game renders those cutscenes full height (BCCameraActor.PostBeginPlay
// turns bConstrainAspectRatio off) and covers the top and bottom with two
// black bars of the subtitle movie (GFxText_SF.xxx, SwfMovie GFxText:
// `_root.mcInst_LetterBox`, two copies of a bar clip sliding in and out).
// Kismet's BCSeqAct_HudControl (bShowLetterbox) calls BCHUD.StartLetterbox,
// which calls BCGFxMovieText.CallPlayLetterBox(true):
//   if (LetterBoxMC != None && IsMovieOpen()) LetterBoxMC.ActionScriptVoid("Play");
// and StopLetterbox calls it with false (slide out) or CallStopLetterBox.
//
// While the bars are removed, the script VM's object != operator (GNatives
// 119) answers false for that check when CallPlayLetterBox(true) asks, so the
// bars never slide in; the picture is neither cropped nor stretched. Sliding
// out still works, so bars already on screen when the option is turned on
// leave when that cutscene ends. The option applies live from the next
// cutscene. Bink movies keep their bars.
#pragma once

namespace rex {
class Runtime;
}

namespace asura::game {

// Once the engine exists (frame_rate.cpp's installer thread).
void StartCutsceneBars(rex::Runtime* runtime);

// launcher.cfg no_letterbox; any time (ApplyLiveSettings).
void SetCutsceneBarsRemoved(bool removed);
bool CutsceneBarsRemoved();

}  // namespace asura::game
