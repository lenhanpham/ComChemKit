#include "commands/extract_coords_command.h"
#include "commands/command_helpers.h"
#include "core/signal_handler.h"
#include "ui/help_utils.h"
#include <sstream>
#include <filesystem>
#include <iostream>
#include "extraction/coord_extractor.h"
#include <fstream>
#include <string>
#include <vector>
#include <algorithm>
#include <thread>
#include <atomic>
#include <memory>

std::string ExtractCoordsCommand::get_name() const {
    return "xyz";
}

std::string ExtractCoordsCommand::get_description() const {
    return "Extract coordinates from log files and organize XYZ files";
}

void ExtractCoordsCommand::print_help(const std::string& program_name) const {
    std::string cmd_name = get_name();
    std::cout << "Help for command: " << cmd_name << "\n\n";
    std::cout << "Description: Extract final Cartesian coordinates from Gaussian log files\n";
    std::cout << "             Saves coordinates in XYZ format and organizes based on job status\n\n";
    std::cout << "This command processes specified or all Gaussian log files in the current directory,\n";
    std::cout << "extracts the last set of coordinates, converts to XYZ format, and moves\n";
    std::cout << "the XYZ files to:\n";
    std::cout << "  - {current_dir}_final_coord/   for completed jobs\n";
    std::cout << "  - {current_dir}_running_coord/ for incomplete/failed jobs\n\n";
    std::cout << "Directories are created only if needed.\n\n";
    std::cout << "Additional Options:\n";
    std::cout << "  -f, --files <file1[,file2,...]> Single file or comma-separated list of files to process\n";
    HelpUtils::print_common_options();
    std::cout << "  -h, --help            Show this help message\n";
    std::cout << "  -v, --version         Show version information\n\n";
    std::cout << "Examples:\n";
    std::cout << "  " << program_name << " " << cmd_name << "              # Basic usage\n";
    std::cout << "  " << program_name << " " << cmd_name << " -q           # Quiet mode\n";
    std::cout << "  " << program_name << " " << cmd_name << " -f file1.log,file2.log  # Process specific files\n";
    std::cout << "\n";
}

void ExtractCoordsCommand::parse_args(int argc, char* argv[], int& i, CommandContext& context) {
    std::string arg = argv[i];

    if (arg == "-f" || arg == "--files")
    {
        bool files_found = false;
        // Keep consuming arguments until we hit another option or the end
        while (++i < argc)
        {
            std::string file_arg = argv[i];

            // Check if the argument is another option
            if (file_arg.length() > 1 && file_arg[0] == '-')
            {
                // It's another option, so we're done with files.
                // Decrement i so the main loop can process this new option.
                i--;
                break;
            }

            files_found = true;

            // Process the argument, which may contain multiple filenames separated by commas
            std::replace(file_arg.begin(), file_arg.end(), ',', ' ');
            std::istringstream iss(file_arg);
            std::string        file;
            while (iss >> file)
            {
                if (!file.empty())
                {
                    // Trim whitespace (should be handled by stringstream, but good practice)
                    file.erase(0, file.find_first_not_of(" "));
                    file.erase(file.find_last_not_of(" ") + 1);

                    if (file.empty())
                        continue;

                    bool has_valid_extension = false;
                    for (const auto& ext : context.valid_extensions)
                    {
                        if (file.size() >= ext.size() && file.compare(file.size() - ext.size(), ext.size(), ext) == 0)
                        {
                            has_valid_extension = true;
                            break;
                        }
                    }

                    if (!has_valid_extension)
                    {
                        file += context.extension;
                    }

                    if (!std::filesystem::exists(file))
                    {
                        context.warnings.push_back("Specified file does not exist: " + file);
                    }

                    specific_files.push_back(file);
                }
            }
        }

        if (!files_found)
        {
            context.warnings.push_back("--files requires a filename or list of filenames");
        }
    }
}



int ExtractCoordsCommand::execute(const CommandContext& context)
{

    try
    {
        std::vector<std::string> log_files;
        if (!specific_files.empty())
        {
            // Use specified files
            log_files = specific_files;
            // Filter out invalid files and ensure they exist
            log_files.erase(std::remove_if(log_files.begin(),
                                           log_files.end(),
                                           [&](const std::string& file) {
                                               bool exists = std::filesystem::exists(file);
                                               if (!exists && !context.quiet)
                                               {
                                                   std::cerr << "Warning: File not found: " << file << std::endl;
                                               }
                                               return !exists || !JobCheckerUtils::is_valid_log_file(
                                                                     file, context.max_file_size_mb);
                                           }),
                            log_files.end());
        }
        else
        {
            log_files = CommandHelpers::discover_log_files(context);
        }

        if (log_files.empty())
        {
            CommandHelpers::print_no_files_found(context);
            return 0;
        }

        auto processing_context = CommandHelpers::create_processing_context(context, log_files.size());

        CoordExtractor extractor(processing_context, context.quiet);

        ExtractSummary summary = extractor.extract_coordinates(log_files);

        extractor.print_summary(summary, "Coordinate extraction");

        if (!context.quiet)
        {
            printResourceUsage(*processing_context, context.quiet);
            auto errors = processing_context->error_collector->get_errors();
            if (!errors.empty())
            {
                std::cout << "\nErrors encountered:" << std::endl;
                for (const auto& err : errors)
                {
                    std::cout << "  " << err << std::endl;
                }
            }
        }

        return summary.failed_files > 0 || !processing_context->error_collector->get_errors().empty() ? 1 : 0;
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

