#!/usr/bin/env python3
"""验证入口的范围、失败传播及真实格式/命名规则回归。"""

import importlib.util
import contextlib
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

    def test_production_output_rule_allows_only_current_cli_entrypoints(self):
        for name in VERIFY.PRODUCTION_CLI_ENTRYPOINTS:
            self.write(name, 'std::cout << "JSON"; std::cerr << "启动前错误";\n')
        VERIFY.check_output_streams(self.root)
        legacy = self.write("src/master/MasterApp.h", "std::cout << 1;\n")
        with self.assertRaisesRegex(VERIFY.VerificationError, "src/master/MasterApp.h:1"):
            VERIFY.check_output_streams(self.root)
        legacy.unlink()
        self.source.write_text("std ::\n cerr << 1;\n", encoding="utf-8")
        with self.assertRaisesRegex(VERIFY.VerificationError, "Widget.cpp:1"):
            VERIFY.check_output_streams(self.root)

    def test_stderr_exceptions_are_limited_to_registered_function_bodies(self):
        cases = (
            ("src/infra/process/ManagedProcess.cpp", "void ManagedProcess::Finish(int exitCode) noexcept"),
            ("src/infra/process/ProcessSignalMain.cpp", "int main()"),
            ("src/plugins/framework/application/PluginProcessMain.cpp",
             "int RunPluginMain(int argc, char** argv, std::string_view component, const std::function<int(PluginCommand&)>& handler)"),
        )
        for name, signature in cases:
            with self.subTest(name=name):
                body = signature + '\n{\n    if (true) { std::cerr << "最后诊断 }"; }\n}\n'
                path = self.write(name, body)
                VERIFY.check_output_streams(self.root)
                path.write_text(body + "void Other() { std::cerr << 1; }\n", encoding="utf-8")
                with self.assertRaises(VERIFY.VerificationError):
                    VERIFY.check_output_streams(self.root)
                path.write_text(body.replace("std::cerr", "std::cout"), encoding="utf-8")
                with self.assertRaises(VERIFY.VerificationError):
                    VERIFY.check_output_streams(self.root)
                path.write_text("// " + signature + ' {\nvoid Other() { std::cerr << 1; }\n', encoding="utf-8")
                with self.assertRaises(VERIFY.VerificationError):
                    VERIFY.check_output_streams(self.root)
                path.write_text(signature + " { std::cerr << 1;\n", encoding="utf-8")
                with self.assertRaises(VERIFY.VerificationError):
                    VERIFY.check_output_streams(self.root)
                path.unlink()
        self.write("src/infra/process/OtherMain.cpp", "int main() { std::cerr << 1; }\n")
        with self.assertRaises(VERIFY.VerificationError):
            VERIFY.check_output_streams(self.root)

    def test_production_output_rule_ignores_comments_strings_and_generated_code(self):
        self.source.write_text('''// std::cout << 1;
/* std::cerr << 2; */
const char* normal = "std::cout \\\"// std::cerr";
const char* raw = R"note(std::cout; /* std::cerr */)note";
char quote = '\\'';
''', encoding="utf-8")
        self.write("src/generated.pb.cc", "std::cout << 1;\n")
        VERIFY.check_output_streams(self.root)

    def test_production_output_scenario_and_full_share_the_rule(self):
        with mock.patch.object(VERIFY, "check_output_streams") as check:
            VERIFY.verify(VERIFY.parser().parse_args(["output"]))
        check.assert_called_once_with()
        with mock.patch.object(VERIFY, "check_output_streams", side_effect=VERIFY.VerificationError("裸输出")), \
             mock.patch.object(VERIFY, "run") as run:
            with self.assertRaisesRegex(VERIFY.VerificationError, "裸输出"):
                VERIFY.verify(VERIFY.parser().parse_args(["full"]))
        run.assert_not_called()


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
            VERIFY.tidy_groups([self.source], "debug")
        self.database({"directory": str(self.root / "build/debug"), "file": "../../src/Module/Widget.cpp"})
        self.assertEqual(VERIFY.tidy_groups([self.source], "debug"), [(self.root / "build/debug", [self.source])])
        for files in ([self.header], [self.write("src/Other.cpp", "")]):
            with self.assertRaises(VERIFY.VerificationError):
                VERIFY.tidy_groups(files, "debug")
        self.write("build/debug/compile_commands.json", "{}")
        with self.assertRaises(VERIFY.VerificationError):
            VERIFY.tidy_groups([self.source], "debug")

    def test_explicit_database_uses_its_own_real_driver_and_scope(self):
        database = self.write("external/compile_commands.json", json.dumps([{
            "directory": str(self.root), "file": str(self.source),
            "arguments": [sys.executable, "-std=c++17", "-c", str(self.source)]
        }]))
        self.assertEqual(VERIFY.tidy_groups([self.source], "debug", database), [(database.parent, [self.source])])
        with mock.patch.object(VERIFY, "run", return_value=mock.Mock(stdout="clang version 18.1.8")) as runner:
            self.assertEqual(VERIFY.compiler_arguments(database.parent), [])
            self.assertEqual(runner.call_args.args[0], [sys.executable, "--version"])
        with self.assertRaises(VERIFY.VerificationError):
            VERIFY.tidy_groups([self.write("src/Other.cpp", "")], "debug", database)
        database.write_text(json.dumps([{"directory": str(self.root), "file": str(self.source),
                                        "arguments": ["c++", "-c", str(self.source)]}]))
        with self.assertRaises(VERIFY.VerificationError):
            VERIFY.compiler_arguments(database.parent)

    def test_configured_reports_omissions_and_rejects_empty_or_missing_databases(self):
        self.database({"directory": str(self.root), "file": str(self.source)})
        other = self.write("examples/External.cpp", "")
        with mock.patch.object(VERIFY, "select_files", return_value=[self.source, other]), \
             contextlib.redirect_stdout(io.StringIO()) as output:
            self.assertEqual(VERIFY.configured_files("debug"), [self.source])
        self.assertIn("examples/External.cpp", output.getvalue())
        self.database({"directory": str(self.root), "file": "/external/Vendor.cpp"})
        with mock.patch.object(VERIFY, "select_files", return_value=[self.source]), self.assertRaises(VERIFY.VerificationError):
            VERIFY.configured_files("debug")
        self.write("build/debug/compile_commands.json", "[]")
        with self.assertRaises(VERIFY.VerificationError):
            VERIFY.database_files(self.root / "build/debug/compile_commands.json")
        with self.assertRaises(VERIFY.VerificationError):
            VERIFY.database_files(self.root / "missing/compile_commands.json")

    def test_selection_modes_are_exclusive_and_all_remains_strict_with_real_supplements(self):
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            VERIFY.parser().parse_args(["tidy", "--all", "--configured"])
        with self.assertRaisesRegex(VERIFY.VerificationError, "不能同时"):
            VERIFY.verify(VERIFY.parser().parse_args(["tidy", "--configured", str(self.source)]))
        self.database({"directory": str(self.root), "file": str(self.source)})
        other = self.write("examples/External.cpp", "")
        with self.assertRaisesRegex(VERIFY.VerificationError, "examples/External.cpp"):
            VERIFY.tidy_groups([self.source, other], "debug")
        supplement = self.write("external/compile_commands.json",
            json.dumps([{"directory": str(self.root), "file": str(other)}]))
        self.assertEqual(VERIFY.tidy_groups([self.source, other], "debug", [supplement]),
                         [(self.root / "build/debug", [self.source]), (supplement.parent, [other])])
        with self.assertRaises(VERIFY.VerificationError):
            VERIFY.tidy_groups([], "debug", [supplement])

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
                sys.executable, self.root / "scripts/run_tests.py", "debug", "--suite", "master", "--suite", "worker",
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

    def test_toolchain_compiler_uses_current_cmake_metadata(self):
        self.write("build/debug/CMakeCache.txt", "\n".join([
            "CMAKE_CACHE_MAJOR_VERSION:INTERNAL=4",
            "CMAKE_CACHE_MINOR_VERSION:INTERNAL=2",
            "CMAKE_CACHE_PATCH_VERSION:INTERNAL=3",
        ]) + "\n")
        self.write("build/debug/CMakeFiles/3.31.0/CMakeCXXCompiler.cmake", 'set(CMAKE_CXX_COMPILER "/stale/g++")\n')
        metadata = self.write(
            "build/debug/CMakeFiles/4.2.3/CMakeCXXCompiler.cmake", 'set(CMAKE_CXX_COMPILER "/tools/clang++")\n'
        )
        with mock.patch.object(VERIFY, "run", return_value=mock.Mock(stdout="clang version 18.1.8")) as runner:
            self.assertEqual(VERIFY.compiler_arguments(self.root / "build/debug"), [])
            self.assertEqual(runner.call_args.args[0], ["/tools/clang++", "--version"])
        metadata.unlink()
        with mock.patch.object(VERIFY, "run") as runner:
            with self.assertRaises(VERIFY.VerificationError):
                VERIFY.compiler_arguments(self.root / "build/debug")
            runner.assert_not_called()
        metadata.write_text('set(CMAKE_C_COMPILER "/tools/gcc")\n', encoding="utf-8")
        with self.assertRaises(VERIFY.VerificationError):
            VERIFY.compiler_arguments(self.root / "build/debug")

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


