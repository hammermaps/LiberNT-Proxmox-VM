"""
PROJECT:     LiberNT WireGuard kernel driver
LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
PURPOSE:     Prepare the upstream AMD64 MASM source for LLVM's assembler
COPYRIGHT:   Copyright 2026 LiberNT contributors
"""

import pathlib
import re
import sys

source = pathlib.Path(sys.argv[1]).read_text()
source = source.replace(":NEAR", ":PROC")
source = re.sub(r"(\bPROC)\s+PRIVATE\b", r"\1", source)
pathlib.Path(sys.argv[2]).write_text(source)
