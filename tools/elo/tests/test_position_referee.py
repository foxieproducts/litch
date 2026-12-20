import unittest

from tools.elo.position_referee import expected_score_x2000, paired_delta_x2000, select_common_iteration


def row(depth, multipv, move, wdl, bound=None):
    return {"depth": depth, "multipv": multipv, "move": move,
            "wdl": wdl, "score_bound": bound,
            "wdl_expected_x2000": expected_score_x2000(wdl)}


class PositionRefereeTests(unittest.TestCase):
    def test_highest_bound_iteration_falls_back_to_complete_unbounded(self):
        rows = [
            row(10, 1, "e2e4", [400, 500, 100]),
            row(10, 2, "d2d4", [350, 600, 50]),
            row(10, 3, "g1f3", [300, 650, 50]),
            row(11, 1, "e2e4", [400, 500, 100]),
            row(11, 2, "d2d4", [350, 600, 50]),
            row(11, 3, "g1f3", [300, 650, 50], "upperbound"),
        ]
        depth, scores = select_common_iteration(rows, ["d2d4", "e2e4", "g1f3"])
        self.assertEqual(depth, 10)
        self.assertEqual(set(scores), {"e2e4", "d2d4", "g1f3"})

    def test_mixed_depth_lines_cannot_form_a_common_iteration(self):
        rows = [
            row(12, 1, "e2e4", [400, 500, 100]),
            row(12, 2, "d2d4", [350, 600, 50]),
            row(11, 1, "e2e4", [400, 500, 100]),
            row(11, 2, "d2d4", [350, 600, 50]),
            row(11, 3, "g1f3", [300, 650, 50]),
        ]
        depth, scores = select_common_iteration(rows, ["e2e4", "d2d4", "g1f3"])
        self.assertEqual(depth, 11)
        self.assertEqual(set(scores), {"e2e4", "d2d4", "g1f3"})

    def test_integer_wdl_and_same_move_pair_are_exactly_zero(self):
        units = expected_score_x2000([400, 500, 100])
        self.assertEqual(units, 1300)
        scores = {"e2e4": {"wdl_expected_x2000": units}}
        self.assertEqual(paired_delta_x2000(scores, "e2e4", "e2e4"), 0)


if __name__ == "__main__":
    unittest.main()
