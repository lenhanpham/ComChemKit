/**
 * @file gaussian_extractor.cpp
 * @brief Implementation of core Gaussian log file processing and data extraction
 * @author Le Nhan Pham
 * @date 2025
 *
 * This file implements the core functionality for extracting thermodynamic data
 * from Gaussian computational chemistry log files. It provides multi-threaded
 * processing with comprehensive resource management, thread-safe operations,
 * and integration with job scheduler systems for HPC environments.
 *
 * @section Key Implementations
 * - MemoryMonitor: Thread-safe memory usage tracking and limiting
 * - FileHandleManager: RAII-based file handle resource management
 * - ThreadSafeErrorCollector: Centralized error collection across threads
 * - Result extraction: Core data parsing from Gaussian log files
 * - Multi-threaded processing: Parallel file processing with coordination
 *
 * @section Threading Architecture
 * The implementation uses a producer-consumer model:
 * - Main thread: File discovery, validation, and result coordination
 * - Worker threads: Parallel file processing with resource management
 * - Shared resources: Memory monitor, file handle manager, error collector
 *
 * @section Resource Management
 * Comprehensive resource management prevents system overload:
 * - Memory usage monitoring with configurable limits
 * - File handle limiting to prevent system exhaustion
 * - Thread-safe error collection and reporting
 * - Integration with job scheduler resource limits
 *
 * @section Platform Support
 * The implementation supports multiple platforms:
 * - Windows: Using Windows API for system information
 * - Linux: Using sysinfo and proc filesystem
 * - Other Unix: Using standard POSIX interfaces
 */

#include "extraction/qc_extractor.h"
#include "job_management/job_scheduler.h"
#include "utilities/metadata.h"
#include "thermo/thermo.h"
#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
    #define WIN32_LEAN_AND_MEAN
    #include <windows.h>
// Note: GlobalMemoryStatusEx is available through windows.h (kernel32.dll)
// psapi.h is not needed for this function
#else
    #include <sys/resource.h>
    #include <sys/stat.h>
    #include <unistd.h>
    #ifdef __linux__
        #include <sys/sysinfo.h>
    #endif
#endif

/**
 * @defgroup PhysicalConstants Physical Constants Implementation
 * @brief Definition of fundamental physical constants used throughout calculations
 * @{
 */

/// Universal gas constant in J/(K·mol) - 2018 CODATA value
const double R = 8.314462618;

/// Standard atmospheric pressure in N/m² (exactly 1 atm)
const double Po = 101325;

/// Boltzmann constant in Hartree/K for atomic unit calculations
const double kB = 0.000003166811563;

/** @} */  // end of PhysicalConstants group

// External global variable for shutdown handling
extern std::atomic<bool> g_shutdown_requested;

/**
 * @defgroup MemoryMonitorImpl MemoryMonitor Implementation
 * @brief Implementation of thread-safe memory usage tracking and limiting
 * @{
 */

/**
 * @brief Constructor initializes memory monitor with specified limit
 * @param max_memory_mb Maximum memory usage limit in megabytes
 *
 * Converts megabyte limit to internal byte representation for efficient
 * atomic operations. The limit should account for other system processes.
 */
MemoryMonitor::MemoryMonitor(size_t max_memory_mb) : max_bytes(max_memory_mb * 1024 * 1024) {}

/**
 * @brief Check if allocation would exceed memory limit
 * @param bytes Number of bytes to potentially allocate
 * @return true if allocation is within limits, false if would exceed
 *
 * Thread-safe check using atomic load operation. Should be called before
 * large allocations to prevent memory exhaustion.
 */
bool MemoryMonitor::can_allocate(size_t bytes)
{
    return (current_usage_bytes.load() + bytes) < max_bytes;
}

/**
 * @brief Record memory allocation and update peak usage tracking
 * @param bytes Number of bytes allocated
 *
 * Atomically updates current usage and peak usage statistics. Uses
 * compare-and-swap to handle concurrent peak updates correctly.
 */
void MemoryMonitor::add_usage(size_t bytes)
{
    size_t new_usage    = current_usage_bytes.fetch_add(bytes) + bytes;
    size_t current_peak = peak_usage_bytes.load();
    while (new_usage > current_peak)
    {
        if (peak_usage_bytes.compare_exchange_weak(current_peak, new_usage))
        {
            break;
        }
    }
}

/**
 * @brief Record memory deallocation
 * @param bytes Number of bytes freed
 *
 * Atomically decreases current usage counter. Should be called when
 * memory is freed or objects are destroyed.
 */
void MemoryMonitor::remove_usage(size_t bytes)
{
    current_usage_bytes.fetch_sub(bytes);
}

/**
 * @brief Get current memory usage
 * @return Current memory usage in bytes
 *
 * Thread-safe atomic read of current memory usage.
 */
size_t MemoryMonitor::get_current_usage() const
{
    return current_usage_bytes.load();
}

/**
 * @brief Get peak memory usage since monitor creation
 * @return Peak memory usage in bytes
 *
 * Thread-safe atomic read of peak memory usage for performance analysis.
 */
size_t MemoryMonitor::get_peak_usage() const
{
    return peak_usage_bytes.load();
}

/**
 * @brief Get configured memory limit
 * @return Maximum allowed memory usage in bytes
 */
size_t MemoryMonitor::get_max_usage() const
{
    return max_bytes;
}

/**
 * @brief Update memory limit during runtime
 * @param max_memory_mb New memory limit in megabytes
 *
 * Allows dynamic adjustment of memory limits based on system conditions
 * or user preferences. Not thread-safe for concurrent limit changes.
 */
void MemoryMonitor::set_memory_limit(size_t max_memory_mb)
{
    max_bytes = max_memory_mb * 1024 * 1024;
}

/**
 * @brief Detect total system memory capacity
 * @return Total system memory in megabytes
 *
 * Platform-specific implementation for detecting available system memory.
 * Uses Windows API on Windows and POSIX/Linux interfaces on Unix-like systems.
 * Provides fallback values if detection fails.
 */
size_t MemoryMonitor::get_system_memory_mb()
{
#ifdef _WIN32
    MEMORYSTATUSEX memInfo;
    memInfo.dwLength = sizeof(MEMORYSTATUSEX);
    if (GlobalMemoryStatusEx(&memInfo))
    {
        return static_cast<size_t>(memInfo.ullTotalPhys / (1024 * 1024));
    }
    return DEFAULT_MEMORY_MB;  // Fallback
#else
    // Try multiple methods for Unix-like systems

    // Method 1: sysconf (POSIX)
    long pages     = sysconf(_SC_PHYS_PAGES);
    long page_size = sysconf(_SC_PAGE_SIZE);
    if (pages > 0 && page_size > 0)
    {
        return static_cast<size_t>((pages * page_size) / (1024 * 1024));
    }

    // Method 2: Linux-specific sysinfo (fallback)
    #if defined(__linux__) && defined(__GLIBC__)
    struct sysinfo si;
    if (sysinfo(&si) == 0)
    {
        return static_cast<size_t>((si.totalram * si.mem_unit) / (1024 * 1024));
    }
    #endif

    return DEFAULT_MEMORY_MB;  // Final fallback
#endif
}

