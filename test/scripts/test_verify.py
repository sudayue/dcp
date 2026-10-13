#!/usr/bin/env python3
"""验证入口的范围、失败传播及真实格式/命名规则回归。"""

import hashlib
import importlib.util
import io
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("verify", ROOT / "scripts/verify.py")
VERIFY = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(VERIFY)


class VerifyContractTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp_verify_")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.root_patch = mock.patch.object(VERIFY, "ROOT", self.root)
        self.root_patch.start()
        self.addCleanup(self.root_patch.stop)
        self.source = self.write("src/Module/Widget.cpp", "int value;\n")
        self.header = self.write("src/Module/Widget.h", "int value;\n")

    def write(self, name, content):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")
        return path

    def database(self, *entries):
        self.write("build/debug/compile_commands.json", json.dumps(list(entries)))

    def diagnostic_evidence(self):
        source = self.write("test/modules/acoustic/diagnostics/PchipDiagnostics.cpp", "int main() {}\n")
        script = self.write("test/modules/acoustic/diagnostics/RunPchipDiagnostics.py", "# diagnostic\n")
        engine = self.root / "src/modules/acoustic/src/solver/engine"
        recorded = [source, script]
        for name in ("Pchip.cpp", "Spline.cpp", "Interpolation.cpp", "Trace.cpp", "Pchip.h", "Spline.h",
                     "Interpolation.h", "Trace.h", "EngineParameters.h"):
            recorded.append(self.write(str((engine / name).relative_to(self.root)), "// " + name + "\n"))
        directory = self.root / "build/debug/custom-evidence/run-current"
        directory.mkdir(parents=True, exist_ok=True)
        (directory / "pchip_diagnostics").write_bytes(b"binary")
        commands, compilations = [], []
        for unit in (source, engine / "Pchip.cpp", engine / "Spline.cpp", engine / "Interpolation.cpp", engine / "Trace.cpp"):
            artifact = directory / (unit.stem + ".o")
            artifact.write_bytes(b"object")
            arguments = ["/tools/clang++-18", "-std=c++17", "-c", str(unit), "-o", str(artifact)]
            entry = {"directory": str(directory), "file": str(unit), "output": str(artifact), "arguments": arguments}
            commands.append(entry)
            compilations.append({"directory": str(directory), "file": str(unit), "output": str(artifact),
                                 "command": arguments, "exitCode": 0})
        database = directory / "compile_commands.json"
        database.write_text(json.dumps(commands), encoding="utf-8")
        cases = ["constant", "nonuniform"]
        report = {"status": "passed", "available": cases, "selected": cases, "passed": len(cases), "failed": 0,
                  "runs": [{"case": name, "exitCode": 0} for name in cases], "listing": {"exitCode": 0},
                  "build": {"exitCode": 0, "directory": str(directory),
                            "command": ["/tools/clang++-18", *(entry["output"] for entry in commands),
                                        "-o", str(directory / "pchip_diagnostics")]},
                  "sources": [{"path": str(item.relative_to(self.root)),
                               "sha256": hashlib.sha256(item.read_bytes()).hexdigest()} for item in recorded],
                  "compilations": compilations, "compilationDatabase": "compile_commands.json",
                  "compilationDatabaseSha256": hashlib.sha256(database.read_bytes()).hexdigest()}
        report_path = directory / "report.json"
        report_path.write_text(json.dumps(report), encoding="utf-8")
        configuration = {"tests": [{"name": "dcp_acoustic_pchip_diagnostic_test",
                                    "command": ["python3", str(script), "--output", str(directory.parent)]}]}
        return source, report_path, report, commands, configuration

    def test_isolated_diagnostic_uses_configured_output_and_only_complete_current_success(self):
        source, report_path, _, _, configuration = self.diagnostic_evidence()
        # 较新的失败记录不能替代另一份当前源码成功证据。
        failed = report_path.parent.parent / "run-failed"
        failed.mkdir()
        (failed / "report.json").write_text('{"status": "failed"}', encoding="utf-8")
        with mock.patch.object(VERIFY, "run", return_value=mock.Mock(stdout=json.dumps(configuration))) as runner:
            result = VERIFY.pchip_compilation_database(self.root / "build/debug", source)
            self.assertEqual(result, report_path.parent)
            self.assertEqual(runner.call_args.args[0], ["ctest", "--test-dir", self.root / "build/debug",
                                                       "--show-only=json-v1", "-R",
                                                       "^dcp_acoustic_pchip_diagnostic_test$"])

    def test_isolated_diagnostic_rejects_missing_ambiguous_or_different_ctest_command(self):
        source, _, _, _, configuration = self.diagnostic_evidence()
        command = configuration["tests"][0]["command"]
        invalid = [[], [configuration["tests"][0]] * 2,
                   [{"name": "different_test", "command": command}]]
        for arguments in (["python3", str(self.source), *command[2:]], command[:-1],
                          [*command[:-1], "relative/output"], [*command, "--output", command[-1]]):
            invalid.append([{"name": "dcp_acoustic_pchip_diagnostic_test", "command": arguments}])
        for tests in invalid:
            with self.subTest(tests=tests), mock.patch.object(
                    VERIFY, "run", return_value=mock.Mock(stdout=json.dumps({"tests": tests}))):
                with self.assertRaises(VERIFY.VerificationError):
                    VERIFY.pchip_compilation_database(self.root / "build/debug", source)

    def test_isolated_diagnostic_rejects_absent_failed_partial_or_stale_evidence(self):
        changes = {
            "missing report": lambda path, report: path.unlink(),
            "failed": lambda path, report: report.update(status="failed"),
            "build failed": lambda path, report: report["build"].update(exitCode=1),
            "listing failed": lambda path, report: report["listing"].update(exitCode=1),
            "no link record": lambda path, report: report["build"].pop("command"),
            "link other object": lambda path, report: report["build"]["command"].__setitem__(1, "/other/object.o"),
            "case failed": lambda path, report: report["runs"][0].update(exitCode=1),
            "partial": lambda path, report: report.update(selected=["constant"], passed=1, runs=report["runs"][:1]),
            "empty": lambda path, report: report.update(available=[], selected=[], passed=0, runs=[]),
            "missing hash": lambda path, report: report["sources"].pop(),
            "stale hash": lambda path, report: report["sources"][0].update(sha256="0" * 64),
            "foreign source": lambda path, report: report["sources"][0].update(path="src/Module/Widget.cpp"),
            "duplicate source": lambda path, report: report["sources"].append(report["sources"][0]),
            "missing binary": lambda path, report: (path.parent / "pchip_diagnostics").unlink(),
            "missing record": lambda path, report: report["compilations"].pop(),
            "compile failed": lambda path, report: report["compilations"][0].update(exitCode=1),
        }
        for name, change in changes.items():
            with self.subTest(case=name):
                source, path, report, _, configuration = self.diagnostic_evidence()
                change(path, report)
                if name != "missing report":
                    path.write_text(json.dumps(report), encoding="utf-8")
                with mock.patch.object(VERIFY, "run", return_value=mock.Mock(stdout=json.dumps(configuration))):
                    with self.assertRaises(VERIFY.VerificationError):
                        VERIFY.pchip_compilation_database(self.root / "build/debug", source)

    def test_isolated_diagnostic_rejects_database_without_matching_actual_compile(self):
        changes = {
            "no database": lambda path, entries, report: path.unlink(),
            "changed digest": lambda path, entries, report: report.update(compilationDatabaseSha256="0" * 64),
            "outside database": lambda path, entries, report: report.update(compilationDatabase="../compile_commands.json"),
            "missing entry": lambda path, entries, report: entries.pop(),
            "other unit": lambda path, entries, report: entries[0].update(file=str(self.source)),
            "duplicate unit": lambda path, entries, report: entries.__setitem__(1, entries[0]),
            "command differs": lambda path, entries, report: entries[0]["arguments"].append("-O3"),
            "other directory": lambda path, entries, report: entries[0].update(directory=str(self.root)),
            "no object": lambda path, entries, report: Path(entries[0]["output"]).unlink(),
            "no compile flag": lambda path, entries, report: entries[0]["arguments"].remove("-c"),
        }
        for name, change in changes.items():
            with self.subTest(case=name):
                source, path, report, _, configuration = self.diagnostic_evidence()
                database = path.parent / "compile_commands.json"
                entries = json.loads(database.read_text(encoding="utf-8"))
                change(database, entries, report)
                if name != "no database":
                    database.write_text(json.dumps(entries), encoding="utf-8")
                    if name != "changed digest":
                        report["compilationDatabaseSha256"] = hashlib.sha256(database.read_bytes()).hexdigest()
                path.write_text(json.dumps(report), encoding="utf-8")
                with mock.patch.object(VERIFY, "run", return_value=mock.Mock(stdout=json.dumps(configuration))):
                    with self.assertRaises(VERIFY.VerificationError):
                        VERIFY.pchip_compilation_database(self.root / "build/debug", source)

    def test_tidy_keeps_primary_database_and_runs_only_diagnostic_with_its_actual_flags(self):
        diagnostic, path, _, _, configuration = self.diagnostic_evidence()
        self.database({"directory": str(self.root), "file": str(self.source)})
        primary = self.root / "build/debug/compile_commands.json"
        before = primary.read_bytes()
        def run(command, **kwargs):
            return mock.Mock(stdout=json.dumps(configuration) if command[0] == "ctest" else "")
        with mock.patch.object(VERIFY, "llvm_tool", return_value="/tools/clang-tidy-18"), \
             mock.patch.object(VERIFY, "compiler_arguments", return_value=["--primary-compiler-only"]) as compiler, \
             mock.patch.object(VERIFY, "run", side_effect=run) as runner:
            VERIFY.check_tidy([self.source, diagnostic], "debug")
        compiler.assert_called_once_with(primary.parent)
        commands = [call.args[0] for call in runner.call_args_list if "-p" in call.args[0]]
        self.assertEqual(len(commands), 2)
        self.assertIn(self.source, commands[0])
        self.assertNotIn(diagnostic, commands[0])
        self.assertIn(primary.parent, commands[0])
        self.assertIn("--primary-compiler-only", commands[0])
        self.assertIn(diagnostic, commands[1])
        self.assertNotIn(self.source, commands[1])
        self.assertIn(path.parent, commands[1])
        self.assertNotIn("--primary-compiler-only", commands[1])
        self.assertEqual(primary.read_bytes(), before)
        unknown = self.write("test/modules/acoustic/diagnostics/OtherDiagnostics.cpp", "")
        with self.assertRaises(VERIFY.VerificationError):
            VERIFY.check_tidy([unknown], "debug")

    def test_explicit_files_deduplicate_and_reject_invalid_scope(self):
        self.assertEqual(VERIFY.select_files([self.source, self.source]), [self.source])
        for path in (
            self.write("build/Generated.cpp", ""),
            self.write("src/Generated.pb.cc", ""),
            self.write("src/readme.md", ""),
            self.root / "src/Missing.cpp",
            Path(self.temporary.name).parent / "outside.cpp",
        ):
            with self.subTest(path=path), self.assertRaises(VERIFY.VerificationError):
                VERIFY.source_file(path)
        outside_link = self.root / "src/Escape.cpp"
        outside_link.symlink_to(ROOT / "src/infra/net/Endpoint.cpp")
        with self.assertRaises(VERIFY.VerificationError):
            VERIFY.source_file(outside_link)

    def test_empty_selection_and_ambiguous_all_fail(self):
        for files, all_files in (([], False), ([self.source], True)):
            with self.assertRaises(VERIFY.VerificationError):
                VERIFY.select_files(files, all_files)

    def test_all_includes_new_public_sources_ignores_deleted_and_handles_spaces(self):
        spaced = self.write("test/With Space/WidgetTest.cpp", "")
        public = self.write("include/dcp/acoustic/Client.h", "")
        example = self.write("examples/Use.cpp", "")
        catalog = b"src/Module/Widget.cpp\0test/With Space/WidgetTest.cpp\0src/Generated.pb.cc\0src/README.md\0src/Deleted.cpp\0include/dcp/acoustic/Client.h\0examples/Use.cpp\0"
        with mock.patch.object(VERIFY, "run", return_value=mock.Mock(stdout=catalog)) as runner:
            self.assertEqual(VERIFY.select_files([], True), [self.source, spaced, public, example])
            self.assertEqual(runner.call_args.args[0], ["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard", "--", "src", "test", "plugins", "include", "examples"])

    def test_tidy_requires_real_database_entry_and_rejects_header(self):
        with self.assertRaises(VERIFY.VerificationError):
            VERIFY.compilation_units([self.source], "debug")
        self.database({"directory": str(self.root / "build/debug"), "file": "../../src/Module/Widget.cpp"})
        self.assertEqual(VERIFY.compilation_units([self.source], "debug"), self.root / "build/debug")
        for files in ([self.header], [self.write("src/Other.cpp", "")]):
            with self.assertRaises(VERIFY.VerificationError):
                VERIFY.compilation_units(files, "debug")
        self.write("build/debug/compile_commands.json", "{}")
        with self.assertRaises(VERIFY.VerificationError):
            VERIFY.compilation_units([self.source], "debug")

    def test_tool_version_mismatch_is_not_silently_accepted(self):
        with mock.patch.object(VERIFY.shutil, "which", return_value="/tools/clang-format"):
            for version in ("Ubuntu clang-format version 21.1.8", "unknown"):
                with mock.patch.object(VERIFY, "run", return_value=mock.Mock(stdout=version)):
                    with self.assertRaises(VERIFY.VerificationError):
                        VERIFY.llvm_tool("clang-format")
            with mock.patch.object(VERIFY, "run", return_value=mock.Mock(stdout="clang-format version 18.1.8")):
                self.assertEqual(VERIFY.llvm_tool("clang-format"), "/tools/clang-format")

    def test_quick_requires_tests_and_header_consumer_before_building(self):
        for arguments in (["quick"], ["quick", "--suite", "common", str(self.header)]):
            with mock.patch.object(VERIFY, "run") as runner:
                with self.assertRaises(VERIFY.VerificationError):
                    VERIFY.verify(VERIFY.parser().parse_args(arguments))
                runner.assert_not_called()

    def test_quick_reuses_test_selection_and_propagates_failure(self):
        args = VERIFY.parser().parse_args(["quick", "--suite", "master", "--suite", "worker", "--regex", "config"])
        with mock.patch.object(VERIFY, "run") as runner:
            VERIFY.verify(args)
            self.assertEqual(runner.call_args_list[0].args[0], [self.root / "scripts/build.sh", "debug"])
            self.assertEqual(runner.call_args_list[-1].args[0], [
                self.root / "scripts/run_tests.sh", "debug", "--suite", "master", "--suite", "worker",
                "--regex", "config",
            ])
        with mock.patch.object(VERIFY, "run", side_effect=subprocess.CalledProcessError(7, ["tests"])):
            with self.assertRaises(subprocess.CalledProcessError):
                VERIFY.verify(args)

    def test_gcc_uses_build_compiler_library_and_clang_keeps_its_driver(self):
        self.write("build/debug/CMakeCache.txt", "CMAKE_CXX_COMPILER:FILEPATH=/tools/g++\n")
        library = self.write("toolchain/15/libgcc.a", "")
        with mock.patch.object(VERIFY, "run", side_effect=[
            mock.Mock(stdout="g++ (GCC) 15.2"), mock.Mock(stdout=str(library) + "\n")
        ]):
            arguments = VERIFY.compiler_arguments(self.root / "build/debug")
            self.assertIn(f"--extra-arg-before=--gcc-install-dir={library.parent}", arguments)
        with mock.patch.object(VERIFY, "run", return_value=mock.Mock(stdout="clang version 18.1.8")):
            self.assertEqual(VERIFY.compiler_arguments(self.root / "build/debug"), [])
        self.write("build/debug/CMakeCache.txt", "")
        with self.assertRaises(VERIFY.VerificationError):
            VERIFY.compiler_arguments(self.root / "build/debug")

    def test_format_never_writes_or_fixes_inputs(self):
        with mock.patch.object(VERIFY, "llvm_tool", return_value="/tools/clang-format-18"):
            with mock.patch.object(VERIFY, "run") as runner:
                VERIFY.check_format([self.source])
                command = runner.call_args.args[0]
                self.assertIn("--dry-run", command)
                self.assertIn("--Werror", command)
                self.assertNotIn("-i", command)

    def test_tidy_anchors_headers_and_passes_no_fix_flag(self):
        self.database({"directory": str(self.root), "file": str(self.source)})
        with mock.patch.object(VERIFY, "llvm_tool", return_value="/tools/clang-tidy-18"):
            with (
                mock.patch.object(VERIFY, "compiler_arguments", return_value=[]),
                mock.patch.object(VERIFY, "run") as runner,
            ):
                VERIFY.check_tidy([self.source], "debug")
                command = runner.call_args.args[0]
                self.assertIn("-p", command)
                self.assertTrue(any(str(value).startswith("--header-filter=^") for value in command))
                self.assertNotIn("--fix", command)


