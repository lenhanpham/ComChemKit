/**
 * @file test_core.cpp
 * @brief Native C++ unit tests for src/core/ (signal_handler, resource_manager, file_discovery, job_scheduler)
 */

#include "core/file_discovery.h"
#include "core/job_scheduler.h"
#include "core/resource_manager.h"
#include "core/signal_handler.h"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#define CHECK(cond)                                                                                    \
    do                                                                                                 \
    {                                                                                                  \
        if (!(cond))                                                                                   \
        {                                                                                              \
            std::cerr << "CHECK failed at " << __FILE__ << ":" << __LINE__ << ": " << #cond << "\n";   \
            std::exit(1);                                                                              \
        }                                                                                              \
    } while (0)

namespace
{
    void test_signal_handler()
    {
        CHECK(!Core::is_shutdown_requested());
        g_shutdown_requested.store(true);
        CHECK(Core::is_shutdown_requested());
        g_shutdown_requested.store(false);
        CHECK(!Core::is_shutdown_requested());
    }

    void test_memory_monitor()
    {
        MemoryMonitor mon(10);  // 10 MB
        CHECK(mon.get_current_usage() == 0);
        CHECK(mon.get_peak_usage() == 0);
        CHECK(mon.get_max_usage() == 10ULL * 1024ULL * 1024ULL);
        CHECK(mon.can_allocate(1024 * 1024));
        CHECK(!mon.can_allocate(20ULL * 1024ULL * 1024ULL));

        mon.add_usage(2 * 1024 * 1024);
        CHECK(mon.get_current_usage() == 2 * 1024 * 1024);
        CHECK(mon.get_peak_usage() == 2 * 1024 * 1024);

        mon.remove_usage(1024 * 1024);
        CHECK(mon.get_current_usage() == 1024 * 1024);
        CHECK(mon.get_peak_usage() == 2 * 1024 * 1024);

        CHECK(formatMemorySize(512) == "512.00 B");
        CHECK(formatMemorySize(1024) == "1.00 KB");
        CHECK(formatMemorySize(1024 * 1024) == "1.00 MB");
    }

    void test_file_handle_manager_and_errors()
    {
        FileHandleManager mgr;
        {
            auto g1 = mgr.acquire();
            CHECK(g1.is_acquired());
            auto g2 = std::move(g1);
            CHECK(!g1.is_acquired());
            CHECK(g2.is_acquired());
        }

        ThreadSafeErrorCollector ec;
        CHECK(!ec.has_errors());
        ec.add_warning("w1");
        CHECK(!ec.has_errors());
        ec.add_error("e1");
        CHECK(ec.has_errors());
        CHECK(ec.get_errors().size() == 1 && ec.get_errors()[0] == "e1");
        CHECK(ec.get_warnings().size() == 1 && ec.get_warnings()[0] == "w1");
        ec.clear();
        CHECK(!ec.has_errors());
    }

    void test_job_aware_scaling()
    {
        JobResources job;
        job.scheduler_type      = SchedulerType::SLURM;
        job.has_cpu_limit       = true;
        job.allocated_cpus      = 4;
        job.has_memory_limit    = true;
        job.allocated_memory_mb = 4096;

        // Capped by job CPU limit (4)
        CHECK(calculateSafeThreadCount(16, 100, job) == 4);
        // Capped by file count (2)
        CHECK(calculateSafeThreadCount(16, 2, job) == 2);
        // Always at least 1
        CHECK(calculateSafeThreadCount(0, 0, job) == 1);

        // Memory capped at 95% of job allocation (3891 MB)
        const size_t mem = calculateSafeMemoryLimit(8192, 4, job);
        CHECK(mem <= 4096 * 95 / 100);
        CHECK(mem >= MIN_MEMORY_MB);
    }

    void test_file_discovery_and_safe_parsing()
    {
        double        d = 0.0;
        int           i = 0;
        unsigned long u = 0;
        CHECK(safe_stod("3.14", d) && d > 3.13 && d < 3.15);
        CHECK(!safe_stod("3.14xyz", d));
        CHECK(safe_stoi("-42", i) && i == -42);
        CHECK(!safe_stoi("12.3", i));
        CHECK(safe_stoul("99", u) && u == 99UL);
        CHECK(!safe_stoul("abc", u));

        const auto orig_cwd = std::filesystem::current_path();
        const auto tmp_dir  = std::filesystem::temp_directory_path() / "cck_test_core_discovery";
        std::filesystem::remove_all(tmp_dir);
        std::filesystem::create_directories(tmp_dir);
        std::filesystem::current_path(tmp_dir);

        {
            std::ofstream("a.log") << "hello\n";
            std::ofstream("b.OUT") << "world\n";
            std::ofstream("c.txt") << "ignore\n";
        }

        const auto files = findLogFiles(std::vector<std::string>{".log", ".out"}, 10);
        CHECK(files.size() == 2);
        CHECK(files[0] == "a.log");
        CHECK(files[1] == "b.OUT");
        CHECK(validateFileSize("a.log", 1));
        CHECK(!validateFileSize("missing.log", 1));

        std::filesystem::current_path(orig_cwd);
        std::filesystem::remove_all(tmp_dir);
    }
}  // namespace

int main()
{
    test_signal_handler();
    test_memory_monitor();
    test_file_handle_manager_and_errors();
    test_job_aware_scaling();
    test_file_discovery_and_safe_parsing();
    std::cout << "All core unit tests passed!\n";
    return 0;
}
