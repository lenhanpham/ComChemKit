/**
 * @file command_helpers.h
 * @brief Shared CLI command orchestration helpers for file discovery, resource setup, and reporting
 * @author Le Nhan Pham
 * @date 2026
 *
 * Eliminates boilerplate duplication across `src/commands/` by providing a single,
 * consistent implementation of:
 * - Case-insensitive log file discovery (`discover_log_files`)
 * - Standard empty-directory messaging (`print_no_files_found`)
 * - Job-aware `ProcessingContext` construction with memory limits (`create_processing_context`)
 * - Standardized completion footer (`print_completion_footer`)
 */

#ifndef COMMANDS_COMMAND_HELPERS_H
#define COMMANDS_COMMAND_HELPERS_H

#include "commands/command_system.h"
#include "core/file_discovery.h"
#include "core/resource_manager.h"
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace CommandHelpers
{
    /**
     * @brief Check whether @p ext is the default ".log" extension (case-insensitive)
     */
    bool is_default_log_extension(const std::string& ext) noexcept;

    /**
     * @brief Discover log files in the current directory according to @p context
     *
     * When `context.extension` is `.log` (case-insensitive), searches both `.log` and `.out`
     * in a single directory sweep. Respects `context.max_file_size_mb` and `context.batch_size`.
     */
    std::vector<std::string> discover_log_files(const CommandContext& context);

    /**
     * @brief Print the standard "No <ext> files found in current directory." notice when not quiet
     */
    void print_no_files_found(const CommandContext& context);

    /**
     * @brief Create a ProcessingContext configured with safe thread and memory limits
     * @param context Parsed CLI CommandContext
     * @param work_item_count Number of files or work units to process (used for safe thread capping)
     * @param memory_limit_mb Requested memory limit in MB (0 = auto-calculate via calculateSafeMemoryLimit)
     * @param temp Base temperature in Kelvin (default: 298.15)
     * @param pressure Base pressure in atm (default: 1.0)
     * @param concentration Concentration in mM (default: 1000)
     * @param use_input_temp Whether explicit temperature override was requested
     * @param use_input_press Whether explicit pressure override was requested
     * @return Shared ProcessingContext with MemoryMonitor limit already configured
     */
    std::shared_ptr<ProcessingContext> create_processing_context(const CommandContext& context,
                                                                 size_t                work_item_count = 1,
                                                                 size_t                memory_limit_mb = 0,
                                                                 double                temp            = 298.15,
                                                                 double                pressure        = 1.0,
                                                                 int                   concentration   = 1000,
                                                                 bool                  use_input_temp  = false,
                                                                 bool                  use_input_press = false);

    /**
     * @brief Print standardized execution time and memory usage footer when not quiet
     */
    void print_completion_footer(const ProcessingContext& context, double execution_time_seconds, bool quiet);

}  // namespace CommandHelpers

#endif  // COMMANDS_COMMAND_HELPERS_H
