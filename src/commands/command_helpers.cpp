/**
 * @file command_helpers.cpp
 * @brief Implementation of shared CLI command orchestration helpers
 * @author Le Nhan Pham
 * @date 2026
 */

#include "commands/command_helpers.h"
#include <algorithm>
#include <cctype>
#include <iostream>

namespace CommandHelpers
{
    bool is_default_log_extension(const std::string& ext) noexcept
    {
        return ext.length() == 4 && ext[0] == '.' &&
               std::tolower(static_cast<unsigned char>(ext[1])) == 'l' &&
               std::tolower(static_cast<unsigned char>(ext[2])) == 'o' &&
               std::tolower(static_cast<unsigned char>(ext[3])) == 'g';
    }

    std::vector<std::string> discover_log_files(const CommandContext& context)
    {
        if (is_default_log_extension(context.extension))
        {
            const std::vector<std::string> extensions = {".log", ".out"};
            if (context.batch_size > 0)
            {
                return findLogFiles(extensions, context.max_file_size_mb, context.batch_size);
            }
            return findLogFiles(extensions, context.max_file_size_mb);
        }

        if (context.batch_size > 0)
        {
            return findLogFiles(context.extension, context.max_file_size_mb, context.batch_size);
        }
        return findLogFiles(context.extension, context.max_file_size_mb);
    }

    void print_no_files_found(const CommandContext& context)
    {
        if (context.quiet)
        {
            return;
        }
        if (is_default_log_extension(context.extension))
        {
            std::cout << "No .log or .out files found in current directory." << std::endl;
        }
        else
        {
            std::cout << "No " << context.extension << " files found in current directory." << std::endl;
        }
    }

    std::shared_ptr<ProcessingContext> create_processing_context(const CommandContext& context,
                                                                 size_t                work_item_count,
                                                                 size_t                memory_limit_mb,
                                                                 double                temp,
                                                                 double                pressure,
                                                                 int                   concentration,
                                                                 bool                  use_input_temp,
                                                                 bool                  use_input_press)
    {
        const unsigned int count = static_cast<unsigned int>(std::max<size_t>(1, work_item_count));
        const unsigned int safe_threads =
            calculateSafeThreadCount(context.requested_threads, count, context.job_resources);
        const size_t safe_mem_mb = calculateSafeMemoryLimit(memory_limit_mb, safe_threads, context.job_resources);

        auto processing_context = std::make_shared<ProcessingContext>(temp,
                                                                      pressure,
                                                                      concentration,
                                                                      use_input_temp,
                                                                      use_input_press,
                                                                      safe_threads,
                                                                      context.extension,
                                                                      context.max_file_size_mb,
                                                                      context.job_resources);
        processing_context->memory_monitor->set_memory_limit(safe_mem_mb);
        return processing_context;
    }

    void print_completion_footer(const ProcessingContext& context, double execution_time_seconds, bool quiet)
    {
        if (quiet)
        {
            return;
        }
        printExecutionTime(execution_time_seconds, false);
        printResourceUsage(context, false);
    }

}  // namespace CommandHelpers