size_t MemoryMonitor::calculate_optimal_memory_limit(unsigned int thread_count, size_t system_memory_mb)
{
    if (system_memory_mb == 0)
    {
        system_memory_mb = get_system_memory_mb();
    }

    // Use percentage of system memory based on thread count and environment
    double memory_percentage = 0.5;  // Default 50% of system memory

    // Adjust based on thread count
    if (thread_count <= 4)
    {
        memory_percentage = 0.3;  // Conservative for few threads
    }
    else if (thread_count <= 8)
    {
        memory_percentage = 0.4;  // Moderate usage
    }
    else if (thread_count <= 16)
    {
        memory_percentage = 0.5;  // Standard usage
    }
    else
    {
        memory_percentage = 0.6;  // Higher usage for many threads
    }

    // Be more conservative in cluster environments
    bool is_cluster = (std::getenv("SLURM_JOB_ID") != nullptr || std::getenv("PBS_JOBID") != nullptr ||
                       std::getenv("SGE_JOB_ID") != nullptr || std::getenv("LSB_JOBID") != nullptr);

    if (is_cluster)
    {
        memory_percentage *= 0.7;  // Use 70% of calculated amount in clusters
    }

    size_t calculated_memory = static_cast<size_t>(system_memory_mb * memory_percentage);

    // Apply bounds
    calculated_memory = std::max(calculated_memory, MIN_MEMORY_MB);
    calculated_memory = std::min(calculated_memory, MAX_MEMORY_MB);

    return calculated_memory;
}

// FileHandleManager implementation
FileHandleManager::FileGuard::FileGuard(FileHandleManager* mgr) : manager(mgr), acquired(false)
{
    if (manager)
    {
#if __cpp_lib_semaphore >= 201907L
        manager->semaphore.acquire();
#else
        std::unique_lock<std::mutex> lock(manager->mutex_);
        manager->cv_.wait(lock, [mgr] {
            return mgr->available_handles.load() > 0;
        });
        manager->available_handles.fetch_sub(1);
#endif
        acquired = true;
    }
}

FileHandleManager::FileGuard::~FileGuard()
{
    if (acquired && manager)
    {
#if __cpp_lib_semaphore >= 201907L
        manager->semaphore.release();
#else
        {
            std::lock_guard<std::mutex> lock(manager->mutex_);
            manager->available_handles.fetch_add(1);
        }
        manager->cv_.notify_one();
#endif
    }
}

FileHandleManager::FileGuard::FileGuard(FileGuard&& other) noexcept : manager(other.manager), acquired(other.acquired)
{
    other.manager  = nullptr;
    other.acquired = false;
}

FileHandleManager::FileGuard& FileHandleManager::FileGuard::operator=(FileGuard&& other) noexcept
{
    if (this != &other)
    {
        if (acquired && manager)
        {
#if __cpp_lib_semaphore >= 201907L
            manager->semaphore.release();
#else
            {
                std::lock_guard<std::mutex> lock(manager->mutex_);
                manager->available_handles.fetch_add(1);
            }
            manager->cv_.notify_one();
#endif
        }
        manager        = other.manager;
        acquired       = other.acquired;
        other.manager  = nullptr;
        other.acquired = false;
    }
    return *this;
}

FileHandleManager::FileGuard FileHandleManager::acquire()
{
    return FileGuard(this);
}

void FileHandleManager::release()
{
#if __cpp_lib_semaphore >= 201907L
    semaphore.release();
#else
    {
        std::lock_guard<std::mutex> lock(mutex_);
        available_handles.fetch_add(1);
    }
    cv_.notify_one();
#endif
}

// ThreadSafeErrorCollector implementation
void ThreadSafeErrorCollector::add_error(const std::string& error)
{
    std::lock_guard<std::mutex> lock(error_mutex);
    errors.push_back(error);
}

void ThreadSafeErrorCollector::add_warning(const std::string& warning)
{
    std::lock_guard<std::mutex> lock(error_mutex);
    warnings.push_back(warning);
}

std::vector<std::string> ThreadSafeErrorCollector::get_errors() const
{
    std::lock_guard<std::mutex> lock(error_mutex);
    return errors;
}

std::vector<std::string> ThreadSafeErrorCollector::get_warnings() const
{
    std::lock_guard<std::mutex> lock(error_mutex);
    return warnings;
}

bool ThreadSafeErrorCollector::has_errors() const
{
    std::lock_guard<std::mutex> lock(error_mutex);
    return !errors.empty();
}

void ThreadSafeErrorCollector::clear()
{
    std::lock_guard<std::mutex> lock(error_mutex);
    errors.clear();
    warnings.clear();
}

// Utility functions implementation
bool safe_stod(const std::string& str, double& result)
{
    try
    {
        size_t pos;
        result = std::stod(str, &pos);
        return pos == str.length();  // Ensure entire string was consumed
    }
    catch (const std::exception&)
    {
        return false;
    }
}

bool safe_stoi(const std::string& str, int& result)
{
    try
    {
        size_t pos;
        result = std::stoi(str, &pos);
        return pos == str.length();
    }
    catch (const std::exception&)
    {
        return false;
    }
}

bool safe_stoul(const std::string& str, unsigned long& result)
{
    try
    {
        size_t pos;
        result = std::stoul(str, &pos);
        return pos == str.length();
    }
    catch (const std::exception&)
    {
        return false;
    }
}

std::string formatMemorySize(size_t bytes)
{
    const char* units[] = {"B", "KB", "MB", "GB"};
    int         unit    = 0;
    double      size    = static_cast<double>(bytes);

    while (size >= 1024.0 && unit < 3)
    {
        size /= 1024.0;
        unit++;
    }

    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2) << size << " " << units[unit];
    return oss.str();
}

bool validateFileSize(const std::string& filename, size_t max_size_mb)
{
    try
    {
        std::filesystem::path file_path(filename);
        if (!std::filesystem::exists(file_path))
        {
            return false;
        }

        auto   file_size = std::filesystem::file_size(file_path);
        size_t max_bytes = max_size_mb * 1024 * 1024;

        return file_size <= max_bytes;
    }
    catch (const std::filesystem::filesystem_error&)
    {
        return false;
    }
}

// This function is implemented in a way that is not that efficient when dealing with a large number of files.
// std::vector<std::string> findLogFiles(const std::string& extension, size_t max_file_size_mb) {
//    std::vector<std::string> log_files;
//
//    try {
//        for (const auto& entry : std::filesystem::directory_iterator(".")) {
//            if (g_shutdown_requested.load()) {
//                break;
//            }
//
//            if (entry.is_regular_file() && entry.path().extension() == extension) {
//                std::string filename = entry.path().string();
//
//                // Validate file size before adding
//                if (validateFileSize(filename, max_file_size_mb)) {
//                    log_files.push_back(filename);
//                } else {
//                    std::cerr << "Warning: Skipping oversized file: " << filename
//                              << " (>" << max_file_size_mb << "MB)" << std::endl;
//                }
//            }
//        }
//    } catch (const std::filesystem::filesystem_error& e) {
//        throw std::runtime_error("Error accessing directory: " + std::string(e.what()));
//    }
//
//    // Sort files for consistent processing order
//    // Skip sorting to improve performance
//    //std::sort(log_files.begin(), log_files.end());
//    return log_files;
//}

// Function to find log files with multiple extensions
std::vector<std::string> findLogFiles(const std::vector<std::string>& extensions, size_t max_file_size_mb)
{
    std::vector<std::string> all_log_files;

    for (const auto& extension : extensions)
    {
        auto files = findLogFiles(extension, max_file_size_mb);
        all_log_files.insert(all_log_files.end(), files.begin(), files.end());
    }

    // Remove duplicates and sort
    std::sort(all_log_files.begin(), all_log_files.end());
    auto last = std::unique(all_log_files.begin(), all_log_files.end());
    all_log_files.erase(last, all_log_files.end());

    return all_log_files;
}

// Batch processing version for multiple extensions
std::vector<std::string>
findLogFiles(const std::vector<std::string>& extensions, size_t max_file_size_mb, size_t batch_size)
{
    std::vector<std::string> all_log_files;

    for (const auto& extension : extensions)
    {
        auto files = findLogFiles(extension, max_file_size_mb, batch_size);
        all_log_files.insert(all_log_files.end(), files.begin(), files.end());
    }

    // Remove duplicates and sort
    std::sort(all_log_files.begin(), all_log_files.end());
    auto last = std::unique(all_log_files.begin(), all_log_files.end());
    all_log_files.erase(last, all_log_files.end());

    return all_log_files;
}

