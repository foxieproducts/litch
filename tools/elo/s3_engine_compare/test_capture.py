"""Recorded protocol line parsing and device binding; no hardware required."""
import unittest
from unittest.mock import patch
import capture

STATUS = ('BENCH status app=litch-rust-cpp-s3-v1 serial=ABCDEF123456 nonce=0123abcd '
          'elf=0123456789abcdef usb=303a:4001 mhz=240 worker_core=0 worker_stack=65536 '
          'worker=1 busy=0 phase=scalar opt=engine-o3 cpp_workspace=11600 rust_tables=67024 '
          'rust_tt_entry=12 heap=197284 largest=163828 min_heap=191924 storage_attempts=0')
RESULT = ('BENCH result ok=1 arm=cpp-raw-scalar case=1 name=opening_Italian work=forward '
          'limit=16 tt=320 clock=4 elapsed_us=252 cycles=60420 checksum=69691905 '
          'nodes=0 depth=0 score=0 move=- guard=0 stack_sample=32 task_hwm=53888 '
          'heap_before=197284 heap_after=197284 core=0 mhz=240')

class CaptureTest(unittest.TestCase):
    def test_status_and_row(self):
        with patch.object(capture, 'query', return_value=[STATUS]):
            got = capture.check_status(None, '0123456789abcdef' + '0'*48, 'abcdef123456')
            self.assertEqual(got['nonce'], '0123abcd')
            with self.assertRaises(ValueError):
                capture.check_status(None, '0123456789abcdef' + '0'*48, 'abcdef123457')
            with self.assertRaises(ValueError):
                capture.check_status(None, 'f'*64, 'abcdef123456')
        self.assertEqual(capture.typed_result(RESULT)['checksum'], '69691905')
        with self.assertRaises(ValueError):
            capture.typed_result(RESULT.replace('mhz=240', 'mhz=160'))
        forced = RESULT.replace('cpp-raw-scalar', 'rust-scalar').replace('case=1', 'case=4').replace('clock=4', 'clock=0').replace('work=forward', 'work=nodes').replace('move=-', 'move=a8b8')
        self.assertEqual(capture.typed_result(forced)['nodes'], 0)
        with self.assertRaises(ValueError):
            capture.typed_result(forced.replace('move=a8b8', 'move=a8a7'))
        ep = forced.replace('case=4', 'case=9').replace('move=a8b8', 'move=e4d3')
        self.assertEqual(capture.typed_result(ep)['nodes'], 0)
        with self.assertRaises(ValueError):
            capture.typed_result(ep.replace('move=e4d3', 'move=e5d4'))

if __name__ == '__main__':
    unittest.main()
