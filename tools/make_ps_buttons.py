#!/usr/bin/env python3
"""The Android touch controls' PlayStation art, from Kenney's Input Prompts
pack (CC0, www.kenney.nl), like the Xbox art next to it.

    tools/make_ps_buttons.py kenney_input-prompts_1.5.zip

Writes android/app/src/main/res/drawable-nodpi/touch_ps_*.png.
"""
import os
import sys
import zipfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PS = "PlayStation Series/Double/"

TOUCH = {
    "touch_ps_cross": "playstation_button_color_cross_outline",
    "touch_ps_circle": "playstation_button_color_circle_outline",
    "touch_ps_square": "playstation_button_color_square_outline",
    "touch_ps_triangle": "playstation_button_color_triangle_outline",
    "touch_ps_l1": "playstation_trigger_l1_outline",
    "touch_ps_r1": "playstation_trigger_r1_outline",
    "touch_ps_l2": "playstation_trigger_l2_outline",
    "touch_ps_r2": "playstation_trigger_r2_outline",
    "touch_ps_select": "playstation3_button_select_outline",
    "touch_ps_start": "playstation3_button_start_outline",
    "touch_ps_stick_left": "playstation_stick_top_l",
    "touch_ps_stick_right": "playstation_stick_top_r",
}


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    out = os.path.join(REPO, "android", "app", "src", "main", "res", "drawable-nodpi")
    with zipfile.ZipFile(sys.argv[1]) as z:
        for name, src in TOUCH.items():
            with open(os.path.join(out, name + ".png"), "wb") as f:
                f.write(z.read(PS + src + ".png"))
    print("wrote", len(TOUCH), "touch images")


if __name__ == "__main__":
    main()
