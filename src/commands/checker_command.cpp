#include "commands/checker_command.h"
#include "commands/command_helpers.h"
#include "core/signal_handler.h"
#include "ui/help_utils.h"
#include "job_management/job_checker.h"
#include <iostream>
#include <fstream>
#include <string>
#include <vector>
#include <algorithm>
#include <thread>
#include <filesystem>
#include <atomic>
#include <memory>

CheckerCommand::CheckerCommand(CommandType type, std::string name, std::string desc)
    : type(type), name(name), desc(desc) {}

std::string CheckerCommand::get_name() const {
    return name;
}

std::string CheckerCommand::get_description() const {
    return desc;
}

void CheckerCommand::print_help(const std::string& program_name) const {
    std::string cmd_name = get_name();
    std::cout << "Help for command: " << cmd_name << "\n\n";
    if (type == CommandType::CHECK_DONE) {
        std::cout << "Description: Check and organize completed Gaussian jobs\n\n";
        std::cout << "This command looks for 'Normal termination' in log files\n";
        std::cout << "and moves completed jobs along with their .gau and .chk files\n";
        std::cout << "to a directory named {current_dir}-done/ by default.\n\n";
    } else if (type == CommandType::CHECK_ERRORS) {
        std::cout << "Description: Check and organize Gaussian jobs that failed\n\n";
        std::cout << "This command looks for error terminations in log files and\n";
        std::cout << "moves failed jobs along with their .gau and .chk files to errorJobs/\n\n";
    } else if (type == CommandType::CHECK_PCM) {
        std::cout << "Description: Check and organize Gaussian jobs with PCM convergence failures\n\n";
        std::cout << "This command looks for 'failed in PCMMkU' messages in log files\n";
        std::cout << "and moves failed jobs along with their .gau and .chk files to PCMMkU/\n\n";
    } else if (type == CommandType::CHECK_IMAGINARY) {
        std::cout << "Description: Check and organize jobs with imaginary frequencies\n\n";
        std::cout << "This command identifies Gaussian jobs with negative vibrational\n";
        std::cout << "frequencies and moves them to a designated directory.\n\n";
    } else if (type == CommandType::CHECK_ALL) {
        std::cout << "Description: Run all job checks (done, errors, pcm) in sequence\n\n";
    } else {
        std::cout << "Description: " << desc << "\n\n";
    }
    HelpUtils::print_common_options();
    if (type == CommandType::CHECK_DONE) {
        std::cout << "  --dir-suffix <suffix> Directory suffix (default: done)\n";
        std::cout << "                        Creates {current_dir}-{suffix}/\n";
    }
    if (type == CommandType::CHECK_ERRORS || type == CommandType::CHECK_PCM) {
        std::cout << "  --target-dir <name>   Custom target directory name\n";
    }
    if (type == CommandType::CHECK_ERRORS) {
        std::cout << "  --show-details        Show actual error messages found\n";
    }
    std::cout << "  -h, --help            Show this help message\n";
    std::cout << "  -v, --version         Show version information\n\n";
    std::cout << "Examples:\n";
    std::cout << "  " << program_name << " " << cmd_name << "              # Basic usage\n";
    std::cout << "  " << program_name << " " << cmd_name << " -q           # Quiet mode\n";
    std::cout << "  " << program_name << " " << cmd_name << " -nt 4        # Use 4 threads\n";
    if (type == CommandType::CHECK_DONE) {
        std::cout << "  " << program_name << " " << cmd_name << " --dir-suffix completed  # Use 'completed' suffix\n";
    }
    std::cout << "\n";
}

void CheckerCommand::parse_args(int argc, char* argv[], int& i, CommandContext& context) {
    std::string arg = argv[i];

    if (arg == "--target-dir")
    {
        if (++i < argc)
        {
            target_dir = argv[i];
        }
        else
        {
            context.warnings.push_back("Error: Target directory name required after --target-dir.");
        }
    }
    else if (arg == "--dir-suffix")
    {
        if (++i < argc)
        {
            dir_suffix = argv[i];
        }
        else
        {
            context.warnings.push_back("Error: Directory suffix required after --dir-suffix.");
        }
    }
    else if (arg == "--show-details")
    {
        show_error_details = true;
    }
    else if (!arg.empty() && arg.front() == '-')
    {
        context.warnings.push_back("Warning: Unknown argument '" + arg + "' ignored.");
    }
}

int CheckerCommand::execute(const CommandContext& context) {
    CommandContext ctx = context;
    ctx.command = type; // Ensure the correct command type is set
    
    switch(type) {
        case CommandType::CHECK_DONE: return execute_check_done(ctx);
        case CommandType::CHECK_ERRORS: return execute_check_errors(ctx);
        case CommandType::CHECK_PCM: return execute_check_pcm(ctx);
        case CommandType::CHECK_IMAGINARY: return execute_check_imaginary(ctx);
        case CommandType::CHECK_ALL: return execute_check_all(ctx);
        default: return 1;
    }
}

