"""Clang constructor observations are local evidence, including conflicting writes."""

import json
import subprocess
import tempfile
from pathlib import Path

CLI = Path(__file__).resolve().parents[1] / "lifegraph"
SOURCE = """
struct Rep { int value; };
struct Table {
    Rep *rep_;
    Table();
    Table(int) : rep_(nullptr) {}
    Table(Rep *p) : rep_(p) {}
    int read() { return rep_->value; }
};
Table::Table() : rep_(new Rep) {}
struct Loader {
    Rep *data;
    Rep *extra = new Rep;
    Rep *missing;
    Loader(Loader &other) {
        other.data = nullptr;
        this->data = new Rep;
    }
};
struct Reset {
    Rep *data;
    Reset() : data{new Rep} { data = nullptr; }
};
struct Maybe {
    static void *operator new(decltype(sizeof(0))) noexcept;
    Maybe *p;
    Maybe() : p(new Maybe(0)) {}
    Maybe(int) : p() {}
};
"""


def check(constructors):
    def observations(name):
        groups = [rows for rows in constructors.values() if rows[0]["name"] == name]
        assert len(groups) == 1, (name, groups)
        rows = groups[0]
        assert all(row["constructor"] and "sample.cpp:" in row["location"] for row in rows)
        return rows

    table = observations("Table::rep_")
    assert len({row["constructor"] for row in table}) == len(table) == 3
    assert {row["kind"] for row in table} == {"nonnull_new", "null", "unknown"}

    def writes(name):
        return sorted((row["origin"], row["kind"]) for row in observations(name))

    assert writes("Loader::data") == [("body_assignment", "nonnull_new")]
    assert writes("Loader::extra") == [("default_member", "nonnull_new")]
    assert writes("Loader::missing") == [("omitted", "unknown")]
    assert writes("Reset::data") == [("body_assignment", "null"), ("member", "nonnull_new")]
    assert writes("Maybe::p") == [("member", "null"), ("member", "unknown")]


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / "sample.cpp"
        source.write_text(SOURCE)
        output = Path(tmp) / "report.json"
        subprocess.run([CLI, "--core", source, "--json", output], check=True, capture_output=True)
        check(json.loads(output.read_text())["constructors"])
