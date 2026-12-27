"""Collect independent libclang results in deterministic compilation-unit order."""

import hashlib
import json
import os
import stat
import subprocess
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from functools import lru_cache
from pathlib import Path

from lifegraph.compdb import group_commands


def _digest(obj):
    return hashlib.sha256(json.dumps(obj, sort_keys=True).encode()).hexdigest()


def _stat(path):
    info = path.stat()
    if not stat.S_ISREG(info.st_mode):
        raise ValueError(f"not a regular file: {path}")
    return info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns, info.st_ctime_ns


def _fingerprint(path, signature):
    with path.open("rb") as stream:
        h = hashlib.sha256()
        for block in iter(lambda: stream.read(256 * 1024), b""):
            h.update(block)
    if signature != _stat(path):
        raise ValueError(f"file changed while reading: {path}")
    return (*signature, h.hexdigest())


def _dependencies(unit, cwd, source, fingerprint, started=None):
    if not isinstance(unit, dict) or not isinstance(unit.get("includes"), list):
        raise ValueError("expected a JSON object with an includes array")
    files = {source}
    for path in unit["includes"]:
        if not isinstance(path, str) or not path or "\0" in path:
            raise ValueError("invalid path in includes")
        # Preserve symlink components so that remapping a header invalidates it.
        files.add(cwd / path)
    checks = []
    for path in sorted(files):
        signature = _stat(path)
        if started is not None and signature[-1] >= started:
            # Do not publish a result against dependencies edited during parsing.
            return None
        checks.append((str(path), fingerprint(path, signature)))
    return _digest(checks)


def _cached(path, cwd, source, fingerprint):
    try:
        entry = json.loads(path.read_text(encoding="utf-8"))
        if isinstance(entry, dict) and entry.get("checksum") == _digest(entry.get("unit")):
            unit = entry["unit"]
            if entry["deps"] == _dependencies(unit, cwd, source, fingerprint):
                return unit
    except (OSError, KeyError, ValueError, RecursionError):
        pass
    return None


def _publish(path, unit, deps):
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(
        mode="w", encoding="utf-8", dir=path.parent, prefix=".tmp-", delete=False
    ) as tmp:
        try:
            json.dump(dict(unit=unit, deps=deps, checksum=_digest(unit)), tmp)
            tmp.close()
            os.replace(tmp.name, path)
        finally:
            Path(tmp.name).unlink(missing_ok=True)


def scan(database, binary, system_flags, extra, command, cache_dir=None, jobs=2, no_cache=False):
    """Run the supplied analyzer, never the compiler command in the database."""
    if not isinstance(jobs, int) or jobs < 1:
        raise ValueError("jobs must be a positive integer")
    db = Path(database).absolute()
    if db.is_dir():
        db /= "compile_commands.json"
    binary = Path(binary).resolve(strict=True)
    cache = Path(cache_dir).absolute() if cache_dir is not None else db.parent / ".lifegraph-cache"
    result = dict(units=[], errors=[], hits=0, misses=0, skipped=[])
    groups = group_commands(db, errors=result["errors"])
    tasks = []
    for source, entries in sorted(groups.items()):
        if source.suffix != ".C" and source.suffix.lower() not in {
            ".cc",
            ".cpp",
            ".cxx",
            ".c++",
            ".cp",
            ".cppm",
            ".ixx",
            ".h",
            ".hh",
            ".hpp",
            ".hxx",
        }:
            result["skipped"].append(str(source))
            continue
        try:
            # Decode each entry separately through the same option whitelist as
            # the single-file launcher. Output paths and debug flags can differ.
            configs = set()
            for item in entries:
                cwd, flags = command(source, [item])
                configs.add((cwd, tuple(flags)))
            if len(configs) != 1:
                raise ValueError("conflicting compilation commands")
            cwd, flags = configs.pop()
            if not source.is_file():
                raise ValueError("source file not found")
            argv = [
                str(binary),
                str(source),
                "@project",
                "",
                "-x",
                "c++",
                "-std=c++20",
                *flags,
                *extra,
                *system_flags,
            ]
            if "--lifegraph-tu" in argv:
                raise ValueError("invalid translation unit separator")
            tasks.append((source, cwd, argv))
        except (OSError, ValueError, RuntimeError) as exc:
            result["errors"].append(f"{source}: {exc}")

    # Share hashing of large system headers across TUs within this scan only.
    fingerprint = lru_cache(maxsize=16384)(_fingerprint)
    env = os.environ.copy()
    env.pop("LIFEGRAPH_FLOW", None)
    env.pop("LIFEGRAPH_PROVE", None)
    include_env = {
        k: v
        for k, v in env.items()
        if k.endswith("_INCLUDE_PATH")
        or k.startswith(
            (
                "LIFEGRAPH_INFER",
                "LIFEGRAPH_REGIONS",
                "LIFEGRAPH_EVENTS",
                "LIFEGRAPH_SHARED_",
                "CLANG_",
                "LIBCLANG_",
                "NIX_",
            )
        )
        or k
        in {
            "CPATH",
            "INCLUDE",
            "SDKROOT",
            "LD_LIBRARY_PATH",
            "LD_PRELOAD",
            "MACOSX_DEPLOYMENT_TARGET",
            "SOURCE_DATE_EPOCH",
            "GCC_EXEC_PREFIX",
        }
    }
    analyzer = None if no_cache else fingerprint(binary, _stat(binary))

    def process(task):
        source, cwd, argv = task
        key = _digest([1, analyzer, str(cwd), argv, include_env])
        path = cache / (key + ".json")
        if not no_cache:
            unit = _cached(path, cwd, source, fingerprint)
            if unit is not None:
                return True, dict(unit, source=str(source)), None
        try:
            started = time.time_ns()
            p = subprocess.run(
                argv,
                cwd=cwd,
                env=dict(env, PWD=str(cwd)),
                capture_output=True,
                text=True,
                encoding="utf-8",
            )
            if p.returncode:
                raise ValueError(p.stderr.strip() or f"analyzer exited with code {p.returncode}")
            unit = json.loads(p.stdout)
            if (
                not isinstance(unit, dict)
                or not isinstance(unit.get("includes"), list)
                or not all(isinstance(s, str) and s and "\0" not in s for s in unit["includes"])
            ):
                raise ValueError("invalid analyzer response, expected an includes array")
        except (OSError, ValueError, RecursionError) as exc:
            return False, None, f"{source}: {exc}"
        warning = None
        if not no_cache:
            try:
                deps = _dependencies(unit, cwd, source, fingerprint, started)
                if deps is not None:
                    _publish(path, unit, deps)
            except (OSError, ValueError) as exc:
                warning = f"{source}: could not write cache: {exc}"
        return False, dict(unit, source=str(source)), warning

    with ThreadPoolExecutor(max_workers=jobs) as pool:
        for hit, unit, error in pool.map(process, tasks):
            result["hits" if hit else "misses"] += 1
            if unit is not None:
                result["units"].append(unit)
            if error:
                result["errors"].append(error)
    return result
