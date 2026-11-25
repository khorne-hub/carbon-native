#!/usr/bin/env python3
# SpeedBreaker. GPL-3.0-or-later (see COPYING).
#
# Fast registers: XenonRecomp's output reads and writes every guest register
# in the PPCContext (memory) on every instruction, and its guest loads and
# stores are volatile, which clobbers everything for the optimizer: a hot
# function's registers go to memory and back on each guest access. This
# rewrites chosen functions with the guest registers (r, f, v, cr, ctr, xer,
# lr, reserved, fpscr, msr) as C++ locals, loaded from ctx on entry and after
# each call, stored to ctx only where other code can see them: before calls
# (guest functions, indirect calls, mid-asm hooks) and returns, and only the
# ones written since the last sync. Where it is safe (see NvSafe), its guest
# loads and stores are plain instead of volatile. The save/restore helpers
# (__savegprlr_N, ...) are inlined.
#
# Correct by construction: a function with anything it doesn't know (an
# unknown call, setjmp, ctx used some other way, a recompiler error) is left
# as it was. Each rewritten function is a weak sub_X that takes over the
# recompiler's own weak alias of __imp__sub_X (linked as objects, ahead of
# the recompiled library), so the runtime's hooks (strong) still win; with
# g_sbFastRegsOff set it calls the recompiled __imp__sub_X instead (A/B).
#
# The output is generated from the player's own default.xex (through
# XenonRecomp's output) at build time and never committed.
#
#   fast_regs.py --ppc <XenonRecomp output dir> --list <functions.txt> --out <dir> [--files N]
#                [--config <recompiler toml>] [--report <file>]
#   fast_regs.py ... --harness <file.cpp>: the rewritten functions as __fast__sub_X only (a local A/B test).
import argparse
import os
import re
import sys

REG = r'(?:r\d+|f\d+|v\d+|cr\d|ctr|xer|lr|reserved|fpscr|msr)'
REG_RE = re.compile(r'\bctx\.(' + REG + r')\b')
LABEL_RE = re.compile(r'^(loc_[0-9A-F]+):$')
CALL_RE = re.compile(r'^\s*([A-Za-z_]\w*)\(ctx, base\);$')
INDIRECT_RE = re.compile(r'^\s*PPC_CALL_INDIRECT_FUNC\((.*)\);$')
GOTO_RE = re.compile(r'^\s*goto (loc_[0-9A-F]+);$')
IF_GOTO_RE = re.compile(r'^\s*if \((.*)\) goto (loc_[0-9A-F]+);$')
IF_RETURN_RE = re.compile(r'^\s*if \((.*)\) return;$')
IF_OPEN_RE = re.compile(r'^\s*if \((.*)\) \{$')
SWITCH_RE = re.compile(r'^\s*switch \((.*)\) \{$')
CASE_RE = re.compile(r'^\s*case [-\d]+:$')
FOR_RE = re.compile(r'^\s*for \(.*\)$')
FREE_CALL_RE = re.compile(r'^\s*([A-Za-z_]\w*)\((.*)\);$')
LOAD_RE = re.compile(r'PPC_LOAD_U(8|16|32|64)\(')

TYPES = {'r': 'PPCRegister', 'f': 'PPCRegister', 'v': 'PPCVRegister', 'c': 'PPCCRRegister'}
SPECIAL_TYPES = {'ctr': 'PPCRegister', 'reserved': 'PPCRegister', 'xer': 'PPCXERRegister', 'lr': 'uint64_t',
                 'fpscr': 'PPCFPSCRRegister', 'msr': 'uint32_t'}

# Statement-level calls that don't see ctx (beside the register arguments, by value).
HELPERS = re.compile(r'^(memset|memcpy|memmove|ppc_vupkd3d128|ppc_vpkd3d128|simde_\w+|__builtin_\w+|__atomic_thread_fence|'
                     r'PPC_STORE_U\d+|PPC_MM_STORE_U\d+)$')


def reg_type(r):
    if r in SPECIAL_TYPES:
        return SPECIAL_TYPES[r]
    return TYPES[r[0]]


def reg_key(r):
    order = 'rfvcxlpm'
    if r in SPECIAL_TYPES:
        return (9, r)
    return (order.index(r[0]), int(re.sub(r'\D', '', r) or 0))


class Skip(Exception):
    pass


def written_regs(line):
    """Registers a statement may write."""
    out = set()
    s = line.strip()
    # The statement's lvalue: ctx.REG[.member][[index]] op= ...
    m = re.match(r'^ctx\.(' + REG + r')\b(?:\.\w+)?(?:\[[^\]]*\])?\s*(?:[-+*/%|&^]|<<|>>)?=(?!=)', s)
    if m:
        out.add(m.group(1))
    for m in re.finditer(r'(?:\+\+|--)ctx\.(' + REG + r')\b|\bctx\.(' + REG + r')\b(?:\.\w+)?(?:\[[^\]]*\])?(?:\+\+|--)', line):
        out.add(m.group(1) or m.group(2))
    for m in REG_RE.finditer(line):
        r = m.group(1)
        after = line[m.end():]
        before = line[:m.start()]
        # A method (compare, setFromMask, the fpscr's): they write the register.
        if re.match(r'\.\w+\s*(?:\(|<(?![<=]))', after):
            out.add(r)
            continue
        # The first argument of a store (simde_mm_store_*): written through a pointer.
        if re.search(r'store\w*\(\s*(?:\([^()]*\)\s*)?$', before):
            out.add(r)
            continue
        # The destination of the D3D pack/unpack helpers.
        if re.search(r'ppc_v(?:up|p)kd3d128\(\s*$', before):
            out.add(r)
            continue
        # The whole register as an argument (by reference): conservatively written.
        if re.match(r'\s*[,)]', after) and re.search(r'[(,]\s*$', before):
            if not re.search(r'compare<[^>]*>\(.*$', before) or r != 'xer':
                out.add(r)
    return out


