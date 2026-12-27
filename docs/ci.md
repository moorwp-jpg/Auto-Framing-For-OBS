# Continuous integration

The `CI` workflow runs on pull requests, pushes to `main` and manual dispatch. It has read-only contents permission
and cancels superseded runs. It does not build the OBS plugin, download OBS, ONNX Runtime or models, package, publish
or use repository secrets.

| Job | Runner | What it checks |
| --- | --- | --- |
| `Project statistics fixtures` | `ubuntu-24.04` | Runs offline Python tests, including publication to a disposable local Git remote. |
| `Core Build & Tests (Windows)` | `windows-2025` | Configures and builds the portable core with MSVC and runs CTest. |
| `C++ Format` | `windows-2025` | Installs the pinned LLVM `clang-format` and runs `scripts/check_format.ps1`. |
| `PowerShell Syntax` | `windows-2025` | Parses the maintained scripts and runs the DirectML runtime acquisition and artifact integrity tests. |
| `Public Installer Policy` | `windows-2025` | Runs the installer, publisher, release naming and release ZIP policy tests on fixtures. |
| `Core Build & Tests (Linux, advisory)` | `ubuntu-latest` | Builds the core and runs CTest; failures do not fail the workflow. |
| `Core Sanitizers (Linux, ASan+UBSan)` | `ubuntu-24.04` | Builds the core with Clang 18 under AddressSanitizer and UndefinedBehaviorSanitizer and runs CTest. |
| `Core Sanitizers (Linux, TSan)` | `ubuntu-24.04` | Builds the core with Clang 18 under ThreadSanitizer and runs CTest. |

The policy tests use fixtures under `out/test`; they never install, uninstall, publish or change GitHub settings.

Every `uses:` entry is pinned to a full commit SHA, with `persist-credentials: false` on checkout:

- `actions/checkout@3d3c42e5aac5ba805825da76410c181273ba90b1` (v7.0.1)
- `actions/upload-artifact@cf430e030ddbb5b0abf93d22962f4752f3646cd9` (v7.0.2)

The separate [project statistics workflow](project-stats.md#workflow-and-bootstrap) also uses
`actions/download-artifact@9000827ccba6bdab643e8b6fd33ac0654aef8333` (v8.0.2). It runs on a daily schedule,
published releases and manual dispatch. Only its publication job has write permission.

All three declare `using: node24`. The CI workflow has no nested JavaScript actions, no `setup-node` and no environment
variable that forces a Node.js runtime.

Local equivalent:

```powershell
pwsh -NoProfile -File scripts/verify_repo.ps1 -Clean
```

`verify_repo.ps1` runs the Windows core build, CTest, the format check, the PowerShell syntax check and the same
script policy tests. It does not run the Linux or sanitizer jobs. For the statistics fixtures, follow the
[local checks](project-stats.md#local-checks).

GitHub Pages builds the public website from `main` using the existing Pages configuration.
Run the [website checks](website.md#deployment-checks) separately for layout, fallback and browser behavior.
The statistics workflow updates only the snapshot branch. See [palette migration](project-stats.md#badge-palette-migration).

## Linux sanitizers locally

Both sanitizer jobs raise the worker thread pool test timeout from 15 to 60 seconds and keep JUnit XML and
`LastTest.log` for seven days. To reproduce them on Ubuntu 24.04 with Clang 18, run each block in a separate shell
from the repository root.

ASan+UBSan:

```bash
cmake -S . -B build_asan -DBUILD_PLUGIN=OFF -DENABLE_TESTS=ON \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_C_COMPILER=clang-18 -DCMAKE_CXX_COMPILER=clang++-18 \
  -DOBS_AUTO_FRAMING_TEST_TIMEOUT_SCALE=4 \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build_asan --parallel
export ASAN_OPTIONS=detect_leaks=1:abort_on_error=1:strict_string_checks=1:detect_stack_use_after_return=1:check_initialization_order=1
export UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1
ctest --test-dir build_asan --output-on-failure
```

TSan:

```bash
cmake -S . -B build_tsan -DBUILD_PLUGIN=OFF -DENABLE_TESTS=ON \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_C_COMPILER=clang-18 -DCMAKE_CXX_COMPILER=clang++-18 \
  -DOBS_AUTO_FRAMING_TEST_TIMEOUT_SCALE=4 \
  -DCMAKE_CXX_FLAGS="-fsanitize=thread -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread -fno-omit-frame-pointer"
cmake --build build_tsan --parallel
export TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1:history_size=7
ctest --test-dir build_tsan --output-on-failure
```

## Common failures

- **Formatting:** install LLVM clang-format 22.x or set `CLANG_FORMAT` to the executable, then rerun
  `scripts/check_format.ps1`.
- **PowerShell parse:** the syntax check reports `file:line:column`; it parses scripts through the PowerShell AST and
  never runs them.
- **CTest:** use `--output-on-failure`, read the failed test's output, and check the uploaded `LastTest.log` when CI
  fails.
- **Policy tests:** the release and installer policy scripts require PowerShell 7; run them with
  `pwsh -NoProfile -File`.
