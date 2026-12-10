#include "job_management/job_checker.h"
#include "utilities/config_manager.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <string_view>
#include <thread>

// JobChecker Implementation
JobChecker::JobChecker(std::shared_ptr<ProcessingContext> ctx, bool quiet, bool show_details)
    : context(ctx), quiet_mode(quiet), show_error_details(show_details) {}

CheckSummary JobChecker::check_completed_jobs(const std::vector<std::string>& log_files,
                                             const std::string& target_dir_suffix) {
    CheckSummary summary;
    summary.total_files = log_files.size();

    auto start_time = std::chrono::high_resolution_clock::now();

    // Create target directory (current_dir-suffix)
    std::string target_dir = get_current_directory_name() + "-" + target_dir_suffix;
    if (!create_target_directory(target_dir)) {
        summary.errors.push_back("Failed to create target directory: " + target_dir);
        return summary;
    }

    if (!quiet_mode) {
        std::cout << "Found " << log_files.size() << " " << context->extension << " files" << std::endl;
        std::cout << "Checking for completed jobs..." << std::endl;
    }

    // Thread-safe containers
    std::vector<JobCheckResult> completed_jobs;
    std::mutex results_mutex;
    std::atomic<size_t> file_index{0};
    std::atomic<size_t> processed_count{0};

    // Calculate safe thread count
    unsigned int num_threads = calculateSafeThreadCount(context->requested_threads,
                                                       log_files.size(),
                                                       context->job_resources);

    if (!quiet_mode) {
        std::cout << "Using " << num_threads << " threads" << std::endl;
    }

    // Process files in parallel
    std::vector<std::thread> threads;
    threads.reserve(num_threads);
    for (unsigned int i = 0; i < num_threads; ++i) {
        threads.emplace_back([&]() {
            size_t index;
            while ((index = file_index.fetch_add(1, std::memory_order_relaxed)) < log_files.size()) {
                if (g_shutdown_requested.load(std::memory_order_relaxed)) break;

                try {
                    auto file_guard = context->file_manager->acquire();
                    if (!file_guard.is_acquired()) continue;

                    // Fast tail-only completion check (never loads full file on running jobs)
                    JobCheckResult result = check_completed_directly(log_files[index]);

                    if (result.status == JobStatus::COMPLETED) {
                        std::lock_guard<std::mutex> lock(results_mutex);
                        completed_jobs.push_back(std::move(result));
                    }

                    size_t current = processed_count.fetch_add(1, std::memory_order_relaxed) + 1;
                    if (!quiet_mode && current % 50 == 0) {
                        report_progress(current, summary.total_files, "checking");
                    }

                } catch (const std::exception& e) {
                    std::lock_guard<std::mutex> lock(results_mutex);
                    summary.errors.push_back("Error checking " + log_files[index] + ": " + e.what());
                }
            }
        });
    }

    // Wait for completion
    for (auto& thread : threads) {
        thread.join();
    }

    summary.processed_files = processed_count.load();
    summary.matched_files = completed_jobs.size();

    if (!quiet_mode && summary.processed_files > 0) {
        report_progress(summary.processed_files, summary.total_files, "checking");
        std::cout << std::endl;
    }

    // Move completed jobs
    if (!completed_jobs.empty()) {
        if (!quiet_mode) {
            std::cout << "Found " << completed_jobs.size() << " completed jobs" << std::endl;
            std::cout << "Moving files to " << target_dir << "/" << std::endl;
        }

        for (const auto& job : completed_jobs) {
            if (move_job_files(job, target_dir)) {
                summary.moved_files++;
                if (!quiet_mode) {
                    std::cout << job.filename << " done" << std::endl;
                }
            } else {
                summary.failed_moves++;
            }
        }
    } else if (!quiet_mode) {
        std::cout << "No completed jobs found" << std::endl;
    }

    auto end_time = std::chrono::high_resolution_clock::now();
    summary.execution_time = std::chrono::duration<double>(end_time - start_time).count();

    return summary;
}

