import os
import stat
import unittest

from tests.e2e.harness import AlwideSession, Keys


class TestSecurityAndCli(unittest.TestCase):
    def test_cli_double_dash_filename(self):
        with AlwideSession() as s:
            s.start(args=["--", "--weird-file.txt"])
            s.type_text("ok")
            s.send(Keys.CTRL_S, delay=0.08)

            state = s.quit(expect_quit_popup=False)
            self.assertEqual(state["files"][0]["content"], "ok")
            self.assertEqual(s.read_file("--weird-file.txt"), "ok")

    def test_invalid_utf8_and_bidi_no_crash(self):
        with AlwideSession() as s:
            raw = b"ok \xe2\x80\xae bidi \xff\xfe \x01 end\n"
            path = s.write_file("untrusted.txt", raw)
            s.start(args=[path])

            for _ in range(10):
                s.send(Keys.RIGHT, delay=0.01)
            s.type_text("!")

            state = s.quit(save=False, expect_quit_popup=True)
            self.assertIn("!", state["files"][0]["content"])
            self.assertTrue(state["files"][0]["content"].endswith("end\n"))

    def test_atomic_save_preserves_permissions_and_no_temp_leftover(self):
        with AlwideSession() as s:
            path = s.write_file("perm.txt", "v1\n")
            os.chmod(path, 0o640)
            s.start(args=[path])

            s.type_text("v2 ")
            s.send(Keys.CTRL_S, delay=0.08)

            state = s.quit(expect_quit_popup=False)
            self.assertEqual(state["files"][0]["content"], "v2 v1\n")
            self.assertEqual(s.read_file("perm.txt"), "v2 v1\n")
            self.assertEqual(stat.S_IMODE(os.stat(path).st_mode), 0o640)

            leftovers = [name for name in os.listdir(s.work_dir) if name.startswith(".alwide_tmp_")]
            self.assertEqual(leftovers, [])

    def test_multiple_files_dump_state(self):
        with AlwideSession() as s:
            p1 = s.write_file("a.txt", "first")
            p2 = s.write_file("b.txt", "second")
            s.start(args=[p1, p2])

            s.type_text("1:")
            state = s.quit(save=False, expect_quit_popup=True)

            self.assertEqual(state["file_count"], 2)
            self.assertEqual(state["active_file_index"], 0)
            self.assertEqual(state["files"][0]["content"], "1:first")
            self.assertTrue(state["files"][0]["edited"])
            self.assertEqual(state["files"][1]["content"], "second")
            self.assertFalse(state["files"][1]["edited"])


if __name__ == "__main__":
    unittest.main()
