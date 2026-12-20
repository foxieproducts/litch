import unittest

from tools.elo.short_s3.capture import mailbox_complete, read_cutoff


class ShortStudyReaderTests(unittest.TestCase):
    def test_waits_for_quiescent_cpu_selection(self):
        worker_done = {'active': False, 'quiescent_ms': 9000, 'cancel': False, 'final_valid': False}
        self.assertFalse(mailbox_complete(worker_done, 'cpu9'))
        self.assertTrue(mailbox_complete({**worker_done, 'final_valid': True}, 'cpu9'))
        self.assertTrue(mailbox_complete(worker_done, 'hint5'))

    def test_distinguishes_the_scored_promotion_from_displayed_squares(self):
        values = read_cutoff(['short: mode=2 case=5 before_nodes=44544 before_ms=4998',
                              'short: consumed move=a7a8q age_ms=4990 kind=3 source=0 depth=9 score_valid=1 score=3080 completed_nodes=38058 replay=0'])
        self.assertEqual(values['before_nodes'], 44544)
        self.assertEqual(values['consumed']['kind'], 'ClassicFull')
        self.assertEqual(values['consumed']['move'], 'a7a8q')
        self.assertEqual(values['consumed']['completed_nodes'], 38058)


if __name__ == '__main__':
    unittest.main()
