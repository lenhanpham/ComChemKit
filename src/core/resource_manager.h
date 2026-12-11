/**
 * @file resource_manager.h
 * @brief Core runtime resource management, monitoring, and job-aware scaling for ComChemKit
 * @author Le Nhan Pham
 * @date 2026
 *
 * Centralizes shared runtime resource primitives used across all ComChemKit
 * computational modules (extraction, high_level, job_management, input_gen,
 * rmsd, marcus, ivcoord, thermo):
 * - MemoryMonitor             — Thread-safe atomic memory usage tracking and limiting
 * - FileHandleManager         — RAII semaphore/CV file handle pool (FileGuard)
 * - ThreadSafeErrorCollector  — Synchronized error & warning collection across worker threads
 * - ProcessingContext         — Shared execution context bundling resource managers and parameters
 * - calculateSafeThreadCount() / calculateSafeMemoryLimit() — HPC job-aware resource scaling
 * - formatMemorySize(), printResourceUsage(), printJobResourceInfo(), printExecutionTime()
 */

#ifndef CORE_RESOURCE_MANAGER_H
#define CORE_RESOURCE_MANAGER_H

#include "core/job_scheduler.h"
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#if __cpp_lib_semaphore >= 201907L
    #include <semaphore>
#endif

/**
 * @defgroup SafetyLimits Resource Safety Limits
 * @brief Constants defining safe operating limits for resource usage
 * @{
 */
inline constexpr size_t DEFAULT_MEMORY_MB        = 4096;   ///< Default memory limit: 4 GB
inline constexpr size_t MIN_MEMORY_MB            = 1024;   ///< Minimum safe memory limit: 1 GB
inline constexpr size_t MAX_MEMORY_MB            = 32768;  ///< Maximum memory limit: 32 GB
inline constexpr size_t MAX_FILE_HANDLES         = 20;     ///< Maximum concurrent file operations
inline constexpr size_t DEFAULT_MAX_FILE_SIZE_MB = 500;    ///< Default maximum individual file size: 500 MB
/** @} */

/**
 * @class MemoryMonitor
 * @brief Thread-safe memory usage tracking and limiting system
 */
class MemoryMonitor
{
private:
    std::atomic<size_t> current_usage_bytes{0};
    std::atomic<size_t> peak_usage_bytes{0};
    size_t              max_bytes;

public:
    /**
     * @brief Constructor with memory limit specification
     * @param max_memory_mb Maximum memory usage limit in megabytes
     */
    explicit MemoryMonitor(size_t max_memory_mb = DEFAULT_MEMORY_MB);

    /**
     * @brief Check if a memory allocation would stay within the configured limit
     * @param bytes Number of bytes to potentially allocate
     * @return true if allocation is within limit, false otherwise
     */
    bool can_allocate(size_t bytes);

    /**
     * @brief Record memory allocation and update peak usage atomically
     * @param bytes Number of bytes allocated
     */
    void add_usage(size_t bytes);

    /**
     * @brief Record memory deallocation atomically
     * @param bytes Number of bytes freed
     */
    void remove_usage(size_t bytes);

    /**
     * @brief Get current tracked memory usage in bytes
     */
    size_t get_current_usage() const;

    /**
     * @brief Get peak tracked memory usage in bytes since monitor creation
     */
    size_t get_peak_usage() const;

    /**
     * @brief Get configured maximum memory limit in bytes
     */
    size_t get_max_usage() const;

    /**
     * @brief Update memory limit during runtime
     * @param max_memory_mb New memory limit in megabytes
     */
    void set_memory_limit(size_t max_memory_mb);

    /**
     * @brief Detect total system physical memory in megabytes
     */
    static size_t get_system_memory_mb();

    /**
     * @brief Calculate optimal memory limit in MB for given thread count
     * @param thread_count Number of worker threads
     * @param system_memory_mb Total system memory in MB (0 = auto-detect)
     */
    static size_t calculate_optimal_memory_limit(unsigned int thread_count, size_t system_memory_mb = 0);
};

/**
 * @class FileHandleManager
 * @brief Thread-safe RAII file handle limiter preventing file descriptor exhaustion
 */
