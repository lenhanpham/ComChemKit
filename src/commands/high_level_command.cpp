#include "commands/high_level_command.h"
#include "ui/help_utils.h"
#include "commands/signal_handler.h"
#include "utilities/config_manager.h"
#include "high_level/high_level_energy.h"
#include <chrono>
#include <iomanip>
#include <iostream>
#include <fstream>
#include <string>
#include <vector>
#include <algorithm>
#include <cctype>
#include <thread>
#include <filesystem>
#include <atomic>
#include <memory>

extern std::atomic<bool> g_shutdown_requested;

extern ConfigManager g_config_manager;

namespace {
/**
 * @brief Built-in default sort column for each high-level command.
 *
 * high-kj sorts by G in kJ/mol (column 2); high-au sorts by G in atomic
 * units (column 8). Both therefore rank rows by Gibbs free energy by
 * default, so the two tables agree on the ordering of the same compounds.
 */
int default_sort_column_for(CommandType cmd_type) {
    return cmd_type == CommandType::HIGH_LEVEL_AU ? 8 : 2;
}

/**
 * @brief Discover matching high-level log files in the current directory in a single pass.
 *
 * Mirrors the default ".log" -> {".log", ".out"} case-insensitive discovery rule
 * used across ComChemKit while honoring --batch-size and --max-file-size.
 *
 * @param context Active CLI command context.
 * @return Sorted list of matching filenames in the current working directory.
 */
std::vector<std::string> discover_high_level_files(const CommandContext& context) {
    const bool is_log_ext =
        (context.extension.length() == 4 &&
         std::tolower(static_cast<unsigned char>(context.extension[1])) == 'l' &&
         std::tolower(static_cast<unsigned char>(context.extension[2])) == 'o' &&
         std::tolower(static_cast<unsigned char>(context.extension[3])) == 'g');

    if (is_log_ext) {
        const std::vector<std::string> extensions = {".log", ".out"};
        return (context.batch_size > 0)
                   ? findLogFiles(extensions, context.max_file_size_mb, context.batch_size)
                   : findLogFiles(extensions, context.max_file_size_mb);
    }

    return (context.batch_size > 0)
               ? findLogFiles(context.extension, context.max_file_size_mb, context.batch_size)
               : findLogFiles(context.extension, context.max_file_size_mb);
}
}  // namespace

HighLevelCommand::HighLevelCommand(CommandType type, std::string name, std::string desc)
    : type(type), name(name), desc(desc) {
    sort_column = default_sort_column_for(type);
    if (g_config_manager.is_config_loaded()) {
        temp               = g_config_manager.get_default_temperature();
        concentration      = static_cast<int>(g_config_manager.get_default_concentration() * 1000);
        // high-au has its own default (G a.u, column 8) so that it ranks rows
        // the same way as high-kj, which ranks by G kJ/mol (column 2).
        sort_column        = g_config_manager.get_int(
            type == CommandType::HIGH_LEVEL_AU ? "default_sort_column_au" : "default_sort_column",
            default_sort_column_for(type));
        output_format      = g_config_manager.get_default_output_format();
        use_input_temp     = g_config_manager.get_bool("use_input_temp");
        memory_limit_mb    = g_config_manager.get_size_t("memory_limit_mb");
    }
}

std::string HighLevelCommand::get_name() const {
    return name;
}

std::string HighLevelCommand::get_description() const {
    return desc;
}