CheckSummary JobChecker::check_error_jobs(const std::vector<std::string>& log_files,
                                         const std::string& target_dir) {
    CheckSummary summary;
    summary.total_files = log_files.size();

    auto start_time = std::chrono::high_resolution_clock::now();

    // Create target directory
    if (!create_target_directory(target_dir)) {
        summary.errors.push_back("Failed to create target directory: " + target_dir);
        return summary;
    }

    if (!quiet_mode) {
        std::cout << "Found " << log_files.size() << " " << context->extension << " files" << std::endl;
        std::cout << "Checking for error jobs..." << std::endl;
    }

    // Thread-safe containers
    std::vector<JobCheckResult> error_jobs;
    std::mutex results_mutex;
    std::atomic<size_t> file_index{0};
    std::atomic<size_t> processed_count{0};

    // Calculate safe thread count
    unsigned int num_threads = calculateSafeThreadCount(context->requested_threads,
                                                       log_files.size(),
                                                       context->job_resources);

    if (!quiet_mode) {
        std::cout << "Using " << num_threads << " threads" << std::endl;
    }

    // Process files in parallel
    std::vector<std::thread> threads;
    threads.reserve(num_threads);
    for (unsigned int i = 0; i < num_threads; ++i) {
        threads.emplace_back([&]() {
            size_t index;
            while ((index = file_index.fetch_add(1, std::memory_order_relaxed)) < log_files.size()) {
                if (g_shutdown_requested.load(std::memory_order_relaxed)) break;

                try {
                    auto file_guard = context->file_manager->acquire();
                    if (!file_guard.is_acquired()) continue;

                    // Use direct error checking (independent of job status)
                    JobCheckResult result = check_error_directly(log_files[index]);

                    if (result.status == JobStatus::ERROR) {
                        std::lock_guard<std::mutex> lock(results_mutex);
                        error_jobs.push_back(std::move(result));
                    }

                    size_t current = processed_count.fetch_add(1, std::memory_order_relaxed) + 1;
                    if (!quiet_mode && current % 50 == 0) {
                        report_progress(current, summary.total_files, "checking");
                    }

                } catch (const std::exception& e) {
                    std::lock_guard<std::mutex> lock(results_mutex);
                    summary.errors.push_back("Error checking " + log_files[index] + ": " + e.what());
                }
            }
        });
    }

    // Wait for completion
    for (auto& thread : threads) {
        thread.join();
    }

    summary.processed_files = processed_count.load();
    summary.matched_files = error_jobs.size();

    if (!quiet_mode && summary.processed_files > 0) {
        report_progress(summary.processed_files, summary.total_files, "checking");
        std::cout << std::endl;
    }

    // Move error jobs
    if (!error_jobs.empty()) {
        if (!quiet_mode) {
            std::cout << "Found " << error_jobs.size() << " error jobs" << std::endl;
            std::cout << "Moving files to " << target_dir << "/" << std::endl;
        }

        for (const auto& job : error_jobs) {
            if (move_job_files(job, target_dir)) {
                summary.moved_files++;
                if (!quiet_mode || show_error_details) {
                    std::cout << job.filename << ": " << job.error_message << std::endl;
                }
            } else {
                summary.failed_moves++;
            }
        }
    } else if (!quiet_mode) {
        std::cout << "No error jobs found" << std::endl;
    }

    auto end_time = std::chrono::high_resolution_clock::now();
    summary.execution_time = std::chrono::duration<double>(end_time - start_time).count();

    return summary;
}

CheckSummary JobChecker::check_pcm_failures(const std::vector<std::string>& log_files,
                                           const std::string& target_dir) {
    CheckSummary summary;
    summary.total_files = log_files.size();

    auto start_time = std::chrono::high_resolution_clock::now();

    // Create target directory
    if (!create_target_directory(target_dir)) {
        summary.errors.push_back("Failed to create target directory: " + target_dir);
        return summary;
    }

    if (!quiet_mode) {
        std::cout << "Found " << log_files.size() << " " << context->extension << " files" << std::endl;
        std::cout << "Checking for PCM convergence failures..." << std::endl;
    }

    // Thread-safe containers
    std::vector<JobCheckResult> pcm_failed_jobs;
    std::mutex results_mutex;
    std::atomic<size_t> file_index{0};
    std::atomic<size_t> processed_count{0};

    // Calculate safe thread count
    unsigned int num_threads = calculateSafeThreadCount(context->requested_threads,
                                                       log_files.size(),
                                                       context->job_resources);

    if (!quiet_mode) {
        std::cout << "Using " << num_threads << " threads" << std::endl;
    }

    // Process files in parallel
    std::vector<std::thread> threads;
    threads.reserve(num_threads);
    for (unsigned int i = 0; i < num_threads; ++i) {
        threads.emplace_back([&]() {
            size_t index;
            while ((index = file_index.fetch_add(1, std::memory_order_relaxed)) < log_files.size()) {
                if (g_shutdown_requested.load(std::memory_order_relaxed)) break;

                try {
                    auto file_guard = context->file_manager->acquire();
                    if (!file_guard.is_acquired()) continue;

                    // Use direct PCM checking (independent of job status)
                    JobCheckResult result = check_pcm_directly(log_files[index]);

                    if (result.status == JobStatus::PCM_FAILED) {
                        std::lock_guard<std::mutex> lock(results_mutex);
                        pcm_failed_jobs.push_back(std::move(result));
                    }

                    size_t current = processed_count.fetch_add(1, std::memory_order_relaxed) + 1;
                    if (!quiet_mode && current % 50 == 0) {
                        report_progress(current, summary.total_files, "checking");
                    }

                } catch (const std::exception& e) {
                    std::lock_guard<std::mutex> lock(results_mutex);
                    summary.errors.push_back("Error checking " + log_files[index] + ": " + e.what());
                }
            }
        });
    }

    // Wait for completion
    for (auto& thread : threads) {
        thread.join();
    }

    summary.processed_files = processed_count.load();
    summary.matched_files = pcm_failed_jobs.size();

    if (!quiet_mode && summary.processed_files > 0) {
        report_progress(summary.processed_files, summary.total_files, "checking");
        std::cout << std::endl;
    }

    // Move PCM failed jobs
    if (!pcm_failed_jobs.empty()) {
        if (!quiet_mode) {
            std::cout << "Found " << pcm_failed_jobs.size() << " PCM failed jobs" << std::endl;
            std::cout << "Moving files to " << target_dir << "/" << std::endl;
        }

        for (const auto& job : pcm_failed_jobs) {
            if (move_job_files(job, target_dir)) {
                summary.moved_files++;
                if (!quiet_mode) {
                    std::cout << job.filename << " " << job.error_message << std::endl;
                    std::cout << job.filename << " moved to " << target_dir << std::endl;
                }
            } else {
                summary.failed_moves++;
            }
        }
    } else if (!quiet_mode) {
        std::cout << "No PCM failed jobs found" << std::endl;
    }

    auto end_time = std::chrono::high_resolution_clock::now();
    summary.execution_time = std::chrono::duration<double>(end_time - start_time).count();

    return summary;
}