class PchipDiagnosticBuildContractTest(unittest.TestCase):
    def test_compilation_database_records_only_executed_per_unit_commands_and_compile_failure(self):
        spec = importlib.util.spec_from_file_location("pchip_diagnostic", ROOT / "test/modules/acoustic/diagnostics/RunPchipDiagnostics.py")
        diagnostic = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(diagnostic)
        for fail_compile in (False, True):
            with self.subTest(fail_compile=fail_compile), tempfile.TemporaryDirectory(prefix="dcp_diagnostic_") as directory:
                root = Path(directory)
                source_dir = root / "test/modules/acoustic/diagnostics"
                source_dir.mkdir(parents=True)
                script = source_dir / "RunPchipDiagnostics.py"
                script.write_text("# script\n", encoding="utf-8")
                (source_dir / "PchipDiagnostics.cpp").write_text("int main() {}\n", encoding="utf-8")
                engine = root / "src/modules/acoustic/src/solver/engine"
                engine.mkdir(parents=True)
                for name in ("Pchip.cpp", "Spline.cpp", "Interpolation.cpp", "Trace.cpp", "Pchip.h", "Spline.h",
                             "Interpolation.h", "Trace.h", "EngineParameters.h"):
                    (engine / name).write_text("// input\n", encoding="utf-8")
                output = root / "evidence"
                calls = []
                def execute(command, log, environment, timeout, directory=None):
                    arguments = list(map(str, command))
                    calls.append(arguments)
                    code = 1 if fail_compile and "-c" in arguments else 0
                    if "-o" in arguments and code == 0:
                        Path(arguments[arguments.index("-o") + 1]).write_bytes(b"artifact")
                    log.write_text("constant\nnonuniform\n" if "--list-cases" in arguments else "", encoding="utf-8")
                    return {"command": arguments, "directory": str(directory or root), "exitCode": code,
                            "seconds": 0.0, "log": log.name}
                with mock.patch.object(sys, "argv", ["diagnostic", "--repo-root", str(root), "--output", str(output)]), \
                     mock.patch.object(diagnostic, "__file__", str(script)), \
                     mock.patch.object(diagnostic.shutil, "which", return_value="relative-tools/clang++-18"), \
                     mock.patch.object(diagnostic.subprocess, "check_output", return_value="clang version 18.1.8"), \
                     mock.patch.object(diagnostic, "eigen_include", return_value=root / "eigen"), \
                     mock.patch.object(diagnostic, "gcc_arguments", return_value=["--gcc-install-dir=/actual/gcc"]), \
                     mock.patch.object(diagnostic, "execute", side_effect=execute), \
                     mock.patch.object(sys, "stdout", io.StringIO()):
                    self.assertEqual(diagnostic.main(), 1 if fail_compile else 0)
                run = next(output.glob("run-*"))
                report = json.loads((run / "report.json").read_text(encoding="utf-8"))
                database = run / "compile_commands.json"
                entries = json.loads(database.read_text(encoding="utf-8"))
                self.assertEqual(report["compilationDatabaseSha256"], hashlib.sha256(database.read_bytes()).hexdigest())
                self.assertEqual(len(entries), 1 if fail_compile else 5)
                self.assertEqual(entries[0]["arguments"][0], str(Path("relative-tools/clang++-18").absolute()))
                self.assertEqual([entry["arguments"] for entry in entries], [call for call in calls if "-c" in call])
                self.assertTrue(all(entry["directory"] == str(run) for entry in entries))
                self.assertTrue(all("--gcc-install-dir=/actual/gcc" in entry["arguments"] for entry in entries))
                self.assertTrue(all("-fsanitize=address,undefined" in entry["arguments"] for entry in entries))
                self.assertTrue(all("-DEIGEN_INITIALIZE_MATRICES_BY_NAN" in entry["arguments"] for entry in entries))
                self.assertEqual(report["status"], "build_failed" if fail_compile else "passed")
                if not fail_compile:
                    self.assertEqual(report["available"], report["selected"])
                    self.assertTrue(all(entry["output"] in report["build"]["command"] for entry in entries))
                    self.assertNotIn("-c", report["build"]["command"])