// A better version of findLogfiles
// Helper to collect all files using batches
std::vector<std::string> findLogFiles(const std::string& extension, size_t max_file_size_mb)
{
    std::vector<std::string> log_files;

    try
    {
        // Use single directory iteration with direct push_back for better performance
        for (const auto& entry : std::filesystem::directory_iterator("."))
        {
            if (g_shutdown_requested.load())
            {
                break;
            }

            if (entry.is_regular_file())
            {
                std::string file_ext = entry.path().extension().string();
                // Case-insensitive extension comparison
                bool extension_match = false;
                if (file_ext.length() == extension.length())
                {
                    extension_match = true;
                    for (size_t i = 0; i < file_ext.length(); ++i)
                    {
                        if (std::tolower(file_ext[i]) != std::tolower(extension[i]))
                        {
                            extension_match = false;
                            break;
                        }
                    }
                }
                if (extension_match)
                {
                    auto file_size = entry.file_size();
                    if (file_size <= max_file_size_mb * 1024 * 1024)
                    {
                        log_files.push_back(entry.path().filename().string());
                    }
                }
            }
        }

        // Sort the files for consistent processing order
        std::sort(log_files.begin(), log_files.end());
    }
    catch (const std::filesystem::filesystem_error& e)
    {
        throw std::runtime_error("Error accessing directory: " + std::string(e.what()));
    }

    return log_files;
}

// Batch processing version for handling millions of files with controlled memory usage
std::vector<std::string> findLogFiles(const std::string& extension, size_t max_file_size_mb, size_t batch_size)
{
    std::vector<std::string> all_log_files;
    std::vector<std::string> batch_files;
    batch_files.reserve(batch_size);

    try
    {
        // Process files in batches to control memory usage
        for (const auto& entry : std::filesystem::directory_iterator("."))
        {
            if (g_shutdown_requested.load())
            {
                break;
            }

            if (entry.is_regular_file())
            {
                std::string file_ext = entry.path().extension().string();
                // Case-insensitive extension comparison
                bool extension_match = false;
                if (file_ext.length() == extension.length())
                {
                    extension_match = true;
                    for (size_t i = 0; i < file_ext.length(); ++i)
                    {
                        if (std::tolower(file_ext[i]) != std::tolower(extension[i]))
                        {
                            extension_match = false;
                            break;
                        }
                    }
                }
                if (extension_match)
                {
                    auto file_size = entry.file_size();
                    if (file_size <= max_file_size_mb * 1024 * 1024)
                    {
                        batch_files.push_back(entry.path().filename().string());

                        // When batch is full, sort and move to main vector
                        if (batch_files.size() >= batch_size)
                        {
                            std::sort(batch_files.begin(), batch_files.end());
                            all_log_files.insert(all_log_files.end(),
                                                 std::make_move_iterator(batch_files.begin()),
                                                 std::make_move_iterator(batch_files.end()));
                            batch_files.clear();
                        }
                    }
                }
            }
        }

        // Handle remaining files in last batch
        if (!batch_files.empty())
        {
            std::sort(batch_files.begin(), batch_files.end());
            all_log_files.insert(all_log_files.end(),
                                 std::make_move_iterator(batch_files.begin()),
                                 std::make_move_iterator(batch_files.end()));
        }

        // Final sort of all batches together to maintain global order
        std::sort(all_log_files.begin(), all_log_files.end());
    }
    catch (const std::filesystem::filesystem_error& e)
    {
        throw std::runtime_error("Error accessing directory: " + std::string(e.what()));
    }

    return all_log_files;
}


void printResourceUsage(const ProcessingContext& context, bool quiet)
{
    if (quiet)
        return;

    size_t current_mem = context.memory_monitor->get_current_usage();
    size_t peak_mem    = context.memory_monitor->get_peak_usage();
    size_t max_mem     = context.memory_monitor->get_max_usage();

    std::cout << "Memory usage: " << formatMemorySize(current_mem) << " (peak: " << formatMemorySize(peak_mem) << ")"
              << " / " << formatMemorySize(max_mem) << std::endl;
}

void printJobResourceInfo(const JobResources& job_resources, bool quiet)
{
    if (quiet || job_resources.scheduler_type == SchedulerType::NONE)
        return;

    std::cout << "\n=== Job Scheduler Information ===" << std::endl;
    std::cout << "Scheduler: " << JobSchedulerDetector::scheduler_name(job_resources.scheduler_type) << std::endl;
    std::cout << "Job ID: " << job_resources.job_id << std::endl;

    if (job_resources.has_cpu_limit)
    {
        std::cout << "Allocated CPUs: " << job_resources.allocated_cpus << std::endl;
    }

    if (job_resources.has_memory_limit)
    {
        std::cout << "Allocated Memory: " << formatMemorySize(job_resources.allocated_memory_mb * 1024 * 1024)
                  << std::endl;
    }

    if (!job_resources.partition.empty())
    {
        std::cout << "Partition/Queue: " << job_resources.partition << std::endl;
    }

    if (!job_resources.account.empty())
    {
        std::cout << "Account: " << job_resources.account << std::endl;
    }

    std::cout << "=================================\n" << std::endl;
}

unsigned int
calculateSafeThreadCount(unsigned int requested_threads, unsigned int file_count, const JobResources& job_resources)
{
    unsigned int hardware_cores = std::thread::hardware_concurrency();
    if (hardware_cores == 0)
        hardware_cores = 4;

    // Start with user's request (which defaults to half cores)
    unsigned int max_safe_threads = requested_threads;

    // Apply limits based on execution environment
    bool has_job_limits = (job_resources.scheduler_type != SchedulerType::NONE && job_resources.has_cpu_limit);

    if (has_job_limits)
    {
        // Running in a job with CPU limits - respect job allocation
        // Job limits are applied later in the function
    }
    else
    {
        // Interactive session or head node - allow requested amount with reasonable caps
        unsigned int reasonable_limit;

        if (hardware_cores >= 32)
        {
            // Large systems (32+ cores): allow up to half cores, capped at 32
            reasonable_limit = std::min(hardware_cores / 2, 32u);
        }
        else if (hardware_cores >= 16)
        {
            // Medium systems (16-31 cores): allow up to half cores, capped at 16
            reasonable_limit = std::min(hardware_cores / 2, 16u);
        }
        else
        {
            // Small systems (<16 cores): allow up to 8 threads
            reasonable_limit = std::min(hardware_cores, 8u);
        }

        // Only limit if user requests more than reasonable amount
        if (requested_threads > reasonable_limit)
        {
            max_safe_threads = reasonable_limit;
        }
    }

    // Apply job scheduler CPU limits if available
    if (job_resources.has_cpu_limit && job_resources.allocated_cpus > 0)
    {
        max_safe_threads = std::min(max_safe_threads, job_resources.allocated_cpus);
    }

    // Never exceed file count
    max_safe_threads = std::min(max_safe_threads, file_count);

    return std::max(1u, max_safe_threads);
}

size_t
calculateSafeMemoryLimit(size_t requested_memory_mb, unsigned int thread_count, const JobResources& job_resources)
{
    size_t calculated_memory = requested_memory_mb;

    // If no explicit request, calculate based on system and threads
    if (requested_memory_mb == 0)
    {
        calculated_memory = MemoryMonitor::calculate_optimal_memory_limit(thread_count);
    }

    // Apply job scheduler memory limits if available
    if (job_resources.has_memory_limit && job_resources.allocated_memory_mb > 0)
    {
        // Leave 5% overhead for system processes
        size_t job_memory_with_overhead = job_resources.allocated_memory_mb * 95 / 100;
        calculated_memory               = std::min(calculated_memory, job_memory_with_overhead);
    }

    // Apply bounds
    calculated_memory = std::max(calculated_memory, MIN_MEMORY_MB);
    calculated_memory = std::min(calculated_memory, MAX_MEMORY_MB);

    return calculated_memory;
}

