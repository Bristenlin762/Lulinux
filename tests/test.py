import os
import re
import signal
import subprocess as sp
import tempfile
import time
import unittest
from pathlib import Path


class System(unittest.TestCase):
    def test_file_descriptors(self):
        out = self.run_script('echo hello >a\necho world >b\ncat a b a\ncat a >>a\nbytes a', True)
        self.assertEqual(out, 'hello\nworld\nhello\n6\n')

    def test_children(self):
        out = self.run_script('zombie 400 &\norphan 400 &\nsleep 60\nps\nwait\njobs')
        self.assertRegex(out, r'(?m)^\d+ 2 2 0 zombie .*sleep$')
        self.assertRegex(out, r'(?m)^\d+ 1 \d+ 0 sleep .*sleep$')
        self.assertTrue(out.endswith('TICKS CMD\n'))

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.exe = ['./lulinux', str(Path(tmp.name) / 'disk')]

    def run_script(self, script, errors=False):
        p = sp.run(self.exe, input=script, text=True, capture_output=True,
                   timeout=6, check=True)
        self.assertEqual(bool(p.stderr), errors, p.stderr)
        return p.stdout

    def test_persistence(self):
        self.run_script('mkdir a\ncd a\nmkdir b\necho "a | b" > b/f\necho c >> b/f\nsync\n')
        self.assertEqual(self.run_script('cd /a/b\npwd\nupper <f\ncd ..\nls\n'),
                         '/a/b\nA | B\nC\nb/\n')

    def test_indirect_pipe(self):
        self.assertEqual(self.run_script('gen 200001|upper|cat > f\nbytes f\n'), '200001\n')
        self.assertEqual(self.run_script('cat f'), 'X'*200001)

    def test_truncate(self):
        self.assertEqual(self.run_script('gen 17000 >f\necho x>f\nbytes f\nrm f\nls'), '2\n')

    def test_broken_pipe(self):
        self.assertEqual(self.run_script('gen 999999|echo done\necho ok'), 'done\nok\n')

    def test_errors(self):
        self.assertEqual(self.run_script('cat <missing\necho |\nmkdir d\ncd d\nrmdir /d\npwd\n', True), '/d\n')

    def test_reaping(self):
        self.assertEqual(self.run_script('echo ok\n'*200), 'ok\n'*200)

    def test_job_control(self):
        out = self.run_script('busy 0 &\nstop 2\nrenice 2 1\njobs\nbg 2\nsleep 50\njobs\nkill 2\nwait\necho ok')
        self.assertIn('2 1 2 1 stopped', out)
        self.assertRegex(out, r'2 1 2 1 ready [1-9]')
        self.assertTrue(out.endswith('ok\n'))

    def test_preemption(self):
        out = self.run_script('busy 0 &\nbusy 0 &\nsleep 170\nps\nexit')
        ticks = re.findall(r' (\d+) busy$', out, re.M)
        self.assertEqual(len(ticks), 2)
        self.assertGreater(min(map(int, ticks)), 0)

    def test_terminal_and_lock(self):
        with sp.Popen(self.exe, stdin=sp.PIPE, stdout=sp.PIPE, stderr=sp.PIPE,
                      text=True) as p:
            try:
                p.stdin.write('echo start\nbusy 0\njobs\nfg 3\necho resumed\nexit\n')
                p.stdin.flush()
                self.assertEqual(p.stdout.readline(), 'start\n')
                time.sleep(.1)
                self.assertNotEqual(sp.run(self.exe, input=b'', capture_output=True).returncode, 0)
                p.send_signal(signal.SIGTSTP)
                time.sleep(.15)
                p.send_signal(signal.SIGINT)
                out, err = p.communicate(timeout=3)
                self.assertFalse(err, err)
                self.assertIn('stopped', out)
                self.assertTrue(out.endswith('resumed\n'))
            finally:
                if p.poll() is None:
                    p.kill()


if __name__ == '__main__':
    unittest.main(verbosity=2)