def body_of(lines, start):
    """Lines of the function whose PPC_FUNC_IMPL line is lines[start], up to its closing '}'."""
    out = []
    for i in range(start + 1, len(lines)):
        if lines[i] == '}':
            return out
        out.append(lines[i])
    raise Skip('no closing brace')


class Index:
    """Where each function of the recompiled output is: name -> (file, line)."""

    def __init__(self, ppc):
        self.ppc = ppc
        self.where = {}
        self.cache = {}
        self.decls = {}  # mid-asm hooks: name -> their extern declaration
        for f in sorted(os.listdir(ppc)):
            if not (f.startswith('ppc_recomp.') and f.endswith('.cpp')):
                continue
            with open(os.path.join(ppc, f), encoding='utf-8', errors='replace') as h:
                for i, line in enumerate(h):
                    if line.startswith('PPC_FUNC_IMPL(__imp__'):
                        self.where[line[len('PPC_FUNC_IMPL(__imp__'):line.index(')')]] = (f, i)
                    elif line.startswith('extern void '):
                        m = re.match(r'^extern void (\w+)\(.*\);$', line.rstrip())
                        if m:
                            self.decls[m.group(1)] = m.group(0)

    def lines(self, f):
        if f not in self.cache:
            with open(os.path.join(self.ppc, f), encoding='utf-8', errors='replace') as h:
                self.cache[f] = h.read().split('\n')
        return self.cache[f]

    def body(self, name):
        f, i = self.where[name]
        return body_of(self.lines(f), i)


def strip_body(raw, name):
    out = []
    for line in raw:
        s = line.strip()
        if s.startswith('// ERROR'):
            raise Skip('recompiler error')
        if s.startswith('//') or s == '' or s == 'PPC_FUNC_PROLOGUE();':
            continue
        out.append(line.rstrip())
    return out


def helper_body(index, name, cache):
    """A save/restore helper's statements, to inline (None: not straight-line)."""
    if name in cache:
        return cache[name]
    res = None
    if name in index.where:
        lines = strip_body(index.body(name), name)
        if lines and lines[-1].strip() == 'return;':
            lines = lines[:-1]
        ok = all(not (LABEL_RE.match(l.strip()) or 'goto' in l or 'return' in l or CALL_RE.match(l)
                      or 'PPC_CALL_INDIRECT_FUNC' in l or l.strip() in ('{', '}')) for l in lines)
        decls = [l for l in lines if re.match(r'^\s*(uint\d+_t|PPCRegister|PPCVRegister|simde__\w+) \w+\{\};$', l)]
        res = lines if ok else None
        if res is not None and decls:
            res = ['\t{'] + ['\t' + l for l in lines] + ['\t}']
    cache[name] = res
    return res


def is_helper(name):
    return re.match(r'^__(save|rest)(gprlr|fpr|vmx)_\d+$', name) is not None


class Fn:
    pass


def analyze(index, name, hooks, helper_cache):
    """Parse a function into statements and check it's one this rewrite knows."""
    raw = index.body(name)
    lines = strip_body(raw, name)
    # Inline the save/restore helpers.
    out = []
    for line in lines:
        m = CALL_RE.match(line)
        if m and is_helper(m.group(1)):
            h = helper_body(index, m.group(1), helper_cache)
            if h is not None:
                out.extend(h)
                continue
        out.append(line)
    lines = out
    fn = Fn()
    fn.name = name
    fn.lines = lines
    fn.kinds = []
    used = set()
    for line in lines:
        s = line.strip()
        if 'ctx = ' in s or ' = ctx;' in s or 'PPCContext' in s:
            raise Skip('setjmp (ctx copied)')
        # Every ctx use must be a register or a (ctx, base) call.
        rest = REG_RE.sub('', line).replace('(ctx, base)', '')
        if re.search(r'\bctx\b', rest):
            raise Skip('ctx used otherwise: ' + s[:80])
        if LABEL_RE.match(s):
            kind = 'label'
        elif CALL_RE.match(line):
            kind = 'call'
        elif INDIRECT_RE.match(line):
            kind = 'call'
        elif 'PPC_CALL_INDIRECT_FUNC' in s:
            raise Skip('indirect call in an expression')
        elif GOTO_RE.match(line):
            kind = 'goto'
        elif IF_GOTO_RE.match(line):
            kind = 'ifgoto'
        elif s == 'return;':
            kind = 'return'
        elif IF_RETURN_RE.match(line):
            kind = 'ifreturn'
        elif 'return' in s:
            raise Skip('return in an expression')
        elif IF_OPEN_RE.match(line):
            kind = 'ifopen'
        elif SWITCH_RE.match(line):
            kind = 'switch'
        elif CASE_RE.match(line):
            kind = 'case'
        elif s == 'default:':
            kind = 'default'
        elif s == '{':
            kind = 'open'
        elif s == '}':
            kind = 'close'
        elif s == '__builtin_unreachable();':
            kind = 'unreachable'
        elif FOR_RE.match(line):
            kind = 'for'
        elif 'goto' in s or re.search(r'\b(while|do|else)\b', s):
            raise Skip('control flow: ' + s[:80])
        else:
            m = FREE_CALL_RE.match(line)
            if m and not HELPERS.match(m.group(1)) and '.' not in m.group(1):
                if m.group(1) in hooks:
                    kind = 'hook'
                else:
                    raise Skip('unknown call ' + m.group(1))
            else:
                kind = 'stmt'
        fn.kinds.append(kind)
        used.update(REG_RE.findall(line))
    if any(k == 'for' for k in fn.kinds):
        # A for's body is the next line: a single statement.
        for i, k in enumerate(fn.kinds):
            if k == 'for' and (i + 1 >= len(fn.kinds) or fn.kinds[i + 1] != 'stmt'):
                raise Skip('for without a single statement')
    fn.used = used
    # The FP environment: the recompiler sets the host's flush-to-zero (and rounding) before float ops, with an
    # asm the optimizer doesn't order float math against; each float statement is pinned instead (see pins).
    fn.fpmode = None
    fn.hooks = sorted(set(FREE_CALL_RE.match(l).group(1) for l, k in zip(lines, fn.kinds) if k == 'hook'))
    fn.writes = [written_regs(l) if k in ('stmt', 'ifopen', 'ifgoto', 'ifreturn', 'switch') else set()
                 for l, k in zip(lines, fn.kinds)]
    return fn