CheckSummary JobChecker::check_all_job_types(const std::vector<std::string>& log_files) {
    // Use optimized version for better performance
    return check_all_job_types_optimized(log_files);
}

CheckSummary JobChecker::check_all_job_types_optimized(const std::vector<std::string>& log_files) {
    CheckSummary total_summary;
    total_summary.total_files = log_files.size();

    auto start_time = std::chrono::high_resolution_clock::now();

    if (!quiet_mode) {
        std::cout << "Running optimized all job checks..." << std::endl;
        std::cout << "Found " << log_files.size() << " " << context->extension << " files" << std::endl;
    }

    // Create target directories
    std::string done_dir = get_current_directory_name() + "-done";
    std::string error_dir = "errorJobs";
    std::string pcm_dir = "PCMMkU";

    bool dirs_ok = create_target_directory(done_dir) &&
                   create_target_directory(error_dir) &&
                   create_target_directory(pcm_dir);

    if (!dirs_ok) {
        total_summary.errors.push_back("Failed to create one or more target directories");
        return total_summary;
    }

    // Thread-safe containers for classified jobs
    std::vector<JobCheckResult> completed_jobs;
    std::vector<JobCheckResult> error_jobs;
    std::vector<JobCheckResult> pcm_failed_jobs;
    std::mutex results_mutex;
    std::atomic<size_t> file_index{0};
    std::atomic<size_t> processed_count{0};

    // Calculate safe thread count
    unsigned int num_threads = calculateSafeThreadCount(context->requested_threads,
                                                       log_files.size(),
                                                       context->job_resources);

    if (!quiet_mode) {
        std::cout << "Using " << num_threads << " threads for single-pass classification" << std::endl;
    }

    // Process files in parallel with single-pass classification
    std::vector<std::thread> threads;
    for (unsigned int i = 0; i < num_threads; ++i) {
        threads.emplace_back([&]() {
            size_t index;
            while ((index = file_index.fetch_add(1)) < log_files.size()) {
                if (g_shutdown_requested.load()) break;

                try {
                    auto file_guard = context->file_manager->acquire();
                    if (!file_guard.is_acquired()) continue;

                    // Single comprehensive status check with priority-based classification
                    JobCheckResult result = check_job_status(log_files[index]);

                    if (result.status == JobStatus::COMPLETED ||
                        result.status == JobStatus::ERROR ||
                        result.status == JobStatus::PCM_FAILED) {
                        std::lock_guard<std::mutex> lock(results_mutex);

                        // Classify based on priority: completed > error > PCM
                        if (result.status == JobStatus::COMPLETED) {
                            completed_jobs.push_back(std::move(result));
                        } else if (result.status == JobStatus::ERROR) {
                            error_jobs.push_back(std::move(result));
                        } else {
                            pcm_failed_jobs.push_back(std::move(result));
                        }
                    }

                    size_t current = processed_count.fetch_add(1) + 1;

                    // Report progress
                    if (!quiet_mode && current % 50 == 0) {
                        report_progress(current, total_summary.total_files, "classifying");
                    }

                } catch (const std::exception& e) {
                    std::lock_guard<std::mutex> lock(results_mutex);
                    total_summary.errors.push_back("Error checking " + log_files[index] + ": " + e.what());
                }
            }
        });
    }

    // Wait for classification to complete
    for (auto& thread : threads) {
        thread.join();
    }

    total_summary.processed_files = processed_count.load();
    total_summary.matched_files = completed_jobs.size() + error_jobs.size() + pcm_failed_jobs.size();

    if (!quiet_mode && total_summary.processed_files > 0) {
        report_progress(total_summary.processed_files, total_summary.total_files, "classifying");
        std::cout << std::endl;
    }

    // Move files in batches
    if (!quiet_mode) {
        std::cout << "\n=== Classification Results ===" << std::endl;
        std::cout << "Completed jobs found: " << completed_jobs.size() << std::endl;
        std::cout << "Error jobs found: " << error_jobs.size() << std::endl;
        std::cout << "PCM failed jobs found: " << pcm_failed_jobs.size() << std::endl;
    }

    // Move completed jobs
    if (!completed_jobs.empty()) {
        if (!quiet_mode) {
            std::cout << "\nMoving completed jobs to " << done_dir << "/" << std::endl;
        }
        for (const auto& job : completed_jobs) {
            if (move_job_files(job, done_dir)) {
                total_summary.moved_files++;
                if (!quiet_mode) {
                    std::cout << job.filename << " done" << std::endl;
                }
            } else {
                total_summary.failed_moves++;
            }
        }
    }

    // Move error jobs
    if (!error_jobs.empty()) {
        if (!quiet_mode) {
            std::cout << "\nMoving error jobs to " << error_dir << "/" << std::endl;
        }
        for (const auto& job : error_jobs) {
            if (move_job_files(job, error_dir)) {
                total_summary.moved_files++;
                if (!quiet_mode || show_error_details) {
                    std::cout << job.filename << ": " << job.error_message << std::endl;
                }
            } else {
                total_summary.failed_moves++;
            }
        }
    }

    // Move PCM failed jobs
    if (!pcm_failed_jobs.empty()) {
        if (!quiet_mode) {
            std::cout << "\nMoving PCM failed jobs to " << pcm_dir << "/" << std::endl;
        }
        for (const auto& job : pcm_failed_jobs) {
            if (move_job_files(job, pcm_dir)) {
                total_summary.moved_files++;
                if (!quiet_mode) {
                    std::cout << job.filename << " " << job.error_message << std::endl;
                }
            } else {
                total_summary.failed_moves++;
            }
        }
    }

    auto end_time = std::chrono::high_resolution_clock::now();
    total_summary.execution_time = std::chrono::duration<double>(end_time - start_time).count();

    if (!quiet_mode) {
        std::cout << "\n=== Overall Summary ===" << std::endl;
        std::cout << "Completed jobs moved: " << completed_jobs.size() << std::endl;
        std::cout << "Error jobs moved: " << error_jobs.size() << std::endl;
        std::cout << "PCM failed jobs moved: " << pcm_failed_jobs.size() << std::endl;
        std::cout << "Total files processed: " << total_summary.processed_files << std::endl;
        std::cout << "Total files moved: " << total_summary.moved_files << std::endl;
        if (total_summary.failed_moves > 0) {
            std::cout << "Failed moves: " << total_summary.failed_moves << std::endl;
        }
        std::cout << "Total execution time: " << std::fixed << std::setprecision(3)
                  << total_summary.execution_time << " seconds" << std::endl;
    }

    return total_summary;
}

