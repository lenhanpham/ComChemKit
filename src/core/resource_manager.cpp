/**
 * @file resource_manager.cpp
 * @brief Implementation of core runtime resource management, monitoring, and job-aware scaling
 * @author Le Nhan Pham
 * @date 2026
 */

#include "core/resource_manager.h"
#include <algorithm>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <thread>

#ifdef _WIN32
    #define NOMINMAX
    #include <windows.h>
#else
    #include <unistd.h>
    #if defined(__linux__) && defined(__GLIBC__)
        #include <sys/sysinfo.h>
    #endif
#endif

// MemoryMonitor implementation
MemoryMonitor::MemoryMonitor(size_t max_memory_mb) : max_bytes(max_memory_mb * 1024 * 1024) {}

bool MemoryMonitor::can_allocate(size_t bytes)
{
    return (current_usage_bytes.load() + bytes) < max_bytes;
}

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

void MemoryMonitor::remove_usage(size_t bytes)
{
    current_usage_bytes.fetch_sub(bytes);
}

size_t MemoryMonitor::get_current_usage() const
{
    return current_usage_bytes.load();
}

size_t MemoryMonitor::get_peak_usage() const
{
    return peak_usage_bytes.load();
}

size_t MemoryMonitor::get_max_usage() const
{
    return max_bytes;
}

void MemoryMonitor::set_memory_limit(size_t max_memory_mb)
{
    max_bytes = max_memory_mb * 1024 * 1024;
}

size_t MemoryMonitor::get_system_memory_mb()
{
#ifdef _WIN32
    MEMORYSTATUSEX memInfo;
    memInfo.dwLength = sizeof(MEMORYSTATUSEX);
    if (GlobalMemoryStatusEx(&memInfo))
    {
        return static_cast<size_t>(memInfo.ullTotalPhys / (1024 * 1024));
    }
    return DEFAULT_MEMORY_MB;
#else
    long pages     = sysconf(_SC_PHYS_PAGES);
    long page_size = sysconf(_SC_PAGE_SIZE);
    if (pages > 0 && page_size > 0)
    {
        return static_cast<size_t>((pages * page_size) / (1024 * 1024));
    }

    #if defined(__linux__) && defined(__GLIBC__)
    struct sysinfo si;
    if (sysinfo(&si) == 0)
    {
        return static_cast<size_t>((si.totalram * si.mem_unit) / (1024 * 1024));
    }
    #endif

    return DEFAULT_MEMORY_MB;
#endif
}

size_t MemoryMonitor::calculate_optimal_memory_limit(unsigned int thread_count, size_t system_memory_mb)
{
    if (system_memory_mb == 0)
    {
        system_memory_mb = get_system_memory_mb();
    }

    double memory_percentage = 0.5;
    if (thread_count <= 4)
    {
        memory_percentage = 0.3;
    }
    else if (thread_count <= 8)
    {
        memory_percentage = 0.4;
    }
    else if (thread_count <= 16)
    {
        memory_percentage = 0.5;
    }
    else
    {
        memory_percentage = 0.6;
    }

    bool is_cluster = (std::getenv("SLURM_JOB_ID") != nullptr || std::getenv("PBS_JOBID") != nullptr ||
                       std::getenv("SGE_JOB_ID") != nullptr || std::getenv("LSB_JOBID") != nullptr);
    if (is_cluster)
    {
        memory_percentage *= 0.7;
    }

    size_t calculated_memory = static_cast<size_t>(system_memory_mb * memory_percentage);
    calculated_memory        = std::max(calculated_memory, MIN_MEMORY_MB);
    calculated_memory        = std::min(calculated_memory, MAX_MEMORY_MB);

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

// Formatting and reporting functions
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

void printResourceUsage(const ProcessingContext& context, bool quiet)
{
    if (quiet || !context.memory_monitor)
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

void printExecutionTime(double execution_time_seconds, bool quiet)
{
    if (quiet)
        return;

    std::cout << "Total execution time: " << std::fixed << std::setprecision(3) << execution_time_seconds
              << " seconds" << std::endl;
}

unsigned int
calculateSafeThreadCount(unsigned int requested_threads, unsigned int file_count, const JobResources& job_resources)
{
    unsigned int hardware_cores = std::thread::hardware_concurrency();
    if (hardware_cores == 0)
        hardware_cores = 4;

    unsigned int max_safe_threads = requested_threads;

    bool has_job_limits = (job_resources.scheduler_type != SchedulerType::NONE && job_resources.has_cpu_limit);
    if (!has_job_limits)
    {
        unsigned int reasonable_limit;
        if (hardware_cores >= 32)
        {
            reasonable_limit = std::min(hardware_cores / 2, 32u);
        }
        else if (hardware_cores >= 16)
        {
            reasonable_limit = std::min(hardware_cores / 2, 16u);
        }
        else
        {
            reasonable_limit = std::min(hardware_cores, 8u);
        }

        if (requested_threads > reasonable_limit)
        {
            max_safe_threads = reasonable_limit;
        }
    }

    if (job_resources.has_cpu_limit && job_resources.allocated_cpus > 0)
    {
        max_safe_threads = std::min(max_safe_threads, job_resources.allocated_cpus);
    }

    max_safe_threads = std::min(max_safe_threads, file_count);

    return std::max(1u, max_safe_threads);
}

size_t
calculateSafeMemoryLimit(size_t requested_memory_mb, unsigned int thread_count, const JobResources& job_resources)
{
    size_t calculated_memory = requested_memory_mb;

    if (requested_memory_mb == 0)
    {
        calculated_memory = MemoryMonitor::calculate_optimal_memory_limit(thread_count);
    }

    if (job_resources.has_memory_limit && job_resources.allocated_memory_mb > 0)
    {
        size_t job_memory_with_overhead = job_resources.allocated_memory_mb * 95 / 100;
        calculated_memory               = std::min(calculated_memory, job_memory_with_overhead);
    }

    calculated_memory = std::max(calculated_memory, MIN_MEMORY_MB);
    calculated_memory = std::min(calculated_memory, MAX_MEMORY_MB);

    return calculated_memory;
}
