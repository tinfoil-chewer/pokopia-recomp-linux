# SPDX-License-Identifier: GPL-3.0-or-later
"""Check emitted boundaries, default opt-out and metadata against actual output."""
from pathlib import Path
import re
import sys

build = Path(sys.argv[1])
instrumented = '\n'.join(p.read_text() for p in (build / 'gen/checkpoint_cpu').glob('c_*.cpp'))
plain = '\n'.join(p.read_text() for p in (build / 'gen/plain_cpu').glob('c_*.cpp'))
assert 'nx_guest_checkpoint(c)' not in plain
assert 'nxmod_plain_lifecycle = 0u;' in (build / 'gen/plain_cpu/module_plain.cpp').read_text()
assert 'nxmod_loops_lifecycle = NXRECOMP_LIFECYCLE_VERSION;' in (
    build / 'gen/checkpoint_cpu/module_loops.cpp').read_text()
supplement = (build / 'supplement/c_test.cpp').read_text()
for text in (instrumented, supplement):
    # Every goto destination, including branch-only self loops and fallback labels, owns its poll.
    for label in re.findall(r'goto (L_[0-9a-f]+);', text):
        assert re.search(label + r': nx_guest_checkpoint\(c\);', text), label
    for body in re.split(r'void [fu]_[0-9a-f]+\([^)]*\) \{', text)[1:]:
        assert 'nx_guest_checkpoint(c);' in body.split('}', 1)[0]
for body in re.split(r'void u_[0-9a-f]+\([^)]*\) \{', supplement)[1:]:
    assert 'nx_guest_checkpoint(c);' in body.split('if (rp)', 1)[0]
assert 'nx_guest_checkpoint(c); goto L_10328;' in instrumented  # conditional fall-through entry
assert 'L_dispatch: switch (jt)' in supplement
assert 'case 0x90004ULL: goto L_90004;' in supplement
assert 'L_90004: nx_guest_checkpoint(c);' in supplement
assert 'switch (c->x[1])' in supplement
print('PASS: opt-in/out, lifecycle markers, function/resume entries, labels and indirect dispatch')