def dirty_sets(fn, through=frozenset()):
    """Per statement, the registers that may differ from ctx there (written since entry or the last call;
    `through`: stored to ctx at each write, never different)."""
    labels = {}
    for i, (l, k) in enumerate(zip(fn.lines, fn.kinds)):
        if k == 'label':
            labels[l.strip()[:-1]] = i
    IN = {name: set() for name in labels}
    at = [None] * len(fn.lines)
    end = None
    for _ in range(100):
        changed = False

        def join(label, d):
            nonlocal changed
            if label not in IN:
                raise Skip('goto to a label outside: ' + label)
            if d is not None and not d <= IN[label]:
                IN[label] |= d
                changed = True

        d = set()
        stack = []
        for i, (l, k) in enumerate(zip(fn.lines, fn.kinds)):
            if k == 'label':
                name = l.strip()[:-1]
                d = set(IN[name]) if d is None else d | IN[name]
                at[i] = d
                continue
            at[i] = None if d is None else set(d)
            if k == 'ifopen':
                stack.append(('if', None if d is None else set(d)))
                continue
            if k == 'switch':
                stack.append(('switch', None if d is None else set(d)))
                continue
            if k == 'open':
                stack.append(('open', None))
                continue
            if k == 'close':
                if not stack:
                    raise Skip('unbalanced braces')
                what, saved = stack.pop()
                if what == 'if':
                    if saved is not None:
                        d = saved if d is None else d | saved
                elif what == 'switch':
                    d = None if d is None else d  # default: unreachable (checked below)
                continue
            if k in ('case', 'default'):
                if not stack or stack[-1][0] != 'switch':
                    raise Skip('case outside a switch')
                saved = stack[-1][1]
                d = None if saved is None else set(saved)
                continue
            if d is None:
                continue
            if k == 'goto':
                join(GOTO_RE.match(l).group(1), d)
                d = None
            elif k == 'ifgoto':
                d |= fn.writes[i] - through
                join(IF_GOTO_RE.match(l).group(2), d)
            elif k in ('call', 'hook'):
                d = set()
            elif k == 'return':
                d = None
            elif k == 'ifreturn':
                d |= fn.writes[i] - through
            elif k == 'unreachable':
                d = None
            else:
                d |= fn.writes[i] - through
        end = d
        if stack:
            raise Skip('unbalanced braces')
        if not changed:
            break
    else:
        raise Skip('no fixpoint')
    return at, end


