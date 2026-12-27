from pathlib import Path
import re, urllib.request
base = "https://raw.githubusercontent.com/llvm/llvm-project/llvmorg-22.1.8/clang/include/"
seen = set()
def get(name):
    if name in seen:
        return
    seen.add(name)
    path = Path('.deps') / name
    path.parent.mkdir(parents=True, exist_ok=True)
    if not path.exists():
        print(name, flush=True)
        path.write_bytes(urllib.request.urlopen(base+name, timeout=30).read())
    for dep in re.findall(r'#include [<"](clang-c/[\w.]+)[">]', path.read_text()):
        get(dep)
get('clang-c/Index.h')
