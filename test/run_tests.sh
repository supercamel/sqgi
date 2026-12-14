#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build"
SQGI_BIN="${BUILD_DIR}/sqgi"
SQGICHECK_BIN="${BUILD_DIR}/sqgicheck"

if [[ "${1:-}" == "--help" || "${1:-}" == "-h" ]]; then
  cat <<'EOF'
Usage: test/run_tests.sh [--no-build]

Runs the runtime, sqgipkg, and sqgicheck tests with local binaries.
By default, configures/builds first.
EOF
  exit 0
fi

DO_BUILD=1
if [[ "${1:-}" == "--no-build" ]]; then
  DO_BUILD=0
fi

if [[ ${DO_BUILD} -eq 1 ]]; then
  echo "==> Configuring project"
  cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" >/dev/null
  echo "==> Building project"
  cmake --build "${BUILD_DIR}" -j"$(nproc)" >/dev/null
fi

if [[ ! -x "${SQGI_BIN}" ]]; then
  echo "ERROR: sqgi binary not found at ${SQGI_BIN}" >&2
  echo "Run: cmake -S . -B build && cmake --build build" >&2
  exit 1
fi
if [[ ! -x "${SQGICHECK_BIN}" ]]; then
  echo "ERROR: sqgicheck binary not found at ${SQGICHECK_BIN}" >&2
  echo "Run: cmake -S . -B build && cmake --build build" >&2
  exit 1
fi

export LD_LIBRARY_PATH="${BUILD_DIR}/Squirrel3/squirrel:${BUILD_DIR}/Squirrel3/sqstdlib:${BUILD_DIR}${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"

TESTS=(
  "test_glib.nut"
  "test_glib_recipes.nut"
  "test_gobject.nut"
  "test_signals.nut"
  "test_import_nut.nut"
  "test_async.nut"
  "test_async_jsstyle.nut"
  "test_async_reentrancy.nut"
  "test_callback_async_lifetime.nut"
  "test_async_stack_balance.nut"
  "test_gio_try_write.nut"
  "test_gio_read_string.nut"
  "test_inline_async.nut"
  "test_application.nut"
  "test_application_command_line.nut"
  "test_vget_download.nut"
  "test_soup_server.nut"
  "test_gio_recipes.nut"
  "test_gstreamer_recipes.nut"
  "test_gdkpixbuf_recipes.nut"
  "test_cairo.nut"
  "test_cairo_pixels.nut"
  "test_boxed_record_constructor.nut"
  "test_gtk_textbuffer.nut"
  "test_math_extended.nut"
  "test_stdlib_helpers.nut"
  "test_table_member_cache.nut"
  "test_application_run_crash_regression.nut"
)

PASS_COUNT=0
FAIL_COUNT=0

for test_file in "${TESTS[@]}"; do
  echo "==> Running ${test_file}"
  if "${SQGI_BIN}" "${ROOT_DIR}/test/${test_file}"; then
    echo "PASS: ${test_file}"
    PASS_COUNT=$((PASS_COUNT + 1))
  else
    echo "FAIL: ${test_file}"
    FAIL_COUNT=$((FAIL_COUNT + 1))
  fi
  echo
done

echo "==> Running native Cairo ownership and GTK callback tests"
if ctest --test-dir "${BUILD_DIR}" -R '^sqgi_test_(c_cairo|cairo_gtk|cairo_runtime)$' --output-on-failure; then
  PASS_COUNT=$((PASS_COUNT + 1))
else
  FAIL_COUNT=$((FAIL_COUNT + 1))
fi

echo "==> Running test_shebang.sh"
if bash "${ROOT_DIR}/test/test_shebang.sh" "${SQGI_BIN}"; then
  echo "PASS: test_shebang.sh"
  PASS_COUNT=$((PASS_COUNT + 1))
else
  echo "FAIL: test_shebang.sh"
  FAIL_COUNT=$((FAIL_COUNT + 1))
fi
echo

echo "==> Running tools/sqgipkg_tests/run_tests.sh"
if bash "${ROOT_DIR}/tools/sqgipkg_tests/run_tests.sh" "${SQGI_BIN}"; then
  echo "PASS: tools/sqgipkg_tests/run_tests.sh"
  PASS_COUNT=$((PASS_COUNT + 1))
else
  echo "FAIL: tools/sqgipkg_tests/run_tests.sh"
  FAIL_COUNT=$((FAIL_COUNT + 1))
fi
echo

echo "==> Running tools/sqgicheck_tests/run_tests.sh"
if bash "${ROOT_DIR}/tools/sqgicheck_tests/run_tests.sh" "${SQGICHECK_BIN}"; then
  echo "PASS: tools/sqgicheck_tests/run_tests.sh"
  PASS_COUNT=$((PASS_COUNT + 1))
else
  echo "FAIL: tools/sqgicheck_tests/run_tests.sh"
  FAIL_COUNT=$((FAIL_COUNT + 1))
fi
echo

echo "Summary: ${PASS_COUNT} passed, ${FAIL_COUNT} failed"

if [[ ${FAIL_COUNT} -ne 0 ]]; then
  exit 1
fi
