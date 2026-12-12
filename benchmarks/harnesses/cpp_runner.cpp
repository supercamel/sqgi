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

struct BenchmarkCase {
    const char *name;
    Int (*integer)(Int);
    double (*floating)(Int);
    Int scale, check_n;
    double expected, epsilon;
    std::vector<const char *> sets;
};

#include "benchmark_registry.inc"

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
        bool check_only = false;
        std::string kernel_set = "all";
        std::string only_case;
        std::vector<std::string> pos;
        for(int i = 1; i < argc; ++i) {
            std::string arg(argv[i]);
            if(arg.rfind("--case=", 0) == 0) only_case = arg.substr(7);
            else if(arg.rfind("--kernel-set=", 0) == 0) kernel_set = arg.substr(13);
            else if(arg == "--check") check_only = true;
            else pos.push_back(arg);
        }
        if(pos.size() > 2 || (check_only && !pos.empty()))
            throw std::runtime_error("usage: cpp_runner [iterations [warmups]] [--case=NAME] [--kernel-set=NAME] [--check] | --metadata");
        Int iterations = check_only ? 1 : !pos.empty() ? number(pos[0].c_str(), false) : 80000;
        Int warmups = pos.size() > 1 ? number(pos[1].c_str(), true) : 5;
        std::vector<BenchmarkCase> cases;
        for(const auto &k : benchmarks) {
            for(const auto *set : k.sets) {
                if(kernel_set == set) cases.push_back(k);
            }
        }
        if(cases.empty()) throw std::runtime_error("unknown kernel set: " + kernel_set);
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