def write_through(fn, nv):
    """The registers better stored to ctx at each write than at each sync point where they may be dirty:
    a loop with a call in it would store a register written before the loop at every call (the dirty sets
    are per site). Costs weighted by loop depth (x8 a level); a write in a call-free innermost loop of a
    function with plain guest accesses costs a level less (the optimizer keeps such a store out of the loop)."""
    at, end = dirty_sets(fn)
    n = len(fn.lines)
    spans = loops(fn)
    depth = [0] * n
    inner = [None] * n  # the innermost loop around each statement
    for a, b in sorted(spans, key=lambda x: x[0] - x[1]):  # widest first: narrower ones overwrite
        for i in range(a, b + 1):
            depth[i] += 1
            inner[i] = (a, b)
    callfree = {sp: not any(fn.kinds[i] in ('call', 'hook') for i in range(sp[0], sp[1] + 1)) for sp in spans}
    weight = [8 ** min(d, 6) for d in depth]
    flush_cost, write_cost = {}, {}
    for i, k in enumerate(fn.kinds):
        if k in ('call', 'hook', 'return', 'ifreturn') and at[i]:
            for r in at[i]:
                flush_cost[r] = flush_cost.get(r, 0) + weight[i]
        if fn.writes[i]:
            w = weight[i]
            if nv and inner[i] is not None and callfree[inner[i]]:
                w = max(1, w // 8)
            for r in fn.writes[i]:
                write_cost[r] = write_cost.get(r, 0) + w
    for r in end or ():
        flush_cost[r] = flush_cost.get(r, 0) + 1
    # Only registers every write of which is a plain statement (the store goes right after it).
    bad = set()
    for i, k in enumerate(fn.kinds):
        if k != 'stmt':
            bad |= fn.writes[i]
    return frozenset(r for r in flush_cost if r not in bad and r != 'fpscr' and write_cost.get(r, 0) <= flush_cost[r])


def valid_sets(fn, all_regs):
    """Calls mode: per statement, the registers whose local holds their value there on every path (loaded on
    entry; written since; not since the last call, after which ctx has it)."""
    labels = {}
    for i, (l, k) in enumerate(zip(fn.lines, fn.kinds)):
        if k == 'label':
            labels[l.strip()[:-1]] = i
    full = frozenset(all_regs)
    IN = {name: set(full) for name in labels}  # a must-analysis: start full, shrink
    jumped = {name: False for name in labels}
    at = [None] * len(fn.lines)
    for _ in range(200):
        changed = False

        def join(label, v):
            nonlocal changed
            if label not in IN:
                raise Skip('goto to a label outside: ' + label)
            if v is None:
                return
            new = IN[label] & v if jumped[label] else set(v)
            if not jumped[label] or new != IN[label]:
                IN[label] = new
                jumped[label] = True
                changed = True

        v = set(full)
        stack = []
        for i, (l, k) in enumerate(zip(fn.lines, fn.kinds)):
            if k == 'label':
                name = l.strip()[:-1]
                if jumped[name]:
                    v = set(IN[name]) if v is None else v & IN[name]
                elif v is None:
                    v = set()  # never jumped to and nothing falls through: unreachable, assume nothing
                at[i] = set(v)
                continue
            at[i] = None if v is None else set(v)
            if k == 'ifopen':
                stack.append(('if', None if v is None else set(v)))
                continue
            if k == 'switch':
                stack.append(('switch', None if v is None else set(v)))
                continue
            if k == 'open':
                stack.append(('open', None))
                continue
            if k == 'close':
                what, saved = stack.pop()
                if what == 'if' and saved is not None:
                    v = saved if v is None else v & saved
                continue
            if k in ('case', 'default'):
                saved = stack[-1][1]
                v = None if saved is None else set(saved)
                continue
            if v is None:
                continue
            if k == 'goto':
                join(GOTO_RE.match(l).group(1), v)
                v = None
            elif k == 'ifgoto':
                join(IF_GOTO_RE.match(l).group(2), v)
            elif k in ('call', 'hook'):
                v = set()
            elif k in ('return', 'unreachable'):
                v = None
            else:
                v |= fn.writes[i]
        if not changed:
            break
    else:
        raise Skip('no fixpoint (valid)')
    return at


def loops(fn):
    """(label line, back-edge line) of each backward goto."""
    labels = {}
    out = []
    for i, (l, k) in enumerate(zip(fn.lines, fn.kinds)):
        if k == 'label':
            labels[l.strip()[:-1]] = i
        elif k in ('goto', 'ifgoto'):
            m = GOTO_RE.match(l) or IF_GOTO_RE.match(l)
            target = m.groups()[-1]
            if target in labels:
                out.append((labels[target], i))
    return out


def call_args(line, start):
    """The top-level arguments of the call whose '(' is at line[start - 1]."""
    args, depth, j, cur = [], 0, start, start
    while j < len(line):
        c = line[j]
        if c in '([':
            depth += 1
        elif c in ')]':
            if depth == 0:
                args.append(line[cur:j])
                return args
            depth -= 1
        elif c == ',' and depth == 0:
            args.append(line[cur:j])
            cur = j + 1
        j += 1
    return args


def guest_accesses(line):
    """(loads, stores): the address expressions of a line's guest memory accesses."""
    loads, stores = [], []
    for m in LOAD_RE.finditer(line):
        loads.extend(call_args(line, m.end())[:1])
    for m in re.finditer(r'\bsimde_mm_load\w*\(', line):
        args = call_args(line, m.end())
        if args and 'base' in args[0]:
            loads.append(args[0])
    for m in re.finditer(r'\bPPC_STORE_U\d+\(|\bmemset\(|\bmemcpy\(|\bsimde_mm_store\w*\(', line):
        args = call_args(line, m.end())
        if args and ('base' in args[0] or m.group(0).startswith('PPC_STORE')):
            stores.append(args[0])
    return loads, stores


def addr_regs(addr):
    """The registers an address depends on; None when it uses a temporary (ea, temp, i): taken as varying."""
    if re.search(r'\b(ea|temp|i)\b', addr):
        return None
    return set(REG_RE.findall(addr))


def nv_safe(fn):
    """Whether plain (non-volatile) guest loads and stores are safe here: no fences, reservations,
    timebase or mid-asm hooks (cross-thread protocols), and no call-free loop that reads a guest
    address it doesn't change (a polled flag the optimizer could hoist out of the loop)."""
    text = '\n'.join(fn.lines)
    for bad, why in (('__atomic', 'fence'), ('reserved', 'reservation'), ('PPC_QUERY_TIMEBASE', 'timebase'),
                     ('msr', 'msr'), ('PPC_MM_', 'mmio')):
        if bad in text:
            return False, why
    if any(k == 'hook' for k in fn.kinds):
        return False, 'mid-asm hook'
    for a, b in loops(fn):
        span = range(a, b + 1)
        if any(fn.kinds[i] in ('call', 'hook') for i in span):
            continue
        written = set()
        loads, stores = [], []
        for i in span:
            written |= fn.writes[i]
            ld, st = guest_accesses(fn.lines[i])
            loads += ld
            stores += st
        store_regs = [addr_regs(x) for x in stores]
        for addr in loads:
            regs = addr_regs(addr)
            if regs is None or regs & written:
                continue  # the address changes in the loop
            if regs and regs <= {'r1'}:
                continue  # the stack
            # A loop-invariant guest load: the optimizer may hoist it out of the loop unless a
            # store in the loop could alias it (another base it can't tell apart).
            if any(sr is None or sr != regs for sr in store_regs):
                continue
            return False, 'loop polls ' + addr.strip()[:40]
    return True, ''


def flush(regs):
    return ' '.join('ctx.%s = L_%s;' % (r, r) for r in sorted(regs, key=reg_key))


def reload(regs):
    return ' '.join('L_%s = ctx.%s;' % (r, r) for r in sorted(regs, key=reg_key))


def local(line):
    return REG_RE.sub(lambda m: 'L_' + m.group(1), line)


FLOATY = re.compile(r'\bctx\.(?:f\d+|v\d+)\b|\btemp\.f(?:32|64)\b|\bvTemp\.f32\b')


def pins(line, writes):
    """A float statement pinned between volatile empty asms: its float inputs (the registers and temporaries it
    names) go through one before it and what it writes through one after. Volatile asms keep their order, the
    recompiler's FPCR switches are volatile asms too, so the statement stays between the same switches as in
    the recompiled code (the optimizer takes the FP environment as constant and would move it), and its inputs
    are opaque, as when they came from memory (no narrowing of double(float(sqrt(x))), say). Nothing at run time."""
    if not FLOATY.search(line):
        return '', ''
    regs = set(REG_RE.findall(line))

    def pin(r):
        if re.match(r'^f\d+$', r):
            return 'SB_PIN_F(L_%s);' % r
        if re.match(r'^v\d+$', r):
            return 'SB_PIN_V(L_%s);' % r
        if re.match(r'^cr\d$', r):
            return 'SB_PIN_CR(L_%s);' % r
        if re.match(r'^r\d+$', r) or r in ('ctr', 'reserved'):
            return 'SB_PIN_R(L_%s);' % r
        return ''
    pre = ' '.join(pin(r) for r in sorted(regs, key=reg_key) if re.match(r'^[fv]\d+$', r))
    if re.search(r'\btemp\b', line):
        pre += ' SB_PIN_T(temp);'
    if re.search(r'\bvTemp\b', line):
        pre += ' SB_PIN_VT(vTemp);'
    post = ' '.join(pin(r) for r in sorted(writes, key=reg_key))
    if re.match(r'^\s*temp\.\w+\s*=', line):
        post += ' SB_PIN_T(temp);'
    if re.match(r'^\s*(?:simde_mm_store\w*\(\s*(?:\([^)]*\))?\s*)?vTemp\b', line):
        post += ' SB_PIN_VT(vTemp);'
    return pre.strip(), post.strip()


def launder(regs):
    """Each float register written, made opaque to the optimizer (an empty asm): in ctx, the recompiled code's
    next instruction reads it back from memory, so the optimizer never sees that a double is a widened float
    or what it came from (it narrows double(float(sqrt(x))) to a float sqrt, say, which gives another NaN)."""
    return ''.join(' __asm__("" : "+w"(L_%s.f64));' % r for r in sorted(regs, key=reg_key) if re.match(r'^f\d+$', r))


def checkable(fn):
    """Whether a check variant can run it on its own: a leaf whose guest memory accesses are all
    PPC_LOAD/PPC_STORE (no base + ... in memset or vector accesses), without timebase or atomics."""
    text = '\n'.join(fn.lines)
    if any(k in ('call', 'hook') for k in fn.kinds):
        return False
    if re.search(r'\bbase\b', text) or 'PPC_QUERY_TIMEBASE' in text or '__atomic' in text or 'reserved' in text:
        return False
    return True


def ck_macros(line):
    line = re.sub(r'\bPPC_LOAD_U(\d+)\(', r'PPC_CK_LOAD_U\1(', line)
    return re.sub(r'\bPPC_STORE_U(\d+)\(', r'PPC_CK_STORE_U\1(', line)


def emit_calls(fn, nv, harness, variant, head):
    """A function with calls: every register write also stored to ctx (ctx is always current, nothing to sync at
    calls), reads from the local where it holds the value on every path, else loaded from ctx right before
    (after a call). Like the recompiled code with its reloads after each guest access gone; with plain guest
    accesses the optimizer drops the ctx stores a later write overwrites before anything can see them."""
    used = sorted(fn.used, key=reg_key)
    out = list(head)
    restore = assert_ = ''
    if fn.fpmode:
        out.append('\tPPCFPSCRRegister L_fpscr = ctx.fpscr;')
        out.append('\tuint32_t L_fz = SbFzAssert<%s>(L_fpscr.csr);' % fn.fpmode)
        restore = 'SbFzRestore(L_fpscr, L_fz);'
        assert_ = 'L_fpscr = ctx.fpscr; L_fz = SbFzAssert<%s>(L_fpscr.csr);' % fn.fpmode
    for r in used:
        if r != 'fpscr' or not fn.fpmode:
            out.append('\t%s L_%s = ctx.%s;' % (reg_type(r), r, r))
    regs_all = set(used) - ({'fpscr'} if fn.fpmode else set())
    at = valid_sets(fn, regs_all)

    def need(i, line):
        v = at[i]
        if v is None:
            return []
        return sorted((set(REG_RE.findall(line)) & regs_all) - v, key=reg_key)

    pending = None
    for i, (l, k) in enumerate(zip(fn.lines, fn.kinds)):
        if variant == 'ck':
            l = ck_macros(l)
        elif nv:
            l = re.sub(r'\bPPC_LOAD_U(\d+)\(', r'PPC_NV_LOAD_U\1(', l)
            l = re.sub(r'\bPPC_STORE_U(\d+)\(', r'PPC_NV_STORE_U\1(', l)
        if k == 'hook':
            out.append('\t{ %s %s %s }' % (restore, l.strip(), assert_))
            continue
        loads = need(i, l)
        for_body = pending == i
        if k == 'for':
            # The loop's body is the next line: its loads go before the for.
            loads = sorted(set(loads) | set(need(i + 1, fn.lines[i + 1])), key=reg_key)
            pending = i + 1
        elif pending == i:
            loads = []
            pending = None
        pre = reload(loads)
        if k == 'label':
            out.append(l)
        elif k == 'call':
            out.append('\t{ %s %s %s %s }' % (pre, restore, local(l).strip(), assert_))
        elif k in ('return', 'ifreturn'):
            out.append('\t' + pre + ' ' + local(l).strip().replace('return;', '{ %s return; }' % restore))
        elif k in ('case', 'default', 'close', 'open', 'unreachable', 'goto'):
            out.append(local(l))
        else:
            post = flush(fn.writes[i]) if k == 'stmt' else ''
            p1, p2 = pins(fn.lines[i], fn.writes[i]) if k == 'stmt' and not for_body else ('', '')
            pre = (pre + ' ' + p1).strip()
            post = (p2 + ' ' + post).strip()
            out.append('\t' + pre + ' ' + local(l).strip() + ' ' + post if (pre or post) else local(l))
    out.append('\t' + restore)
    out.append('}')
    return out


def emit(fn, nv, harness, variant=None):
    """The rewritten function. variant='ck': its check twin (guest memory through the check's overlay)."""
    through = write_through(fn, nv and variant is None)
    at, end = dirty_sets(fn, through)
    used = sorted(fn.used, key=reg_key)
    out = []
    ret_name = fn.name
    check = not harness and variant is None and checkable(fn)
    if harness:
        out.append('extern "C" PPC_FUNC(__fast__%s) {' % ret_name)
    elif variant == 'ck':
        out.append('extern "C" PPC_FUNC(__ckfast__%s) {' % ret_name)
    else:
        out.append('extern "C" PPC_FUNC(__fast__%s) {' % ret_name)
        if check:
            out.append('\tif (__builtin_expect(g_sbFastRegsOff, 0)) { if (g_sbFastRegsOff == 2) SbFastCheck(ctx, base, '
                       '__ckfast__%s, __ckorig__%s, __imp__%s, 0x%s); else __imp__%s(ctx, base); return; }'
                       % (ret_name, ret_name, ret_name, ret_name[4:], ret_name))
        else:
            out.append('\tif (__builtin_expect(g_sbFastRegsOff, 0)) { __imp__%s(ctx, base); return; }' % ret_name)
    out.append('\tPPC_FUNC_PROLOGUE();')
    if any(k in ('call', 'hook') for k in fn.kinds):
        out = emit_calls(fn, nv, harness, variant, out)
        if not harness and variant is None:
            out.append('__attribute__((weak, alias("__fast__%s"))) PPC_FUNC(%s);' % (ret_name, ret_name))
        return '\n'.join(out) + '\n'
    # The function's flush-to-zero direction, set in the host's FPCR before its registers are loaded (and again
    # after each call, before they're reloaded): every float op it does depends on those loads, which can't move
    # above it. Before calls and returns the FPCR goes back to what ctx says (what the recompiled code would have
    # there), after a barrier its stores of float results can't cross.
    restore = ''
    if fn.fpmode:
        out.append('\tPPCFPSCRRegister L_fpscr = ctx.fpscr;')
        out.append('\tuint32_t L_fz = SbFzAssert<%s>(L_fpscr.csr);' % fn.fpmode)
        restore = 'SbFzRestore(L_fpscr, L_fz);'
    for r in used:
        if r != 'fpscr' or not fn.fpmode:
            out.append('\t%s L_%s = ctx.%s;' % (reg_type(r), r, r))
    reload_all = reload(used)
    if fn.fpmode:
        reload_all = 'L_fpscr = ctx.fpscr; L_fz = SbFzAssert<%s>(L_fpscr.csr); %s' % (
            fn.fpmode, reload([r for r in used if r != 'fpscr']))
    for i, (l, k) in enumerate(zip(fn.lines, fn.kinds)):
        d = at[i] or set()
        if variant == 'ck':
            l = ck_macros(l)
        elif nv:
            l = re.sub(r'\bPPC_LOAD_U(\d+)\(', r'PPC_NV_LOAD_U\1(', l)
            l = re.sub(r'\bPPC_STORE_U(\d+)\(', r'PPC_NV_STORE_U\1(', l)
        if k == 'call':
            out.append('\t{ %s %s %s %s }' % (flush(d), restore, local(l).strip(), reload_all))
        elif k == 'hook':
            # Mid-asm hooks take ctx's registers by reference: theirs, synced around the call.
            out.append('\t{ %s %s %s %s }' % (flush(d), restore, l.strip(), reload_all))
        elif k in ('return', 'ifreturn'):
            out.append(local(l).replace('return;', '{ %s %s return; }' % (flush(d), restore)))
        elif k == 'stmt':
            p1, p2 = pins(fn.lines[i], fn.writes[i]) if not (i > 0 and fn.kinds[i - 1] == 'for') else ('', '')
            post = (p2 + ' ' + flush(fn.writes[i] & through)).strip()
            out.append(('\t' + p1 + ' ' + local(l).strip() + ' ' + post) if (p1 or post) else local(l))
        else:
            out.append(local(l))
    if end is not None:
        out.append('\t%s %s' % (flush(end), restore))
    out.append('}')
    if not harness and variant is None:
        out.append('__attribute__((weak, alias("__fast__%s"))) PPC_FUNC(%s);' % (ret_name, ret_name))
    text = '\n'.join(out) + '\n'
    if check:
        # NFSMW_FAST_REGS=check: the recompiled code (helpers inlined) and the rewrite, each on its own
        # copy of ctx with guest stores kept aside, compared; then the recompiled function for real.
        ck = ['extern "C" PPC_FUNC(__ckorig__%s) {' % ret_name, '\tPPC_FUNC_PROLOGUE();']
        ck += [ck_macros(l) for l in fn.lines]
        ck.append('}')
        text = '\n'.join(ck) + '\n' + emit(fn, nv, harness, 'ck') + text
    return text


HEADER = '''// Generated by scripts/fast_regs.py from the recompiled code of the player's own
// default.xex: never committed. The guest registers as locals (see the script).
#include "ppc_recomp_shared.h"

extern "C" unsigned char g_sbFastRegsOff;  // runtime/cpu/fast_regs.cpp: 1 = the recompiled functions

typedef uint16_t __attribute__((aligned(1))) sb_nv_u16;
typedef uint32_t __attribute__((aligned(1))) sb_nv_u32;
typedef uint64_t __attribute__((aligned(1))) sb_nv_u64;
#define PPC_NV_LOAD_U8(x) (*(uint8_t*)(base + (x)))
#define PPC_NV_LOAD_U16(x) __builtin_bswap16(*(sb_nv_u16*)(base + (x)))
#define PPC_NV_LOAD_U32(x) __builtin_bswap32(*(sb_nv_u32*)(base + (x)))
#define PPC_NV_LOAD_U64(x) __builtin_bswap64(*(sb_nv_u64*)(base + (x)))
#define PPC_NV_STORE_U8(x, y) (*(uint8_t*)(base + (x)) = (y))
#define PPC_NV_STORE_U16(x, y) (*(sb_nv_u16*)(base + (x)) = __builtin_bswap16(y))
#define PPC_NV_STORE_U32(x, y) (*(sb_nv_u32*)(base + (x)) = __builtin_bswap32(y))
#define PPC_NV_STORE_U64(x, y) (*(sb_nv_u64*)(base + (x)) = __builtin_bswap64(y))
// NFSMW_FAST_REGS=check (runtime/cpu/fast_regs.cpp): guest memory through the check's overlay.
extern "C" uint64_t SbCkLoad(uint8_t* base, uint32_t address, int size);
extern "C" void SbCkStore(uint8_t* base, uint32_t address, uint64_t value, int size);
extern "C" void SbFastCheck(PPCContext& ctx, uint8_t* base, PPCFunc* fast, PPCFunc* orig, PPCFunc* real, uint32_t guest);
#define PPC_CK_LOAD_U8(x) uint8_t(SbCkLoad(base, (x), 1))
#define PPC_CK_LOAD_U16(x) uint16_t(SbCkLoad(base, (x), 2))
#define PPC_CK_LOAD_U32(x) uint32_t(SbCkLoad(base, (x), 4))
#define PPC_CK_LOAD_U64(x) uint64_t(SbCkLoad(base, (x), 8))
#define PPC_CK_STORE_U8(x, y) SbCkStore(base, (x), uint64_t(y), 1)
#define PPC_CK_STORE_U16(x, y) SbCkStore(base, (x), uint64_t(y), 2)
#define PPC_CK_STORE_U32(x, y) SbCkStore(base, (x), uint64_t(y), 4)
#define PPC_CK_STORE_U64(x, y) SbCkStore(base, (x), uint64_t(y), 8)
// A float statement's inputs and results through volatile empty asms (scripts/fast_regs.py pins).
typedef float sb_v4f __attribute__((vector_size(16)));
#if defined(__aarch64__)
#define SB_PIN_F(x) __asm__ __volatile__("" : "+w"((x).f64))
#define SB_PIN_V(x) __asm__ __volatile__("" : "+w"(*(sb_v4f*)&(x)))
#else
#define SB_PIN_F(x) __asm__ __volatile__("" : "+x"((x).f64))
#define SB_PIN_V(x) __asm__ __volatile__("" : "+x"(*(sb_v4f*)&(x)))
#endif
#define SB_PIN_R(x) __asm__ __volatile__("" : "+r"((x).u64))
#define SB_PIN_T(x) __asm__ __volatile__("" : "+r"((x).u64))
#define SB_PIN_VT(x) SB_PIN_V(x)
#define SB_PIN_CR(x) do { uint32_t t_; memcpy(&t_, &(x), 4); __asm__ __volatile__("" : "+r"(t_)); memcpy(&(x), &t_, 4); } while (0)
// A function's flush-to-zero direction in the host's FPCR, then a compiler barrier (nothing after it is read
// from memory before it); and back to ctx's value, after a barrier (stores before it stay before it).
template<bool On> static inline uint32_t SbFzAssert(uint32_t csr)
{
    uint32_t want = On ? (csr | uint32_t(PPCFPSCRRegister::FlushMask)) : (csr & ~uint32_t(PPCFPSCRRegister::FlushMask));
    if (want != csr)
        PPCFPSCRRegister{}.setcsr(want);
    __asm__ __volatile__("" ::: "memory");
    return want;
}
static inline void SbFzRestore(PPCFPSCRRegister& f, uint32_t asserted)
{
    __asm__ __volatile__("" ::: "memory");
    if (f.csr != asserted)
        f.setcsr(f.csr);
}
'''


def read_list(path):
    names = []
    for line in open(path, encoding='utf-8'):
        line = line.split('#')[0].strip()
        if not line:
            continue
        tok = line.split()[0]
        if re.match(r'^(0x)?[0-9A-Fa-f]{8}$', tok):
            tok = 'sub_%08X' % int(tok, 16)
        names.append(tok)
    return names


def read_hooks(path):
    hooks = set()
    if path and os.path.exists(path):
        text = open(path, encoding='utf-8').read()
        for m in re.finditer(r'\[\[midasm_hook\]\]\s*name\s*=\s*"(\w+)"', text):
            hooks.add(m.group(1))
    return hooks


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--ppc', required=True)
    ap.add_argument('--list', required=True)
    ap.add_argument('--out')
    ap.add_argument('--files', type=int, default=4)
    ap.add_argument('--config')
    ap.add_argument('--report')
    ap.add_argument('--harness')
    ap.add_argument('--no-nv', action='store_true')
    a = ap.parse_args()
    index = Index(a.ppc)
    hooks = read_hooks(a.config)
    names = []
    seen = set()
    for n in read_list(a.list):
        if n not in seen:
            seen.add(n)
            names.append(n)
    helper_cache = {}
    done, skipped = [], []
    for n in names:
        if n not in index.where:
            skipped.append((n, 'not in the recompiled code'))
            continue
        try:
            fn = analyze(index, n, hooks, helper_cache)
            nv, why = (False, 'off') if a.no_nv else nv_safe(fn)
            missing = [h for h in fn.hooks if h not in index.decls]
            if missing:
                raise Skip('no declaration of ' + missing[0])
            decl = ''.join(index.decls[h] + '\n' for h in fn.hooks)
            done.append((n, decl + emit(fn, nv, bool(a.harness)), nv, why))
        except Skip as e:
            skipped.append((n, str(e)))
    report = ['%d functions: %d rewritten (%d with plain loads/stores), %d left as they were'
              % (len(names), len(done), sum(1 for d in done if d[2]), len(skipped))]
    report += ['  volatile %s: %s' % (n, why) for n, _, nv, why in done if not nv]
    report += ['  skipped %s: %s' % (n, why) for n, why in skipped]
    if a.report:
        with open(a.report, 'w', encoding='utf-8', newline='\n') as h:
            h.write('\n'.join(report) + '\n')
    print(report[0])
    if a.harness:
        with open(a.harness, 'w', encoding='utf-8', newline='\n') as h:
            h.write(HEADER.replace('extern "C" unsigned char g_sbFastRegsOff;', ''))
            for n, code, nv, why in done:
                h.write('extern "C" PPC_FUNC(__imp__%s);\n' % n)
                h.write(code)
            h.write('extern "C" const char* const g_sbFastNames[] = {%s nullptr};\n'
                    % ''.join('"%s", ' % n for n, _, _, _ in done))
        return
    os.makedirs(a.out, exist_ok=True)
    chunks = [[] for _ in range(a.files)]
    for i, d in enumerate(done):
        chunks[i % a.files].append(d)
    for f, chunk in enumerate(chunks):
        text = [HEADER]
        for n, code, nv, why in chunk:
            text.append('extern "C" PPC_FUNC(__imp__%s);\n' % n)
            text.append(code)
        if f == 0:
            # The functions and their fast bodies, for the runtime's check that they're the ones linked.
            text.append('struct SbFastEntry { uint32_t guest; PPCFunc* fast; };\n')
            for n, _, _, _ in done:
                text.append('extern "C" PPC_FUNC(__fast__%s);\n' % n)
            text.append('extern "C" const SbFastEntry g_sbFastTable[] = {\n%s\t{ 0, nullptr } };\n'
                        % ''.join('\t{ 0x%s, __fast__%s },\n' % (n[4:], n) for n, _, _, _ in done if n.startswith('sub_')))
            text.append('extern "C" const unsigned g_sbFastCount = %d;\n' % sum(1 for d in done if d[0].startswith('sub_')))
        path = os.path.join(a.out, 'ppc_fast.%d.cpp' % f)
        new = ''.join(text)
        old = None
        if os.path.exists(path):
            old = open(path, encoding='utf-8').read()
        if old != new:
            with open(path, 'w', encoding='utf-8', newline='\n') as h:
                h.write(new)


if __name__ == '__main__':
    main()