bool compareResults(const Result& a, const Result& b, int column)
{
    switch (column)
    {
        case 2:
            return a.etgkj < b.etgkj;
        case 3:
            return a.lf < b.lf;
        case 4:
            return a.GibbsFreeHartree < b.GibbsFreeHartree;
        case 5:
            return a.nucleare < b.nucleare;
        case 6:
            return a.scf < b.scf;
        case 7:
            return a.zpe < b.zpe;
        case 10:
            return a.copyright_count < b.copyright_count;
        default:
            return false;
    }
}

namespace
{
    constexpr size_t EXTRACT_CHUNK_BYTES = 128 * 1024;
    constexpr std::streamoff TAIL_CHECK_BYTES = 2048;

    inline std::string_view ltrim_sv(std::string_view sv) noexcept
    {
        size_t i = 0;
        while (i < sv.size() && (sv[i] == ' ' || sv[i] == '\t'))
        {
            ++i;
        }
        return sv.substr(i);
    }

    inline bool starts_with_sv(std::string_view sv, std::string_view prefix) noexcept
    {
        return sv.size() >= prefix.size() && std::memcmp(sv.data(), prefix.data(), prefix.size()) == 0;
    }

    inline bool parse_double_sv(std::string_view tok, double& out) noexcept
    {
        if (tok.empty() || tok.size() >= 63)
        {
            return false;
        }
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
        if (tok.find_first_of("Dd") == std::string_view::npos)
        {
            std::string_view clean = tok;
            if (clean.front() == '+')
            {
                clean.remove_prefix(1);
            }
            if (!clean.empty())
            {
                double val = 0.0;
                auto [ptr, ec] = std::from_chars(clean.data(), clean.data() + clean.size(), val);
                if (ec == std::errc{} && ptr == clean.data() + clean.size() && std::isfinite(val))
                {
                    out = val;
                    return true;
                }
            }
            return false;
        }
#endif
        char buf[64];
        for (size_t i = 0; i < tok.size(); ++i)
        {
            const char c = tok[i];
            buf[i]       = (c == 'D' || c == 'd') ? 'E' : c;
        }
        buf[tok.size()] = '\0';
        char*  endptr   = nullptr;
        double val      = std::strtod(buf, &endptr);
        if (endptr == buf + tok.size() && std::isfinite(val))
        {
            out = val;
            return true;
        }
        return false;
    }

    /**
     * @brief Parse the first whitespace-delimited floating-point token starting at `offset`.
     */
    inline bool parse_first_double_at(std::string_view line, size_t offset, double& out) noexcept
    {
        const size_t n = line.size();
        size_t       p = offset;
        while (p < n && (line[p] == ' ' || line[p] == '\t'))
        {
            ++p;
        }
        if (p >= n)
        {
            return false;
        }
        const size_t start = p;
        while (p < n && line[p] != ' ' && line[p] != '\t')
        {
            ++p;
        }
        return parse_double_sv(line.substr(start, p - start), out);
    }

    /**
     * @brief Identify QC program from the first <= 200 lines of an already-loaded chunk buffer.
     *
     * Mirrors util::deterprog() priority order without re-opening or rewinding the file.
     * Sets `need_fallback = true` only if the chunk ended before 200 lines on a multi-chunk file.
     */
    std::string identify_program_from_chunk(std::string_view first_chunk,
                                            bool             is_complete_file,
                                            bool&            need_fallback)
    {
        need_fallback = false;
        bool is_xtb = false, is_gau = false, is_orca = false, is_gamess = false;
        bool is_nw = false, is_cp2k = false, is_vasp = false, is_qchem = false;

        size_t pos        = 0;
        int    line_count = 0;
        while (pos < first_chunk.size() && line_count < 200)
        {
            const size_t     nl   = first_chunk.find('\n', pos);
            const size_t     end  = (nl == std::string_view::npos) ? first_chunk.size() : nl;
            std::string_view line = first_chunk.substr(pos, end - pos);

            if (!is_xtb && line.find("generated by the xtb code") != std::string_view::npos)
                is_xtb = true;
            if (!is_gau && (line.find("Gaussian, Inc") != std::string_view::npos ||
                            line.find("Entering Gaussian System") != std::string_view::npos))
                is_gau = true;
            if (!is_orca && line.find("O   R   C   A") != std::string_view::npos)
                is_orca = true;
            if (!is_gamess && line.find("GAMESS") != std::string_view::npos)
                is_gamess = true;
            if (!is_nw && line.find("Northwest Computational Chemistry Package") != std::string_view::npos)
                is_nw = true;
            if (!is_cp2k && line.find("CP2K|") != std::string_view::npos)
                is_cp2k = true;
            if (!is_vasp && line.find("vasp") != std::string_view::npos)
                is_vasp = true;
            if (!is_qchem && line.find("Welcome to Q-Chem") != std::string_view::npos)
                is_qchem = true;

            ++line_count;
            if (nl == std::string_view::npos)
            {
                break;
            }
            pos = nl + 1;
        }

        if (is_xtb)    return "xTB";
        if (is_gau)    return "Gaussian";
        if (is_orca)   return "ORCA";
        if (is_gamess) return "GAMESS-US";
        if (is_nw)     return "NWChem";
        if (is_cp2k)   return "CP2K";
        if (is_vasp)   return "VASP";
        if (is_qchem)  return "Q-Chem";

        if (!is_complete_file && line_count < 200)
        {
            need_fallback = true;
        }
        return "Unknown";
    }
}  // namespace

