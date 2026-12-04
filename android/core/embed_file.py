#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Embed a build-generated synthetic ELF/NSO, never an externally supplied game image."""
from pathlib import Path
import sys

source, output = map(Path, sys.argv[1:])
output.write_text("constexpr unsigned char guest_image[] = {\n" +
                  ",".join(str(byte) for byte in source.read_bytes()) + "\n};\n")