void HighLevelCommand::print_help(const std::string& program_name) const {
    std::string cmd_name = get_name();
    std::cout << "Help for command: " << cmd_name << "\n\n";
    if (type == CommandType::HIGH_LEVEL_KJ) {
        std::cout << "Description: Calculate high-level energies with output in kJ/mol units\n";
        std::cout << "             Uses high-level electronic energy combined with low-level thermal corrections\n\n";
        std::cout << "This command reads high-level electronic energies from current directory\n";
        std::cout << "and thermal corrections from parent directory (../) to compute final\n";
        std::cout << "thermodynamic quantities. Output format focuses on final Gibbs energies.\n\n";
        std::cout << "Additional Options:\n";
        std::cout << "  -T, --temp <K>          Temperature in Kelvin (default: from input or 298.15)\n";
        std::cout << "  -conc, -c, -C, --cm <M> Concentration for PCorr (default: 1.0)\n";
        std::cout << "  -P, --pressure <atm>    Pressure in atm (default: from input or 1.0)\n";
        std::cout << "  -f, --format <fmt>      Output format: text|csv (default: text)\n";
        std::cout << "  -col, --column <N>      Sort column 1-7 (default: 2)\n";
        std::cout << "                        1=Name, 2=G kJ/mol, 3=G a.u, 4=G eV, 5=LowFQ, 6=Status, 7=PhCorr\n";
        std::cout << "  -lowvibmeth <method>    Low-freq vibrational treatment (default: grimme)\n";
        std::cout << "                          Options: 0/Harmonic, 1/Truhlar, 2/Grimme, 3/Minenkov, 4/HeadGordon\n";
        std::cout << "                          Applied when -T, -P or -conc is specified\n";
        std::cout << "  -ravib <cm-1>           Crossover frequency for quasi-RRHO (default: 100.0)\n\n";
    } else {
        std::cout << "Description: Calculate detailed energy components in atomic units\n";
        std::cout << "             Uses high-level electronic energy combined with low-level thermal corrections\n\n";
        std::cout << "This command reads high-level electronic energies from current directory\n";
        std::cout << "and thermal corrections from parent directory (../) to compute detailed\n";
        std::cout << "energy component breakdown including ZPE, TC, TS, H, and G values.\n\n";
        std::cout << "Additional Options:\n";
        std::cout << "  -T, --temp <K>          Temperature in Kelvin (default: from input or 298.15)\n";
        std::cout << "  -conc, -c, -C, --cm <M> Concentration for PCorr (default: 1.0)\n";
        std::cout << "  -P, --pressure <atm>    Pressure in atm (default: from input or 1.0)\n";
        std::cout << "  -f, --format <fmt>      Output format: text|csv (default: text)\n";
        std::cout << "  -col, --column <N>      Sort column 1-10 (default: 8 = G a.u)\n";
        std::cout << "                          1=Name, 2=E high, 3=E low, 4=ZPE, 5=TC, 6=TS, 7=H, 8=G, 9=LowFQ, 10=PhCorr\n";
        std::cout << "  -lowvibmeth <method>    Low-freq vibrational treatment (default: grimme)\n";
        std::cout << "                          Options: 0/Harmonic, 1/Truhlar, 2/Grimme, 3/Minenkov, 4/HeadGordon\n";
        std::cout << "                          Applied when -T, -P or -conc is specified\n";
        std::cout << "  -ravib <cm-1>           Crossover frequency for quasi-RRHO (default: 100.0)\n\n";
    }
    HelpUtils::print_common_options();
    std::cout << "  -h, --help            Show this help message\n";
    std::cout << "  -v, --version         Show version information\n\n";
    std::cout << "Examples:\n";
    if (type == CommandType::HIGH_LEVEL_KJ) {
        std::cout << "  " << program_name << " " << cmd_name << "              # Basic usage\n";
        std::cout << "  " << program_name << " " << cmd_name << " -q           # Quiet mode\n";
        std::cout << "  " << program_name << " " << cmd_name << " -col 5       # Sort by frequency\n";
        std::cout << "  " << program_name << " " << cmd_name << " -T 300 -col 2 -f csv  # Custom temp, sort by G kJ/mol, CSV\n";
        std::cout << "  " << program_name << " " << cmd_name << " -T 253.15 -conc 1 -lowvibmeth harmonic  # Harmonic treatment\n";
        std::cout << "  " << program_name << " " << cmd_name << " -T 253.15 -lowvibmeth grimme -ravib 150  # Grimme with custom crossover\n";
    } else {
        std::cout << "  " << program_name << " " << cmd_name << "              # Basic usage\n";
        std::cout << "  " << program_name << " " << cmd_name << " -q           # Quiet mode\n";
        std::cout << "  " << program_name << " " << cmd_name << " -col 8       # Sort by Gibbs energy\n";
        std::cout << "  " << program_name << " " << cmd_name << " -T 273 -col 4 -f csv  # Custom temp, sort by ZPE, CSV\n";
        std::cout << "  " << program_name << " " << cmd_name << " -T 253.15 -conc 1 -lowvibmeth harmonic  # Harmonic treatment\n";
        std::cout << "  " << program_name << " " << cmd_name << " -T 253.15 -lowvibmeth grimme -ravib 150  # Grimme with custom crossover\n";
    }
    std::cout << "\n";
}

