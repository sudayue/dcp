#!/usr/bin/env python3
"""V1.2.1 纠正阶段 Scope/Tree 门禁命令行测试。"""

import csv
import pathlib
import subprocess
import tempfile
import unittest


ROOT_DIRECTORY = pathlib.Path(__file__).resolve().parents[2]
SCOPE_CHECKER = ROOT_DIRECTORY / "scripts" / "ci" / "check-remediation-v121-scope.py"
TREE_CHECKER = ROOT_DIRECTORY / "scripts" / "ci" / "check-remediation-v121-tree.py"


class RemediationCheckerTest(unittest.TestCase):
    """通过临时 Git 仓库验证纠正门禁的外部行为。"""

    def setUp(self):
        self.temporary_directory = tempfile.TemporaryDirectory(prefix="dcp_remediation_checker_")
        self.addCleanup(self.temporary_directory.cleanup)
        self.repository = pathlib.Path(self.temporary_directory.name)
        subprocess.run(["git", "init", "-q"], cwd=self.repository, check=True)
        subprocess.run(["git", "config", "user.email", "test@dcp.local"], cwd=self.repository, check=True)
        subprocess.run(["git", "config", "user.name", "DCP Test"], cwd=self.repository, check=True)
        (self.repository / "docs" / "remediation" / "v1.2.1" / "trees").mkdir(parents=True)
        (self.repository / "allowed.txt").write_text("baseline\n", encoding="utf-8")

    def _write_metadata(self, rows):
        remediation_directory = self.repository / "docs" / "remediation" / "v1.2.1"
        (remediation_directory / "progress.md").write_text(
            "| Phase | Status | Start HEAD | End HEAD |\n"
            "|---|---|---|---|\n"
            "| C01 | DOING | - | - |\n",
            encoding="utf-8",
        )
        with (remediation_directory / "file-allowlist.csv").open("w", encoding="utf-8", newline="") as handle:
            writer = csv.writer(handle)
            writer.writerow(("phase", "action", "source_path", "target_path", "purpose"))
            writer.writerow(("C01", "MODIFY", "docs/remediation/v1.2.1/progress.md", "", "记录阶段起点"))
            writer.writerows(rows)

    def _commit_baseline(self):
        subprocess.run(["git", "add", "."], cwd=self.repository, check=True)
        subprocess.run(["git", "commit", "-q", "-m", "baseline"], cwd=self.repository, check=True)
        return subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=self.repository, text=True).strip()

    def _set_start_head(self, start_head):
        progress_path = self.repository / "docs" / "remediation" / "v1.2.1" / "progress.md"
        progress_path.write_text(
            progress_path.read_text(encoding="utf-8").replace("| C01 | DOING | - |", f"| C01 | DOING | {start_head} |"),
            encoding="utf-8",
        )

    def _run(self, checker):
        return subprocess.run(
            ["python3", str(checker), "C01"],
            cwd=self.repository,
            capture_output=True,
            text=True,
        )

    def test_scope_accepts_allowed_unicode_untracked_file(self):
        self._write_metadata((("C01", "ADD", "docs/中文说明.md", "", "验证中文路径"),))
        start_head = self._commit_baseline()
        self._set_start_head(start_head)
        (self.repository / "docs" / "中文说明.md").write_text("测试\n", encoding="utf-8")

        result = self._run(SCOPE_CHECKER)

        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        self.assertIn("[PASS] C01", result.stdout)

    def test_scope_accepts_allowed_unicode_staged_file(self):
        self._write_metadata((("C01", "ADD", "docs/中文说明.md", "", "验证已暂存中文路径"),))
        start_head = self._commit_baseline()
        self._set_start_head(start_head)
        unicode_path = self.repository / "docs" / "中文说明.md"
        unicode_path.write_text("测试\n", encoding="utf-8")
        subprocess.run(["git", "add", str(unicode_path)], cwd=self.repository, check=True)

        result = self._run(SCOPE_CHECKER)

        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        self.assertIn("[PASS] C01", result.stdout)

    def test_scope_reports_unexpected_and_missing_changes(self):
        self._write_metadata((("C01", "MODIFY", "allowed.txt", "", "必须修改"),))
        start_head = self._commit_baseline()
        self._set_start_head(start_head)
        (self.repository / "unexpected.txt").write_text("越界\n", encoding="utf-8")

        result = self._run(SCOPE_CHECKER)

        self.assertEqual(1, result.returncode, result.stdout + result.stderr)
        self.assertIn("越界变化", result.stdout)
        self.assertIn("尚未完成的白名单动作", result.stdout)

    def test_scope_rejects_unknown_start_head(self):
        self._write_metadata((("C01", "MODIFY", "allowed.txt", "", "必须修改"),))
        self._commit_baseline()
        self._set_start_head("deadbeef")

        result = self._run(SCOPE_CHECKER)

        self.assertEqual(2, result.returncode, result.stdout + result.stderr)
        self.assertIn("Start HEAD", result.stderr)

    def test_tree_counts_tracked_and_unicode_untracked_files(self):
        self._write_metadata(())
        snapshot_path = self.repository / "docs" / "remediation" / "v1.2.1" / "trees" / "C01.txt"
        expected_paths = (
            "allowed.txt",
            "docs/remediation/v1.2.1/file-allowlist.csv",
            "docs/remediation/v1.2.1/progress.md",
            "docs/remediation/v1.2.1/trees/C01.txt",
            "docs/中文说明.md",
        )
        snapshot_path.write_text(
            "# C01 目录快照\n\n## 完整文件清单\n\n```text\n"
            + "\n".join(expected_paths)
            + "\n```\n",
            encoding="utf-8",
        )
        self._commit_baseline()
        (self.repository / "docs" / "中文说明.md").write_text("测试\n", encoding="utf-8")

        result = self._run(TREE_CHECKER)

        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        self.assertIn("[PASS] C01", result.stdout)

    def test_tree_reports_extra_file(self):
        self._write_metadata(())
        snapshot_path = self.repository / "docs" / "remediation" / "v1.2.1" / "trees" / "C01.txt"
        snapshot_path.write_text(
            "# C01 目录快照\n\n## 完整文件清单\n\n```text\n"
            "allowed.txt\n"
            "docs/remediation/v1.2.1/file-allowlist.csv\n"
            "docs/remediation/v1.2.1/progress.md\n"
            "docs/remediation/v1.2.1/trees/C01.txt\n"
            "```\n",
            encoding="utf-8",
        )
        self._commit_baseline()
        (self.repository / "extra.txt").write_text("越界\n", encoding="utf-8")

        result = self._run(TREE_CHECKER)

        self.assertEqual(1, result.returncode, result.stdout + result.stderr)
        self.assertIn("额外文件", result.stdout)


if __name__ == "__main__":
    unittest.main()
