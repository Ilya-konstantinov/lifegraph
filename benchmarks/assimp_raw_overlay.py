"""Convert the two experimental weak links to non-owning links in an isolated copy."""
import sys
from pathlib import Path

directory = Path(sys.argv[1]) / "AssetLib/Blender"
header = directory / "BlenderScene.h"
source = directory / "BlenderScene.cpp"
text = header.read_text()
for name in ("CollectionChild", "GroupObject"):
    old = f"std::weak_ptr<{name}> prev"
    assert text.count(old) == 1
    text = text.replace(old, f"{name} *prev = nullptr")
if source.exists():
    code = source.read_text()
    assert code.count("dest.prev = previous;") == 2
    source.write_text(code.replace("dest.prev = previous;", "dest.prev = previous.get();"))
header.write_text(text)
