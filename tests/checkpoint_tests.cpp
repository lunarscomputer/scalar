#include "checkpoint.hpp"
#include "pi.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

void check(bool condition, const char* what) {
    if (!condition) {
        std::cerr << "FAIL: " << what << '\n';
        std::exit(1);
    }
}

scalar::CheckpointHeader chudnovsky_header(std::uint64_t digits,
                                           std::uint64_t guard,
                                           std::uint64_t parallel_depth) {
    return scalar::CheckpointHeader{
        scalar::CHECKPOINT_MAGIC,
        scalar::CHECKPOINT_FORMAT_VERSION,
        static_cast<std::uint32_t>(scalar::CheckpointAlgorithm::Chudnovsky),
        digits,
        guard,
        static_cast<std::uint8_t>(parallel_depth != 0 ? 1 : 0),
        0
    };
}

scalar::CheckpointHeader master_header(std::uint64_t digits,
                                       std::uint64_t guard,
                                       std::uint64_t parallel_depth) {
    return scalar::CheckpointHeader{
        scalar::CHECKPOINT_MAGIC,
        scalar::CHECKPOINT_FORMAT_VERSION,
        static_cast<std::uint32_t>(scalar::CheckpointAlgorithm::Master),
        digits,
        guard,
        static_cast<std::uint8_t>(parallel_depth != 0 ? 1 : 0),
        0
    };
}

std::vector<char> read_bytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    check(static_cast<bool>(in), "open file for corruption test");
    return std::vector<char>(std::istreambuf_iterator<char>(in),
                             std::istreambuf_iterator<char>());
}

void write_bytes(const fs::path& path, const std::vector<char>& bytes) {
    std::ofstream out(path, std::ios::binary);
    check(static_cast<bool>(out), "rewrite corrupted file");
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    check(static_cast<bool>(out), "write corrupted file");
}

} // namespace

