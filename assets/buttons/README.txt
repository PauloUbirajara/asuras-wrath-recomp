Button art.

ps3/          The game's own PlayStation 3 glyphs (Controls > Extras > Button prompts),
              see src/game/button_prompts.cpp.

keyboard/     The keys drawn over the game's prompts while the keyboard is in use
              (src/game/button_prompts.cpp), one per key name of the binds (Space.png,
              LMB.png; Mouse.png is mouse movement). From Kenney's Input Prompts pack,
              Keyboard & Mouse/Double, CC0 (www.kenney.nl).

xbox/         The launcher's controller art (Controls > Controller > Test the controller),
playstation/  one folder per button family (src/ui/pad_style.h). From Kenney's Input
              Prompts pack, CC0 (www.kenney.nl); most are the Android touch controls'
              own (android/app/src/main/res/drawable-nodpi/touch_*.png; PlayStation
              ones made by tools/make_ps_buttons.py). Android keeps them flat with
              prefixes, as its res/ folders can't have subfolders.

Android's controller test (Controls > Test) also has the d-pad, Guide and
PS ones, as drawable-nodpi/pad_dpad_*.png, pad_guide.png, pad_ps_dpad_*.png
and pad_ps_home.png.

Not in the touch controls, from the pack's Double folders:
  xbox/dpad.png, xbox/dpad_{up,down,left,right}.png   xbox_dpad_none, xbox_dpad_*_outline
  playstation/dpad.png, playstation/dpad_*.png        playstation_dpad_none, playstation_dpad_*_outline
  xbox/guide.png                                      xbox_guide_outline
  playstation/home.png                                Generic: generic_button_circle_outline (the
                                                      pack has no PS button; the launcher writes
                                                      "PS" on it)
  playstation/l3.png, playstation/r3.png              playstation_button_l3/r3_outline
