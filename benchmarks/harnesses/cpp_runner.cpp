// Consolidated C++ benchmark harness.
// Includes individual benchmark sources from benchmarks/cases/<name>/<name>.hpp.
// No fast-math or BLAS.
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

using Int = std::int64_t;
static_assert(sizeof(Int) == 8 && sizeof(double) == 8, "64-bit benchmark values required");
#if defined(__GNUC__) || defined(__clang__)
#define BENCH_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define BENCH_NOINLINE __declspec(noinline)
#else
#define BENCH_NOINLINE
#endif
#ifndef SQGI_CPP_BENCH_FLAGS
#define SQGI_CPP_BENCH_FLAGS "unspecified (manual build)"
#endif

#include "../cases/direct_call/direct_call.hpp"
#include "../cases/branch_call/branch_call.hpp"
#include "../cases/float_call/float_call.hpp"
#include "../cases/numeric_loop/numeric_loop.hpp"
#include "../cases/vector/vector.hpp"
#include "../cases/dynamic_member/dynamic_member.hpp"
#include "../cases/dynamic_key_get_set/dynamic_key_get_set.hpp"
#include "../cases/object_member_write_fallback/object_member_write_fallback.hpp"
#include "../cases/array_append/array_append.hpp"
#include "../cases/array_write/array_write.hpp"
#include "../cases/array_read/array_read.hpp"
#include "../cases/array_float/array_float.hpp"
#include "../cases/math_intrinsic/math_intrinsic.hpp"
#include "../cases/math_variable/math_variable.hpp"
#include "../cases/matrix/matrix.hpp"
#include "../cases/mandelbrot/mandelbrot.hpp"
#include "../cases/nbody_step/nbody_step.hpp"
#include "../cases/sieve_primes/sieve_primes.hpp"
#include "../cases/gcd_collatz/gcd_collatz.hpp"
#include "../cases/rk4_oscillator/rk4_oscillator.hpp"
#include "../cases/bitwise_crc32/bitwise_crc32.hpp"
#include "../cases/heapsort_small/heapsort_small.hpp"
#include "../cases/fsm_dispatch/fsm_dispatch.hpp"
#include "../cases/biquad_dsp/biquad_dsp.hpp"
#include "../cases/recursive_tak/recursive_tak.hpp"
#include "../cases/fft_radix2/fft_radix2.hpp"
#include "../cases/ray_sphere/ray_sphere.hpp"
#include "../cases/levenshtein_dp/levenshtein_dp.hpp"
#include "../cases/closure_map_reduce/closure_map_reduce.hpp"
#include "../cases/string_hash_parse/string_hash_parse.hpp"
#include "../cases/string_concat_build/string_concat_build.hpp"
#include "../cases/string_slice_search/string_slice_search.hpp"
#include "../cases/string_case_ascii/string_case_ascii.hpp"
#include "../cases/string_split_join/string_split_join.hpp"
#include "../cases/string_glob_match/string_glob_match.hpp"
#include "../cases/string_rle_encode/string_rle_encode.hpp"
#include "../cases/binary_search/binary_search.hpp"
#include "../cases/hash_table_churn/hash_table_churn.hpp"
#include "../cases/bfs_grid_path/bfs_grid_path.hpp"
#include "../cases/lu_solve_4x4/lu_solve_4x4.hpp"
#include "../cases/shunting_yard_eval/shunting_yard_eval.hpp"
#include "../cases/json_mini_parse/json_mini_parse.hpp"
#include "../cases/ini_config_parse/ini_config_parse.hpp"
#include "../cases/bytecode_stack_vm/bytecode_stack_vm.hpp"
#include "../cases/dijkstra_small/dijkstra_small.hpp"
#include "../cases/knapsack_01_dp/knapsack_01_dp.hpp"
#include "../cases/lz77_compress/lz77_compress.hpp"
#include "../cases/base64_roundtrip/base64_roundtrip.hpp"
#include "../cases/mergesort_int/mergesort_int.hpp"
#include "../cases/regex_nfa_match/regex_nfa_match.hpp"
#include "../cases/oo_shapes_polymorphic/oo_shapes_polymorphic.hpp"
#include "../cases/oo_entity_simulation/oo_entity_simulation.hpp"
#include "../cases/oo_expr_ast_eval/oo_expr_ast_eval.hpp"
#include "../cases/oo_bank_ledger/oo_bank_ledger.hpp"
#include "../cases/oo_ring_queue/oo_ring_queue.hpp"
#include "../cases/oo_state_machine/oo_state_machine.hpp"
#include "../cases/oo_bst_dynamic/oo_bst_dynamic.hpp"
#include "../cases/oo_lru_cache/oo_lru_cache.hpp"
#include "../cases/oo_particle_pool/oo_particle_pool.hpp"
#include "../cases/oo_dynamic_ast/oo_dynamic_ast.hpp"
#include "../cases/oo_scene_graph/oo_scene_graph.hpp"
#include "../cases/oo_method_loop/oo_method_loop.hpp"
#include "../cases/foreach_array_table/foreach_array_table.hpp"
#include "../cases/table_nested_index/table_nested_index.hpp"
#include "../cases/template_render/template_render.hpp"
#include "../cases/closure_stateful_prng/closure_stateful_prng.hpp"
#include "../cases/closure_event_bus/closure_event_bus.hpp"
#include "../cases/array_higher_order/array_higher_order.hpp"
#include "../cases/grid_2d_life/grid_2d_life.hpp"
#include "../cases/array_sort_objects/array_sort_objects.hpp"
#include "../cases/recursive_descent_expr/recursive_descent_expr.hpp"
#include "../cases/quicksort_recursive/quicksort_recursive.hpp"
#include "../cases/default_params_varargs/default_params_varargs.hpp"
#include "../cases/try_catch_hot_guard/try_catch_hot_guard.hpp"
#include "../cases/generator_stream/generator_stream.hpp"
#include "../cases/delegate_proxy_props/delegate_proxy_props.hpp"

