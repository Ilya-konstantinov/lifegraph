"""Compare selected AST observations with the manually recorded source inventory."""
from pathlib import Path
import re
import sys
import json

here = Path(__file__).resolve().parent
folder = here.parent / "build/public" / (sys.argv[1] if len(sys.argv)>1 else "final")
counts = dict(initializers=0, cleanup=0, conditional=0)
for suite in ("expected", "holdout", "confirmation"):
    for case, spec in json.loads((here / (suite+".json")).read_text()).items():
        text = (folder / (case+".txt")).read_text()
        assert "[REVIEW]" not in text and "[CYCLE]" not in text, case
        if "initializer_reads" in spec:
            actual = set(re.findall(r"^  (\w+) → (\w+) · initializer list",text,re.M))
            expected = {(a,b) for a,items in spec["initializer_reads"].items() for b in items}
            assert actual == expected, (case, actual ^ expected)
            counts["initializers"] += len(actual)
        if "cleanup" in spec:
            rows = re.findall(r"^\[CLEANUP\] (.*?) · (.*?) · ", text, re.M)
            assert [a for a,_ in rows] == spec["cleanup"], (case, rows)
            conditional = [a for a,tag in rows if tag=="branch/loop"]
            assert conditional == spec["conditional"], (case, conditional)
            counts["cleanup"] += len(rows)
            counts["conditional"] += len(conditional)
        if "field" in spec:
            assert spec["field"] in text, case
        if case=="spdlog":
            assert "[COPY] loggers_[…] ← default_logger_" in text
        print(suite, case, "OK")
print(counts)
linked = folder / 'builder_linked.txt'
if linked.exists():
    control = (folder/'builder_rep.txt').read_text()
    improved = linked.read_text()
    actual = re.findall(r'^\[BIND\] (\w+\.options_) → (\w+) ·', improved, re.M)
    assert sorted(actual) == [('data_block.options_', 'options'), ('index_block.options_', 'index_block_options')], actual
    for field, _ in actual:
        assert '[UNKNOWN] '+field in control
        assert '[UNKNOWN] '+field not in improved and '[WRITE] '+field not in improved
    assert '[REVIEW]' not in improved
    print('LevelDB: two unresolved fields without auxiliary TU, 2/2 exact constructor bindings with it')
release = folder/'release_flow.txt'
if release.exists():
    trace = release.read_text()
    assert '[HAVOC] this.input_version_->Unref()' in trace
    assert '[EXIT] this.input_version_ → {nullptr}' in trace
    print('LevelDB ReleaseInputs: input_version_ null on both normal paths')
