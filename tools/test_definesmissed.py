#!/usr/bin/env python3
"""Host test of psp_build.py's defines check: a unit testing a PSP_ define the build gives other units but not it is
named, printed as an error, and stops the build before the link (lesson psp-unit-define). usage: python3 tools/test_definesmissed.py"""
import contextlib, io, os, sys, unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import psp_build  # noqa: E402  (no build runs on import)


class DefinesMissed(unittest.TestCase):
    def setUp(self):
        psp_build.DEFINES_SEEN.clear()

    def test_unit_missing_a_define_refuses(self):
        # two engine units given PSP_RETAINED; psp_rloop.c tests it and isn't given it (the rloop4 case)
        psp_build.DEFINES_SEEN.update({
            "source/a.c": ({"PSP_RETAINED"}, {"PSP_RETAINED", "PSP_OBJLEAN"}),
            "source/b.c": (set(), {"PSP_RETAINED"}),
            "psp/src/psp_rloop.c": ({"PSP_RETAINED", "PSP_ONLY_HERE"}, set()),
        })
        self.assertEqual(psp_build.defines_missed(), [("psp_rloop.c", "PSP_RETAINED")])
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            missed = psp_build.report_defines_missed()
        self.assertEqual(missed, [("psp_rloop.c", "PSP_RETAINED")])
        self.assertIn("psp_build: error: psp_rloop.c tests PSP_RETAINED", out.getvalue())
        with self.assertRaises(SystemExit) as stop:
            psp_build.refuse_defines_missed(missed)
        self.assertTrue(stop.exception.code)  # a message: a non-zero exit
        self.assertIn("not linking: 1 units", str(stop.exception.code))

    def test_every_unit_given_passes(self):
        psp_build.DEFINES_SEEN.update({
            "source/a.c": ({"PSP_RETAINED"}, {"PSP_RETAINED"}),
            "psp/src/psp_ge.c": (set(), set()),
        })
        with contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(psp_build.report_defines_missed(), [])
        self.assertEqual(out.getvalue(), "")
        psp_build.refuse_defines_missed([])  # no exit


if __name__ == "__main__":
    unittest.main()