void HighLevelCommand::parse_args(int argc, char* argv[], int& i, CommandContext& context) {
    std::string arg = argv[i];

    if (arg == "-T" || arg == "-t" || arg == "--temp")
    {
        if (++i < argc)
        {
            try
            {
                temp = std::stod(argv[i]);
                if (temp <= 0)
                {
                    context.warnings.push_back("Warning: Temperature must be positive. Using default 298.15 K.");
                    temp = 298.15;
                }
                else
                {
                    use_input_temp = true;
                }
            }
            catch (const std::exception& e)
            {
                context.warnings.push_back("Error: Invalid temperature format. Using default 298.15 K.");
                temp = 298.15;
            }
        }
        else
        {
            context.warnings.push_back("Error: Temperature value required after -T/--temp.");
        }
    }
    else if (arg == "-P" || arg == "-p" || arg == "--pressure")
    {
        if (++i < argc)
        {
            try
            {
                pressure = std::stod(argv[i]);
                if (pressure <= 0)
                {
                    context.warnings.push_back("Warning: Pressure must be positive. Using default 1.0 atm.");
                    pressure = 1.0;
                }
                else
                {
                    use_input_pressure = true;
                }
            }
            catch (const std::exception& e)
            {
                context.warnings.push_back("Error: Invalid pressure format. Using default 1.0 atm.");
                pressure = 1.0;
            }
        }
        else
        {
            context.warnings.push_back("Error: Pressure value required after -P/--pressure.");
        }
    }
    else if (arg == "-conc" || arg == "-c" || arg == "-C" || arg == "--cm" || arg == "--conc")
    {
        if (++i < argc)
        {
            try
            {
                double conc = std::stod(argv[i]);
                if (conc <= 0)
                {
                    context.warnings.push_back("Error: Concentration must be positive. Using configured default.");
                    concentration = static_cast<int>(g_config_manager.get_default_concentration() * 1000);
                }
                else
                {
                    concentration = static_cast<int>(conc * 1000);
                    use_input_concentration = true;
                }
            }
            catch (const std::exception& e)
            {
                context.warnings.push_back("Error: Invalid concentration format. Using configured default.");
                concentration = static_cast<int>(g_config_manager.get_default_concentration() * 1000);
            }
        }
        else
        {
            context.warnings.push_back("Error: Concentration value required after -conc/-c.");
        }
    }
    else if (arg == "-col" || arg == "--column")
    {
        if (++i < argc)
        {
            try
            {
                int col = std::stoi(argv[i]);
                if (col >= 1 && col <= 10)
                {
                    sort_column = col;
                }
                else
                {
                    context.warnings.push_back("Error: Column must be between 1-10. Using default column " +
                                               std::to_string(sort_column) + ".");
                }
            }
            catch (const std::exception& e)
            {
                context.warnings.push_back("Error: Invalid column format. Using default column " +
                                           std::to_string(sort_column) + ".");
            }
        }
        else
        {
            context.warnings.push_back("Error: Column value required after -col/--column.");
        }
    }
    else if (arg == "-f" || arg == "--format")
    {
        if (++i < argc)
        {
            std::string fmt = argv[i];
            if (fmt == "text" || fmt == "csv")
            {
                output_format = fmt;
            }
            else
            {
                context.warnings.push_back("Error: Format must be 'text' or 'csv'. Using default 'text'.");
                output_format = "text";
            }
        }
        else
        {
            context.warnings.push_back("Error: Format value required after -f/--format.");
        }
    }
    else if (arg == "--memory-limit")
    {
        if (++i < argc)
        {
            try
            {
                int size = std::stoi(argv[i]);
                if (size <= 0)
                {
                    context.warnings.push_back("Error: Memory limit must be positive. Using auto-calculated limit.");
                }
                else
                {
                    memory_limit_mb = static_cast<size_t>(size);
                }
            }
            catch (const std::exception& e)
            {
                context.warnings.push_back("Error: Invalid memory limit format. Using auto-calculated limit.");
            }
        }
        else
        {
            context.warnings.push_back("Error: Memory limit value required after --memory-limit.");
        }
    }
    else if (arg == "--resource-info")
    {
        show_resource_info = true;
    }
    else if (arg == "-lowvibmeth" && i + 1 < argc)
    {
        ++i;
        std::string meth = argv[i];
        // Normalise to lowercase for comparison
        std::string meth_lc = meth;
        for (auto& c : meth_lc) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        // Same accepted values as the thermo module: 0/Harmonic, 1/Truhlar,
        // 2/Grimme, 3/Minenkov, 4/HeadGordon (names are case-insensitive).
        static const std::vector<std::string> valid_methods = {
            "harmonic", "truhlar", "grimme", "minenkov", "headgordon"
        };
        int selected = -1;
        for (size_t k = 0; k < valid_methods.size(); ++k)
        {
            if (meth_lc == valid_methods[k]) { selected = static_cast<int>(k); break; }
        }
        if (selected < 0 && meth_lc.size() == 1 && meth_lc[0] >= '0' && meth_lc[0] <= '4')
        {
            selected = meth_lc[0] - '0';
        }
        if (selected >= 0)
        {
            low_vib_method = valid_methods[static_cast<size_t>(selected)];
        }
        else
        {
            context.warnings.push_back(
                "Warning: Unknown -lowvibmeth value '" + meth +
                "'. Valid: 0/harmonic, 1/truhlar, 2/grimme, 3/minenkov, 4/headgordon. Using grimme.");
            low_vib_method = "grimme";
        }
    }
    else if (arg == "-ravib" && i + 1 < argc)
    {
        ++i;
        try
        {
            double v = std::stod(argv[i]);
            if (v <= 0)
            {
                context.warnings.push_back("Warning: -ravib must be positive. Using default 100.0 cm-1.");
            }
            else
            {
                ravib = v;
            }
        }
        catch (const std::exception&)
        {
            context.warnings.push_back("Warning: Invalid -ravib value. Using default 100.0 cm-1.");
        }
    }
    else if (!arg.empty() && arg.front() == '-')
    {
        context.warnings.push_back("Warning: Unknown argument '" + arg + "' ignored.");
    }
    else if (!arg.empty())
    {
        context.files.push_back(arg);
    }
}

