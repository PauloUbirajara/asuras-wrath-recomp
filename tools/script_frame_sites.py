#!/usr/bin/env python3
"""Generates src/game/script_frame_sites.inc: the script steps the game makes
once per tick (made for 30 fps) that src/game/script_frame_scale.cpp scales
by the frame's length above 30 fps.

  script_frame_sites.py <BCGame.upk> <out .inc>

BCGame.upk: tools/xxx_unpack <dir> extracted/BCGame/CookedXbox360/BCGame.xxx.
Find candidates with ue3_script.py (statements in Tick code without
DeltaTime); each entry below names the statement and the native in it.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ue3_script as u  # noqa: E402

pkg = u.ax.Package(sys.argv[1])
out_path = sys.argv[2]
# (function, statement or op offset, native): the op at that offset, or the
# first such native in the statement starting there.
# Comments say what the per-frame step is.
CURATED = [
  # Button-mash / hold QTE gauges (anim blend weight): drains and hold fill.
  ('BCAnim_FadeByButtonRep.CalcParam', 0x0ff, 185, 'mash: drain while not pressed'),
  ('BCAnim_FadeByButtonRep.CalcParam', 0x19e, 185, 'mash: extra drain after the no-press time'),
  ('BCAnim_FadeByHoldTime.CalcParam', 0x09b, 184, 'hold: fill while held'),
  ('BCAnim_FadeByHoldTime.CalcParam', 0x16d, 185, 'hold: drain after the no-hold time'),
  ('BCAnim_FadeByHoldTime.CalcParam', 0x1a1, 185, 'hold: drain while not held'),
  # Per-tick velocity / speed changes.
  ('BCAICmd_Attack_BodyPress.InJumpUp_LP.Tick', 0x49, 185, 'jump-up deceleration'),
  ('BCAICmd_Attack_BodyPress.InJumpDown_LP.Tick', 0x49, 185, 'fall acceleration'),
  ('BCAICmd_Attack_Oni_SekiSei.InSekisei.Tick', 0x62, 185, 'fall acceleration'),
  ('BCAICmd_Attack_Kam_SwingTackle.CalcVeloXY', 0x34, 184, 'swing tackle acceleration'),
  ('BCAICmd_Attack_Kam_SwingTackle.CalcVeloXY', 0x57, 185, 'swing tackle braking'),
  ('BCAICmd_Attack_Kam_SwingTackle.CalcVeloXY', 0x8b, 161, 'swing tackle turn'),
  ('BCAICmd_RiseAndAttack.Combat.Tick', 0x22a, 212, 'rise acceleration'),
  ('BCAICmd_Move_InertialGuidance.InMove.Tick', 0x013, 184, 'vertical acceleration'),
  ('BCAICmd_Move_InertialGuidance.InMove.Tick', 0x173, 212, 'sideways step'),
  ('BCAICmd_Move_InertialGuidance.InMove.Tick', 0x192, 184, 'vertical step'),
  ('BCAICmd_Move_InertialGuidance.InMove.Tick', 0x22b, 212, 'sideways step (undo)'),
  ('BCAICmd_Move_InertialGuidance.InMove.Tick', 0x24a, 212, 'last partial step'),
  # Charges, rushes and dashes: position += direction * speed each tick, and steering.
  ('BCAI_jzo03_Bossbit.Tick', 0x55, 212, 'bit return lerp'),
  ('BCAICmd_Attack_Cbt03_Special.MoveTick', 0x138, 212, 'approach lerp'),
  ('BCAICmd_Attack_Dus03_SearchDash.MoveToward', 0x1b4, 212, 'dash steering'),
  ('BCAICmd_Attack_Dus03_SearchDash.MoveToward', 0x1dd, 212, 'dash step'),
  ('BCAICmd_Attack_Dus03_ShortDash.MoveToward', 0x200, 212, 'dash step'),
  ('BCAICmd_Attack_Tackle.MoveTick', 0x0b0, 212, 'tackle steering'),
  ('BCAICmd_Attack_Tackle.MoveTick', 0x0e4, 212, 'tackle step'),
  ('BCAICmd_Attack_Kym01_Charge.MoveTick', 0x099, 212, 'charge step'),
  ('BCAICmd_Attack_Kym01_Charge.SetPawnRotation', 0x1d9, 212, 'charge turn'),
  ('BCAICmd_Attack_Kym02_CntTackle.MoveTick', 0x190, 212, 'counter tackle step'),
  ('BCAICmd_Attack_Mhr01_Press.MoveStartTick', 0x138, 212, 'press steering'),
  ('BCAICmd_Attack_Mhr01_Press.MoveStartTick', 0x16c, 212, 'press step'),
  ('BCAICmd_Attack_Mhr01_Special.RotMoveTick', 0x0c1, 212, 'circling steering'),
  ('BCAICmd_Attack_Mhr01_Special.RotMoveTick', 0x12e, 212, 'circling step'),
  ('BCAICmd_Attack_Ogs01_Charge.MoveTick', 0x357, 212, 'charge steering'),
  ('BCAICmd_Attack_Ogs01_Charge.MoveTick', 0x38b, 212, 'charge step'),
  ('BCAICmd_Attack_SLE_Tackle_Mhr01.MoveTick', 0x1d8, 212, 'tackle steering'),
  ('BCAICmd_Attack_SLE_Tackle_Mhr01.MoveTick', 0x20c, 212, 'tackle step'),
  ('BCAICmd_Attack_SLE_Tackle_Ogs01.MoveTick', 0x141, 212, 'tackle steering'),
  ('BCAICmd_Attack_SLE_Tackle_Ogs01.MoveTick', 0x175, 212, 'tackle step'),
  ('BCAICmd_Attack_Vtr03_Combo.MoveTick', 0x20f, 212, 'rush steering'),
  ('BCAICmd_Attack_Vtr03_Combo.MoveTick', 0x23f, 212, 'rush step'),
  ('BCAICmd_Attack_Vtr03_HeavyShoot.RotMoveTick', 0x0c1, 212, 'circling steering'),
  ('BCAICmd_Attack_Vtr03_HeavyShoot.RotMoveTick', 0x12e, 212, 'circling step'),
  # Per-tick turns (yaw units) and spins.
  ('BCAICmd_Attack_kam_BodyPress.HomingRotation', 0x206, 161, 'homing turn'),
  ('BCAICmd_Attack_kam_BodyPress.HomingRotation', 0x240, 162, 'homing turn'),
  ('BCAICmd_Attack_Kam_SingleAttack.HomingRotation', 0x282, 161, 'homing turn'),
  ('BCAICmd_Attack_Kam_SingleAttack.HomingRotation', 0x309, 162, 'homing turn'),
  ('BCAICmd_Attack_kam_Tackle.InTackle_lp.HomingRotation', 0x242, 161, 'homing turn'),
  ('BCAICmd_Attack_kam_Tackle.InTackle_lp.HomingRotation', 0x27c, 162, 'homing turn'),
  ('BCAICmd_Attack_kam_BodyPress.LandedRolling', 0x04c, 161, 'rolling spin-up'),
  ('BCAICmd_Attack_kam_BodyPress.LandedRolling', 0x06f, 161, 'rolling spin'),
  ('BCAICmd_Attack_Kam_SwingTackle.LandedRolling', 0x04c, 161, 'rolling spin-up'),
  ('BCAICmd_Attack_Kam_SwingTackle.LandedRolling', 0x06f, 161, 'rolling spin'),
  # Fade of walls and props between the camera and the player (per tick).
  ('BCStaticMeshActor.MaterialTrCtrl', 0x018, 185, 'fade out'),
  ('BCStaticMeshActor.MaterialTrCtrl', 0x056, 185, 'fade to half'),
  ('BCStaticMeshActor.MaterialTrCtrl', 0x094, 184, 'fade in'),
  # Idle bobbing / hovering phases.
  ('BCAI_jzo03.MoveUpDown', 0x3a, 184, 'hover bob'),
  ('BCAICmd_Attack_Mhr01_Special.MoveLoopTick', 0x0, 184, 'wait sway'),
  ('BCAICmd_Attack_Vtr03_HeavyShoot.MoveLoopTick', 0x0, 184, 'wait sway'),
  ('BCAICmd_Move_BS01.Base.Tick', 0x11b, 184, 'march phase'),
]
d = u.Dis(pkg)
funcs = {}
for i, e in enumerate(pkg.exports, 1):
    if pkg.class_name(e) == 'Function':
        funcs.setdefault(pkg.full_path(e), e)
entries = {}
sites = []
for name, stmt, native, why in CURATED:
    e = funcs[name]
    code, ms = u.function_script(pkg, e)
    stm = d.run(code)
    starts = [m for m, _ in stm]
    exact = [at for at, n, _ in d.ops if n == native and at == stmt]
    if exact:
        ops = exact
        stmt = max(m for m in starts if m <= stmt)
    else:
        assert stmt in starts, (name, hex(stmt), [hex(s) for s in starts])
        end = min([m for m in starts if m > stmt] + [ms])
        ops = [at for at, n, _ in d.ops if n == native and stmt <= at < end]
    assert ops, (name, hex(stmt), native)
    text = dict(stm)[stmt]
    assert len(d.mem) == ms, (name, len(d.mem), ms)
    entries[name] = (ms, bytes(d.mem), bytes(d.mask))
    sites.append((name, ops[0], native, why, text))
    print(f'{name} @{ops[0]:#x} n{native}: {text[:110]}')
names = sorted(entries)
with open(out_path, 'w') as f:
    f.write('// Generated by tools/script_frame_sites.py from the bytecode in BCGame.xxx.\n')
    f.write('// Each function: in-memory script size, bytes (pointers and names zeroed) and\n')
    f.write('// a mask of the bytes to compare; each site: the native op\'s script offset.\n\n')
    for k, n in enumerate(names):
        ms, mem, mask = entries[n]
        f.write(f'// {n}\nconstexpr uint8_t kFunc{k}Bytes[] = {{' + ','.join(str(b & m) for b, m in zip(mem, mask)) + '};\n')
        f.write(f'constexpr uint8_t kFunc{k}Mask[] = {{' + ','.join('1' if m else '0' for m in mask) + '};\n')
    f.write('\nconstexpr ScriptFunction kScriptFunctions[] = {\n')
    for k, n in enumerate(names):
        f.write(f'    {{"{n}", {entries[n][0]}, kFunc{k}Bytes, kFunc{k}Mask}},\n')
    f.write('};\n\nconstexpr ScriptSite kScriptSites[] = {\n')
    for n, at, native, why, text in sites:
        f.write(f'    {{{names.index(n)}, {at:#x}, {native}}},  // {n}: {why}\n')
    f.write('};\n')
