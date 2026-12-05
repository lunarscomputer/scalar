#include "pi.hpp"
#include "checkpoint.hpp"

#include <charconv>
#include <csignal>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#ifdef __has_include
#if __has_include(<filesystem>)
#include <filesystem>
namespace fs = std::filesystem;
#endif
#endif

namespace {
void usage(std::ostream& out) {
    out << "scalar — arbitrary-precision mathematics\n\n"
        << "Usage:\n"
        << "  scalar pi [--algorithm chudnovsky|agm|master] [--digits N] [--round] [--output FILE]\n"
        << "            [--progress] [--parallel] [--thread N] [--resume]\n"
        << "            [--checkpoint-path FILE] [--checkpoint-interval N]\n"
        << "  scalar verify-pi REFERENCE [--digits N]\n"
        << "  scalar --help\n\n"
        << "Checkpoint/resume options:\n"
        << "  --resume                 Resume from the latest checkpoint if one exists\n"
        << "  --checkpoint-path FILE   Path to the checkpoint file\n"
        << "                           (default: output file path + \".ckpt\", or\n"
        << "                           \"./scalar-checkpoint.ckpt\")\n"
        << "  --checkpoint-interval N  Save a checkpoint every N chunks/iterations\n"
        << "                           (default: 8; 0 = only on interruption)\n"
        << "  --thread N               Request N worker threads for parallel mode\n"
        << "  --parallel               Parallelize splitting and allow parallel products;\n"
        << "                            without it computation runs single-threaded\n";
}

bool parse_size(std::string_view text, std::size_t& value) {
    if (text.empty()) return false;
    auto [end, error] = std::from_chars(text.data(), text.data()+text.size(), value);
    return error == std::errc{} && end == text.data()+text.size();
}

std::string read_reference(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot open reference: " + path);
    return std::string(std::istreambuf_iterator<char>(input), {});
}

std::string normalize(std::string text) {
    std::string result;
    for (char c : text)
        if ((c >= '0' && c <= '9') || c == '.') result.push_back(c);
    return result;
}

// Signal handler: only sets an atomic flag.  All actual work happens
// on the main thread at safe checkpoint boundaries.
void sigint_handler(int /*sig*/) {
    scalar::checkpoint_request_interruption();
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || std::string_view(argv[1]) == "--help") {
            usage(argc < 2 ? std::cout : std::cout);
            return argc < 2 ? 2 : 0;
        }
        const std::string command = argv[1];
        std::size_t digits = 100;
        std::string output_path;
        std::string reference_path;
        std::string algorithm = "chudnovsky";
        std::string checkpoint_path;
        std::size_t checkpoint_interval = 8;
        std::size_t thread_count = 0;
        bool progress = false;
        bool parallel = false;
        bool round_nearest = false;
        bool resume = false;
        int i = 2;
        if (command == "verify-pi") {
            if (i >= argc) throw std::invalid_argument("verify-pi needs a reference file");
            reference_path = argv[i++];
        } else if (command != "pi") {
            usage(std::cerr);
            throw std::invalid_argument("unknown command: " + command);
        }
        while (i < argc) {
            const std::string_view option(argv[i++]);
            if (option == "--digits" && i < argc) {
                if (!parse_size(argv[i++], digits))
                    throw std::invalid_argument("digits must be a non-negative integer");
            } else if (option == "--output" && i < argc && command == "pi") {
                output_path = argv[i++];
            } else if (option == "--algorithm" && i < argc) {
                algorithm = argv[i++];
            } else if (option == "--progress" && command == "pi") {
                progress = true;
            } else if (option == "--round") {
                round_nearest = true;
            } else if (option == "--parallel") {
                parallel = true;
            } else if (option == "--resume" && command == "pi") {
                resume = true;
            } else if (option == "--checkpoint-path" && i < argc && command == "pi") {
                checkpoint_path = argv[i++];
            } else if (option == "--checkpoint-interval" && i < argc && command == "pi") {
                if (!parse_size(argv[i++], checkpoint_interval))
                    throw std::invalid_argument("checkpoint-interval must be a non-negative integer");
            } else if ((option == "--thread" || option == "-t") && i < argc && command == "pi") {
                if (!parse_size(argv[i++], thread_count) || thread_count == 0)
                    throw std::invalid_argument("thread count must be a positive integer");
            } else {
                throw std::invalid_argument("invalid or incomplete option: " + std::string(option));
            }
        }

        if (algorithm != "chudnovsky" && algorithm != "agm" && algorithm != "master")
            throw std::invalid_argument("algorithm must be chudnovsky, agm, or master");
        if (parallel && algorithm == "agm")
            throw std::invalid_argument("--parallel is currently available with chudnovsky and master");
        if (thread_count != 0 && !parallel)
            throw std::invalid_argument("--thread requires --parallel");
        unsigned parallel_depth = 0;
        if (parallel) {
            if (thread_count != 0) {
                // binary_split spawns at most 2^depth leaf workers.  Round up
                // to the nearest power of two, capped at a reasonable depth.
                parallel_depth = 1;
                std::size_t workers = 2;
                while (workers < thread_count && parallel_depth < 8) {
                    workers *= 2;
                    ++parallel_depth;
                }
            } else {
                parallel_depth = 2;
            }
        }