Result extract(const std::string& file_name_param, const ProcessingContext& context)
{
    if (g_shutdown_requested.load(std::memory_order_relaxed))
    {
        throw std::runtime_error("Processing interrupted by shutdown signal");
    }

    auto file_guard = context.file_manager->acquire();
    if (!file_guard.is_acquired())
    {
        throw std::runtime_error("Could not acquire file handle for: " + file_name_param);
    }

    std::string file_name = file_name_param;
    if (file_name.size() >= 2 && file_name[0] == '.' && file_name[1] == '/')
    {
        file_name.erase(0, 2);
    }

    // Track per-thread 128 KB stream buffer in MemoryMonitor (matches actual resident usage)
    if (!context.memory_monitor->can_allocate(EXTRACT_CHUNK_BYTES))
    {
        throw std::runtime_error("Insufficient memory to process file: " + file_name_param);
    }
    context.memory_monitor->add_usage(EXTRACT_CHUNK_BYTES);

    struct MemoryGuard
    {
        std::shared_ptr<MemoryMonitor> monitor;
        size_t                         bytes;
        MemoryGuard(std::shared_ptr<MemoryMonitor> m, size_t b) : monitor(std::move(m)), bytes(b) {}
        ~MemoryGuard()
        {
            if (monitor)
                monitor->remove_usage(bytes);
        }
    };
    MemoryGuard memory_guard(context.memory_monitor, EXTRACT_CHUNK_BYTES);

    // Open file ONCE in binary mode to get size, identify program from chunk #1, and stream
    std::ifstream file(file_name_param, std::ios::binary | std::ios::ate);
    if (!file.is_open())
    {
        throw std::runtime_error("Could not open file: " + file_name_param);
    }

    const std::streamoff raw_size = file.tellg();
    file.seekg(0, std::ios::beg);

    thread_local std::vector<char> buf(EXTRACT_CHUNK_BYTES);
    if (buf.size() < EXTRACT_CHUNK_BYTES)
    {
        buf.resize(EXTRACT_CHUNK_BYTES);
    }

    size_t first_got = 0;
    if (raw_size > 0)
    {
        const size_t to_read = std::min<size_t>(static_cast<size_t>(raw_size), buf.size());
        file.read(buf.data(), static_cast<std::streamsize>(to_read));
        first_got = static_cast<size_t>(file.gcount());
    }

    const bool  is_single_chunk = (raw_size >= 0 && static_cast<size_t>(raw_size) == first_got);
    bool        need_id_fallback = false;
    std::string prog_name        = identify_program_from_chunk(
        std::string_view(buf.data(), first_got), is_single_chunk, need_id_fallback);
    if (need_id_fallback)
    {
        prog_name = ThermoInterface::identify_program(file_name_param);
    }

    int         copyright_count = 0;
    int         normal_count    = 0;
    int         error_count     = 0;
    double      scf = 0.0, zpe = 0.0, tcg = 0.0, etg = 0.0, ezpe = 0.0, nucleare = 0.0;
    double      scfEqui = 0.0, scftd = 0.0;
    double      temp       = context.base_temp;
    double      pressure   = context.base_pressure;
    bool        has_neg    = false;
    double      last_neg   = 0.0;
    bool        has_pos    = false;
    double      min_pos    = 0.0;
    bool        has_scrf   = context.use_input_concentration;
    std::string status     = "UNDONE";
    std::string phaseCorr  = context.use_input_concentration ? "YES" : "NO";
    double      lf         = 0.0;

    if (prog_name == "Unknown")
    {
        file.close();
        status = "UNDONE";
    }
    else if (prog_name != "Gaussian" || context.use_input_temp || context.use_input_pressure ||
             context.use_input_concentration)
    {
        file.close();
        // Rule B: thermo module – all non-Gaussian programs, and Gaussian with any argument flag.
        int    nfreq    = 0;
        double corrG_au = 0.0, corrH_au = 0.0, zpe_au = 0.0, lf_cm = 0.0;
        if (ThermoInterface::extract_basic_properties(file_name_param,
                                                      temp,
                                                      pressure,
                                                      scf,
                                                      corrG_au,
                                                      corrH_au,
                                                      zpe_au,
                                                      lf_cm,
                                                      nfreq,
                                                      prog_name,
                                                      context.low_vib_method,
                                                      context.ravib))
        {
            lf = lf_cm;
            if (nfreq > 0)
            {
                zpe = zpe_au;
                etg = scf + corrG_au;
            }
            else
            {
                etg = scf;
            }

            std::string termination_signal;
            if (prog_name == "ORCA")
            {
                termination_signal = "****ORCA TERMINATED NORMALLY****";
            }
            else if (prog_name == "Gaussian")
            {
                termination_signal = "Normal termination";
            }

            if (termination_signal.empty())
            {
                status = "DONE";
            }
            else
            {
                std::ifstream tail_file(file_name_param, std::ios::binary | std::ios::ate);
                if (!tail_file.is_open())
                {
                    context.error_collector->add_warning("Could not reopen file for termination check: " +
                                                         file_name_param);
                    status = "UNDONE";
                }
                else
                {
                    const std::streamoff fsize = tail_file.tellg();
                    constexpr std::streamoff TAIL_BYTES = 4096;
                    const std::streamoff read_len = std::min<std::streamoff>(fsize, TAIL_BYTES);
                    tail_file.seekg(fsize - read_len, std::ios::beg);
                    char tail_buf[TAIL_BYTES];
                    tail_file.read(tail_buf, read_len);
                    const auto got_tail = static_cast<size_t>(tail_file.gcount());
                    tail_file.close();

                    status = (std::string_view(tail_buf, got_tail).find(termination_signal) != std::string_view::npos)
                                 ? "DONE"
                                 : "UNDONE";
                }
            }
        }
        else
        {
            status = "ERROR";
        }
    }
    else
    {
        // Rule A: Single-pass 128 KB chunked std::string_view streaming for native Gaussian logs
        const bool need_temp_or_press = (!context.use_input_temp || !context.use_input_pressure);

        auto process_line = [&](std::string_view line) {
            if (!has_scrf && line.find("scrf") != std::string_view::npos)
            {
                has_scrf  = true;
                phaseCorr = "YES";
            }

            const std::string_view t = ltrim_sv(line);
            if (t.empty())
            {
                return;
            }

            switch (t.front())
            {
                case 'N':
                    if (starts_with_sv(t, "Normal termination"))
                    {
                        ++normal_count;
                    }
                    break;
                case 'E':
                    if (starts_with_sv(t, "Error termination"))
                    {
                        ++error_count;
                    }
                    break;
                case 'C':
                    if (starts_with_sv(t, "Copyright"))
                    {
                        ++copyright_count;
                    }
                    break;
                case 'S':
                    if (starts_with_sv(t, "SCF Done"))
                    {
                        const size_t eq = t.find('=');
                        if (eq != std::string_view::npos)
                        {
                            double val = 0.0;
                            if (parse_first_double_at(t, eq + 1, val))
                            {
                                scf = val;
                            }
                        }
                    }
                    else if (starts_with_sv(t, "Sum of electronic and thermal Free Energies"))
                    {
                        const size_t eq = t.find('=');
                        if (eq != std::string_view::npos)
                        {
                            parse_first_double_at(t, eq + 1, etg);
                        }
                    }
                    else if (starts_with_sv(t, "Sum of electronic and zero-point Energies"))
                    {
                        const size_t eq = t.find('=');
                        if (eq != std::string_view::npos)
                        {
                            parse_first_double_at(t, eq + 1, ezpe);
                        }
                    }
                    break;
                case 'T':
                    if (starts_with_sv(t, "Total Energy, E(CIS"))
                    {
                        const size_t eq = t.find('=');
                        if (eq != std::string_view::npos)
                        {
                            parse_first_double_at(t, eq + 1, scftd);
                        }
                    }
                    else if (starts_with_sv(t, "Thermal correction to Gibbs Free Energy"))
                    {
                        const size_t eq = t.find('=');
                        if (eq != std::string_view::npos)
                        {
                            parse_first_double_at(t, eq + 1, tcg);
                        }
                    }
                    else if (need_temp_or_press && starts_with_sv(t, "Temperature") &&
                             t.find("Kelvin.  Pressure") != std::string_view::npos)
                    {
                        if (!context.use_input_temp)
                        {
                            double parsed_t = 0.0;
                            if (parse_first_double_at(t, 11, parsed_t))
                            {
                                temp = parsed_t;
                            }
                        }
                        if (!context.use_input_pressure)
                        {
                            const size_t ppos = t.find("Pressure");
                            if (ppos != std::string_view::npos)
                            {
                                double parsed_p = 0.0;
                                if (parse_first_double_at(t, ppos + 8, parsed_p))
                                {
                                    pressure = parsed_p;
                                }
                            }
                        }
                    }
                    break;
                case 'A':
                    if (starts_with_sv(t, "After PCM corrections, the energy is"))
                    {
                        parse_first_double_at(t, 36, scfEqui);
                    }
                    break;
                case 'Z':
                    if (starts_with_sv(t, "Zero-point correction"))
                    {
                        const size_t eq = t.find('=');
                        if (eq != std::string_view::npos)
                        {
                            parse_first_double_at(t, eq + 1, zpe);
                        }
                    }
                    break;
                case 'n':
                    if (starts_with_sv(t, "nuclear repulsion energy"))
                    {
                        double val = 0.0;
                        if (parse_first_double_at(t, 24, val))
                        {
                            nucleare = val;
                        }
                    }
                    break;
                case 'F':
                    if (starts_with_sv(t, "Frequencies"))
                    {
                        size_t       p         = 0;
                        const size_t n         = t.size();
                        bool         after_del = false;
                        while (p < n)
                        {
                            while (p < n && (t[p] == ' ' || t[p] == '\t'))
                            {
                                ++p;
                            }
                            if (p >= n)
                            {
                                break;
                            }
                            const size_t s = p;
                            while (p < n && t[p] != ' ' && t[p] != '\t')
                            {
                                ++p;
                            }
                            const std::string_view tok = t.substr(s, p - s);
                            if (!after_del)
                            {
                                if (tok == "--")
                                {
                                    after_del = true;
                                }
                            }
                            else
                            {
                                double freq = 0.0;
                                if (parse_double_sv(tok, freq))
                                {
                                    if (freq < 0.0)
                                    {
                                        last_neg = freq;
                                        has_neg  = true;
                                    }
                                    else if (!has_pos || freq < min_pos)
                                    {
                                        min_pos = freq;
                                        has_pos = true;
                                    }
                                }
                            }
                        }
                    }
                    break;
                default:
                    break;
            }
        };

        size_t bytes_remaining = (raw_size > 0) ? (static_cast<size_t>(raw_size) - first_got) : 0;
        size_t carry           = 0;
        size_t valid           = first_got;
        bool   first_iteration = true;

        while (true)
        {
            if (!first_iteration)
            {
                if (bytes_remaining == 0)
                {
                    break;
                }
                if (g_shutdown_requested.load(std::memory_order_relaxed))
                {
                    throw std::runtime_error("Processing interrupted by shutdown signal");
                }
                if (carry == buf.size())
                {
                    buf.resize(buf.size() * 2);
                }
                const size_t to_read = std::min(buf.size() - carry, bytes_remaining);
                file.read(buf.data() + carry, static_cast<std::streamsize>(to_read));
                const auto got = static_cast<size_t>(file.gcount());
                if (got == 0)
                {
                    break;
                }
                bytes_remaining -= got;
                valid = carry + got;
            }
            first_iteration = false;

            const char* data       = buf.data();
            size_t      line_start = 0;
            while (line_start < valid)
            {
                const void* nl_ptr = std::memchr(data + line_start, '\n', valid - line_start);
                if (!nl_ptr)
                {
                    break;
                }
                const size_t nl_pos   = static_cast<size_t>(static_cast<const char*>(nl_ptr) - data);
                size_t       line_len = nl_pos - line_start;
                if (line_len > 0 && data[line_start + line_len - 1] == '\r')
                {
                    --line_len;
                }
                process_line(std::string_view(data + line_start, line_len));
                line_start = nl_pos + 1;
            }

            carry = valid - line_start;
            if (carry > 0 && bytes_remaining > 0 && !file.eof())
            {
                std::memmove(buf.data(), data + line_start, carry);
            }
            else if (carry > 0)
            {
                size_t line_len = carry;
                if (line_len > 0 && data[line_start + line_len - 1] == '\r')
                {
                    --line_len;
                }
                process_line(std::string_view(data + line_start, line_len));
                carry = 0;
            }
        }

        if (carry > 0)
        {
            size_t line_len = carry;
            if (line_len > 0 && buf[line_len - 1] == '\r')
            {
                --line_len;
            }
            process_line(std::string_view(buf.data(), line_len));
            carry = 0;
        }

        // Finalize extracted values
        if (has_neg)
        {
            lf = last_neg;
        }
        else if (has_pos)
        {
            lf = min_pos;
        }

        scf = (scfEqui != 0.0) ? scfEqui : ((scftd != 0.0) ? scftd : scf);

        // Determine status using termination counts + last 2 KB tail check on the ALREADY-OPEN file
        if (error_count > 0)
        {
            status = "ERROR";
        }
        else if (normal_count >= copyright_count && copyright_count > 0)
        {
            bool normal_in_tail = false;
            if (is_single_chunk)
            {
                const size_t tail_len = std::min<size_t>(first_got, static_cast<size_t>(TAIL_CHECK_BYTES));
                const std::string_view tail_sv(buf.data() + (first_got - tail_len), tail_len);
                normal_in_tail = (tail_sv.find("Normal termination") != std::string_view::npos);
            }
            else if (raw_size > 0)
            {
                const std::streamoff tail_len = std::min<std::streamoff>(raw_size, TAIL_CHECK_BYTES);
                file.clear();
                file.seekg(raw_size - tail_len, std::ios::beg);
                file.read(buf.data(), tail_len);
                const auto got_tail = static_cast<size_t>(file.gcount());
                normal_in_tail =
                    (std::string_view(buf.data(), got_tail).find("Normal termination") != std::string_view::npos);
            }
            status = normal_in_tail ? "DONE" : "UNDONE";
        }
        else
        {
            status = "UNDONE";
        }

        file.close();
    }

    const double current_pressure_Pa = pressure * Po;
    const double GphaseCorr =
        R * temp * std::log(context.concentration * R * temp / current_pressure_Pa) * 0.0003808798033989866 / 1000.0;
    const double GibbsFreeHartree = (phaseCorr == "YES" && etg != 0.0) ? etg + GphaseCorr : etg;
    const double etgkj            = GibbsFreeHartree * 2625.5002;

    return Result{file_name, etgkj, lf, GibbsFreeHartree, nucleare, scf, zpe, status, phaseCorr, copyright_count};
}