CheckSummary JobChecker::check_imaginary_frequencies(const std::vector<std::string>& log_files,
                                                     const std::string& target_dir_suffix) {
    CheckSummary summary;
    summary.total_files = log_files.size();
    auto start_time = std::chrono::high_resolution_clock::now();


    std::string target_dir = get_current_directory_name() + "-" + target_dir_suffix;
    if (!create_target_directory(target_dir)) {
        summary.errors.push_back("Failed to create target directory: " + target_dir);
        return summary;
    }

    if (!quiet_mode) {
        std::cout << "Found " << log_files.size() << " " << context->extension << " files" << std::endl;
        std::cout << "Checking for imaginary frequencies..." << std::endl;
    }

    std::vector<JobCheckResult> imag_freq_jobs;
    std::mutex results_mutex;
    std::atomic<size_t> file_index{0};
    std::atomic<size_t> processed_count{0};

    unsigned int num_threads = calculateSafeThreadCount(context->requested_threads,
                                                       log_files.size(),
                                                       context->job_resources);
    if (!quiet_mode) {
        std::cout << "Using " << num_threads << " threads" << std::endl;
    }

    std::vector<std::thread> threads;
    threads.reserve(num_threads);
    for (unsigned int i = 0; i < num_threads; ++i) {
        threads.emplace_back([&]() {
            size_t index;
            while ((index = file_index.fetch_add(1, std::memory_order_relaxed)) < log_files.size()) {
                if (g_shutdown_requested.load(std::memory_order_relaxed)) break;

                try {
                    auto file_guard = context->file_manager->acquire();
                    if (!file_guard.is_acquired()) continue;

                    const bool has_imag_freq = has_imaginary_frequency(log_files[index]);

                    if (has_imag_freq) {
                        JobCheckResult result(log_files[index], JobStatus::UNKNOWN);
                        result.related_files = find_related_files(log_files[index]);

                        std::lock_guard<std::mutex> lock(results_mutex);
                        imag_freq_jobs.push_back(std::move(result));
                    }

                    size_t current = processed_count.fetch_add(1, std::memory_order_relaxed) + 1;
                    if (!quiet_mode && current % 50 == 0) {
                        report_progress(current, summary.total_files, "checking");
                    }

                } catch (const std::exception& e) {
                    std::lock_guard<std::mutex> lock(results_mutex);
                    summary.errors.push_back("Error checking " + log_files[index] + ": " + e.what());
                }
            }
        });
    }

    for (auto& thread : threads) {
        thread.join();
    }

    summary.processed_files = processed_count.load();
    summary.matched_files = imag_freq_jobs.size();

    if (!quiet_mode && summary.processed_files > 0) {
        report_progress(summary.processed_files, summary.total_files, "checking");
        std::cout << std::endl;
    }

    if (!imag_freq_jobs.empty()) {
        if (!quiet_mode) {
            std::cout << "Found " << imag_freq_jobs.size() << " jobs with imaginary frequencies" << std::endl;
            std::cout << "Moving files to " << target_dir << "/" << std::endl;
        }

        for (const auto& job : imag_freq_jobs) {
            if (move_job_files(job, target_dir)) {
                summary.moved_files++;
                if (!quiet_mode) {
                    std::cout << job.filename << " moved" << std::endl;
                }
            } else {
                summary.failed_moves++;
            }
        }
    } else if (!quiet_mode) {
        std::cout << "No jobs with imaginary frequencies found" << std::endl;
    }

    auto end_time = std::chrono::high_resolution_clock::now();
    summary.execution_time = std::chrono::duration<double>(end_time - start_time).count();

    return summary;
}