class FileHandleManager
{
private:
#if __cpp_lib_semaphore >= 201907L
    std::counting_semaphore<MAX_FILE_HANDLES> semaphore{MAX_FILE_HANDLES};
#else
    mutable std::mutex              mutex_;
    mutable std::condition_variable cv_;
    std::atomic<int>                available_handles{MAX_FILE_HANDLES};
#endif

public:
    /**
     * @class FileGuard
     * @brief Move-only RAII guard for automatic file handle acquisition and release
     */
    class FileGuard
    {
    private:
        FileHandleManager* manager;
        bool               acquired;

    public:
        explicit FileGuard(FileHandleManager* mgr);
        ~FileGuard();

        FileGuard(const FileGuard&)            = delete;
        FileGuard& operator=(const FileGuard&) = delete;

        FileGuard(FileGuard&& other) noexcept;
        FileGuard& operator=(FileGuard&& other) noexcept;

        bool is_acquired() const
        {
            return acquired;
        }
    };

    /**
     * @brief Acquire an RAII FileGuard (blocks until a handle slot is available)
     */
    FileGuard acquire();

    /**
     * @brief Manually release a file handle slot back to the pool
     */
    void release();
};

/**
 * @class ThreadSafeErrorCollector
 * @brief Thread-safe collector for error and warning messages across worker threads
 */
class ThreadSafeErrorCollector
{
private:
    mutable std::mutex       error_mutex;
    std::vector<std::string> errors;
    std::vector<std::string> warnings;

public:
    void                     add_error(const std::string& error);
    void                     add_warning(const std::string& warning);
    std::vector<std::string> get_errors() const;
    std::vector<std::string> get_warnings() const;
    bool                     has_errors() const;
    void                     clear();
};

/**
 * @struct ProcessingContext
 * @brief Shared execution context coordinating memory, file handles, errors, and job parameters
 */
struct ProcessingContext
{
    std::shared_ptr<MemoryMonitor>            memory_monitor;
    std::shared_ptr<FileHandleManager>        file_manager;
    std::shared_ptr<ThreadSafeErrorCollector> error_collector;
    double                                    base_temp;
    double                                    base_pressure;
    int                                       concentration;
    bool                                      use_input_temp;
    bool                                      use_input_pressure;
    bool                                      use_input_concentration = false;
    std::string                               extension;
    unsigned int                              requested_threads;
    size_t                                    max_file_size_mb;
    JobResources                              job_resources;
    std::string                               low_vib_method = "grimme";
    double                                    ravib          = 100.0;

    ProcessingContext(double              temp         = 298.15,
                      double              pressure     = 1.0,
                      int                 C            = 1000,
                      bool                use_temp     = false,
                      bool                use_pressure = false,
                      unsigned int        thread_count = 1,
                      const std::string&  ext          = ".log",
                      size_t              max_file_mb  = DEFAULT_MAX_FILE_SIZE_MB,
                      const JobResources& job_res      = JobResources{})
        : memory_monitor(std::make_shared<MemoryMonitor>(MemoryMonitor::calculate_optimal_memory_limit(thread_count))),
          file_manager(std::make_shared<FileHandleManager>()),
          error_collector(std::make_shared<ThreadSafeErrorCollector>()),
          base_temp(temp),
          base_pressure(pressure),
          concentration(C),
          use_input_temp(use_temp),
          use_input_pressure(use_pressure),
          extension(ext),
          requested_threads(thread_count),
          max_file_size_mb(max_file_mb),
          job_resources(job_res)
    {}
};

/**
 * @brief Format a byte count into a human-readable string (B, KB, MB, GB)
 */
std::string formatMemorySize(size_t bytes);

/**
 * @brief Print current, peak, and maximum memory usage from a ProcessingContext
 */
void printResourceUsage(const ProcessingContext& context, bool quiet = false);

/**
 * @brief Print detected HPC job scheduler resource allocation information
 */
void printJobResourceInfo(const JobResources& job_resources, bool quiet = false);

/**
 * @brief Print standardized execution time line ("Total execution time: X.XXX seconds")
 */
void printExecutionTime(double execution_time_seconds, bool quiet = false);

/**
 * @brief Calculate safe thread count respecting user request, HPC scheduler limits, and file count
 */
unsigned int
calculateSafeThreadCount(unsigned int requested_threads, unsigned int file_count, const JobResources& job_resources);

/**
 * @brief Calculate safe memory limit in MB respecting user request, thread count, and HPC scheduler limits
 */
size_t
calculateSafeMemoryLimit(size_t requested_memory_mb, unsigned int thread_count, const JobResources& job_resources);

#endif  // CORE_RESOURCE_MANAGER_H
