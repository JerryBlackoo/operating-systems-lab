import importlib.util
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location("board_check", Path(__file__).parents[1] / "tools/check-board-log.py")
board = importlib.util.module_from_spec(spec)
spec.loader.exec_module(board)
REV = "0123456789ab"
LOG = """U-Boot 2018.01
## Starting application at 0x00100020 ...
[boot] arch: armv7-a
[verify] revision=0123456789ab
[verify] mapping ownership and rollback ok
[verify] lifecycle rollback ok exec=3 fork=3
[sync] prodcons ok count=1000
[verify] semaphore FIFO and handoff ok rounds=4
[verify] scheduler worker-a dispatches=3 max_wait_ticks=3
[verify] scheduler worker-b dispatches=3 max_wait_ticks=3
sh> commands: help ps cat echo fork_test mkdir exit
sh> Welcome to operating-systems-lab
sh> mkdir: ok
sh> fork_test: parent
fork_test: child
"""


class CheckerTests(unittest.TestCase):
    def test_valid_contract_fixture(self):
        self.assertEqual(board.check(LOG.replace("\n", "\r\n"), REV), [])

    def test_fpga_checks_input_change_irq_count_and_dma(self):
        fpga = "gpio: data=0 irq_events=1\ngpio: data=1 irq_events=2\ndma_test: six loopback lengths passed\n"
        self.assertEqual(board.check(LOG + fpga, REV, fpga=True), [])
        self.assertTrue(board.check(LOG + fpga.replace("irq_events=2", "irq_events=1"), REV, fpga=True))
        self.assertTrue(board.check(LOG + fpga, REV, fpga=True, dcache=True))

    def test_sd_does_not_imply_media_reboot_evidence(self):
        self.assertTrue(board.check(LOG, REV, sd=True))
        extra = "[sdhci] initialized Zynq SD0 (PIO)\n[fs] mounted existing OSFS v2\nsync: ok\n"
        self.assertEqual(board.check(LOG + extra, REV, sd=True), [])

    def test_no_reuse_or_qemu(self):
        for bad in (LOG[LOG.index("[boot]"):], LOG.replace(REV, "111111111111"), LOG + f"[verify] revision={REV}\n"):
            self.assertTrue(board.check(bad, REV))

    def test_requires_interactive_shell_and_no_failures(self):
        self.assertTrue(board.check(LOG[:LOG.index("sh> ")], REV))
        self.assertTrue(board.check(LOG + "PANIC\n", REV))


if __name__ == "__main__":
    unittest.main()
