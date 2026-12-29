"""Price evidence policy at the public HTTP boundaries, independent of the decoder."""
import unittest

from trade_evidence import BARS, QUOTES, closing_projections, daily_projections


class EvidenceHTTP(unittest.TestCase):
    def test_daily_projection(self):
        actual = daily_projections()
        for case in BARS:
            with self.subTest(label=case.label):
                expected = [1.1, 10.0] if case.valid else [None, None]
                self.assertEqual(len(actual[case.label]), 6)
                self.assertEqual(list(actual[case.label].values()), [expected] * 6)

    def test_closing_quotes(self):
        actual = closing_projections()
        for name, (valid, _) in QUOTES.items():
            with self.subTest(label=name):
                expected = [1.1, 10.0] if valid else [None, None]
                self.assertEqual(list(actual[name].values()), [expected] * 3)


if __name__ == "__main__":
    unittest.main(verbosity=2)