int CheckerCommand::execute_check_done(const CommandContext& context)
{
    try
    {
        auto log_files = CommandHelpers::discover_log_files(context);
        if (log_files.empty())
        {
            CommandHelpers::print_no_files_found(context);
            return 0;
        }

        auto processing_context = CommandHelpers::create_processing_context(context, log_files.size());
        JobChecker checker(processing_context, context.quiet, false);

        std::string current_dir_suffix = target_dir.empty() ? dir_suffix : target_dir;
        CheckSummary summary = checker.check_completed_jobs(log_files, current_dir_suffix);

        if (!context.quiet)
        {
            checker.print_summary(summary, "Job completion check");
            printResourceUsage(*processing_context, context.quiet);
        }

        return (summary.errors.empty()) ? 0 : 1;
    }
    catch (const std::exception& e)
    {
        std::cerr << "Fatal error: " << e.what() << std::endl;
        return 1;
    }
    catch (...)
    {
        std::cerr << "Fatal error: Unknown exception occurred" << std::endl;
        return 1;
    }
}

int CheckerCommand::execute_check_errors(const CommandContext& context)
{
    try
    {
        auto log_files = CommandHelpers::discover_log_files(context);
        if (log_files.empty())
        {
            CommandHelpers::print_no_files_found(context);
            return 0;
        }

        auto processing_context = CommandHelpers::create_processing_context(context, log_files.size());
        JobChecker checker(processing_context, context.quiet, show_error_details);

        std::string current_target_dir = target_dir.empty() ? "errorJobs" : target_dir;
        CheckSummary summary = checker.check_error_jobs(log_files, current_target_dir);

        if (!context.quiet)
        {
            checker.print_summary(summary, "Error job check");
            printResourceUsage(*processing_context, context.quiet);
        }

        return (summary.errors.empty()) ? 0 : 1;
    }
    catch (const std::exception& e)
    {
        std::cerr << "Fatal error: " << e.what() << std::endl;
        return 1;
    }
    catch (...)
    {
        std::cerr << "Fatal error: Unknown exception occurred" << std::endl;
        return 1;
    }
}

int CheckerCommand::execute_check_pcm(const CommandContext& context)
{
    try
    {
        auto log_files = CommandHelpers::discover_log_files(context);
        if (log_files.empty())
        {
            CommandHelpers::print_no_files_found(context);
            return 0;
        }

        auto processing_context = CommandHelpers::create_processing_context(context, log_files.size());
        JobChecker checker(processing_context, context.quiet, false);

        std::string current_target_dir = target_dir.empty() ? "PCMMkU" : target_dir;
        CheckSummary summary = checker.check_pcm_failures(log_files, current_target_dir);

        if (!context.quiet)
        {
            checker.print_summary(summary, "PCM failure check");
            printResourceUsage(*processing_context, context.quiet);
        }

        return (summary.errors.empty()) ? 0 : 1;
    }
    catch (const std::exception& e)
    {
        std::cerr << "Fatal error: " << e.what() << std::endl;
        return 1;
    }
    catch (...)
    {
        std::cerr << "Fatal error: Unknown exception occurred" << std::endl;
        return 1;
    }
}

int CheckerCommand::execute_check_all(const CommandContext& context)
{
    try
    {
        auto log_files = CommandHelpers::discover_log_files(context);
        if (log_files.empty())
        {
            CommandHelpers::print_no_files_found(context);
            return 0;
        }

        auto processing_context = CommandHelpers::create_processing_context(context, log_files.size());
        JobChecker checker(processing_context, context.quiet, show_error_details);

        CheckSummary summary = checker.check_all_job_types(log_files);

        if (!context.quiet)
        {
            printResourceUsage(*processing_context, context.quiet);
        }

        return (summary.errors.empty()) ? 0 : 1;
    }
    catch (const std::exception& e)
    {
        std::cerr << "Fatal error: " << e.what() << std::endl;
        return 1;
    }
    catch (...)
    {
        std::cerr << "Fatal error: Unknown exception occurred" << std::endl;
        return 1;
    }
}

int CheckerCommand::execute_check_imaginary(const CommandContext& context)
{
    try
    {
        auto log_files = CommandHelpers::discover_log_files(context);
        if (log_files.empty())
        {
            CommandHelpers::print_no_files_found(context);
            return 0;
        }

        auto processing_context = CommandHelpers::create_processing_context(context, log_files.size());
        JobChecker checker(processing_context, context.quiet, false);

        std::string target_dir_suffix = target_dir.empty() ? "imaginary_freqs" : target_dir;
        CheckSummary summary = checker.check_imaginary_frequencies(log_files, target_dir_suffix);

        if (!context.quiet)
        {
            checker.print_summary(summary, "Imaginary frequency check");
            printResourceUsage(*processing_context, context.quiet);
        }

        return (summary.errors.empty()) ? 0 : 1;
    }
    catch (const std::exception& e)
    {
        std::cerr << "Fatal error: " << e.what() << std::endl;
        return 1;
    }
    catch (...)
    {
        std::cerr << "Fatal error: Unknown exception occurred" << std::endl;
        return 1;
    }
}