JobCheckResult JobChecker::check_job_status(const std::string& log_file) {
    JobCheckResult result(log_file, JobStatus::UNKNOWN);

    try {
        // Use unified reading with TAIL mode for efficiency
        std::string tail_content = read_file_unified(log_file, FileReadMode::TAIL, 10);

        // Check for normal termination first
        if (check_normal_termination(tail_content)) {
            result.status = JobStatus::COMPLETED;
            result.related_files = find_related_files(log_file);
            return result;
        }

        // Check for error termination first (matches bash script priority)
        std::string error_msg;
        if (check_error_termination(tail_content, error_msg)) {
            result.status = JobStatus::ERROR;
            result.error_message = error_msg;
            result.related_files = find_related_files(log_file);
            return result;
        }

        // Check for PCM failure: check already-read tail first, then stream backward in chunks
        if (check_pcm_failure(tail_content) || file_contains_pattern(log_file, "failed in PCMMkU")) {
            result.status = JobStatus::PCM_FAILED;
            result.error_message = "failed in PCMMkU";
            result.related_files = find_related_files(log_file);
            return result;
        }

        // If none of the above, assume still running
        result.status = JobStatus::RUNNING;

    } catch (const std::exception& e) {
        result.status = JobStatus::UNKNOWN;
        result.error_message = "Failed to read file: " + std::string(e.what());
    }

    return result;
}

bool JobChecker::check_normal_termination(const std::string& content) {
    // Look for "Normal" - matches bash: grep Normal
    return content.find("Normal") != std::string::npos;
}

bool JobChecker::check_error_termination(const std::string& content, std::string& error_msg) {
    // Replicate bash script logic exactly:
    // n=$(tail -10 $file_name|grep "Error" | tail -1)    # Last Error line
    // en=$(tail -10 $file_name|grep "Error on")          # Any "Error on" line
    // if [[ ! -z "$n" && -z "$en" ]]; then              # Has Error AND no "Error on"

    std::string_view view(content);
    std::string_view last_error_line;
    bool has_error_on = false;

    size_t pos = 0;
    while (pos < view.size()) {
        size_t nl = view.find('\n', pos);
        std::string_view line = (nl == std::string_view::npos)
                                    ? view.substr(pos)
                                    : view.substr(pos, nl - pos);

        if (line.find("Error") != std::string_view::npos) {
            last_error_line = line;
            if (show_error_details && !quiet_mode) {
                std::cerr << "DEBUG: Found Error line: " << line << std::endl;
            }
            if (!has_error_on && line.find("Error on") != std::string_view::npos) {
                has_error_on = true;
                if (show_error_details && !quiet_mode) {
                    std::cerr << "DEBUG: Found 'Error on' line: " << line << std::endl;
                }
            }
        }

        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }

    if (last_error_line.empty()) {
        if (show_error_details && !quiet_mode) {
            std::cerr << "DEBUG: No error lines found" << std::endl;
        }
        return false;
    }

    // Apply bash logic: has Error AND no "Error on"
    if (!has_error_on) {
        error_msg.assign(last_error_line.data(), last_error_line.size());
        if (show_error_details && !quiet_mode) {
            std::cerr << "DEBUG: Error detected - Last error: " << last_error_line << std::endl;
        }
        return true;
    }

    if (show_error_details && !quiet_mode) {
        std::cerr << "DEBUG: No error detected - Last error: '" << last_error_line
                  << "', Has 'Error on': true" << std::endl;
    }

    return false;
}

bool JobChecker::check_pcm_failure(const std::string& content) {
    // Look for "failed in PCMMkU" - matches bash: grep "failed in PCMMkU"
    return content.find("failed in PCMMkU") != std::string::npos;
}

// Direct completion checking - tail-only, never falls back to full-file reads
JobCheckResult JobChecker::check_completed_directly(const std::string& log_file) {
    JobCheckResult result(log_file, JobStatus::UNKNOWN);

    try {
        std::string tail_content = read_file_unified(log_file, FileReadMode::TAIL, 10);

        if (check_normal_termination(tail_content)) {
            result.status = JobStatus::COMPLETED;
            result.related_files = find_related_files(log_file);
            return result;
        }

        result.status = JobStatus::RUNNING;
    } catch (const std::exception& e) {
        result.status = JobStatus::UNKNOWN;
        result.error_message = "Failed to read file: " + std::string(e.what());
    }

    return result;
}

// Independent error checking - matches bash script exactly
JobCheckResult JobChecker::check_error_directly(const std::string& log_file) {
    JobCheckResult result(log_file, JobStatus::UNKNOWN);

    try {
        // Use unified reading with TAIL mode for efficiency
        std::string tail_content = read_file_unified(log_file, FileReadMode::TAIL, 10);

        // Check for normal termination first - if found, skip file
        if (check_normal_termination(tail_content)) {
            result.status = JobStatus::COMPLETED;
            return result;
        }

        // Check for error termination using bash script logic
        std::string error_msg;
        if (check_error_termination(tail_content, error_msg)) {
            result.status = JobStatus::ERROR;
            result.error_message = error_msg;
            result.related_files = find_related_files(log_file);

            if (show_error_details && !quiet_mode) {
                std::cerr << "DEBUG ERROR: " << log_file << " -> " << error_msg << std::endl;
            }
            return result;
        }

        // If no error found, assume still running
        result.status = JobStatus::RUNNING;

    } catch (const std::exception& e) {
        result.status = JobStatus::UNKNOWN;
        result.error_message = "Failed to read file: " + std::string(e.what());
    }

    return result;
}

