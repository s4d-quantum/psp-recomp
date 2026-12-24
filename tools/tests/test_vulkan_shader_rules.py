"""Rules for the Vulkan shader sources that no compiler or validation layer checks."""

from pathlib import Path
import re
import unittest

SHADERS = Path(__file__).resolve().parents[2] / "src/rt/gpu_sdl3vk/shaders"
PUSH_BLOCK = re.compile(
    r"layout\s*\([^)]*push_constant[^)]*\)\s*uniform\s+\w+\s*\{.*?\}\s*(\w+)\s*;", re.S)


def push_constant_indices(source: str) -> list[str]:
    """The indices into push constants that are not plain numbers."""
    source = re.sub(r"/\*.*?\*/|//[^\n]*", "", source, flags=re.S)
    found = []
    for name in PUSH_BLOCK.findall(source):
        for index in re.findall(rf"\b{name}\.\w+\s*\[([^\]]*)\]", source):
            if not re.fullmatch(r"\s*\d+u?\s*", index):
                found.append(index.strip())
    return found


class PushConstantIndexTest(unittest.TestCase):
    """A push constant may only be indexed with a value all invocations share. RADV uses the index
    of one pixel for all it shades together, so dither rows were wrong and changed from run to run."""

    def test_rule_finds_the_fault(self):
        block = "layout(push_constant) uniform PC { ivec4 rows; } pc;\n"
        self.assertEqual(push_constant_indices(block + "int r = pc.rows[pixel.y & 3];"),
                         ["pixel.y & 3"])
        self.assertEqual(push_constant_indices(block + "int r = pc.rows[2]; /* pc.rows[y] */"), [])

    def test_shaders(self):
        paths = [p for p in SHADERS.rglob("*") if p.suffix in (".vert", ".frag", ".comp")]
        blocks = 0
        for path in paths:
            source = path.read_text(encoding="utf-8")
            blocks += len(PUSH_BLOCK.findall(source))
            self.assertEqual(push_constant_indices(source), [], path.name)
        self.assertGreater(blocks, 0)


if __name__ == "__main__":
    unittest.main()
