import importlib.util
from pathlib import Path
import sys
import unittest

here = Path(__file__).resolve().parents[1] / "display_mapping"
sys.path.insert(0, str(here / "solve"))
spec = importlib.util.spec_from_file_location("make_display_table", here / "solve" / "make_display_table.py")
table = importlib.util.module_from_spec(spec)
spec.loader.exec_module(table)
header_path = Path(__file__).resolve().parents[2] / "Extension" / "UI" / "Overlay" / "display_mapping_table.h"


def numbers(text, start, end):
    """The numbers of the array between the line starting with `start` and the next line starting with `end`."""
    lines = text.splitlines()
    first = next(i for i, line in enumerate(lines) if line.startswith(start)) + 1
    last = next(i for i in range(first, len(lines)) if lines[i].startswith(end))
    return [int(v) for line in lines[first:last] for v in line.strip().rstrip(",").split(",")]


class DisplayMappingTableTests(unittest.TestCase):
    """The header in the repository is what the solver makes of measured/: its words and its forward table. The inverse
    takes too long to solve here (README.md), so a placeholder stands in for it; its numbers are checked by running
    make_display_table.py itself."""

    @classmethod
    def setUpClass(cls):
        cls.header = header_path.read_text()
        cls.forward = table.Forward(table.load_grid(str(here / "measured")))

    def test_forward_table_is_the_measurements(self):
        made = numbers(table.header(self.forward, self.placeholder_inverse()), "inline constexpr std::uint16_t forward[", "};")
        kept = numbers(self.header, "inline constexpr std::uint16_t forward[", "};")
        self.assertEqual(len(kept), 27 ** 3 * 4)
        self.assertTrue(made == kept, "the forward table differs")

    def test_header_names_this_script(self):
        line = table.version_line() + "\n"
        self.assertTrue(line in self.header, "the header does not have " + line)

    def test_header_is_the_script_output_but_for_the_numbers(self):
        made = table.header(self.forward, self.placeholder_inverse())
        words = [line for line in made.splitlines() if not line.startswith("    ")]
        kept = [line for line in self.header.splitlines() if not line.startswith("    ")]
        self.assertEqual(words, kept)

    def test_curve_is_fitted_again_from_the_2026_11_18_greys(self):
        import fit_curve
        greys = here / "measured" / "greys-2026-11-18"
        paths = sorted(str(p) for pattern in ("g-*.csv", "t-*.csv") for p in greys.glob(pattern))
        self.assertEqual(len(paths), 9)
        q, _ = fit_curve.fit(fit_curve.binned([pair for path in paths for pair in fit_curve.near_neutral_pairs(path)]))
        for name, value in zip(("t0", "s1", "s2", "x0", "w"), q):
            self.assertAlmostEqual(value, table.P[name], delta=1e-5, msg=name)

    @staticmethod
    def placeholder_inverse():
        return {(r, g, b): [0.0, 0.0, 0.0] for r in range(table.NI) for g in range(table.NI) for b in range(table.NI)}


if __name__ == "__main__":
    unittest.main()