int HighLevelCommand::execute(const CommandContext& context) {
    CommandContext ctx = context;
    ctx.command = type; 
    
    if (type == CommandType::HIGH_LEVEL_KJ) {
        return execute_kj(ctx);
    } else {
        return execute_au(ctx);
    }
}

int HighLevelCommand::execute_kj(const CommandContext& context)
{
    const auto start_time = std::chrono::high_resolution_clock::now();
    try
    {
        // Single-pass directory discovery + parent directory validation
        const std::vector<std::string> filtered_files = discover_high_level_files(context);
        if (filtered_files.empty() || !std::filesystem::exists("../"))
        {
            std::cerr << "Error: This command must be run from a directory containing high-level .log files"
                      << std::endl;
            std::cerr << "       with a parent directory containing low-level thermal data." << std::endl;
            return 1;
        }

        if (!context.quiet)
        {
            std::cout << "Found " << filtered_files.size() << " " << context.extension << " files" << std::endl;

            unsigned int hardware_cores = std::thread::hardware_concurrency();
            std::cout << "System: " << hardware_cores << " cores detected" << std::endl;
            std::cout << "Requested: " << context.requested_threads << " threads";
            if (context.requested_threads == hardware_cores / 2)
            {
                std::cout << " (default: half cores)";
            }
            std::cout << std::endl;

            if (context.job_resources.scheduler_type != SchedulerType::NONE)
            {
                std::cout << "Environment: "
                          << JobSchedulerDetector::scheduler_name(context.job_resources.scheduler_type)
                          << " job execution" << std::endl;
            }
            else
            {
                std::cout << "Environment: Interactive/local execution" << std::endl;
            }
        }

        double concentration_m = static_cast<double>(concentration) / 1000.0;

        unsigned int requested_threads =
            context.requested_threads > 0
                ? context.requested_threads
                : calculateSafeThreadCount(context.requested_threads,
                                           static_cast<unsigned int>(filtered_files.size()),
                                           context.job_resources);
        unsigned int thread_count = std::min(requested_threads, static_cast<unsigned int>(filtered_files.size()));

        if (!context.quiet)
        {
            std::cout << "Using: " << thread_count << " threads";
            if (thread_count < requested_threads)
            {
                std::cout << " (reduced for safety)";
            }
            std::cout << std::endl;
            std::cout << "Max file size limit: " << context.max_file_size_mb << " MB" << std::endl;
        }

        JobResources job_resources;
        job_resources.allocated_memory_mb = memory_limit_mb > 0
                                                ? memory_limit_mb
                                                : calculateSafeMemoryLimit(0, thread_count, context.job_resources);
        job_resources.allocated_cpus      = thread_count;

        if (!context.quiet)
        {
            std::cout << "Memory limit: " << formatMemorySize(job_resources.allocated_memory_mb * 1024 * 1024)
                      << std::endl;
        }

        auto processing_context = std::make_shared<ProcessingContext>(temp,
                                                                      pressure,
                                                                      concentration,
                                                                      use_input_temp,
                                                                      use_input_pressure,
                                                                      thread_count,
                                                                      context.extension,
                                                                      context.max_file_size_mb,
                                                                      job_resources);
        processing_context->memory_monitor->set_memory_limit(job_resources.allocated_memory_mb);

        HighLevelEnergyCalculator calculator(
            processing_context, temp, concentration_m, sort_column, false);
        calculator.set_use_input_temp(use_input_temp);
        calculator.set_use_input_pressure(use_input_pressure);
        calculator.set_use_input_concentration(use_input_concentration);
        calculator.set_low_vib_method(low_vib_method);
        calculator.set_ravib(ravib);

        // Pass pre-discovered files directly to avoid re-scanning the directory
        std::vector<HighLevelEnergyData> results = calculator.process_files_with_limits(
            filtered_files, thread_count, job_resources.allocated_memory_mb, context.quiet);

        if (processing_context->error_collector->has_errors())
        {
            auto errors = processing_context->error_collector->get_errors();
            if (!context.quiet)
            {
                std::cerr << "Errors encountered during processing:" << std::endl;
                for (const auto& error : errors)
                {
                    std::cerr << "  " << error << std::endl;
                }
            }
        }

        auto warnings = processing_context->error_collector->get_warnings();
        if (!warnings.empty() && !context.quiet)
        {
            std::cout << "Warnings:" << std::endl;
            for (const auto& warning : warnings)
            {
                std::cout << "  " << warning << std::endl;
            }
        }

        if (results.empty())
        {
            if (!context.quiet)
            {
                std::cout << "No valid " << context.extension << " files processed." << std::endl;
            }
            return processing_context->error_collector->has_errors() ? 1 : 0;
        }

        if (!context.quiet)
        {
            std::cout << "Successfully processed " << results.size() << "/" << filtered_files.size() << " files."
                      << std::endl;
        }

        if (output_format == "csv")
        {
            calculator.print_gibbs_csv_format(results, context.quiet);
        }
        else
        {
            calculator.print_gibbs_format_dynamic(results, context.quiet);
        }

        std::string file_extension = (output_format == "csv") ? ".csv" : ".results";
        std::string output_filename =
            HighLevelEnergyUtils::get_current_directory_name() + "-highLevel-kJ" + file_extension;

        std::ofstream output_file(output_filename);
        if (output_file.is_open())
        {
            if (output_format == "csv")
            {
                calculator.print_gibbs_csv_format(results, false, &output_file);
            }
            else
            {
                calculator.print_gibbs_format_dynamic(results, false, &output_file);
            }
            output_file.close();

            if (!context.quiet)
            {
                const auto                          end_time = std::chrono::high_resolution_clock::now();
                const std::chrono::duration<double> duration = end_time - start_time;
                std::cout << "\nResults saved to: " << output_filename << std::endl;
                std::cout << "Total execution time: " << std::fixed << std::setprecision(3) << duration.count()
                          << " seconds" << std::endl;

                auto peak_memory = processing_context->memory_monitor->get_peak_usage();
                std::cout << "Peak memory usage: " << formatMemorySize(peak_memory) << std::endl;
            }
        }
        else
        {
            std::cerr << "Warning: Could not save results to " << output_filename << std::endl;
        }

        return processing_context->error_collector->has_errors() ? 1 : 0;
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

int HighLevelCommand::execute_au(const CommandContext& context)
{
    const auto start_time = std::chrono::high_resolution_clock::now();
    try
    {
        // Single-pass directory discovery + parent directory validation
        const std::vector<std::string> filtered_files = discover_high_level_files(context);
        if (filtered_files.empty() || !std::filesystem::exists("../"))
        {
            std::cerr << "Error: This command must be run from a directory containing high-level .log files"
                      << std::endl;
            std::cerr << "       with a parent directory containing low-level thermal data." << std::endl;
            return 1;
        }

        if (!context.quiet)
        {
            std::cout << "Found " << filtered_files.size() << " " << context.extension << " files" << std::endl;

            unsigned int hardware_cores = std::thread::hardware_concurrency();
            std::cout << "System: " << hardware_cores << " cores detected" << std::endl;
            std::cout << "Requested: " << context.requested_threads << " threads";
            if (context.requested_threads == hardware_cores / 2)
            {
                std::cout << " (default: half cores)";
            }
            std::cout << std::endl;

            if (context.job_resources.scheduler_type != SchedulerType::NONE)
            {
                std::cout << "Environment: "
                          << JobSchedulerDetector::scheduler_name(context.job_resources.scheduler_type)
                          << " job execution" << std::endl;
            }
            else
            {
                std::cout << "Environment: Interactive/local execution" << std::endl;
            }
        }

        double concentration_m = static_cast<double>(concentration) / 1000.0;

        unsigned int requested_threads =
            context.requested_threads > 0
                ? context.requested_threads
                : calculateSafeThreadCount(context.requested_threads,
                                           static_cast<unsigned int>(filtered_files.size()),
                                           context.job_resources);
        unsigned int thread_count = std::min(requested_threads, static_cast<unsigned int>(filtered_files.size()));

        if (!context.quiet)
        {
            std::cout << "Using: " << thread_count << " threads";
            if (thread_count < requested_threads)
            {
                std::cout << " (reduced for safety)";
            }
            std::cout << std::endl;
            std::cout << "Max file size limit: " << context.max_file_size_mb << " MB" << std::endl;
        }

        JobResources job_resources;
        job_resources.allocated_memory_mb = memory_limit_mb > 0
                                                ? memory_limit_mb
                                                : calculateSafeMemoryLimit(0, thread_count, context.job_resources);
        job_resources.allocated_cpus      = thread_count;

        if (!context.quiet)
        {
            std::cout << "Memory limit: " << formatMemorySize(job_resources.allocated_memory_mb * 1024 * 1024)
                      << std::endl;
        }

        auto processing_context = std::make_shared<ProcessingContext>(temp,
                                                                      pressure,
                                                                      concentration,
                                                                      use_input_temp,
                                                                      use_input_pressure,
                                                                      thread_count,
                                                                      context.extension,
                                                                      context.max_file_size_mb,
                                                                      job_resources);
        processing_context->memory_monitor->set_memory_limit(job_resources.allocated_memory_mb);

        HighLevelEnergyCalculator calculator(
            processing_context, temp, concentration_m, sort_column, true);
        calculator.set_use_input_temp(use_input_temp);
        calculator.set_use_input_pressure(use_input_pressure);
        calculator.set_use_input_concentration(use_input_concentration);
        calculator.set_low_vib_method(low_vib_method);
        calculator.set_ravib(ravib);

        // Pass pre-discovered files directly to avoid re-scanning the directory
        std::vector<HighLevelEnergyData> results = calculator.process_files_with_limits(
            filtered_files, thread_count, job_resources.allocated_memory_mb, context.quiet);

        if (processing_context->error_collector->has_errors())
        {
            auto errors = processing_context->error_collector->get_errors();
            if (!context.quiet)
            {
                std::cerr << "Errors encountered during processing:" << std::endl;
                for (const auto& error : errors)
                {
                    std::cerr << "  " << error << std::endl;
                }
            }
        }

        auto warnings = processing_context->error_collector->get_warnings();
        if (!warnings.empty() && !context.quiet)
        {
            std::cout << "Warnings:" << std::endl;
            for (const auto& warning : warnings)
            {
                std::cout << "  " << warning << std::endl;
            }
        }

        if (results.empty())
        {
            if (!context.quiet)
            {
                std::cout << "No valid " << context.extension << " files processed." << std::endl;
            }
            return processing_context->error_collector->has_errors() ? 1 : 0;
        }

        if (!context.quiet)
        {
            std::cout << "Successfully processed " << results.size() << "/" << filtered_files.size() << " files."
                      << std::endl;
        }

        if (output_format == "csv")
        {
            calculator.print_components_csv_format(results, context.quiet);
        }
        else
        {
            calculator.print_components_format_dynamic(results, context.quiet);
        }

        std::string file_extension = (output_format == "csv") ? ".csv" : ".results";
        std::string output_filename =
            HighLevelEnergyUtils::get_current_directory_name() + "-highLevel-au" + file_extension;

        std::ofstream output_file(output_filename);
        if (output_file.is_open())
        {
            if (output_format == "csv")
            {
                calculator.print_components_csv_format(results, false, &output_file);
            }
            else
            {
                calculator.print_components_format_dynamic(results, false, &output_file);
            }
            output_file.close();

            if (!context.quiet)
            {
                const auto                          end_time = std::chrono::high_resolution_clock::now();
                const std::chrono::duration<double> duration = end_time - start_time;
                std::cout << "\nResults saved to: " << output_filename << std::endl;
                std::cout << "Total execution time: " << std::fixed << std::setprecision(3) << duration.count()
                          << " seconds" << std::endl;

                auto peak_memory = processing_context->memory_monitor->get_peak_usage();
                std::cout << "Peak memory usage: " << formatMemorySize(peak_memory) << std::endl;
            }
        }
        else
        {
            std::cerr << "Warning: Could not save results to " << output_filename << std::endl;
        }

        return processing_context->error_collector->has_errors() ? 1 : 0;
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

