import io
from pathlib import Path
import tempfile
import unittest

from native_profile import Frame, GuestMap, summarize


class ProfilingTest(unittest.TestCase):
    def guest_map(self, src):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'map'
            p.write_text(src)
            return GuestMap(p)

    def test_half_open_and_nested_ranges(self):
        guest = self.guest_map('100 100 200 outer\n120 120 130 inner\nbad\n')
        hit = lambda pc: guest.label(Frame(pc, 'host_sym', 'binary'))
        self.assertEqual(hit(0x100), ('guest:outer', ('outer',), 0))
        self.assertEqual(hit(0x120)[:2], ('guest:[ambiguous]', ('inner', 'outer')))
        self.assertEqual(hit(0x130), ('guest:outer', ('outer',), 0x30))
        self.assertEqual(hit(0x200)[0], 'host:host_sym [binary]')
        self.assertEqual(guest.rejected, 1)

    def test_weights_inclusive_recursion_and_missing_pc(self):
        guest = self.guest_map('100 100 200 fn\n')
        report = summarize(io.StringIO('''
           2 cycles:u:
                 108 [unknown] (map)
                 104 [unknown] (map)
                 300 helper (host)

           9 cycles:u:
                 300 helper (host)
                 104 [unknown] (map)

           3 instructions:u:
               malformed
'''), guest, 10)
        d = report['events']['cycles:u']
        self.assertEqual((d['samples'], d['period']), (2, 11))
        self.assertEqual(d['self'][0]['period'], 9)
        self.assertEqual([x['period'] for x in d['inclusive']], [11, 11])
        self.assertEqual(d['guest_offset'][0]['key'], ('guest:fn', '+0x8'))
        d = report['events']['instructions:u']
        self.assertEqual(d['missing_pc'], 1)
        self.assertEqual(d['unresolved_self_period'], 3)
        self.assertEqual(report['diagnostics'], {'unparsed_frames': 1})


if __name__ == '__main__':
    unittest.main()
