"""The commit ledger must preserve the price policy and the complete roster."""
import os
import unittest

from trade_evidence import BARS, QUOTES, archive_projection


class EvidenceArchive(unittest.TestCase):
    def test_dated_commit_and_receipt(self):
        actual = archive_projection(os.environ["JKC_TEST_ARCHIVE"])
        for case in BARS:
            with self.subTest(label=case.label):
                self.assertEqual(actual[case.label], case.valid)

    def test_closing_commit_and_receipt(self):
        actual = archive_projection(os.environ["JKC_TEST_ARCHIVE"], closing=True)
        for label, (valid, _) in QUOTES.items():
            with self.subTest(label=label):
                self.assertEqual(actual[label], valid)

    def test_insufficient_coverage_is_not_a_publication(self):
        actual = archive_projection(os.environ["JKC_TEST_ARCHIVE"], gate=True)
        self.assertFalse(any(actual.values()))


if __name__ == "__main__":
    unittest.main(verbosity=2)
