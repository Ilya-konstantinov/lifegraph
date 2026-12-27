"""Verify cross-TU constructor bindings with and without a build database."""
import json
from pathlib import Path
import subprocess
import tempfile

tool = Path(__file__).resolve().parents[1] / 'lifegraph'
with tempfile.TemporaryDirectory() as folder:
    root = Path(folder)
    (root / 'api.h').write_text('''#pragma once
struct R {};
struct Holder { R* target; Holder(R*); };
struct Engine { R a,b; Holder h; Engine():h(&b){} };
''')
    (root / 'main.cpp').write_text('#include "api.h"\n')
    (root / 'aux.cpp').write_text('#include "api.h"\nHolder::Holder(R*p):target(p){}\n')
    (root / 'extra.cpp').write_text('struct Unrelated {};\n')
    binding = '[BIND] h.target → b'

    def check(*options, bound=False, status=0):
        p = subprocess.run([tool, 'main.cpp', '--root', 'Engine', *options], cwd=root,
                           capture_output=True, text=True, timeout=30)
        assert p.returncode == status, (options, p.returncode, p.stdout, p.stderr)
        assert (binding in p.stdout) == bound, (options, p.stdout, p.stderr)

    check()
    check('--with-tu', 'aux.cpp', bound=True)
    check('--with-tu', 'extra.cpp', '--with-tu', 'aux.cpp', bound=True)
    check('--with-tu', './main.cpp', status=2)
    check('--with-tu', 'missing.cpp', status=2)

    entries = []
    for unit in ('main', 'aux'):
        build = root / ('build ' + unit)
        build.mkdir()
        (build / 'config.h').write_text(f'#define CONFIG_{unit} 1\n')
        source = root / (unit + '.cpp')
        source.write_text(f'''#include <config.h>
#if !CONFIG_{unit} || !FLAG_{unit} || !COMMON
#error incorrect directory or flags for {unit}
#endif
''' + source.read_text())
        rel = '../' + source.name
        entries.append(dict(directory=str(build), file=rel,
                            arguments=['c++', '-I.', '-DFLAG_' + unit, '-c', rel]))
    (root / 'compile_commands.json').write_text(json.dumps(entries))
    check('-p', '.', '--', '-DCOMMON')
    check('-p', '.', '--with-tu', 'aux.cpp', '--', '-DCOMMON', bound=True)
    check('-p', '.', '--with-tu', 'extra.cpp', '--', '-DCOMMON', status=2)
    print('multitu: cross-file constructor binding, individual flags and cwd OK')