@unittest.skipUnless(shutil.which("clang-format-18") and shutil.which("clang-tidy-18"), "需要 LLVM 18 真实工具")
class ActualToolContractTest(unittest.TestCase):
    def test_format_include_groups_braces_initializers_and_idempotence(self):
        source = """#include "Other.h"
#include <sqlite3.h>
#include <netcdf.h>
#include <vector>
#include "Widget.h"
#include <unistd.h>
#include <brpc/server.h>
#include <string>
namespace dcp {
class Widget { public: Widget(int first,int second):m_first(first),m_second(second) {}
private: int m_first; int m_second; };
int *Build(int &value) {return &value;}
}
"""
        command = [
            "clang-format-18", f"--style=file:{ROOT / '.clang-format'}",
            f"--assume-filename={ROOT / 'src/Widget.cpp'}",
        ]
        result = subprocess.run(command, input=source, capture_output=True, text=True, check=True).stdout
        self.assertTrue(result.startswith(
            '#include "Widget.h"\n\n#include <string>\n#include <vector>\n\n'
            '#include <brpc/server.h>\n#include <netcdf.h>\n#include <sqlite3.h>\n#include <unistd.h>\n\n#include "Other.h"\n'
        ), result)
        self.assertIn("namespace dcp {\nclass Widget\n{", result)
        self.assertIn("        : m_first(first)\n        , m_second(second)", result)
        self.assertIn("int* Build(int& value)\n{", result)
        repeated = subprocess.run(command, input=result, capture_output=True, text=True, check=True).stdout
        self.assertEqual(result, repeated)

    def test_long_parameters_use_block_indent_and_preserve_short_signatures(self):
        source = """namespace dcp {
execution_contract::ExecutionOutcome ModelExecutor::Execute(const ExecutionRequest& request, const PluginExecutionContext& context);
execution_contract::ExecutionOutcome ModelExecutor::Execute(const ExecutionRequest& request, const PluginExecutionContext& context) { return Invoke(request, context); }
void Run() { Dispatch(longRequestIdentity, longExecutionContext, maximumAcceptedInputByteBudget, maximumAcceptedResultByteBudget, configuredTotalDeadline); auto values = std::vector<std::string>{firstLongConfigurationEntry, secondLongConfigurationEntry, thirdLongConfigurationEntry, fourthLongConfigurationEntry}; }
int Add(int a, int b) { return a+b; }
}
"""
        command = ["clang-format-18", f"--style=file:{ROOT / '.clang-format'}"]
        result = subprocess.run(command, input=source, capture_output=True, text=True, check=True).stdout
        signature = ("execution_contract::ExecutionOutcome ModelExecutor::Execute(\n"
                     "    const ExecutionRequest& request, const PluginExecutionContext& context\n")
        self.assertIn(signature + ");", result)
        self.assertIn(signature + ")\n{", result)
        self.assertIn("    Dispatch(\n        longRequestIdentity,", result)
        self.assertIn("configuredTotalDeadline\n    );", result)
        self.assertIn("std::vector<std::string>{\n        firstLongConfigurationEntry", result)
        self.assertIn("fourthLongConfigurationEntry\n    };", result)
        self.assertIn("int Add(int a, int b)\n{", result)
        repeated = subprocess.run(command, input=result, capture_output=True, text=True, check=True).stdout
        self.assertEqual(result, repeated)

    def test_tidy_configuration_and_naming_severity(self):
        config = f"--config-file={ROOT / '.clang-tidy'}"
        subprocess.run(["clang-tidy-18", config, "--verify-config"], cwd=ROOT, check=True, capture_output=True)
        with tempfile.TemporaryDirectory(prefix="dcp_tidy_") as directory:
            source = Path(directory) / "Naming.cpp"
            source.write_text("""namespace dcp {
enum class State { kReady };
constexpr int kLimit = 4;
struct Options { int timeoutMs; };
class Worker { private: int m_count = 0; };
int GoodName(int inputValue) { const int localValue = inputValue; return localValue + kLimit; }
int bad_name(int wrong_name) { return wrong_name; }
}
""", encoding="utf-8")
            result = subprocess.run([
                "clang-tidy-18", config, "--checks=-*,readability-identifier-naming", str(source), "--", "-std=c++17",
            ], capture_output=True, text=True)
            output = result.stdout + result.stderr
            self.assertEqual(result.returncode, 0, output)
            self.assertIn("bad_name", output)
            self.assertIn("wrong_name", output)
            for valid_name in ("kReady", "kLimit", "timeoutMs", "m_count", "inputValue", "localValue"):
                self.assertNotIn(f"'{valid_name}'", output)

    def test_nullptr_is_a_blocking_diagnostic(self):
        with tempfile.TemporaryDirectory(prefix="dcp_tidy_error_") as directory:
            source = Path(directory) / "Null.cpp"
            source.write_text("int* GetPointer() { return 0; }\n", encoding="utf-8")
            result = subprocess.run([
                "clang-tidy-18", f"--config-file={ROOT / '.clang-tidy'}",
                "--checks=-*,modernize-use-nullptr", str(source), "--", "-std=c++17",
            ], capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("modernize-use-nullptr", result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