// Legacy function - now wraps the new job-aware implementation
unsigned int getSafeThreadCount(unsigned int requested_threads, unsigned int file_count)
{
    JobResources job_resources = JobSchedulerDetector::detect_job_resources();
    return calculateSafeThreadCount(requested_threads, file_count, job_resources);
}

void processAndOutputResults(double                          temp,
                             double                          pressure,
                             int                             C,
                             int                             column,
                             const std::string&              extension,
                             bool                            quiet,
                             const std::string&              format,
                             bool                            use_input_temp,
                             bool                            use_input_pressure,
                             bool                            use_input_concentration,
                             unsigned int                    requested_threads,
                             size_t                          max_file_size_mb,
                             size_t                          memory_limit_mb,
                             const std::vector<std::string>& warnings,
                             const JobResources&             job_resources,
                             size_t                          batch_size,
                             const std::string&              low_vib_method,
                             double                          ravib)
{

    auto start_time = std::chrono::high_resolution_clock::now();

    try
    {
        // Detect job scheduler resources if not provided
        JobResources final_job_resources = job_resources;
        if (final_job_resources.scheduler_type == SchedulerType::NONE)
        {
            final_job_resources = JobSchedulerDetector::detect_job_resources();
        }

        // Print job information
        printJobResourceInfo(final_job_resources, quiet);

        // Find and validate log files using batch processing if specified
        std::vector<std::string> log_files;

        // If using default extension (.log), search for both .log and .out files (case-insensitive)
        bool is_log_extension = (extension.length() == 4 && std::tolower(extension[1]) == 'l' &&
                                 std::tolower(extension[2]) == 'o' && std::tolower(extension[3]) == 'g');
        if (is_log_extension)
        {
            std::vector<std::string> extensions = {".log", ".out"};
            if (batch_size > 0)
            {
                log_files = findLogFiles(extensions, max_file_size_mb, batch_size);
            }
            else
            {
                log_files = findLogFiles(extensions, max_file_size_mb);
            }
        }
        else
        {
            if (batch_size > 0)
            {
                log_files = findLogFiles(extension, max_file_size_mb, batch_size);
            }
            else
            {
                log_files = findLogFiles(extension, max_file_size_mb);
            }
        }

        if (log_files.empty())
        {
            if (is_log_extension)
            {
                std::cerr << "No .log or .out files found in the current directory." << std::endl;
            }
            else
            {
                std::cerr << "No " << extension << " files found in the current directory." << std::endl;
            }
            return;
        }

        if (g_shutdown_requested.load())
        {
            std::cerr << "Shutdown requested during file discovery." << std::endl;
            return;
        }

        // Calculate job-aware safe thread count
        unsigned int num_threads = calculateSafeThreadCount(
            requested_threads, static_cast<unsigned int>(log_files.size()), final_job_resources);

        // Calculate job-aware memory limit
        size_t calculated_memory_limit = calculateSafeMemoryLimit(memory_limit_mb, num_threads, final_job_resources);

        if (!quiet)
        {
            if (is_log_extension)
            {
                std::cout << "Found " << log_files.size() << " .log/.out files" << std::endl;
            }
            else
            {
                std::cout << "Found " << log_files.size() << " " << extension << " files" << std::endl;
            }

            // Debug thread calculation with detailed reasoning
            unsigned int hardware_cores = std::thread::hardware_concurrency();
            std::cout << "System: " << hardware_cores << " cores detected" << std::endl;
            std::cout << "Requested: " << requested_threads << " threads";
            if (requested_threads == hardware_cores / 2)
            {
                std::cout << " (default: half cores)";
            }
            std::cout << std::endl;

            // Show job environment
            if (final_job_resources.scheduler_type != SchedulerType::NONE)
            {
                std::cout << "Job scheduler: "
                          << JobSchedulerDetector::scheduler_name(final_job_resources.scheduler_type);
                if (final_job_resources.has_cpu_limit)
                {
                    std::cout << " (CPU limit: " << final_job_resources.allocated_cpus << ")";
                }
                else
                {
                    std::cout << " (no CPU limits detected - interactive session)";
                }
                std::cout << std::endl;
            }
            else
            {
                std::cout << "Environment: Interactive/local execution" << std::endl;
            }

            std::cout << "Using: " << num_threads << " threads";
            if (num_threads < requested_threads)
            {
                std::cout << " (reduced for safety)";
            }
            else if (num_threads == requested_threads)
            {
                std::cout << " (as requested)";
            }
            std::cout << std::endl;

            std::cout << "Max file size limit: " << max_file_size_mb << " MB" << std::endl;

            if (memory_limit_mb > 0 && calculated_memory_limit < memory_limit_mb)
            {
                std::cout << "Note: Memory limit reduced from " << memory_limit_mb << " MB to "
                          << calculated_memory_limit << " MB due to job allocation" << std::endl;
            }
        }

        // Set up output file
        std::filesystem::path cwd              = std::filesystem::current_path();
        std::string           dir_name         = cwd.filename().string();
        std::string           output_extension = (format == "csv") ? ".csv" : ".results";
        std::string           output_filename  = dir_name + output_extension;

        std::ofstream output_file(output_filename);
        if (!output_file.is_open())
        {
            throw std::runtime_error("Could not open output file: " + output_filename);
        }

        // Create processing context with job-aware memory limit
        ProcessingContext context(temp, pressure, C, use_input_temp, use_input_pressure, num_threads, extension, max_file_size_mb, job_resources);
        context.use_input_concentration = use_input_concentration;
        context.low_vib_method = low_vib_method;
        context.ravib = ravib;

        // Apply calculated memory limit
        context.memory_monitor->set_memory_limit(calculated_memory_limit);

        if (!quiet)
        {
            std::cout << "Memory limit: " << formatMemorySize(context.memory_monitor->get_max_usage());
            if (final_job_resources.has_memory_limit)
            {
                std::cout << " (job allocation: "
                          << formatMemorySize(final_job_resources.allocated_memory_mb * 1024 * 1024) << ")";
            }
            std::cout << std::endl;
            if (use_input_temp || use_input_pressure || use_input_concentration)
            {
                std::cout << "Low-frequency vibrational treatment: " << low_vib_method << std::endl;
                std::cout << "Quasi-RRHO crossover frequency (ravib): " << std::fixed << std::setprecision(1) << ravib << " cm-1" << std::endl;
            }
        }

        // Lock-free indexed result storage (zero results_mutex contention across workers)
        std::vector<Result>  result_slots(log_files.size());
        std::vector<uint8_t> slot_valid(log_files.size(), 0);
        std::atomic<size_t>  file_index(0);
        std::atomic<size_t>  completed_files(0);
        const size_t         progress_interval =
            std::max(static_cast<size_t>(1), std::min(log_files.size() / 10, static_cast<size_t>(100)));

        auto worker_function = [&]() {
            while (!g_shutdown_requested.load(std::memory_order_relaxed))
            {
                const size_t i = file_index.fetch_add(1, std::memory_order_relaxed);
                if (i >= log_files.size())
                {
                    break;
                }

                const std::string& file = log_files[i];

                try
                {
                    result_slots[i] = extract(file, context);
                    slot_valid[i]   = 1;

                    const size_t completed = completed_files.fetch_add(1, std::memory_order_relaxed) + 1;
                    if (!quiet && completed % progress_interval == 0)
                    {
                        std::cout << "Processed " << completed << "/" << log_files.size() << " files ("
                                  << (completed * 100 / log_files.size()) << "%)" << std::endl;
                    }
                }
                catch (const std::exception& e)
                {
                    context.error_collector->add_error("Error processing file '" + file + "': " + e.what());
                    completed_files.fetch_add(1, std::memory_order_relaxed);
                }
                catch (...)
                {
                    context.error_collector->add_error("Unknown error processing file: " + file);
                    completed_files.fetch_add(1, std::memory_order_relaxed);
                }
            }
        };

        std::vector<std::thread> workers;
        workers.reserve(num_threads);
        for (unsigned int i = 0; i < num_threads; ++i)
        {
            workers.emplace_back(worker_function);
        }

        for (auto& w : workers)
        {
            if (w.joinable())
            {
                w.join();
            }
        }

        std::vector<Result> results;
        results.reserve(log_files.size());
        for (size_t i = 0; i < log_files.size(); ++i)
        {
            if (slot_valid[i])
            {
                results.push_back(std::move(result_slots[i]));
            }
        }

        // Check for shutdown or critical errors
        if (g_shutdown_requested.load())
        {
            std::cerr << "Processing interrupted by shutdown signal." << std::endl;
            std::cerr << "Processed " << completed_files.load() << "/" << log_files.size()
                      << " files before interruption." << std::endl;
        }

        if (results.empty())
        {
            std::cerr << "No valid results were extracted." << std::endl;

            // Report errors
            auto errors = context.error_collector->get_errors();
            if (!errors.empty())
            {
                std::cerr << "\nErrors encountered:" << std::endl;
                for (const auto& error : errors)
                {
                    std::cerr << "  " << error << std::endl;
                }
            }
            return;
        }

        // Sort results
        std::sort(results.begin(), results.end(), [column](const Result& a, const Result& b) {
            return compareResults(a, b, column);
        });

        // Prepare header information
        std::ostringstream params;


        // Standard header from Metadata module
        params << Metadata::header();

        if (use_input_temp)
        {
            params << "Using specified temperature for all files: " << std::fixed << std::setprecision(3) << temp
                   << " K\n";
        }
        else
        {
            params << "Temperature read per-file from output logs (representative default: " << std::fixed
                   << std::setprecision(3) << temp << " K); use -t <T> to apply a single temperature to all files\n";
        }

        params << "The concentration for phase correction: " << C / 1000.0 << " M or " << C << " mol/m3\n";
        double representative_GphaseCorr = R * temp * std::log(C * R * temp / Po) * 0.0003808798033989866 / 1000;
        params << "Representative Gibbs free correction for phase changing at " << std::fixed << std::setprecision(3)
               << temp << " K: " << std::fixed << std::setprecision(6) << representative_GphaseCorr << " au\n";
        if (use_input_temp || use_input_pressure || use_input_concentration)
        {
            params << "Low-frequency vibrational treatment: " << low_vib_method << "\n";
            params << "Quasi-RRHO crossover frequency (ravib): " << std::fixed << std::setprecision(1) << ravib << " cm-1\n";
        }
        params << "Using " << num_threads << " threads for processing.\n";
        params << "Successfully processed " << results.size() << "/" << log_files.size() << " files.\n";

        // Add resource usage info
        params << "Peak memory usage: " << formatMemorySize(context.memory_monitor->get_peak_usage()) << "\n";

        // Add warnings and errors
        std::vector<std::string> all_warnings        = warnings;
        auto                     processing_warnings = context.error_collector->get_warnings();
        all_warnings.insert(all_warnings.end(), processing_warnings.begin(), processing_warnings.end());

        auto processing_errors = context.error_collector->get_errors();

        if (!all_warnings.empty() || !processing_errors.empty())
        {
            params << "\n-------------------------------------------------------------\n";

            if (!all_warnings.empty())
            {
                params << "Warnings:\n";
                for (const auto& warning : all_warnings)
                {
                    params << "- " << warning << "\n";
                }
            }

            if (!processing_errors.empty())
            {
                params << "Errors:\n";
                for (const auto& error : processing_errors)
                {
                    params << "- " << error << "\n";
                }
            }

            params << "-------------------------------------------------------------\n";
        }

        // Generate output
        std::ostringstream output_stream;

        if (format == "text")
        {
            // Dynamic column widths like extract-au: Output + 1, all other columns + 3
            // (min 3-space gap between numeric columns). Formatting here must match
            // the row printing below (%.6f, %.2f, raw strings, int).
            static const char* headers[10] = {"Output", "ETG kJ/mol", "Low FC",     "ETG a.u",
                                              "Nuclear E au", "SCFE",      "ZPE ",       "Status",
                                              "PCorr",        "Round"};
            size_t widths[10];
            for (int i = 0; i < 10; ++i)
            {
                widths[i] = std::string(headers[i]).size();
            }
            char num_buf[64];
            for (const auto& result : results)
            {
                widths[0] = std::max(widths[0], result.file_name.size());
                int len   = std::snprintf(num_buf, sizeof(num_buf), "%.6f", result.etgkj);
                if (len > 0) widths[1] = std::max(widths[1], static_cast<size_t>(len));
                len = std::snprintf(num_buf, sizeof(num_buf), "%.2f", result.lf);
                if (len > 0) widths[2] = std::max(widths[2], static_cast<size_t>(len));
                len = std::snprintf(num_buf, sizeof(num_buf), "%.6f", result.GibbsFreeHartree);
                if (len > 0) widths[3] = std::max(widths[3], static_cast<size_t>(len));
                len = std::snprintf(num_buf, sizeof(num_buf), "%.6f", result.nucleare);
                if (len > 0) widths[4] = std::max(widths[4], static_cast<size_t>(len));
                len = std::snprintf(num_buf, sizeof(num_buf), "%.6f", result.scf);
                if (len > 0) widths[5] = std::max(widths[5], static_cast<size_t>(len));
                len = std::snprintf(num_buf, sizeof(num_buf), "%.6f", result.zpe);
                if (len > 0) widths[6] = std::max(widths[6], static_cast<size_t>(len));
                widths[7] = std::max(widths[7], result.status.size());
                widths[8] = std::max(widths[8], result.phaseCorr.size());
                len = std::snprintf(num_buf, sizeof(num_buf), "%d", result.copyright_count);
                if (len > 0) widths[9] = std::max(widths[9], static_cast<size_t>(len));
            }
            int w[10];
            w[0] = static_cast<int>(widths[0] + 1);
            for (int i = 1; i < 10; ++i)
            {
                w[i] = static_cast<int>(widths[i] + 3);
            }

            // Text format output
            std::ostringstream header;
            header << std::setw(w[0]) << std::left << "Output" << std::setw(w[1]) << std::right << "ETG kJ/mol"
                   << std::setw(w[2]) << std::right << "Low FC" << std::setw(w[3]) << std::right << "ETG a.u"
                   << std::setw(w[4]) << std::right << "Nuclear E au" << std::setw(w[5]) << std::right << "SCFE"
                   << std::setw(w[6]) << std::right << "ZPE " << std::setw(w[7]) << std::right << "Status"
                   << std::setw(w[8]) << std::right << "PCorr" << std::setw(w[9]) << std::right << "Round" << "\n";

            std::ostringstream separator;
            separator << std::setw(w[0]) << std::left << std::string(widths[0] + 1, '-') << std::setw(w[1])
                      << std::right << std::string(widths[1] + 3, '-') << std::setw(w[2]) << std::right
                      << std::string(widths[2] + 3, '-') << std::setw(w[3]) << std::right
                      << std::string(widths[3] + 3, '-') << std::setw(w[4]) << std::right
                      << std::string(widths[4] + 3, '-') << std::setw(w[5]) << std::right
                      << std::string(widths[5] + 3, '-') << std::setw(w[6]) << std::right
                      << std::string(widths[6] + 3, '-') << std::setw(w[7]) << std::right
                      << std::string(widths[7] + 3, '-') << std::setw(w[8]) << std::right
                      << std::string(widths[8] + 3, '-') << std::setw(w[9]) << std::right
                      << std::string(widths[9] + 3, '-') << "\n";

            for (const auto& result : results)
            {
                output_stream << std::setw(w[0]) << std::left << result.file_name << std::setw(w[1]) << std::right
                              << std::fixed << std::setprecision(6) << result.etgkj << std::setw(w[2]) << std::right
                              << std::fixed << std::setprecision(2) << result.lf << std::setw(w[3]) << std::right
                              << std::fixed << std::setprecision(6) << result.GibbsFreeHartree << std::setw(w[4])
                              << std::right << std::fixed << std::setprecision(6) << result.nucleare << std::setw(w[5])
                              << std::right << std::fixed << std::setprecision(6) << result.scf << std::setw(w[6])
                              << std::right << std::fixed << std::setprecision(6) << result.zpe << std::setw(w[7])
                              << std::right << result.status << std::setw(w[8]) << std::right << result.phaseCorr
                              << std::setw(w[9]) << std::right << result.copyright_count << "\n";
            }

            output_file << params.str() << header.str() << separator.str() << output_stream.str();
            if (!quiet)
            {
                std::cout << params.str() << header.str() << separator.str() << output_stream.str();
            }
        }
        else if (format == "csv")
        {
            // CSV format output
            output_stream << "Output,ETG kJ/mol,Low FC,ETG a.u,Nuclear E au,SCFE,ZPE,Status,PCorr,Round\n";
            for (const auto& result : results)
            {
                output_stream << "\"" << result.file_name << "\"," << std::fixed << std::setprecision(6) << result.etgkj
                              << "," << std::fixed << std::setprecision(2) << result.lf << "," << std::fixed
                              << std::setprecision(6) << result.GibbsFreeHartree << "," << std::fixed
                              << std::setprecision(6) << result.nucleare << "," << std::fixed << std::setprecision(6)
                              << result.scf << "," << std::fixed << std::setprecision(6) << result.zpe << ","
                              << result.status << "," << result.phaseCorr << "," << result.copyright_count << "\n";
            }

            output_file << params.str() << output_stream.str();
            if (!quiet)
            {
                std::cout << params.str() << output_stream.str();
            }
        }
        else
        {
            throw std::runtime_error("Invalid format '" + format + "'. Supported formats: 'text', 'csv'.");
        }

        output_file.close();

        // Final summary
        auto                          end_time = std::chrono::high_resolution_clock::now();
        std::chrono::duration<double> duration = end_time - start_time;

        if (!quiet)
        {
            std::cout << "\nResults written to " << output_filename << std::endl;
            std::cout << "Total execution time: " << std::fixed << std::setprecision(3) << duration.count()
                      << " seconds" << std::endl;

            // Final resource usage
            printResourceUsage(context, false);
        }
        else
        {
            std::cout << "Processed " << results.size() << "/" << log_files.size() << " files. Results written to "
                      << output_filename << " (execution time: " << std::fixed << std::setprecision(1)
                      << duration.count() << "s)" << std::endl;
        }
    }
    catch (const std::exception& e)
    {
        std::cerr << "Fatal error in processAndOutputResults: " << e.what() << std::endl;
        throw;
    }
    catch (...)
    {
        std::cerr << "Unknown fatal error in processAndOutputResults" << std::endl;
        throw;
    }
}
