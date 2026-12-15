# SQGI benchmark demos

Small cross-runtime benchmarks for SQGI, Python, Node.js, GJS, and optional C++.

The [typed kernel benchmark suite](kernels/README.md) covers 135 cases with
handwritten and deprecated LLVM backends, C++ models, Squirrel calls, Node.js and Python.

Run from the repository root:

```sh
demo/benchmarks/run.sh
```

The runner prints tab-separated rows:

```text
runtime  benchmark  iterations  ms  checksum
```

For parse, stringify, and round-trip comparisons across six document shapes,
see the [JSON benchmark suite](json/README.md).

## Workloads

- `numeric`: integer arithmetic in a tight loop.
- `numeric-kernel`: the same arithmetic isolated in a warmed leaf function, so
  runtimes with hot-function compilation can optimize the body without timing
  benchmark formatting.
- `empty-loop`: loop dispatch with a tiny side effect.
- `function-call`: tiny function call overhead.
- `array`: append values, then read them back in reverse.
- `table`: repeated string-key table/object/dict updates.
- `string`: build a larger string from repeated chunks.
- `glib-clock`: repeated `GLib.get_monotonic_time()` calls through GI. This
  runs for SQGI and GJS, and for Python only when PyGObject is installed. Node.js
  is skipped because it has no built-in GObject Introspection bridge.

These are not scientific language shootouts. They are smoke-sized benchmarks
that make SQGI overhead visible across core interpreter work and GI boundary
crossings. Use `--scale=N` to multiply the default iteration counts:

```sh
demo/benchmarks/run.sh --scale=3
```

For a warmed SQGI JIT versus Node.js comparison using the JIT regression kernels:

```sh
python3 tools/run_sqgi_node_benchmarks.py --sqgi build-jit-release/sqgi --runs 5 --cpu 0
```

