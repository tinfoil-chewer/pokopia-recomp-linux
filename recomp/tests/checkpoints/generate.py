# SPDX-License-Identifier: GPL-3.0-or-later
"""Asset-free controlled jump-table and EH-resume emission (no private LSDA needed)."""
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from nxrecomp.image import Image
from nxrecomp.program import Env, GEN_HEADER, lift_function, write_module_files


def main():
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    # add x0,x0,#1; br x1, and a branch-only target which is not the function entry.
    words = [0x91000400, 0xd61f0020, 0x14000000]
    mem = struct.pack('<3I', *words)
    img = Image('supplement', 0x90000, mem, (0, len(mem)))
    env = Env(img)
    env.guest_checkpoints = True
    env.ends = {0x90000: 0x90008, 0x90008: 0x9000c}
    env.starts = sorted(env.ends)
    # Both direct body and registered resume entry must poll before executing the pad.
    env.pads = [0x90004]
    env.catchers = {0x90000}
    fallback, _, bad, resume = lift_function(env, 0x90000)
    assert not bad
    spin, _, bad, _ = lift_function(env, 0x90008)
    assert not bad
    # The same two instructions with a resolved switch must poll on its backward target.
    env.jt = {0x90004: [0x90000]}
    resolved, _, bad, _ = lift_function(env, 0x90000)
    assert not bad
    resolved = resolved.replace('f_90000', 'resolved_loop').replace('u_90000', 'resolved_body')
    (out / 'c_test.cpp').write_text(GEN_HEADER + fallback + '\n' + spin + '\nextern "C" {\n' + resolved + '\n}\n')
    write_module_files(env, str(out), env.starts, resume, sorted(env.catchers))


if __name__ == '__main__':
    main()