@unittest.skipUnless(shutil.which("clang-format-18") and shutil.which("clang-tidy-18"), "需要 LLVM 18 真实工具")
class ActualToolContractTest(unittest.TestCase):
    def test_format_include_groups_braces_initializers_and_idempotence(self):
        source = """#include "Other.h"
#include <sqlite3.h>
#include <sys/socket.h>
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
            '#include <brpc/server.h>\n#include <sqlite3.h>\n#include <sys/socket.h>\n#include <unistd.h>\n\n#include "Other.h"\n'
        ), result)
        self.assertIn("namespace dcp {\nclass Widget\n{", result)
        self.assertIn("        : m_first(first)\n        , m_second(second)", result)
        self.assertIn("int* Build(int& value)\n{", result)
        repeated = subprocess.run(command, input=result, capture_output=True, text=True, check=True).stdout
        self.assertEqual(result, repeated)

    def test_long_parameters_use_block_indent_and_preserve_short_signatures(self):
        source = """namespace dcp {
execution_contract::ExecutionOutcome ModelPlugin::Execute(const ExecutionRequest& request, const PluginExecutionContext& context);
execution_contract::ExecutionOutcome ModelPlugin::Execute(const ExecutionRequest& request, const PluginExecutionContext& context) { return Invoke(request, context); }
void Run() { Dispatch(longRequestIdentity, longExecutionContext, maximumAcceptedInputByteBudget, maximumAcceptedResultByteBudget, configuredTotalDeadline); auto values = std::vector<std::string>{firstLongConfigurationEntry, secondLongConfigurationEntry, thirdLongConfigurationEntry, fourthLongConfigurationEntry}; }
int Add(int a, int b) { return a+b; }
}
"""
        command = ["clang-format-18", f"--style=file:{ROOT / '.clang-format'}"]
        result = subprocess.run(command, input=source, capture_output=True, text=True, check=True).stdout
        signature = ("execution_contract::ExecutionOutcome ModelPlugin::Execute(\n"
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
