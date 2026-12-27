"""Index all spdlog 1.14.1 sources twice and check the warm cache."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PUBLIC = ROOT / 'build/public'
SOURCE = PUBLIC / 'spdlog-1.14.1'
PROJECT = PUBLIC / 'project-spdlog'

# Ground truth from include/spdlog in the pinned source tree.
FIELDS = [
    # details/registry.h:117-119
    ('spdlog::details::registry', 'tp_', 'shared_ptr', 'spdlog::details::thread_pool'),
    ('spdlog::details::registry', 'periodic_flusher_', 'unique_ptr', 'spdlog::details::periodic_worker'),
    ('spdlog::details::registry', 'default_logger_', 'shared_ptr', 'spdlog::logger'),
    # async_logger.h:67 and details/thread_pool.h:22,30 (async_logger_ptr alias)
    ('spdlog::async_logger', 'thread_pool_', 'weak_ptr', 'spdlog::details::thread_pool'),
    ('spdlog::details::async_msg', 'worker_ptr', 'shared_ptr', 'spdlog::async_logger'),
]
FUNCTIONS = {
    'spdlog::details::registry::shutdown',  # details/registry-inl.h:199
    'spdlog::details::thread_pool::post_log',  # details/thread_pool-inl.h:58
    'spdlog::async_logger::flush_',  # async_logger-inl.h:46
    'spdlog::cfg::helpers::load_levels',  # cfg/helpers-inl.h:74
}


def prepare():
    files = sorted((SOURCE / 'src').glob('*.cpp'))
    if len(files) != 7 or not (SOURCE / 'include/spdlog').is_dir():
        raise SystemExit(f'Expected spdlog 1.14.1 with 7 sources at {SOURCE}. Run benchmarks/fetch.sh.')
    flags = ['clang++', '-DSPDLOG_COMPILED_LIB', f'-I{SOURCE / "include"}', '-std=c++17']
    commands = [{'directory': str(SOURCE), 'file': str(path),
                 'arguments': [*flags, '-c', str(path)]} for path in files]
    PROJECT.mkdir(parents=True, exist_ok=True)
    db = PROJECT / 'compile_commands.json'
    content = json.dumps(commands, indent=2) + '\n'
    if not db.exists() or db.read_text() != content:
        db.write_text(content)
    print(f'{db}: {len(files)} translation units', flush=True)
    return len(files)


def check(report, units, warm):
    if report['errors']:
        raise AssertionError(report['errors'])
    stats = report['stats']
    if (stats['units'] != units or stats['hits'] + stats['misses'] != units
            or min(stats['hits'], stats['misses']) < 0
            or (warm and stats['hits'] != units)):
        raise AssertionError(f'Unexpected cache stats (warm={warm}): {stats}')
    records = report['records']
    for owner, name, mode, target in FIELDS:
        matches = [r for r in records.values() if r['name'] == owner]
        if len(matches) != 1:
            raise AssertionError(f'{owner}: expected one record, found {len(matches)}')
        fields = [f for f in matches[0]['fields'] if f['name'] == name]
        if len(fields) != 1:
            raise AssertionError(f'{owner}::{name}: expected one field, found {len(fields)}')
        field = fields[0]
        # The target may be a record USR or an already qualified type name.
        actual = records.get(field['target'], {}).get('name', field['target'])
        if (field['mode'], actual) != (mode, target):
            raise AssertionError(f'{owner}::{name}: expected {mode}<{target}>, got {field}')
    missing = FUNCTIONS - {f['name'] for f in report['functions'].values()}
    if missing:
        raise AssertionError(f'Missing functions: {sorted(missing)}')
    print(f'{stats}, {len(records)} records, {len(report["functions"])} functions, '
          f'{len(FIELDS)} fields and {len(FUNCTIONS)} functions verified', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--prepare', action='store_true', help='only create compile_commands.json')
    args = parser.parse_args()
    units = prepare()
    if args.prepare:
        return
    with tempfile.TemporaryDirectory(dir=PROJECT) as tmp:
        for index in (1, 2):
            output = Path(tmp) / f'index-{index}.json'
            subprocess.run([ROOT / 'lifegraph', '--project', PROJECT, '--json', output,
                            '--jobs', '2'], cwd=tmp, check=True)
            report = json.loads(output.read_text())
            check(report, units, warm=index == 2)
            if index == 1:
                previous = report
            elif any(previous[key] != report[key] for key in ('records', 'functions')):
                raise AssertionError('The cached index differs from the first run')


if __name__ == '__main__':
    main()
