# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Miner contributors
"""PTX embedding helper only. Synthetic text is NOT CUDA compiled or executed."""
import pathlib
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory(prefix='tst ptx ') as directory:
    root = pathlib.Path(directory)
    source, output = root / 'input.ptx', root / 'output.hpp'
    sample = '.version 7.0\n// synthetic build-helper test\n.visible .entry x() { ret; }\n'
    source.write_text(sample)
    command = [sys.argv[1], f'-DINPUT={source}', f'-DOUTPUT={output}', '-P', sys.argv[2]]
    first = subprocess.run(command, capture_output=True, text=True, timeout=3)
    assert first.returncode == 0, first.stderr
    assert f'R"TST_PTX({sample})TST_PTX";' in output.read_text()
    source.write_text(')TST_PTX"')
    rejected = subprocess.run(command, capture_output=True, text=True, timeout=3)
    assert rejected.returncode != 0 and 'delimiter collision' in rejected.stderr
print('3 PTX embedding assertions passed; no CUDA compilation')
