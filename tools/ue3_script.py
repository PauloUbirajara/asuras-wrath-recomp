#!/usr/bin/env python3
"""Minimal UE3 (v841, Xbox 360) UnrealScript bytecode disassembler.

Decompiles a cooked package's functions into one line per statement, with
each statement's offset in the in-memory bytecode (object references are 8
bytes there, 4 in the file), and records each function's in-memory bytes
(pointers and names zeroed, with a mask) and its native operator calls, for
tools/script_frame_sites.py.

  ue3_script.py <package.upk> [function path filter]

Packages come from tools/xxx_unpack (BCGame.xxx -> BCGame.upk).
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import asset_extract as ax  # noqa: E402

NATIVES = {
 129:'!',130:'&&',131:'^^',132:'||',133:'*=b',134:'/=b',135:'+=b',136:'-=b',137:'++pre',138:'--pre',139:'++',140:'--',
 141:'~',142:'==',143:'!=',144:'*',145:'/',146:'+',147:'-',148:'<<',149:'>>',150:'<',151:'>',152:'<=',153:'>=',154:'==',155:'!=',156:'&',157:'^',158:'|',
 159:'*=',160:'/=',161:'+=',162:'-=',163:'++pre',164:'--pre',165:'++',166:'--',167:'Rand',168:'@',169:'-neg',170:'**',171:'*',172:'/',173:'%',174:'+',175:'-',
 176:'<',177:'>',178:'<=',179:'>=',180:'==',181:'!=',182:'*=',183:'/=',184:'+=',185:'-=',186:'Abs',187:'Sin',188:'Cos',189:'Tan',190:'Atan',191:'Exp',192:'Loge',193:'Sqrt',194:'Square',195:'FRand',196:'>>>',197:'IsA',198:'*=bf',
 199:'Min',200:'Max',201:'Clamp',202:'FMin',203:'FMax',204:'FClamp',205:'Lerp',206:'Smerp?',207:'Cos?',
 210:'~=',211:'-negV',212:'*vf',213:'*fv',214:'/vf',215:'+v',216:'-v',217:'==v',218:'!=v',219:'Dot',220:'Cross',221:'*=vf',222:'/=vf',223:'+=v',224:'-=v',225:'VSize',226:'Normal',227:'Invert?',228:'VRand',229:'MirrorVectorByNormal',
 241:'==bf?',242:'==o',243:'!=o',
 250:'++?',251:'--?',254:'==n',255:'!=n',
}
INFIX = set('&& ^^ || * / + - < > <= >= == != & ^ | << >> >>> ** % *= /= += -= ~= @ *vf *fv /vf +v -v ==v !=v *=vf /=vf +=v -=v ==o !=o ==n !=n'.split())

class Dis:
    def __init__(s, pkg): s.p = pkg
    def obj(s, i):
        if i > 0 and i <= len(s.p.exports): return s.p.exports[i-1]['name']
        if i < 0 and -i <= len(s.p.imports): return s.p.imports[-i-1]['name']
        return 'None' if i == 0 else f'?{i}'
    def run(s, b):
        s.b, s.i, s.m = b, 0, 0
        s.mem = bytearray(); s.mask = bytearray(); s.ops = []
        out = []
        while s.i < len(b):
            m = s.m
            try:
                e = s.expr()
            except Exception as ex:
                out.append((m, f'<err {ex} at {s.i}>')); break
            if e == 'EOS': break
            out.append((m, e))
        return out
    def raw(s, n, keep=True):
        s.mem += s.b[s.i:s.i+n]; s.mask += (b'\xff' if keep else b'\0') * n
    def u8(s): s.raw(1); v = s.b[s.i]; s.i += 1; s.m += 1; return v
    def u16(s): s.raw(2); v = struct.unpack_from('>H', s.b, s.i)[0]; s.i += 2; s.m += 2; return v
    def i32(s): s.raw(4); v = struct.unpack_from('>i', s.b, s.i)[0]; s.i += 4; s.m += 4; return v
    def f32(s): s.raw(4); v = struct.unpack_from('>f', s.b, s.i)[0]; s.i += 4; s.m += 4; return v
    def ref(s):
        s.mem += bytes(8); s.mask += bytes(8)
        v = struct.unpack_from('>i', s.b, s.i)[0]; s.i += 4; s.m += 8; return s.obj(v)
    def name(s): s.raw(8, False); v = struct.unpack_from('>i', s.b, s.i)[0]; s.i += 8; s.m += 8; return s.p.name(v, 0)
    def params(s):
        a = []
        while True:
            if s.b[s.i] == 0x16: s.u8(); return a
            a.append(s.expr())
    def expr(s):
        t = s.u8()
        if t == 0x00: return s.ref()
        if t == 0x01: return 'self.' + s.ref()
        if t == 0x02: return 'default.' + s.ref()
        if t == 0x03: return 'state.' + s.ref()
        if t == 0x04: return 'return ' + s.expr()
        if t == 0x05: p = s.ref(); s.u8(); return f'switch({s.expr()})'
        if t == 0x06: return f'goto {s.u16():#x}'
        if t == 0x07: o = s.u16(); return f'if !({s.expr()}) goto {o:#x}'
        if t == 0x08: return 'stop'
        if t == 0x09: s.u16(); s.u8(); return f'assert({s.expr()})'
        if t == 0x0A:
            o = s.u16()
            return 'default:' if o == 0xFFFF else f'case {s.expr()}: (next {o:#x})'
        if t == 0x0B: return 'nothing'
        if t == 0x0C:
            while True:
                n = s.name(); s.i32()
                if n == 'None': break
            return 'labeltable'
        if t == 0x0D: return 'goto ' + s.expr()
        if t == 0x0E: s.ref(); return s.expr()
        if t == 0x0F: l = s.expr(); return f'{l} = {s.expr()}'
        if t == 0x10: i = s.expr(); return f'{s.expr()}[{i}]'
        if t == 0x11: return f'new({s.expr()},{s.expr()},{s.expr()},{s.expr()})'
        if t in (0x12, 0x19):
            a = s.expr(); s.u16(); s.ref(); s.u8(); return f'{a}.{s.expr()}'
        if t == 0x13: c = s.ref(); return f'class<{c}>({s.expr()})'
        if t == 0x14: l = s.expr(); return f'{l} = {s.expr()}'
        if t == 0x15: return 'endparm'
        if t == 0x16: return ')'
        if t == 0x17: return 'self'
        if t == 0x18: s.u16(); return s.expr()
        if t == 0x1A: i = s.expr(); return f'{s.expr()}[{i}]'
        if t == 0x1B: n = s.name(); return f'{n}({", ".join(s.params())})'
        if t == 0x1C: n = s.ref(); return f'{n}({", ".join(s.params())})'
        if t == 0x1D: return str(s.i32())
        if t == 0x1E: return repr(s.f32())
        if t == 0x1F:
            j = s.b.index(0, s.i); v = s.b[s.i:j].decode('latin-1'); s.raw(j + 1 - s.i); s.m += j + 1 - s.i; s.i = j + 1; return repr(v)
        if t == 0x20: return s.ref()
        if t == 0x21: return "'" + s.name() + "'"
        if t == 0x22: return f'rot({s.i32()},{s.i32()},{s.i32()})'
        if t == 0x23: return f'vect({s.f32()},{s.f32()},{s.f32()})'
        if t == 0x24: return str(s.u8())
        if t == 0x25: return '0'
        if t == 0x26: return '1'
        if t == 0x27: return 'true'
        if t == 0x28: return 'false'
        if t == 0x29: return 'nparm ' + s.ref()
        if t == 0x2A: return 'None'
        if t == 0x2C: return str(s.u8())
        if t == 0x2D: return s.expr()
        if t == 0x2E: c = s.ref(); return f'{c}({s.expr()})'
        if t == 0x2F: e = s.expr(); s.u16(); return f'foreach {e}'
        if t in (0x30, 0x31): return 'iterpop' if t == 0x30 else 'iternext'
        if t in (0x32, 0x33): s.ref(); a = s.expr(); return f'{a} {"==" if t==0x32 else "!="} {s.expr()}'
        if t == 0x34:
            j = s.i
            while s.b[j] or s.b[j+1]: j += 2
            v = s.b[s.i:j].decode('utf-16-be','replace'); s.raw(j + 2 - s.i); s.m += j + 2 - s.i; s.i = j + 2; return repr(v)
        if t == 0x35: m = s.ref(); s.ref(); s.u8(); s.u8(); return f'{s.expr()}.{m}'
        if t == 0x36: return f'{s.expr()}.Length'
        if t == 0x37: n = s.name(); return f'global.{n}({", ".join(s.params())})'
        if t == 0x38: c = s.u8(); return f'cast{c:#x}({s.expr()})'
        if t == 0x39: a = s.expr(); return f'{a}.Insert({", ".join(s.params())})'
        if t == 0x3A: s.ref(); return 'return'
        if t in (0x3B,0x3C,0x3D,0x3E): a = s.params(); return f'delegcmp({a})'
        if t == 0x3F: return 'emptydelegate'
        if t == 0x40: a = s.expr(); return f'{a}.Remove({", ".join(s.params())})'
        if t == 0x42: s.u8(); s.ref(); n = s.name(); return f'{n}({", ".join(s.params())})'
        if t == 0x43: n = s.name(); s.ref(); return n
        if t == 0x44: l = s.expr(); return f'{l} = {s.expr()}'
        if t == 0x45:
            c = s.expr(); s.u16(); a = s.expr(); s.u16(); return f'({c} ? {a} : {s.expr()})'
        if t == 0x46: a = s.expr(); s.u16(); return f'{a}.Find({", ".join(s.params())})'
        if t == 0x47: a = s.expr(); s.u16(); return f'{a}.Find({", ".join(s.params())})'
        if t == 0x48: return 'out ' + s.ref()
        if t == 0x49:
            s.u16(); e = s.expr(); s.u8(); return f'defparm {e}'
        if t == 0x4A: return 'emptyparm'
        if t == 0x4B: return s.name()
        if t == 0x51: c = s.ref(); return f'{c}({s.expr()})'
        if t == 0x52: return f'iface({s.expr()})'
        if t == 0x53: return 'EOS'
        if t == 0x54: a = s.expr(); return f'{a}.Add({", ".join(s.params())})'
        if t == 0x55: a = s.expr(); s.u16(); return f'{a}.AddItem({", ".join(s.params())})'
        if t == 0x56: a = s.expr(); s.u16(); return f'{a}.RemoveItem({", ".join(s.params())})'
        if t == 0x57: a = s.expr(); s.u16(); return f'{a}.InsertItem({", ".join(s.params())})'
        if t == 0x58:
            a = s.expr(); b = s.expr(); f = s.u8(); c = s.expr(); s.u16(); return f'foreach {a}({b},{c})'
        if t == 0x59: a = s.expr(); s.u16(); return f'{a}.Sort({", ".join(s.params())})'
        if t == 0x5A: s.u16(); return 'editoronly'
        at = s.m - 1
        if 0x60 <= t <= 0x6F:
            n = ((t - 0x60) << 8) + s.u8()
        elif t >= 0x70:
            n = t
        else:
            raise ValueError(f'token {t:#x}')
        a = s.params()
        s.ops.append((at, n, a))
        op = NATIVES.get(n, f'native{n}')
        if op in INFIX and len(a) == 2: return f'({a[0]} {op} {a[1]})'
        if op in ('++','--'): return f'{a[0]}{op}'
        if op in ('++pre','--pre'): return f'{op[:2]}{a[0]}'
        return f'{op}({", ".join(a)})'

def function_script(pkg, e):
    b = pkg.blob(e)
    # netindex(4) + None(8) + Next + SuperField + Children + memsize + storagesize
    r = 4 + 8 + 12
    memsize, storsize = struct.unpack_from('>ii', b, r)
    return b[r + 8:r + 8 + storsize], memsize

if __name__ == '__main__':
    pkg = ax.Package(sys.argv[1])
    pat = sys.argv[2] if len(sys.argv) > 2 else ''
    d = Dis(pkg)
    for i, e in enumerate(pkg.exports, 1):
        if pkg.class_name(e) != 'Function': continue
        fp = pkg.full_path(e)
        if pat not in fp: continue
        code, ms = function_script(pkg, e)
        print(f'== {fp} (mem {ms})')
        for m, st in d.run(code):
            print(f'  {m:04x}: {st}')