struct BenchmarkCase {
    const char *name;
    Int (*integer)(Int);
    double (*floating)(Int);
    Int scale, check_n;
    double expected, epsilon;
};

static const BenchmarkCase cases[] = {
    {"direct_call", direct_call, nullptr, 20, 400, 193938, 0},
    {"branch_call", branch_call, nullptr, 20, 400, 39196, 0},
    {"float_call", nullptr, float_call, 20, 400, 5.0551181102362204, 1e-12},
    {"numeric_loop", numeric_loop, nullptr, 20, 400, 2500508, 0},
    {"vector", nullptr, vector_kernel, 1, 120, 0.021712587807413163, 1e-12},
    {"dynamic_member", dynamic_member, nullptr, 1, 160, 186190, 0},
    {"dynamic_key_get_set", dynamic_key_get_set, nullptr, 1, 200, 470622, 0},
    {"object_member_write_fallback", object_member_write_fallback, nullptr, 1, 120, 82710, 0},
    {"array_append", array_append, nullptr, 1, 300, 134408, 0},
    {"array_write", array_write, nullptr, 1, 300, 461837, 0},
    {"array_read", array_read, nullptr, 20, 200, 500, 0},
    {"array_float", nullptr, array_float, 20, 200, 400, 0.0005},
    {"math_intrinsic", nullptr, math_intrinsic, 1, 80, 1161.3127449959120, 1e-9},
    {"math_variable", nullptr, math_variable, 1, 80, 122.66761111643609, 1e-9},
    {"matrix", nullptr, matrix, 1, 200, -0.31467322972993278, 1e-12},
    {"mandelbrot", mandelbrot, nullptr, 1, 200, 487, 0},
    {"nbody_step", nullptr, nbody_step, 1, 100, 2.695290069457108, 1e-10},
    {"sieve_primes", sieve_primes, nullptr, 1, 100, 38820, 0},
    {"gcd_collatz", gcd_collatz, nullptr, 1, 200, 7856, 0},
    {"rk4_oscillator", nullptr, rk4_oscillator, 1, 200, -14.764228869821293, 1e-9},
    {"bitwise_crc32", bitwise_crc32, nullptr, 1, 200, 6305086, 0},
    {"heapsort_small", heapsort_small, nullptr, 1, 100, 8290779, 0},
    {"fsm_dispatch", fsm_dispatch, nullptr, 1, 200, 26544, 0},
    {"biquad_dsp", nullptr, biquad_dsp, 1, 200, 32.895401234427709, 1e-9},
    {"recursive_tak", recursive_tak, nullptr, 1, 200, 466, 0},
    {"fft_radix2", nullptr, fft_radix2, 1, 100, 6400.0, 1e-8},
    {"ray_sphere", nullptr, ray_sphere, 1, 200, 12.083527696753036, 1e-9},
    {"levenshtein_dp", levenshtein_dp, nullptr, 1, 100, 934, 0},
    {"closure_map_reduce", closure_map_reduce, nullptr, 1, 200, 167440, 0},
    {"string_hash_parse", string_hash_parse, nullptr, 1, 200, 9586450, 0},
    {"string_concat_build", string_concat_build, nullptr, 1, 200, 48325, 0},
    {"string_slice_search", string_slice_search, nullptr, 1, 200, 208250, 0},
    {"string_case_ascii", string_case_ascii, nullptr, 1, 200, 66500, 0},
    {"string_split_join", string_split_join, nullptr, 1, 200, 71200, 0},
    {"string_glob_match", string_glob_match, nullptr, 1, 200, 700, 0},
    {"string_rle_encode", string_rle_encode, nullptr, 1, 200, 50650, 0},
    {"binary_search", binary_search, nullptr, 1, 200, 13966, 0},
    {"hash_table_churn", hash_table_churn, nullptr, 1, 200, 87600, 0},
    {"bfs_grid_path", bfs_grid_path, nullptr, 1, 100, 1400, 0},
    {"lu_solve_4x4", nullptr, lu_solve_4x4, 1, 200, 1111.1889396367023, 1e-9},
    {"shunting_yard_eval", shunting_yard_eval, nullptr, 1, 200, 7350, 0},
    {"json_mini_parse", json_mini_parse, nullptr, 1, 200, 343849330, 0},
    {"ini_config_parse", ini_config_parse, nullptr, 1, 200, 218100, 0},
    {"bytecode_stack_vm", bytecode_stack_vm, nullptr, 1, 200, 249200, 0},
    {"dijkstra_small", dijkstra_small, nullptr, 1, 100, 13844, 0},
    {"knapsack_01_dp", knapsack_01_dp, nullptr, 1, 100, 18331, 0},
    {"lz77_compress", lz77_compress, nullptr, 1, 100, 263125, 0},
    {"base64_roundtrip", base64_roundtrip, nullptr, 1, 200, 71516, 0},
    {"mergesort_int", mergesort_int, nullptr, 1, 100, 2623434, 0},
    {"regex_nfa_match", regex_nfa_match, nullptr, 1, 200, 500, 0},
    {"oo_shapes_polymorphic", nullptr, oo_shapes_polymorphic, 1, 200, 20.915825514569764, 1e-9},
    {"oo_entity_simulation", nullptr, oo_entity_simulation, 1, 200, 4.927388652255775, 1e-9},
    {"oo_expr_ast_eval", oo_expr_ast_eval, nullptr, 1, 200, 236510, 0},
    {"oo_bank_ledger", oo_bank_ledger, nullptr, 1, 200, 87638, 0},
    {"oo_ring_queue", oo_ring_queue, nullptr, 1, 200, 2194475, 0},
    {"oo_state_machine", oo_state_machine, nullptr, 1, 200, 24253003, 0},
    {"oo_bst_dynamic", oo_bst_dynamic, nullptr, 1, 200, 2056, 0},
    {"oo_lru_cache", oo_lru_cache, nullptr, 1, 200, 157084, 0},
    {"oo_particle_pool", nullptr, oo_particle_pool, 1, 200, 3.516373532266771, 1e-9},
    {"oo_dynamic_ast", oo_dynamic_ast, nullptr, 1, 200, 810968, 0},
    {"oo_scene_graph", nullptr, oo_scene_graph, 1, 200, 1.02925, 1e-9},
    {"oo_method_loop", nullptr, oo_method_loop, 1, 200, 2.881321691527848, 1e-9},
    {"foreach_array_table", foreach_array_table, nullptr, 1, 200, 1417973, 0},
    {"table_nested_index", table_nested_index, nullptr, 1, 200, 94416, 0},
    {"template_render", template_render, nullptr, 1, 200, 65582, 0},
    {"closure_stateful_prng", closure_stateful_prng, nullptr, 1, 200, 293299, 0},
    {"closure_event_bus", closure_event_bus, nullptr, 1, 200, 3999760, 0},
    {"array_higher_order", array_higher_order, nullptr, 1, 200, 608744, 0},
    {"grid_2d_life", grid_2d_life, nullptr, 1, 200, 3460, 0},
    {"array_sort_objects", array_sort_objects, nullptr, 1, 200, 149734, 0},
    {"recursive_descent_expr", recursive_descent_expr, nullptr, 1, 200, 15650, 0},
    {"quicksort_recursive", quicksort_recursive, nullptr, 1, 200, 1630565, 0},
    {"default_params_varargs", default_params_varargs, nullptr, 1, 200, 5124940, 0},
    {"try_catch_hot_guard", try_catch_hot_guard, nullptr, 1, 200, 237811, 0},
    {"generator_stream", generator_stream, nullptr, 1, 200, 1434320, 0},
    {"delegate_proxy_props", delegate_proxy_props, nullptr, 1, 200, 75131, 0},
};