// Independent PCM checking - looks only for PCM failures
JobCheckResult JobChecker::check_pcm_directly(const std::string& log_file) {
    JobCheckResult result(log_file, JobStatus::UNKNOWN);

    try {
        // PCM failures often appear near the end, try tail first with SMART mode
        // This will read tail first, and only read full if pattern might be elsewhere
        std::string content = read_file_unified(log_file, FileReadMode::TAIL, 100);

        //// If not found in tail, check full file
        //if (!check_pcm_failure(content)) {
        //    content = read_file_unified(log_file, FileReadMode::FULL);
        //}

        if (check_pcm_failure(content)) {
            result.status = JobStatus::PCM_FAILED;
            result.error_message = "failed in PCMMkU";
            result.related_files = find_related_files(log_file);

            if (show_error_details && !quiet_mode) {
                std::cerr << "DEBUG PCM: " << log_file << " -> PCM failure detected" << std::endl;
            }
            return result;
        }

        // If no PCM failure found, status remains unknown for this check
        result.status = JobStatus::UNKNOWN;

    } catch (const std::exception& e) {
        result.status = JobStatus::UNKNOWN;
        result.error_message = "Failed to read file: " + std::string(e.what());
    }

    return result;
}

std::string JobChecker::read_file_tail(const std::string& filename, size_t lines) {
    // Delegate to unified function with TAIL mode for backward compatibility
    return read_file_unified(filename, FileReadMode::TAIL, lines);
}

std::string JobChecker::read_file_content(const std::string& filename) {
    // Delegate to unified function with FULL mode for backward compatibility
    return read_file_unified(filename, FileReadMode::FULL);
}

bool JobChecker::file_contains_pattern(const std::string& filename, std::string_view pattern) {
    if (pattern.empty()) return true;

    std::ifstream file(filename, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        throw std::runtime_error("Cannot open file: " + filename);
    }

    const std::streamoff file_size = file.tellg();
    if (file_size <= 0 || static_cast<size_t>(file_size) < pattern.size()) {
        return false;
    }

    constexpr size_t CHUNK_SIZE = 128 * 1024;
    const size_t overlap = pattern.size() - 1;
    thread_local std::vector<char> buffer;
    if (buffer.size() < CHUNK_SIZE + overlap) {
        buffer.resize(CHUNK_SIZE + overlap);
    }

    std::streamoff pos = file_size;
    size_t carry_len = 0;

    while (pos > 0) {
        const std::streamoff read_pos = std::max<std::streamoff>(0, pos - static_cast<std::streamoff>(CHUNK_SIZE));
        const size_t chunk_len = static_cast<size_t>(pos - read_pos);

        // Shift saved head bytes of the previous (later-in-file) chunk right after this chunk
        if (carry_len > 0) {
            std::memmove(buffer.data() + chunk_len, buffer.data(), carry_len);
        }

        file.seekg(read_pos);
        file.read(buffer.data(), static_cast<std::streamsize>(chunk_len));
        const size_t actually_read = static_cast<size_t>(file.gcount());

        std::string_view sv(buffer.data(), actually_read + carry_len);
        if (sv.find(pattern) != std::string_view::npos) {
            return true;
        }

        // Keep the first `overlap` bytes of this chunk at buffer[0..carry_len) for the next earlier chunk
        carry_len = std::min(overlap, actually_read);
        pos = read_pos;
    }

    return false;
}