        // Verification computes only in memory and must never touch the
        // default checkpoint path: that path may belong to an unrelated run.
        if (command == "verify-pi") {
            std::string result;
            if (algorithm == "agm") {
                if (round_nearest)
                    throw std::invalid_argument("--round is not supported with --algorithm agm");
                result = compute_pi_agm(digits);
            } else if (round_nearest) {
                if (digits == std::numeric_limits<std::size_t>::max())
                    throw std::length_error("requested pi precision is too large");
                result = scalar::round_pi_string(compute_pi(digits + 1, parallel), digits);
            } else {
                result = compute_pi(digits, parallel);
            }
            std::string expected = normalize(read_reference(reference_path));
            if (round_nearest)
                expected = scalar::round_pi_string(std::move(expected), digits);
            const std::string actual = normalize(result);
            if (expected.size() < actual.size() ||
                expected.compare(0, actual.size(), actual) != 0) {
                std::cerr << "Reference mismatch at requested precision.\n";
                return 1;
            }
            std::cout << "Verified " << digits << " fractional digits of pi.\n";
            return 0;
        }

        // Determine the checkpoint path.
        if (checkpoint_path.empty()) {
            checkpoint_path = scalar::default_checkpoint_path(output_path);
        }

        // Without --resume a run starts from scratch.  Remove any stale
        // checkpoint so a plain invocation is never silently influenced by
        // a previous run with different parameters.
        if (!resume) {
            scalar::remove_checkpoint(checkpoint_path);
        }

        if (progress) std::cerr << "Computing pi to " << digits << " fractional digits"
                                << " using " << algorithm
                                << (parallel ? " with parallel splitting" : "")
                                << (thread_count != 0 ? " (" + std::to_string(thread_count) + " threads)" : "")
                                << (resume ? " with resume support" : "")
                                << "...\n";

        // Install SIGINT handler so Ctrl+C triggers a graceful checkpoint save.
        struct sigaction sa;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;
        sa.sa_handler = sigint_handler;
        sigaction(SIGINT, &sa, nullptr);

        if (resume) {
            std::ifstream probe(checkpoint_path, std::ios::binary);
            if (probe)
                std::cerr << "Checkpoint found: " << checkpoint_path << '\n';
            else
                std::cerr << "No checkpoint found; starting from scratch.\n";
        }

        std::string result;
        bool resumed_from_checkpoint = false;

        if (algorithm == "agm") {
            if (round_nearest) {
                throw std::invalid_argument("--round is not supported with --algorithm agm");
            }
            result = scalar::compute_pi_agm_checkpointed(
                digits, checkpoint_path, checkpoint_interval, resumed_from_checkpoint);
        } else if (algorithm == "master") {
            result = scalar::compute_pi_master_checkpointed(
                digits + (round_nearest ? 1 : 0), parallel, parallel_depth,
                checkpoint_path, checkpoint_interval, resumed_from_checkpoint);
            if (round_nearest)
                result = scalar::round_pi_string(std::move(result), digits);
        } else if (round_nearest) {
            // Rounded computation: compute one extra digit, then round.
            result = scalar::compute_pi_checkpointed(
                digits + 1, parallel, parallel_depth, checkpoint_path,
                checkpoint_interval, resumed_from_checkpoint);
            result = scalar::round_pi_string(std::move(result), digits);
        } else {
            result = scalar::compute_pi_checkpointed(
                digits, parallel, parallel_depth, checkpoint_path,
                checkpoint_interval, resumed_from_checkpoint);
        }

        // If we reach here, computation completed successfully.
        if (resumed_from_checkpoint)
            std::cerr << "Resumed from checkpoint: " << checkpoint_path << '\n';

        // Write output atomically: write to a temp file, then rename.
        std::string final_output = output_path;
        if (final_output.empty()) {
            std::cout << result << '\n';
            if (!std::cout)
                throw std::runtime_error("failed writing pi result to standard output");
            scalar::remove_checkpoint(checkpoint_path);
            if (progress) std::cerr << "Done.\n";
            return 0;
        }

        std::string tmp_output;
#ifdef __has_include
#if __has_include(<filesystem>)
        try {
            fs::path p(final_output);
            fs::path dir = p.parent_path();
            if (dir.empty()) dir = ".";
            tmp_output = (dir / (p.filename().string() + ".tmp")).string();
        } catch (...) {
            tmp_output = final_output + ".tmp";
        }
#else
        tmp_output = final_output + ".tmp";
#endif
#else
        tmp_output = final_output + ".tmp";
#endif

        {
            std::ofstream out(tmp_output, std::ios::binary);
            if (!out) throw std::runtime_error("cannot open output: " + tmp_output);
            out << result << '\n';
            out.flush();
            if (!out) throw std::runtime_error("failed writing output: " + tmp_output);
        }

        try {
#ifdef __has_include
#if __has_include(<filesystem>)
            fs::rename(tmp_output, final_output);
#else
            if (std::rename(tmp_output.c_str(), final_output.c_str()) != 0)
                throw std::runtime_error("failed to rename output file");
#endif
#else
            if (std::rename(tmp_output.c_str(), final_output.c_str()) != 0)
                throw std::runtime_error("failed to rename output file");
#endif
        } catch (...) {
            // Clean up temp file on failure.
            std::error_code ec;
#ifdef __has_include
#if __has_include(<filesystem>)
            fs::remove(tmp_output, ec);
#endif
#endif
            (void)ec;
            throw;
        }

        scalar::remove_checkpoint(checkpoint_path);
        if (progress) std::cerr << "Done.\n";
        return 0;
    } catch (const std::runtime_error& e) {
        std::string msg = e.what();
        if (msg.find("computation interrupted") != std::string::npos) {
            // Graceful interruption: report the checkpoint state honestly.
            std::cerr << "scalar: " << msg << '\n';
            return 3; // Distinct exit code for interruption
        }
        std::cerr << "scalar: " << e.what() << '\n';
        return 2;
    } catch (const std::exception& e) {
        std::cerr << "scalar: " << e.what() << '\n';
        return 2;
    }
}
