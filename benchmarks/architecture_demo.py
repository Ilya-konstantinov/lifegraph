"""Run an independently prepared refactoring of the three-TU fixture.

This deliberately does not implement a general transformation of C++ fields.
"""
from pathlib import Path
import tempfile
import subprocess
import json
import os
import shutil

root = Path(__file__).resolve().parents[1]
src = root/'examples/architecture'
with tempfile.TemporaryDirectory() as work:
    d = Path(work)
    index=d/'plan.json'
    subprocess.run([root/'lifegraph','--project',src,'--synthesize','--json',index],check=True)
    plan=json.loads(index.read_text())['architecture']
    assert plan['status']=='CHECKED' and plan['solution']['cost']==3
    assert {r['subject']:r['kind'] for r in plan['decisions']}=={
        'media::Camera::encoder':'borrow','media::Preview::encoder':'borrow',
        'media::Encoder::sink':'retain','media::Recording::encoder':'value',
        'media::Monitoring::encoder':'value','media::Recording::sink':'preserve_storage',
        'media::Monitoring::sink':'preserve_storage'}
    for variant in ('before','after'):
        target=d/variant
        target.mkdir()
        for path in [*src.glob('*.cpp'),src/'pipeline.hpp']:
            shutil.copyfile(path,target/path.name)
        if variant=='after':
            header=target/'pipeline.hpp'
            text=header.read_text()
            text=text.replace('std::shared_ptr<Encoder> encoder;', 'Encoder* encoder = nullptr;',2)
            text=text.replace('std::shared_ptr<Encoder> encoder;', 'Encoder encoder;')
            header.write_text(text)
            for name in ('recording.cpp','monitoring.cpp'):
                file=target/name
                text=file.read_text().replace('encoder(std::make_shared<Encoder>()),\n      sink(', 'sink(')
                text=text.replace('.encoder = encoder;', '.encoder = &encoder;')
                file.write_text(text.replace('encoder->sink','encoder.sink'))
        subprocess.run([os.environ.get('CXX','clang++'),'-std=c++20','-Wall','-Wextra','-Werror',
                        'main.cpp','recording.cpp','monitoring.cpp','-o','demo'],cwd=target,check=True)
        subprocess.run([target/'demo'],cwd=target,check=True)
print('Both fixtures passed normal construction, use and destruction. Copy/move not covered.')