bool JobChecker::has_imaginary_frequency(const std::string& log_file) {
    std::ifstream file(log_file, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        throw std::runtime_error("Cannot open file: " + log_file);
    }

    const std::streamoff file_size = file.tellg();
    if (file_size <= 0) {
        return false;
    }

    constexpr std::string_view kFreqMarker = "Frequencies --";
    constexpr size_t CHUNK_SIZE = 128 * 1024;
    constexpr size_t MAX_CARRY = 1024 * 1024;

    auto scan_view_for_imag_freq = [&](std::string_view sv) -> bool {
        size_t pos = 0;
        while ((pos = sv.find(kFreqMarker, pos)) != std::string_view::npos) {
            const size_t val_start = pos + kFreqMarker.size();
            const size_t line_end = sv.find('\n', val_start);
            std::string_view values = (line_end == std::string_view::npos)
                                          ? sv.substr(val_start)
                                          : sv.substr(val_start, line_end - val_start);

            // Parse numbers after "Frequencies --" using stack buffer (zero heap allocs)
            char stack_buf[256];
            std::string heap_buf;
            const char* p = nullptr;
            if (values.size() < sizeof(stack_buf)) {
                std::memcpy(stack_buf, values.data(), values.size());
                stack_buf[values.size()] = '\0';
                p = stack_buf;
            } else {
                heap_buf.assign(values.data(), values.size());
                p = heap_buf.c_str();
            }

            while (*p != '\0') {
                char* endptr = nullptr;
                const double freq = std::strtod(p, &endptr);
                if (endptr == p) {
                    break;
                }
                if (freq < 0.0) {
                    return true;
                }
                p = endptr;
            }

            if (line_end == std::string_view::npos) {
                break;
            }
            pos = line_end + 1;
        }
        return false;
    };

    thread_local std::vector<char> chunk_buf;
    if (chunk_buf.size() < CHUNK_SIZE) {
        chunk_buf.resize(CHUNK_SIZE);
    }

    std::string tail_fragment;
    std::streamoff pos = file_size;

    while (pos > 0) {
        const std::streamoff read_pos = std::max<std::streamoff>(0, pos - static_cast<std::streamoff>(CHUNK_SIZE));
        const size_t chunk_len = static_cast<size_t>(pos - read_pos);

        if (chunk_buf.size() < chunk_len + tail_fragment.size()) {
            chunk_buf.resize(chunk_len + tail_fragment.size());
        }

        file.seekg(read_pos);
        file.read(chunk_buf.data(), static_cast<std::streamsize>(chunk_len));
        const size_t actually_read = static_cast<size_t>(file.gcount());

        if (!tail_fragment.empty()) {
            std::memcpy(chunk_buf.data() + actually_read, tail_fragment.data(), tail_fragment.size());
        }

        const size_t total_len = actually_read + tail_fragment.size();
        std::string_view full_view(chunk_buf.data(), total_len);

        if (read_pos == 0) {
            return scan_view_for_imag_freq(full_view);
        }

        const size_t first_nl = full_view.find('\n');
        if (first_nl == std::string_view::npos) {
            // Entire chunk has no newline; carry forward up to MAX_CARRY bytes
            if (total_len <= MAX_CARRY) {
                tail_fragment.assign(full_view.data(), full_view.size());
            } else {
                if (scan_view_for_imag_freq(full_view)) {
                    return true;
                }
                tail_fragment.clear();
            }
        } else {
            // Search complete lines after first_nl; save partial leading line for the next earlier chunk
            if (scan_view_for_imag_freq(full_view.substr(first_nl + 1))) {
                return true;
            }
            tail_fragment.assign(full_view.data(), first_nl);
        }

        pos = read_pos;
    }

    if (!tail_fragment.empty()) {
        return scan_view_for_imag_freq(tail_fragment);
    }
    return false;
}

std::string JobChecker::read_file_unified(const std::string& filename,
                                          FileReadMode mode,
                                          size_t tail_lines) {
    std::ifstream file(filename, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        throw std::runtime_error("Cannot open file: " + filename);
    }

    const std::streamoff file_size = file.tellg();
    if (file_size <= 0) {
        return "";
    }

    auto read_entire_file = [&]() -> std::string {
        std::string content(static_cast<size_t>(file_size), '\0');
        file.seekg(0, std::ios::beg);
        file.read(&content[0], static_cast<std::streamsize>(file_size));
        content.resize(static_cast<size_t>(file.gcount()));
        return content;
    };

    // For FULL mode, read entire content directly without ostringstream overhead
    if (mode == FileReadMode::FULL) {
        return read_entire_file();
    }

    // For TAIL or SMART mode
    if (mode == FileReadMode::TAIL || mode == FileReadMode::SMART) {
        if (tail_lines == 0) {
            return "";
        }

        auto slice_tail_lines = [&](const std::string& buf) -> std::string {
            size_t start_pos = buf.length();
            size_t newlines_to_find = tail_lines;

            while (start_pos > 0 && newlines_to_find > 0) {
                start_pos--;
                if (buf[start_pos] == '\n') {
                    newlines_to_find--;
                }
            }

            if (start_pos > 0) {
                return buf.substr(start_pos + 1);
            }
            return buf;
        };

        // Fast single-read path sized for typical Gaussian line lengths (~80-160 bytes)
        const size_t initial_window = (tail_lines <= 20)
                                          ? 4096
                                          : std::max<size_t>(16384, tail_lines * 160);
        std::streamoff pos = file_size;
        const std::streamoff first_read_pos =
            std::max<std::streamoff>(0, pos - static_cast<std::streamoff>(initial_window));
        const size_t first_chunk_len = static_cast<size_t>(pos - first_read_pos);

        std::string first_chunk(first_chunk_len, '\0');
        file.seekg(first_read_pos);
        file.read(&first_chunk[0], static_cast<std::streamsize>(first_chunk_len));
        first_chunk.resize(static_cast<size_t>(file.gcount()));

        size_t lines_found = static_cast<size_t>(std::count(first_chunk.begin(), first_chunk.end(), '\n'));
        pos = first_read_pos;

        if (pos == 0 || lines_found >= tail_lines + 1) {
            return slice_tail_lines(first_chunk);
        }

        // Slow path for unusually long lines: collect chunks in reverse, concatenate once (O(N))
        std::vector<std::string> chunks;
        chunks.push_back(std::move(first_chunk));
        size_t total_bytes = chunks.back().size();
        constexpr size_t EXTRA_CHUNK_SIZE = 16384;

        while (pos > 0 && lines_found < tail_lines + 1) {
            const std::streamoff read_pos =
                std::max<std::streamoff>(0, pos - static_cast<std::streamoff>(EXTRA_CHUNK_SIZE));
            const size_t chunk_len = static_cast<size_t>(pos - read_pos);

            std::string chunk(chunk_len, '\0');
            file.seekg(read_pos);
            file.read(&chunk[0], static_cast<std::streamsize>(chunk_len));
            chunk.resize(static_cast<size_t>(file.gcount()));

            lines_found += static_cast<size_t>(std::count(chunk.begin(), chunk.end(), '\n'));
            total_bytes += chunk.size();
            chunks.push_back(std::move(chunk));
            pos = read_pos;
        }

        std::string accumulated;
        accumulated.reserve(total_bytes);
        for (auto it = chunks.rbegin(); it != chunks.rend(); ++it) {
            accumulated.append(*it);
        }

        return slice_tail_lines(accumulated);
    }

    // Fallback for any other mode
    return read_entire_file();
}


