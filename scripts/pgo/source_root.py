#!/usr/bin/env python3
# SpeedBreaker. GPL-3.0-or-later (see COPYING).
#
# An instrumented profile (SB_PGO, CMakeLists.txt) names the runtime's
# file-local functions after their source file as the compiler was given it,
# <checkout>/runtime/gpu/renderer.cpp;Function: built from another checkout,
# those would miss their profile. This rewrites that checkout's path in the
# names to the one being built. The output is only written when it changes
# (a rewrite rebuilds everything).
#   source_root.py <llvm-profdata> <in.profdata> <out.profdata> <source root>
import os
import re
import subprocess
import sys
import tempfile


def main():
    tool, src, dst, root = sys.argv[1:5]
    root = root.replace('\\', '/').rstrip('/') + '/'
    with tempfile.TemporaryDirectory() as tmp:
        txt = os.path.join(tmp, 'profile.txt')
        subprocess.run([tool, 'merge', '--text', '-o', txt, src], check=True)
        with open(txt, encoding='utf-8', errors='surrogateescape') as f:
            text = f.read()
        m = re.search(r'^([^;\n]*?/)runtime/[^;\n]*\.(?:cpp|c|cc|mm);', text, re.M)
        old = m.group(1) if m else root
        if old != root:
            text = text.replace(old, root)
            with open(txt, 'w', encoding='utf-8', errors='surrogateescape') as f:
                f.write(text)
        out = os.path.join(tmp, 'profile.profdata')
        subprocess.run([tool, 'merge', '-o', out, txt], check=True)
        with open(out, 'rb') as f:
            data = f.read()
    if os.path.exists(dst):
        with open(dst, 'rb') as f:
            if f.read() == data:
                return
    os.makedirs(os.path.dirname(os.path.abspath(dst)), exist_ok=True)
    with open(dst, 'wb') as f:
        f.write(data)
    print('PGO profile: %s -> %s (sources %s -> %s)' % (src, dst, old, root))


if __name__ == '__main__':
    main()