This runs [148 matching algorithms](../../benchmarks/README.md), gives each kernel five full warmups per process,
alternates runtime order, and checks integer results exactly and double results
within a tight tolerance. It requires SQGI's int64/double configuration. Omit
`--cpu` when Linux `taskset` is unavailable. `--output results.json` saves metadata,
raw output and samples. Use `--kernel-set classic` for the original 76 and 16 extended kernels,
`--kernel-set steps` for the ten stateful workloads, `--kernel-set records` for two indexed object loops,
`--kernel-set indexed` for two [table update loops](../../benchmarks/README.md#indexed-tables),
`--kernel-set trees` for two [nested method workloads](../../benchmarks/README.md#nested-method-calls),
`--kernel-set graphs` for two [linked object workloads](../../benchmarks/README.md#linked-object-graphs),
`--kernel-set pools` for two [floating-point workloads](../../benchmarks/README.md#floating-point-arrays-and-objects),
`--kernel-set keys` for two [string table workloads](../../benchmarks/README.md#computed-string-keys),
`--kernel-set cycles` for two [periodic input workloads](../../benchmarks/README.md#periodic-inputs-and-conditional-returns),
`--kernel-set ranges` for two [range and distance workloads](../../benchmarks/README.md#ranges-and-distances),
`--kernel-set scalar` for two [scalar math workloads](../../benchmarks/README.md#scalar-math),
`--kernel-set updates` for two [method updates](../../benchmarks/README.md#method-updates),
`--kernel-set buffers` for two [private buffer workloads](../../benchmarks/README.md#private-buffers),
`--kernel-set handoffs` for two [object handoffs](../../benchmarks/README.md#object-handoffs),
`--kernel-set temporaries` for two [numeric workloads](../../benchmarks/README.md#numeric-temporaries),
`--kernel-set captures` for two [mutable capture workloads](../../benchmarks/README.md#mutable-captures),
`--kernel-set links` for two [workloads that change object links](../../benchmarks/README.md#changing-object-links),
`--kernel-set thresholds` for two [workloads with changing thresholds](../../benchmarks/README.md#changing-thresholds),
`--kernel-set filters` for [time windows and packet queues](../../benchmarks/README.md#time-windows-and-packet-queues),
or `--kernel-set calls` for [recursive calls and callbacks](../../benchmarks/README.md#recursive-calls-and-callbacks).
Use `--kernel-set traces` for channel mixing and a recursive rollup.
Use `--kernel-set maps140` to repeat the 140 cases through the two table workloads.
Use `--kernel-set maps` for order amendments and station totals.
Use `--kernel-set calls138` to repeat the 138 cases through recursive calls and reductions.
Use `--kernel-set filters136` to repeat the 136 cases through the time window and queue workloads.
Use `--kernel-set thresholds134` to repeat the 134 cases through the pricing and sensor workloads.
Use `--kernel-set links132` to replay the 132 cases through the object link updates.
Use `--kernel-set captures130` to replay the 130 cases through the mutable closures.
Use `--kernel-set temporaries128` to replay the 128 cases through the numeric temporaries.
Use `--kernel-set handoffs126` to replay the 126 cases through the object handoffs.
Use `--kernel-set buffers124` to run the 124 cases through the private buffers.
Use `--kernel-set updates122` to reproduce the 122-case suite before the buffers were added.
`--kernel-set prior`, `--kernel-set records104`, `--kernel-set indexed106`, `--kernel-set trees108`, `--kernel-set graphs110`, `--kernel-set pools112`, `--kernel-set keys114`, `--kernel-set cycles116`, `--kernel-set ranges118` and `--kernel-set scalar120` repeat the earlier 102, 104, 106, 108, 110, 112, 114, 116, 118 and 120 kernels respectively.
Startup and GI boundary costs are outside this comparison.
The [method update comparison](../../docs/internals/x86-64-jit-study.md#method-updates)
reports the 122 kernels alongside the application and persistent-state suites.

`accessor_calls.nut` is a standalone synthetic benchmark for constant-index
field accessors, metamethod calls, and numeric `typeof` checks. It validates
results and prints the median of five warmed samples per workload:

```sh
SQGI_JIT=0 build-jit-release/sqgi demo/benchmarks/accessor_calls.nut
SQGI_JIT=1 build-jit-release/sqgi demo/benchmarks/accessor_calls.nut
```

Use the same optimised build configuration when comparing runtimes. An optional
positional argument sets the iteration count (default: 500000).

Compare two SQGI builds after changing the interpreter, GI bridge or JIT:

```sh
python3 tools/run_execution_benchmarks.py --baseline /path/to/old/sqgi \
  --candidate /path/to/new/sqgi --suite kernels --runs 5 --cpu 0 \
  --output kernels.json
python3 tools/run_execution_benchmarks.py --baseline /path/to/old/sqgi \
  --candidate /path/to/new/sqgi --suite execution --runs 5 --cpu 0 \
  --iterations 150000 --output execution.json
```

The `execution` suite adds GI scalar calls, GI clock calls, parameter-array
reads and nonescaping temporary numeric arrays. Both suites use five warmups,
alternate process order, compare checksums, and save all samples and output.
Results are microseconds per iteration, excluding startup and compilation.

Use `--suite gio` for socket and byte buffer benchmarks. Each process opens one
loopback TCP connection and leaves one byte unread at one end.
`socket_lookup` retrieves the socket before each poll. `socket_retained`
keeps the two socket objects. Both alternate endpoints and call
`condition_check` on every iteration. After timing, the script moves
the unread byte to the other end and checks both endpoints again after
draining the connection. The third case, `bytes_snapshot`, alternates a
four-byte binary fragment and a 60-byte HTTP response. It times
`GLib.Bytes.new(data).get_size()` and checks the copied contents separately.
These timings exclude setup and network writes.

For changes shared with the interpreter, add `--jit 0` to
`run_execution_benchmarks.py` to compare both builds with native execution
disabled. The default remains `--jit 1`; the saved result records this setting.
Run on an otherwise idle machine. The historical
`object_member_write_fallback` kernel name is retained for comparison. Its private
table and arrays now use [LLVM object-graph elimination](../../devdocs/docs/llvm-local-graphs.md),
including reference swaps and string lengths. Shared transfers retain the boxed
native loop path.

For the same kernels across SQGI, Node, GJS and pure Python:

```sh
python3 tools/run_runtime_benchmarks.py \
  --sqgi /path/to/release/sqgi --sqgi-pgo /path/to/pgo/sqgi \
  --runs 5 --iterations 80000 --warmups 5 --cpu 0 \
  --output runtime-comparison.json
```

`--sqgi-pgo` is optional. Each round rotates runtime order and launches a fresh
process. Results use medians, exact integer checksums and tight double-result
checks. The JSON contains executable identities, versions, build settings,
commands, samples and raw output. The runner requires all requested runtimes.
Add `--jit 0` to measure the SQGI interpreter with native execution disabled.
The [interpreter performance report](../../devdocs/docs/interpreter-performance.md)
documents the original threaded-dispatch experiment. New Linux x86-64 GCC
builds now enable it by default. Check `SQGI_THREADED_DISPATCH` in the CMake
cache before comparing builds.
The [private-table compilation report](../../devdocs/docs/llvm-local-objects.md) describes
the LLVM optimization for the unchanged dynamic-key workload, its correctness
constraints, and before/after results against Node, GJS and Python.
The [modern Node comparison](../../devdocs/docs/modern-node-benchmarks.md) reruns the
runtime suite and typed numerical kernels against Node 24 LTS and Node 26 Current.
The [ordinary-Squirrel Node parity report](../../devdocs/docs/llvm-node-parity.md) records
the subsequent improvements to vectors, mixed classes, append, math and matrix
loops, with a complete five-runtime comparison and raw measurements.
The [LLVM shared-object loop report](../../devdocs/docs/llvm-boxed-loops.md) covers native
reference-valued field updates and precise exits after committed writes.

Node and GJS execute the same JavaScript cases via `benchmarks/harnesses/js_runner.js`. GJS uses ES module
mode (`gjs -m`) by default: classic script bindings can materially change JIT
optimization of calls and math. `--gjs-mode script` measures that mode explicitly.
Python uses ordinary CPython objects, loops, lists and `math`, with fixed-field
classes (`__slots__`), not NumPy/BLAS. Its direct-call kernel explicitly preserves
SQGI/JavaScript's signed-remainder behavior for negative accumulators.

Add an optimized C++ baseline for the same computational workloads:

```sh
cmake --build build-jit-release --target sqgi_bench_cpp_kernels -j4
python3 tools/run_runtime_benchmarks.py --sqgi build-jit-release/sqgi \
  --cpp build-jit-release/sqgi_bench_cpp_kernels \
  --runs 5 --iterations 80000 --warmups 5 --cpu 4 --output runtime-with-cpp.json
```

The optional target uses `-O3 -fno-fast-math -ffp-contract=off` with GCC/Clang,
plus `-march=native` for host builds; MSVC uses `/O2 /fp:strict`. C++ uses int64
and double, typed fields and fixed arrays for numeric objects, growing
`std::vector` without pre-reserving capacity for append, and
`std::unordered_map<std::string, int64_t>` for dynamic string-key fields.
Payload swaps retain reference identity through pointers. This is an algorithm
comparison using normal C++ representations, not a boxed dynamic-language VM.
There are no hand-written SIMD kernels, precomputed results, or BLAS calls.

The C++ harness checks the same known checksums, consumes warmup results, and
uses opaque calls and compiler barriers around timing so pure computations
cannot be reused from warmups. Helpers inside each workload remain inlineable.
The runner includes C++ in rotated process order, checks every checksum against
the interpreter, and records compiler version, target flags, binary/source hashes
and build settings. `--cpp` currently supports `--suite kernels` only.
Run the binary with `--check` for the known-result checks or `--metadata` to
inspect its build identity. Compilation is outside the measured intervals.

The application-component suite has 29 workloads, including patterns
from the Squeeze proxy. `header_lookup` reads optional metadata from a
captured table. `header_filter` skips hop-by-hop names and suppresses
duplicates with a fresh set every eight names. `header_bytes` models an
eleven-field reply, looks up names and values in separate arrays and counts
the wire bytes of retained fields. Repeated Set-Cookie fields are allowed.
`header_bounds` checks short name and value limits before counting bytes.
`header_lines` splits a CRLF block once per eleven fields and finds the
first colon in each line, including a date with embedded colons.
`header_record` builds a temporary record from the name, value and field
index, skips the connection header and reads back the remaining fields.
Those header workloads process one field per iteration. `header_end` scans from the cursor in the receive buffer.
It alternates complete HTTP heads and reads ending one byte before the
terminator. Only complete heads contribute their wire length to the sum.
`header_block` processes
one complete response head per iteration. It alternates short and long replies,
finds the header terminator, slices the buffer and checks the field count
and the lengths of the first and last lines. `header_walk` processes those
same response heads with a foreach loop over the split lines. It skips the
status line and weights each value length by its field position.
`header_pairs` follows the proxy's two passes over parsed name and value
pairs. It collects the single name in the Connection field, then checks
for duplicates and counts the bytes retained. The short fixture places
the excluded field before Connection. The long one repeats Set-Cookie.
`header_templates` models a proxy response with eight prepared fields and
three variable fields. It copies each matching pair and splits Server-Timing,
Date and Content-Length at the first colon. Each iteration weights the combined
name and value lengths by position, then clears the returned value. Sharing a
mutable pair between responses would change the next cycle's checksum.
`header_policy` models the response check in Squeeze's Security.apply.
It lowercases names, tracks the Cache-Control pair and checks whether
the response remains eligible for shared caching. The long reply includes
cookies and the short reply uses mixed-case names. Each iteration counts
the cache directive's length and adds one for an eligible reply.
`header_defaults` calls a module helper with an array of header pairs and
an expected six-field block. Two matches, one late edit and one truncated
block exercise both the comparison and the cost of passing arrays per call.
`request_fields` passes complete request lines to a helper with a captured
byte validator. It sums the status codes for valid, malformed and oversized
requests. The last line of the oversized request also contains a NUL so the
order of the size and content checks affects the checksum.
`header_presence` builds a fresh set of case-insensitive header names,
then counts the bytes in the default values that still need to be added.
The long reply repeats a cookie and already supplies one default.
`cache_rewrite` copies upstream header pairs for each response. It keeps
the public directive for an anonymous request, rewrites it for a private
request, supplies a missing directive and rejects a duplicate. The checksum
counts the bytes in the resulting directive or 502 for the rejected reply.
`cache_eligibility` follows the request checks in Squeeze's Security.inspect.
It rotates through eight requests. Anonymous GET and HEAD qualify, as does
a GET with an Accept field. Even an empty Cookie or Authorization field
rules out sharing. Proxy-Authorization, POST and OPTIONS also rule it out.
Each eligible request contributes a distinct power of two to the checksum.
`request_plan` returns a seven-field request policy record from a helper.
The caller adds five fields to it and reads values from both sides of the
call. Each cycle covers all four combinations of TLS and cache eligibility.
`admission_limits` copies two fields from a captured configuration into
the plan. It checks request sizes below, at and above the body limit,
counting a timeout budget for allowed requests and 413 for oversized ones.
`connection_counts` tracks a burst of opens and closes in a private table, including refused opens
and closes when no connections remain. `parameter_bytes` counts the four-byte
length and decimal text of each PostgreSQL Bind parameter. Its range includes
negative values, zero and four-digit IDs. The seed rotates the input, and the last
batch can be partial. These cases isolate operations from real traffic and
exclude sockets, TLS and database work.

```sh
python3 tools/run_runtime_benchmarks.py --suite applications \
  --sqgi /path/to/candidate/sqgi --sqgi-baseline /path/to/baseline/sqgi \
  --runs 5 --iterations 200000 --warmups 5 --seed 17 --cpu 4 \
  --output applications-seed17.json
```

It covers routing with balanced and skewed branches, pricing with early returns
and retained arguments, a streaming filter, record updates over 64 and 4096
objects with two insertion orders, string-key word counting, and dependent
graph-array reads. Node and GJS share one JavaScript source; Python uses normal
lists and dictionaries. Checksums are first checked against SQGI with JIT off,
then compared across every timed runtime. `--sqgi-baseline` also works with the
original kernel suite. Match baseline and candidate build options when measuring
compiler improvements.

Keep `test/bench_application_workloads.nut` and its ports out of PGO training.
Repeat with a different `--seed` and iteration count (for example seed 83 and
400003 iterations) to change input values and loop boundaries. Input arrays are
constructed before timing; record construction and per-run word-count tables
are included in their workload's timing. State is reset on every invocation.
Results exclude process startup and report microseconds per processed event,
record, word, or graph hop. The JSON preserves raw samples, source hashes,
build settings and timing spread. These are representative components, not
measurements of complete applications or end-to-end latency.

For a quicker SQGI-only paired confirmation, use
`run_execution_benchmarks.py --suite applications --seed 17` with the same
`--baseline`, `--candidate`, `--iterations`, `--runs`, `--cpu` and `--output`
options shown above. This alternates the two builds and preserves checksums,
raw timings, and executable/source hashes. The full cross-runtime runner's
JIT-off reference remains the independent correctness check.

The [AArch64 scalar-call report](https://github.com/supercamel/sqgi/blob/7de5513c2feb807d4587fcece54ba8f88477fe28/devdocs/internals/aarch64-leaf-control-flow-2026-09-09.md)
records the initial results, sanitizer-discovered ownership fix, final PGO/LTO
comparison, independent seeds and timing variability.

The [checked table slots and direct math report](https://github.com/supercamel/sqgi/blob/7de5513c2feb807d4587fcece54ba8f88477fe28/devdocs/internals/guarded-slots-direct-math-2026-09-09.md)
records the subsequent runtime/AArch64 iteration, final cross-runtime results,
independent member/method holdouts, and the rejected cache-only experiment.
It preserves regressions, confirmation runs, counter evidence and remaining gaps.

`vector` constructs and combines `Vec3` objects with list/array-backed elements;
SQGI/Python use overloaded operators and JavaScript uses explicit methods.
`matrix` is an iterative 3×3 matrix–vector calculation with scalar element
updates. These tests do not measure vectorized library kernels, startup, GI
crossings or complete application performance. The PGO build has trained on
these kernel shapes; ordinary Release is shown separately.

To isolate Vec3 allocation, storage and dispatch costs within SQGI:

```sh
python3 tools/run_vec3_benchmarks.py --sqgi /path/to/release/sqgi \
  --runs 5 --iterations 80000 --warmups 5 --cpu 0 --output vec3.json
SQGI_JIT=1 SQGI_JIT_THRESHOLD=1 /path/to/release/sqgi \
  test/bench_vec3.nut --only=arrays_operators --iterations=1000000 --warmups=1
```

The seven variants preserve numerical operation order and check both a known
reference result and agreement across variants/JIT modes. They range from the
original array-backed objects and overloaded operators to reused objects,
reused arrays and scalar locals. The runner reports nanoseconds per iteration
and saves every sample and checksum. These source rewrites measure where
execution time goes; their speedups are not compiler improvements to the
original object program. The runner requires Linux `taskset`.

The [Vec3 object inlining report](https://github.com/supercamel/sqgi/blob/7de5513c2feb807d4587fcece54ba8f88477fe28/devdocs/internals/vec3-implementation-2026-09-08.md)
records the next implementation step: the unchanged array-backed vector kernel
now becomes native scalar code. It includes fresh SQGI/Node/GJS/Python results,
allocation measurements, native-route tests, and the remaining optimization limits.

The [fresh PGO/LTO comparison](https://github.com/supercamel/sqgi/blob/7de5513c2feb807d4587fcece54ba8f88477fe28/devdocs/internals/pgo-lto-after-vec3-2026-09-08.md)
compares the same implementation with ordinary Release, LTO-only and trained
PGO/LTO builds across 19 kernels, then repeats the JavaScript/Python comparison.

The [member-access optimization report](https://github.com/supercamel/sqgi/blob/7de5513c2feb807d4587fcece54ba8f88477fe28/devdocs/internals/member-optimization-2026-09-08.md)
profiles the remaining object/dynamic-member and matrix costs. Its independent
workloads vary table layouts, receiver kinds and array sizes:

```sh
python3 tools/run_member_benchmarks.py \
  --sqgi before=/path/to/before/sqgi --sqgi after=/path/to/after/sqgi \
  --node /usr/bin/node --runs 5 --iterations 200000 --cpu 0 \
  --output member-workloads.json
```

The runner checks all six workloads against the interpreter and Node, rotates
runtime order, and saves hashes and raw samples. Keep these workloads out of
PGO training when using them to check whether an optimization generalises.

Add `--suite owners` to run ten table/class workloads with varying numbers of
displaced array owners and mixed integer/double field writes. Keep these out
of PGO training too. The [object-store optimization report](https://github.com/supercamel/sqgi/blob/7de5513c2feb807d4587fcece54ba8f88477fe28/devdocs/internals/object-store-optimization-2026-09-08.md)
includes the original kernels, both independent suites, and the remaining
large-owner-set costs.

Add `--suite methods` for six mutating-call workloads covering table, class and
mixed-layout receivers, payload exchange and state publication. Keep
`test/bench_member_methods.nut` out of PGO training. The
[dynamic-member report](https://github.com/supercamel/sqgi/blob/7de5513c2feb807d4587fcece54ba8f88477fe28/devdocs/internals/dynamic-member-optimization-2026-09-08.md)
records native method execution, frame-local undo storage, before/after
measurements and the remaining interpreter overhead.

Add `--suite floats` for seven independent floating workloads, including
filtering, multiple channels, integration, retained arguments, branched calls
and a math-helper control. Keep `test/bench_float_workloads.nut` out of PGO
training. Its Node port preserves arithmetic order and the runner requires
exact final checksums against the interpreter. The
[floating-call report](https://github.com/supercamel/sqgi/blob/7de5513c2feb807d4587fcece54ba8f88477fe28/devdocs/internals/float-call-optimization-2026-09-08.md)
includes the original float-call kernel, these independent workloads, hardware
counters and the remaining Node performance gaps.

Compare the old JIT suites with the explicit LLVM Squirrel tier without rewriting
algorithms as typed kernels:

```sh
taskset -c 0 python3 tools/compare_legacy_llvm.py \
  --llvm /path/to/llvm-jit-off/sqgi --legacy /path/to/old-jit-on/sqgi \
  --runs 3 --iterations 40000 --warmups 5 --output /tmp/legacy-llvm
```

This covers 60 cases across the original regression kernels, application/root
workloads, GI execution, floating helpers and member/ownership suites. It compares
the interpreter, explicit LLVM compilation, old JIT and available existing
Node/GJS/Python ports. Temporary instrumented copies opt declared functions,
class methods and case wrappers into LLVM; their algorithm bodies stay unchanged.
Original benchmark files are not modified. Warmup/compilation are outside timings;
checksums, raw output and per-function LLVM counters are retained. Both SQGI builds
should use matching optimization options. `--suite` can select individual suites.

These suites mostly exercise features outside LLVM's promoted-region subset.
The September 17 local comparison entered no promoted regions and explicit LLVM
compilation was slower than the interpreter and old JIT in all 60 cases. Earlier
pure-integer kernel and ordinary scalar-loop wins do not imply equivalent support
for dynamic arrays/tables, ordinary Squirrel callees, math intrinsics or GI calls.

The RouteTastic application validation
compares actual board analysis/routing, cold and warm execution, geometry backends,
and identical spatial trees across SQGI, Node, GJS and Python. It demonstrates
large kernel gains but also ordinary-JIT coverage gaps and an import slowdown.
Reproduce using the [RouteTastic drivers](routetastic/README.md).