std::vector<std::string> JobChecker::find_related_files(const std::string& log_file) {
    std::vector<std::string> related_files;
    std::string base_name_with_path = extract_base_name(log_file); // This returns path/filename_without_ext
    std::filesystem::path log_path(log_file); // For getting the log file's extension

    // Get input extensions from the global config manager
    std::vector<std::string> input_extensions = g_config_manager.get_input_extensions();

    // Add .chk explicitly as it's a common related file and might not be an "input" extension
    input_extensions.push_back(".chk");

    for (const auto& ext : input_extensions) {
        std::string related_file = base_name_with_path + ext;

        // Avoid adding the log file itself if its extension matches an input extension
        if (log_path.extension().string() == ext) {
            continue;
        }

        if (JobCheckerUtils::file_exists(related_file)) {
            related_files.push_back(related_file);
        }
    }

    return related_files;
}

std::string JobChecker::extract_base_name(const std::string& log_file) {
    std::filesystem::path path(log_file);
    std::string stem = path.stem().string();
    std::string parent = path.parent_path().string();

    if (parent.empty()) {
        return stem;
    } else {
        return parent + "/" + stem;
    }
}

bool JobChecker::move_job_files(const JobCheckResult& result, const std::string& target_dir) {
    try {
        std::filesystem::path target_path = target_dir;

        // Move the log file
        std::filesystem::path log_src = result.filename;
        std::filesystem::path log_dest = target_path / log_src.filename();
        std::filesystem::rename(log_src, log_dest);

        // Move related files
        for (const auto& related_file : result.related_files) {
            std::filesystem::path src = related_file;
            std::filesystem::path dest = target_path / src.filename();
            if (std::filesystem::exists(src)) {
                std::filesystem::rename(src, dest);
            }
        }

        return true;

    } catch (const std::filesystem::filesystem_error& e) {
        log_error("Failed to move files for " + result.filename + ": " + e.what());
        return false;
    }
}

bool JobChecker::create_target_directory(const std::string& target_dir) {
    try {
        std::filesystem::path dir_path = target_dir;
        if (!std::filesystem::exists(dir_path)) {
            std::filesystem::create_directories(dir_path);
        }
        return true;
    } catch (const std::filesystem::filesystem_error& e) {
        log_error("Failed to create directory " + target_dir + ": " + e.what());
        return false;
    }
}

std::string JobChecker::get_current_directory_name() {
    try {
        std::filesystem::path current = std::filesystem::current_path();
        return current.filename().string();
    } catch (const std::filesystem::filesystem_error& e) {
        return "unknown";
    }
}

void JobChecker::report_progress(size_t current, size_t total, const std::string& operation) {
    if (quiet_mode) return;

    double percentage = (static_cast<double>(current) / total) * 100.0;
    std::cout << "\r" << operation << ": " << current << "/" << total << " files ("
              << std::fixed << std::setprecision(0) << percentage << "%)" << std::flush;
}

void JobChecker::print_summary(const CheckSummary& summary, const std::string& operation) {
    if (quiet_mode) return;

    std::cout << "\n" << operation << " completed:" << std::endl;
    std::cout << "Files processed: " << summary.processed_files << "/" << summary.total_files << std::endl;
    std::cout << "Files matched: " << summary.matched_files << std::endl;
    std::cout << "Files moved: " << summary.moved_files << std::endl;

    if (summary.failed_moves > 0) {
        std::cout << "Failed moves: " << summary.failed_moves << std::endl;
    }

    std::cout << "Total execution time: " << std::fixed << std::setprecision(3)
              << summary.execution_time << " seconds" << std::endl;

    if (!summary.errors.empty()) {
        std::cout << "\nErrors encountered:" << std::endl;
        for (const auto& error : summary.errors) {
            std::cout << "  " << error << std::endl;
        }
    }
}

void JobChecker::log_message(const std::string& message) {
    if (!quiet_mode) {
        std::cout << message << std::endl;
    }
}

void JobChecker::log_error(const std::string& error) {
    context->error_collector->add_error(error);
}

// JobCheckerUtils Implementation
namespace JobCheckerUtils {

bool file_exists(const std::string& path) {
    return std::filesystem::exists(path);
}

std::string get_file_extension(const std::string& filename) {
    std::filesystem::path path(filename);
    return path.extension().string();
}

bool is_valid_log_file(const std::string& filename, size_t max_size_mb) {
    if (!file_exists(filename)) return false;

    std::string extension = get_file_extension(filename);
    if (extension != ".log" && extension != ".out") return false;

    try {
        std::uintmax_t size = std::filesystem::file_size(filename) / (1024 * 1024);  // Convert to MB
        if (size > max_size_mb) return false;
    } catch (...) {
        return false;
    }
    // Check if readable
    std::ifstream file(filename);
    return file.good();
}
}
