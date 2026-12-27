"""Compile the opt-in C++ probe and consume its events with the region planner."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'python'))
from lifegraph.ownership.regions import analyze


def run(source, folder):
    binary = folder / 'profile'
    subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++20', '-pthread',
                    '-Wall', '-Wextra', '-Wpedantic', '-I', ROOT / 'include', source, '-o', binary],
                   check=True, timeout=90)
    lines = subprocess.check_output([binary], text=True, timeout=30).splitlines()
    return [json.loads(line) for line in lines]


stress = r"""
#include "lifegraph/ownership_profile.hpp"
#include <cassert>
#include <iostream>
#include <thread>
#include <vector>

template<class F> void reject(F action) {
    try { action(); }
    catch (const std::logic_error&) { return; }
    throw std::runtime_error("invalid operation accepted");
}

int main() {
    lifegraph::OwnershipProfile p, other;
    reject([&]{ (void)p.alloc("", 0, 1); });
    reject([&]{ (void)p.alloc("", 1, 3); });
    auto g = p.alloc("test-α\"\\\n\x01", 32, 16);
    reject([&]{ other.use(g); });
    reject([&]{ p.drop(g); });
    p.pin(g);
    reject([&]{ p.free(g); });
    std::cout << p.json() << '\n';
    std::vector<std::thread> workers;
    for (int i = 0; i < 4; ++i) {
        workers.emplace_back([&p, g] {
            for (int j = 0; j < 100; ++j) {
                p.pin(g);
                p.use(g);
                p.drop(g);
            }
        });
    }
    for (auto& worker : workers) worker.join();
    p.drop(g);
    p.free(g);
    auto h = p.alloc("second", 16, 8);
    reject([&]{ p.use(g); });
    reject([&]{ p.pin(g); });
    reject([&]{ p.free(g); });
    p.free(h);
    std::cout << p.json() << '\n';
}
"""
with tempfile.TemporaryDirectory() as work:
    folder = Path(work)
    doc, = run(ROOT / 'examples' / 'profile.cpp', folder)
    stats = doc['stats']
    assert stats['clock'] == 'steady_ns'
    assert stats['totals'] == dict(alloc=3, free=3, use=3, pin=1, drop=1, escape=1)
    assert len(stats['threads']) == 2
    assert len({r['thread'] for r in stats['timeline'] if r['op'] in ('pin', 'drop')}) == 2
    first, second, job = stats['generations']
    assert first['label'] == second['label'] and first['id'] != second['id']
    result = analyze({'events': doc['events']})
    assert result['status'] == 'CHECKED' and result['peak_live_bytes'] == 256
    assert result['arena']['offsets'] == {first['id']: 0, second['id']: 0}
    assert job['peak_pins'] == 1 and not job['live']

    source = folder / 'stress.cpp'
    source.write_text(stress, encoding='utf-8')
    partial, doc = run(source, folder)
    assert partial['stats']['generations'][0]['pins'] == 1
    assert analyze({'events': partial['events']})['status'] == 'UNKNOWN'
    assert analyze({'events': doc['events']})['status'] == 'CHECKED'
    stats = doc['stats']
    assert stats['generations'][0]['label'] == 'test-α"\\\n\x01'
    assert len(stats['threads']) == 5
    assert stats['totals'] == dict(alloc=2, free=2, use=400, pin=401, drop=401, escape=0)
    for op, total in stats['totals'].items():
        for group in ('threads', 'generations'):
            assert sum(r['counts'][op] for r in stats[group]) == total
    t, pins, peak = 0, 0, 0
    for event in stats['timeline']:
        assert event['t'] >= t
        t = event['t']
        pins += (event['op'] == 'pin') - (event['op'] == 'drop')
        assert event['pins'] == pins
        peak = max(peak, pins)
    assert pins == 0 and peak == stats['generations'][0]['peak_pins']
print('profile: threaded C++20 snapshots, invalid handles, counters and region integration passed')
