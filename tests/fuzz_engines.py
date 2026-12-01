#!/usr/bin/env python3
"""Differential fuzzer: random Log+ programs, run in the bytecode VM and in the tree walker, outputs must be identical."""
import random, subprocess, sys, os, tempfile
SAFE = bool(os.environ.get("SAFE"))
LOGL = sys.argv[1]; N = int(sys.argv[2]); SEED = int(sys.argv[3]) if len(sys.argv) > 3 else 1
VARS = ["a", "b", "c", "d", "s", "L"]
def num(r): return str(r.choice([0, 1, 2, 3, 5, 7, 10, -1, -4, 100, 255, 0.5, 2.5]))
def expr(r, depth=0):
    if depth > 3 or r.random() < 0.3:
        k = r.random()
        if k < 0.45: return r.choice(["a", "b", "c", "d"])
        if k < 0.8: return num(r)
        if SAFE: return r.choice(["L.length", "s.length", "true", "false"])
        if k < 0.88: return "'x'" if r.random() < .5 else "s"
        if k < 0.93: return r.choice(["true", "false", "null", "q9"])   # q9: undeclared -> error
        return r.choice(["L[%s]" % expr(r, 3), "L.length", "s.length", "s[%s]" % expr(r, 3)])
    k = r.random()
    if k < 0.55: return "(%s %s %s)" % (expr(r, depth + 1), r.choice(["+", "-", "*", "/", "%", "<", ">", "<=", ">=", "==", "!=", "&", "|", "^", "<<", ">>", "&&", "||", "**", "===", "??"] if not SAFE else ["+", "-", "*", "/", "%", "<", ">", "<=", ">=", "==", "!=", "&", "|", "^", "<<", ">>", "&&", "||"]), expr(r, depth + 1))
    if k < 0.65: return "(%s)" % ("!" + expr(r, depth + 1))
    if k < 0.72: return "(-%s)" % expr(r, depth + 1)
    if k < 0.8: return "(%s ? %s : %s)" % (expr(r, depth + 1), expr(r, depth + 1), expr(r, depth + 1))
    if k < 0.9: return "%s(%s)" % (r.choice(["abs", "floor", "sqrt", "max", "min"]), expr(r, depth + 1))
    return "(%s)" % expr(r, depth + 1)
def stmt(r, d, inloop, ind=""):
    k = r.random(); out = []
    if k < 0.28: out.append('Set:%s("Value;%s")' % (r.choice("abcd"), expr(r)))
    elif k < 0.34: out.append('Var:%s("Value;%s")' % (r.choice("abcdef"), expr(r)))
    elif k < 0.38: out.append('Var:%s:%s("Value;%s")' % (r.choice(["U8", "I32", "F32", "U16"]), r.choice("abcd"), expr(r)))
    elif k < 0.55: out.append('Print("{%s} {%s}")' % (expr(r), r.choice("abcd")))
    elif k < 0.65 and d < 3:
        out.append("If(%s)" % expr(r)); out.append("{"); out += block(r, d + 1, inloop)
        out.append("}")
        if r.random() < 0.4:
            if r.random() < 0.4: out.append("ElseIf(%s)" % expr(r)); out.append("{"); out += block(r, d + 1, inloop); out.append("}")
            out.append("Else"); out.append("{"); out += block(r, d + 1, inloop); out.append("}")
    elif k < 0.71 and d < 3:
        v = r.choice(["i", "j", "k"]); out.append("For:%s(%s,%s%s)" % (v, r.choice(["0", "1", "3", "a"]), r.choice(["4", "6", "b", "0"]), r.choice(["", "", ",1", ",2", ",-1", ",0", ",0.5"])))
        out.append("{"); out += block(r, d + 1, True); out.append("}")
    elif k < 0.75 and d < 3:
        out.append("Repeat(%s)" % r.choice(["0", "2", "4", "a", "-1"])); out.append("{"); out += block(r, d + 1, True); out.append("}")
    elif k < 0.8 and d < 3:
        out.append("Set:c(\"Value;0\")"); out.append("While(c<%s)" % r.choice(["3", "5", "b"])); out.append("{"); out.append('Set:c("Value;c+1")'); out += block(r, d + 1, True); out.append("}")
    elif k < 0.84 and d < 3:
        out.append("Try"); out.append("{"); out += block(r, d + 1, inloop); out.append("}"); out.append("Catch:e"); out.append("{"); out.append('Print("caught {e}")'); out.append("}")
    elif k < 0.87 and inloop: out.append(r.choice(["Break", "Continue"]))
    elif k < 0.89 and d < 3:
        out.append("Switch(%s)" % expr(r)); out.append("{"); out.append("Case(%s)" % num(r)); out.append("{"); out += block(r, d + 1, inloop); out.append("}"); out.append("Default"); out.append("{"); out.append('Print("dflt")'); out.append("}"); out.append("}")
    elif k < 0.92: out.append("%s += %s" % (r.choice("abcd"), num(r)))
    elif k < 0.95: out.append('Var:t%d("Value;%s")' % (r.randint(0, 3), expr(r)))
    elif k < 0.97: out.append('Push:L("Value;%s")' % expr(r))
    else: out.append('Print("v {a} {b} {c} {d}")')
    return out
def block(r, d, inloop):
    o = []
    for _ in range(r.randint(1, 4)): o += stmt(r, d, inloop)
    return o
def program(r):
    p = ["<log+>", 'Var:a("Value;%s")' % num(r), 'Var:b("Value;%s")' % num(r), 'Var:c("Value;%s")' % num(r), 'Var:d("Value;%s")' % num(r), 'Var:s("Text;hey")', 'Var:L("List;1,2,3")']
    if r.random() < 0.5:
        p += ["Def:fn(x)", "{"] + block(r, 1, False) + ['Return("Value;x+a")', "}"]
        p += ['Var:rv("Value;0")', 'Call:fn(%s)("Into;rv")' % expr(r, 2), 'Print("rv {rv}")']
    for _ in range(r.randint(3, 9)): p += stmt(r, 0, False)
    p += ['Print("end {a} {b} {c} {d}")']
    return "\n".join(p) + "\n"
def run(f, flag):
    try:
        res = subprocess.run([LOGL, f, "--no-window", "--plain", "--no-wait"] + flag, capture_output=True, text=True, timeout=4)
        return res.stdout + res.stderr + "rc=%d" % res.returncode
    except subprocess.TimeoutExpired: return "TIMEOUT"
bad = 0; ran = 0; errs = 0; fin = 0
d = tempfile.mkdtemp()
for n in range(N):
    r = random.Random(SEED * 100003 + n); src = program(r); f = os.path.join(d, "f.log+"); open(f, "w").write(src)
    a = run(f, []); b = run(f, ["--no-bytecode"])
    ran += 1
    if "Compilation aborted" in a: ran -= 1; continue
    if "ERROR" in a: errs += 1
    if "FINISHED" in a: fin += 1
    if a != b:
        bad += 1; open("/tmp/fuzz_fail_%d_%d.log+" % (SEED, n), "w").write(src)
        if bad <= 3: print("MISMATCH seed=%d n=%d" % (SEED, n)); print("--- bytecode:\n" + a[-600:]); print("--- tree:\n" + b[-600:])
print("programs=%d finished=%d runtime_errors=%d mismatches=%d" % (ran, fin, errs, bad))
sys.exit(1 if bad else 0)