int main() {
    const auto unique = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path dir = fs::temp_directory_path() /
        ("scalar-checkpoint-tests-" + std::to_string(unique));
    fs::create_directories(dir);

    // ---------------------------------------------------------------------
    // Checkpoint creation and round-trip validation.
    // ---------------------------------------------------------------------
    const auto ckpt = dir / "roundtrip.ckpt";
    scalar::CheckpointPayload payload;
    payload.parallel_depth = 2;
    payload.guard_digits = 12;
    payload.chunk_size = 7;
    payload.total_chunks = 11;
    payload.next_chunk = 4;
    payload.P = BigInt(17);
    payload.Q = BigInt(111);
    payload.T = BigInt(-23);
    payload.chunk_stack = {
        {1, BigInt(2), BigInt(3), BigInt(4)},
        {0, BigInt(5), BigInt(6), BigInt(7)},
    };

    check(scalar::write_checkpoint(ckpt.string(),
                                   chudnovsky_header(1000, 12, 2),
                                   payload),
          "write checkpoint");

    auto loaded = scalar::load_checkpoint(
        ckpt.string(),
        static_cast<std::int64_t>(scalar::CheckpointAlgorithm::Chudnovsky),
        1000, 2, 12);
    check(loaded.found, "checkpoint found");
    check(loaded.valid, "checkpoint valid");
    check(loaded.compatible, "checkpoint compatible");
    check(loaded.payload.chunk_size == 7, "chunk size restored");
    check(loaded.payload.total_chunks == 11, "total chunks restored");
    check(loaded.payload.next_chunk == 4, "next chunk restored");
    check(loaded.payload.P == BigInt(17), "P restored");
    check(loaded.payload.Q == BigInt(111), "Q restored");
    check(loaded.payload.T == BigInt(-23), "T restored");
    check(loaded.payload.chunk_stack.size() == 2, "split stack size restored");
    check(loaded.payload.chunk_stack[0].rank == 1, "split stack rank restored");
    check(loaded.payload.chunk_stack[0].P == BigInt(2), "split stack P restored");
    check(loaded.payload.chunk_stack[1].T == BigInt(7), "split stack T restored");

    const auto old_version = dir / "old-version.ckpt";
    auto version_bytes = read_bytes(ckpt);
    version_bytes[8] = static_cast<char>(scalar::CHECKPOINT_FORMAT_VERSION - 1);
    write_bytes(old_version, version_bytes);
    const auto rejected_version = scalar::load_checkpoint(old_version.string());
    check(rejected_version.found && !rejected_version.valid,
          "checkpoint version mismatch rejected");

    // ---------------------------------------------------------------------
    // Master checkpoints serialize the Chudnovsky phase and split stack.
    // ---------------------------------------------------------------------
    const auto master_ckpt = dir / "master.ckpt";
    scalar::CheckpointPayload master_payload;
    master_payload.parallel_depth = 2;
    master_payload.guard_digits = 12;
    master_payload.master_phase =
        static_cast<std::uint64_t>(scalar::MasterPhase::ChudnovskySplit);
    master_payload.chunk_size = 7;
    master_payload.total_chunks = 11;
    master_payload.next_chunk = 4;
    master_payload.P = BigInt(17);
    master_payload.Q = BigInt(111);
    master_payload.T = BigInt(-23);
    check(scalar::write_checkpoint(master_ckpt.string(),
                                   master_header(1000, 12, 2),
                                   master_payload),
          "write master checkpoint");

    auto master_loaded = scalar::load_checkpoint(
        master_ckpt.string(),
        static_cast<std::int64_t>(scalar::CheckpointAlgorithm::Master),
        1000, 2, 12);
    check(master_loaded.found, "master checkpoint found");
    check(master_loaded.valid, "master checkpoint valid");
    check(master_loaded.compatible, "master checkpoint compatible");
    check(master_loaded.payload.master_phase ==
              static_cast<std::uint64_t>(scalar::MasterPhase::ChudnovskySplit),
          "master phase restored");
    check(master_loaded.payload.chunk_size == 7, "master chunk size restored");
    check(master_loaded.payload.total_chunks == 11, "master total chunks restored");
    check(master_loaded.payload.next_chunk == 4, "master next chunk restored");
    check(master_loaded.payload.P == BigInt(17), "master P restored");
    check(master_loaded.payload.Q == BigInt(111), "master Q restored");
    check(master_loaded.payload.T == BigInt(-23), "master T restored");
    auto master_as_chudnovsky = scalar::load_checkpoint(
        master_ckpt.string(),
        static_cast<std::int64_t>(scalar::CheckpointAlgorithm::Chudnovsky));
    check(master_as_chudnovsky.found && master_as_chudnovsky.valid,
          "master checkpoint still valid on algorithm mismatch");
    check(!master_as_chudnovsky.compatible, "master algorithm mismatch rejected");

    auto master_bad_digits = scalar::load_checkpoint(
        master_ckpt.string(),
        static_cast<std::int64_t>(scalar::CheckpointAlgorithm::Master), 999);
    check(master_bad_digits.found && master_bad_digits.valid,
          "master digit-mismatch checkpoint still valid");
    check(!master_bad_digits.compatible, "master digit mismatch rejected");

    auto master_bad_parallel = scalar::load_checkpoint(
        master_ckpt.string(),
        static_cast<std::int64_t>(scalar::CheckpointAlgorithm::Master), 0, 0);
    check(master_bad_parallel.found && master_bad_parallel.valid,
          "master parallel-mismatch checkpoint still valid");
    check(!master_bad_parallel.compatible, "master parallel mismatch rejected");

    auto master_bad_guard = scalar::load_checkpoint(
        master_ckpt.string(),
        static_cast<std::int64_t>(scalar::CheckpointAlgorithm::Master), 0, -1, 24);
    check(master_bad_guard.found && master_bad_guard.valid,
          "master guard-mismatch checkpoint still valid");
    check(!master_bad_guard.compatible, "master guard mismatch rejected");

    const auto master_corrupt = dir / "master-corrupt.ckpt";
    check(scalar::write_checkpoint(master_corrupt.string(),
                                   master_header(1000, 12, 2),
                                   master_payload),
          "write master checkpoint for corruption test");
    auto master_bytes = read_bytes(master_corrupt);
    check(master_bytes.size() > 10, "master checkpoint has payload");
    master_bytes[master_bytes.size() / 2] ^= 0x5A;
    write_bytes(master_corrupt, master_bytes);

    auto master_corrupted = scalar::load_checkpoint(master_corrupt.string(), 0, 1000);
    check(master_corrupted.found, "corrupted master checkpoint found");
    check(!master_corrupted.valid, "corrupted master checkpoint rejected");

    // ---------------------------------------------------------------------
    // Incompatible precision and configuration are rejected.
    // ---------------------------------------------------------------------
    auto incompatible_digits = scalar::load_checkpoint(ckpt.string(), 0, 999);
    check(incompatible_digits.found && incompatible_digits.valid,
          "incompatible checkpoint still valid");
    check(!incompatible_digits.compatible, "digit mismatch rejected");

    auto incompatible_parallel = scalar::load_checkpoint(ckpt.string(), 0, 0, 0);
    check(incompatible_parallel.found && incompatible_parallel.valid,
          "parallel-mismatch checkpoint still valid");
    check(!incompatible_parallel.compatible, "parallel mismatch rejected");

    auto incompatible_guard = scalar::load_checkpoint(ckpt.string(), 0, 0, -1, 24);
    check(incompatible_guard.found && incompatible_guard.valid,
          "guard-mismatch checkpoint still valid");
    check(!incompatible_guard.compatible, "guard mismatch rejected");

    // ---------------------------------------------------------------------
    // Atomic replacement and failure paths preserve the previous checkpoint.
    // ---------------------------------------------------------------------
    payload.Q = BigInt(222);
    check(scalar::write_checkpoint(ckpt.string(),
                                   chudnovsky_header(1000, 12, 2),
                                   payload),
          "atomic checkpoint replacement");
    check(!fs::exists(ckpt.string() + ".tmp"), "no temp checkpoint left");

    auto replaced = scalar::load_checkpoint(ckpt.string(), 0, 1000);
    check(replaced.compatible && replaced.payload.Q == BigInt(222),
          "replacement checkpoint contents");

    auto bad_header = chudnovsky_header(1000, 12, 2);
    bad_header.algorithm = 99;
    check(!scalar::write_checkpoint(ckpt.string(), bad_header, payload),
          "unsupported algorithm write fails");
    auto preserved = scalar::load_checkpoint(ckpt.string(), 0, 1000);
    check(preserved.found && preserved.valid && preserved.compatible,
          "previous checkpoint preserved after failed write");
    check(preserved.payload.Q == BigInt(222),
          "previous checkpoint contents preserved after failed write");

    // ---------------------------------------------------------------------
    // Corruption and truncation are detected.
    // ---------------------------------------------------------------------
    const auto corrupt = dir / "corrupt.ckpt";
    check(scalar::write_checkpoint(corrupt.string(),
                                   chudnovsky_header(1000, 12, 2),
                                   payload),
          "write checkpoint for corruption test");
    auto bytes = read_bytes(corrupt);
    check(bytes.size() > 10, "checkpoint has payload");
    bytes[bytes.size() / 2] ^= 0x5A;
    write_bytes(corrupt, bytes);

    auto corrupted = scalar::load_checkpoint(corrupt.string(), 0, 1000);
    check(corrupted.found, "corrupted checkpoint found");
    check(!corrupted.valid, "corrupted checkpoint rejected");

    const auto truncated = dir / "truncated.ckpt";
    check(scalar::write_checkpoint(truncated.string(),
                                   chudnovsky_header(1000, 12, 2),
                                   payload),
          "write checkpoint for truncation test");
    auto truncated_bytes = read_bytes(truncated);
    truncated_bytes.resize(truncated_bytes.size() / 2);
    write_bytes(truncated, truncated_bytes);

    auto short_file = scalar::load_checkpoint(truncated.string(), 0, 1000);
    check(short_file.found, "truncated checkpoint found");
    check(!short_file.valid, "truncated checkpoint rejected");

    // ---------------------------------------------------------------------
    // Interruption before any progress is reported honestly.
    // ---------------------------------------------------------------------
    const auto never = dir / "never.ckpt";
    scalar::checkpoint_clear_interruption();
    scalar::checkpoint_request_interruption();
    bool resumed = false;
    bool interrupted = false;
    try {
        (void)scalar::compute_pi_checkpointed(
            1000, false, 0, never.string(), 1, resumed);
    } catch (const std::runtime_error& e) {
        interrupted = true;
        check(std::string(e.what()).find("computation interrupted") != std::string::npos,
              "interruption message");
        check(std::string(e.what()).find("no checkpoint was saved") != std::string::npos,
              "honest no-checkpoint message");
    }
    scalar::checkpoint_clear_interruption();
    check(interrupted, "pre-requested interruption aborts computation");
    check(!fs::exists(never), "no checkpoint claimed when none was written");

    // ---------------------------------------------------------------------
    // Interrupted computation followed by resume, with numerical equality.
    // ---------------------------------------------------------------------
    constexpr std::size_t digits = 50000;
    const auto interrupted_ckpt = dir / "interrupted.ckpt";

    scalar::checkpoint_clear_interruption();
    std::thread interrupter([&interrupted_ckpt] {
        const auto deadline = std::chrono::steady_clock::now() +
            std::chrono::seconds(10);
        while (!fs::exists(interrupted_ckpt) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        scalar::checkpoint_request_interruption();
    });

    interrupted = false;
    resumed = false;
    try {
        (void)scalar::compute_pi_checkpointed(
            digits, false, 0, interrupted_ckpt.string(), 1, resumed);
    } catch (const std::runtime_error& e) {
        interrupted = true;
        const std::string message = e.what();
        check(message.find("computation interrupted") != std::string::npos,
              "interrupted computation message");
        check(message.find("checkpoint saved at") != std::string::npos,
              "saved-checkpoint message");
    }
    interrupter.join();
    scalar::checkpoint_clear_interruption();
    check(interrupted, "running computation can be interrupted");
    check(fs::exists(interrupted_ckpt), "interrupted computation saved a checkpoint");
    check(fs::file_size(interrupted_ckpt) > 0, "saved checkpoint is non-empty");

    resumed = false;
    const std::string resumed_result = scalar::compute_pi_checkpointed(
        digits, false, 0, interrupted_ckpt.string(), 8, resumed);
    check(resumed, "resume loaded the checkpoint");
    check(resumed_result == compute_pi(digits),
          "resumed result equals uninterrupted result");
    check(!fs::exists(interrupted_ckpt),
          "checkpoint removed after successful resume");

    // ---------------------------------------------------------------------
    // Non-checkpointed and checkpointed APIs still agree at small precision.
    // ---------------------------------------------------------------------
    const auto normal_ckpt = dir / "normal.ckpt";
    resumed = false;
    check(scalar::compute_pi_checkpointed(
              1000, false, 0, normal_ckpt.string(), 0, resumed) == compute_pi(1000),
          "checkpointed chudnovsky matches reference");
    check(!resumed, "fresh computation did not report a resume");
    check(!fs::exists(normal_ckpt), "fresh computation cleans up checkpoint");

    const auto agm_ckpt = dir / "agm.ckpt";
    resumed = false;
    check(scalar::compute_pi_agm_checkpointed(
              200, agm_ckpt.string(), 0, resumed) == compute_pi_agm(200),
          "checkpointed AGM matches reference");
    check(!resumed, "fresh AGM did not report a resume");
    check(!fs::exists(agm_ckpt), "fresh AGM cleans up checkpoint");

    const auto master_compute_ckpt = dir / "master-compute.ckpt";
    resumed = false;
    const std::string master_result = scalar::compute_pi_master_checkpointed(
        1000, false, 0, master_compute_ckpt.string(), 8, resumed);
    check(master_result == compute_pi(1000),
          "master Chudnovsky result matches reference");
    check(!resumed, "fresh master did not report a resume");
    check(!fs::exists(master_compute_ckpt), "fresh master cleans up checkpoint");

    const auto master_parallel_ckpt = dir / "master-parallel.ckpt";
    resumed = false;
    check(scalar::compute_pi_master_checkpointed(
              1000, true, 2, master_parallel_ckpt.string(), 8, resumed) == master_result,
          "parallel master result matches serial master");

    for (const std::size_t digits : {100U, 1000U, 5000U}) {
        const std::string serial = compute_pi(digits);
        for (const unsigned depth : {1U, 2U, 3U}) {
            const auto parallel_ckpt = dir /
                ("parallel-" + std::to_string(digits) + "-" +
                 std::to_string(depth) + ".ckpt");
            resumed = false;
            check(scalar::compute_pi_checkpointed(
                      digits, true, depth, parallel_ckpt.string(), 0, resumed) == serial,
                  "parallel depth result matches serial result");
        }
    }

    fs::remove_all(dir);
    std::cout << "Checkpoint and resume tests passed.\n";
    return 0;
}