volatile double sink = 0;

Int invoke(const BenchmarkCase &k, Int n) {
    Int (*volatile fn)(Int) = k.integer;
    return fn(n);
}
double invoke_float(const BenchmarkCase &k, Int n) {
    double (*volatile fn)(Int) = k.floating;
    return fn(n);
}

Int number(const char *text, bool allow_zero) {
    std::string input(text);
    std::size_t used = 0;
    Int n = std::stoll(input, &used);
    if(used != input.size() || n < (allow_zero ? 0 : 1) || n > std::numeric_limits<Int>::max() / 1000)
        throw std::runtime_error("iterations must be positive and warmups nonnegative, within int64 benchmark bounds");
    return n;
}

int main(int argc, char **argv) {
    try {
        if(argc == 2 && std::string(argv[1]) == "--metadata") {
            std::cout << "compiler\t";
#if defined(_MSC_VER) && !defined(__clang__)
            std::cout << "MSVC " << _MSC_FULL_VER;
#elif defined(__clang__)
            std::cout << "Clang " << __clang_version__;
#else
            std::cout << "GCC " << __VERSION__;
#endif
            std::cout << "\nflags\t" << SQGI_CPP_BENCH_FLAGS
                      << "\ninteger_bytes\t" << sizeof(Int) << "\nfloat_bytes\t" << sizeof(double) << '\n';
            return 0;
        }
        const bool check_only = argc == 2 && std::string(argv[1]) == "--check";
        std::string only_case;
        std::vector<std::string> pos;
        for(int i = 1; i < argc; ++i) {
            std::string arg(argv[i]);
            if(arg.rfind("--case=", 0) == 0) only_case = arg.substr(7);
            else if(arg != "--check") pos.push_back(arg);
        }
        if(pos.size() > 2)
            throw std::runtime_error("usage: cpp_runner [iterations [warmups]] [--case=NAME] | --check | --metadata");
        Int iterations = check_only ? 1 : !pos.empty() ? number(pos[0].c_str(), false) : 80000;
        Int warmups = pos.size() > 1 ? number(pos[1].c_str(), true) : 5;
        std::size_t matched = 0;
        for(const auto &k : cases) {
            if(!only_case.empty() && only_case != k.name) continue;
            ++matched;
            double actual = k.integer ? double(invoke(k, k.check_n)) : invoke_float(k, k.check_n);
            if(!std::isfinite(actual) || std::fabs(actual - k.expected) > k.epsilon)
                throw std::runtime_error(std::string(k.name) + ": known checksum failed");
        }
        if(matched == 0) throw std::runtime_error("unknown benchmark case: " + only_case);
        if(check_only) {
            std::cout << "All " << matched << " known checksums passed\n";
            return 0;
        }
        for(const auto &k : cases) {
            if(!only_case.empty() && only_case != k.name) continue;
            Int n = iterations * k.scale;
            for(Int w = 0; w < warmups; ++w)
                sink = sink + (k.integer ? double(invoke(k, n)) : invoke_float(k, n));
            std::atomic_signal_fence(std::memory_order_seq_cst);
            auto start = std::chrono::steady_clock::now();
            Int integer = 0;
            double floating = 0;
            if(k.integer) integer = invoke(k, n);
            else floating = invoke_float(k, n);
            std::atomic_signal_fence(std::memory_order_seq_cst);
            auto end = std::chrono::steady_clock::now();
            double us = std::chrono::duration<double, std::micro>(end - start).count();
            std::cout << "BENCH\t" << k.name << '\t' << n << '\t' << std::fixed << std::setprecision(9) << us / n << '\t';
            if(k.integer) std::cout << integer;
            else std::cout << std::defaultfloat << std::setprecision(17) << floating;
            std::cout << '\n';
        }
        std::cout << "SINK\t" << std::defaultfloat << std::setprecision(17) << sink << '\n';
    } catch(const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
