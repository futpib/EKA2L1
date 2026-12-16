#!/usr/bin/env python3
"""Link a private fixed-function S3E reference against a built Ninja Qt tree."""
import argparse
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
INTERPRETER = Path('src/emu/cpu/src/dyncom/arm_dyncom_interpreter.cpp')


def header(layout, stop_us):
    # The application supplies its authenticated loader addresses. The
    # offline reference only implements imports used for EGL and GLES.
    names = ('first', 'last', 'asid', 'section', 'raster', 'transform', 'lighting', 'empty', 'renderer')
    fields = {key: layout[key] for key in names}
    fields['stop_us'] = stop_us
    first, last = fields['first'], fields['last']
    if first % 4 or last < first or (last - first) % 8 or last >= 0xf0000000:
        raise ValueError('Invalid S3E import range')
    labels = layout['imports']
    if len(set(labels.values())) != len(labels):
        raise ValueError('Duplicate S3E import address')
    for key in labels.values():
        if not first <= key <= last or (key - first) % 8:
            raise ValueError('Invalid S3E import')
    commands = sorted(set(re.findall(r'case s3e::(\w+):', (HERE / 'fixed.cpp').read_text())))
    for index, name in enumerate(commands):
        # Unused entry points receive distinct, unreachable switch values.
        fields[name] = labels.get(name, 0xf0000000 + index)
    if not all(type(n) is int and 0 < n < 2**32 for n in fields.values()):
        raise ValueError('Invalid S3E layout')
    lines = ['#pragma once', '#include <cstdint>', 'namespace s3e {']
    lines.extend(f'constexpr std::uint32_t {key} = {value:#x};' for key, value in fields.items())
    return '\n'.join([*lines, '}', ''])


def inject(source, marker, addition):
    if source.count(marker) != 1:
        raise ValueError(f'Unexpected DynCom source near {marker!r}')
    return source.replace(marker, addition + '\n' + marker)


def build(qt, output, layout, stop_us):
    # Reuse the exact Qt compiler options and link dependencies. Never
    # patch the user's checkout, archive or emulator executable in place.
    def run(*args):
        subprocess.run(args, cwd=qt, check=True)

    commands = subprocess.check_output(['ninja', '-t', 'commands', 'eka2l1_qt'], cwd=qt, text=True).splitlines()
    command, = (shlex.split(line) for line in commands if line.endswith('/' + str(INTERPRETER)))
    src = Path(command[-1])
    if src.read_bytes() != (HERE.parents[3] / INTERPRETER).read_bytes():
        raise ValueError('The Qt build uses a different DynCom source')
    code = inject(src.read_text(), '#define RM BITS', '#include "guest.h"')
    code = inject(code, '    if (cpu->TFlag)\n        cpu->Reg[15] &= 0xfffffffe;', """
    if (!cpu->TFlag && cpu->Reg[15] >= s3e::first && cpu->Reg[15] <= s3e::last) {
        if (const auto used = call_gx(cpu, num_instrs)) {
            link = nullptr;
            num_instrs += used;
            goto DISPATCH;
        }
    }""")
    output.mkdir()
    (output / 's3e_layout.h').write_text(header(layout, stop_us))
    cpp = output / src.name
    cpp.write_text(code)
    obj = output / (src.name + '.o')
    run(*command[:command.index('-MD')], '-I', HERE, '-I', output, '-I', src.parent, '-c', cpp, '-o', obj)
    archive = output / 'libcpu.a'
    shutil.copyfile(qt / 'src/emu/cpu/libcpu.a', archive)
    run('ar', 'r', archive, obj)
    host = output / 'fixed.o'
    run('c++', '-std=c++20', '-O2', '-I', output, '-c', HERE / 'fixed.cpp', '-o', host)
    link = shlex.split(commands[-1])
    args = [arg for arg in link[2:link.index('&&', 2)] if not arg.startswith('-Wl,--dependency-file=')]
    args[args.index('-o') + 1] = str(output / 'eka2l1_s3e')
    if 'src/emu/cpu/libcpu.a' not in args:
        raise ValueError('Unexpected Qt CPU link input')
    run(*(archive if arg == 'src/emu/cpu/libcpu.a' else arg for arg in args), host, '-lEGL', '-lGL')


if __name__ == '__main__':
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--qt-build', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--layout', type=Path, required=True)
    parser.add_argument('--stop-us', type=int, required=True)
    options = parser.parse_args()
    build(options.qt_build.resolve(strict=True), options.output.resolve(),
          json.loads(options.layout.read_text()), options.stop_us)
