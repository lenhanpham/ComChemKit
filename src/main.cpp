/**
 * @file main.cpp
 * @brief Main entry point for the ComChemKit application
 * @author Le Nhan Pham
 * @date 2025
 *
 * This file contains the main function and signal handling for the ComChemKit,
 * a high-performance tool for processing Gaussian computational chemistry log files.
 * The application supports various commands including extraction, job checking, and
 * high-level energy calculations.
 *
 * @section Safety, resouce management, and features
 * - Multi-threaded file processing with resource management
 * - Job scheduler integration (SLURM, PBS, SGE, LSF)
 * - Comprehensive error detection and job status checking
 * - High-level energy calculations with thermal corrections
 * - Configurable through configuration files and command-line options
 * - Graceful shutdown handling for long-running operations
 */

#include "core/resource_manager.h"
#include "core/signal_handler.h"
#include "ui/interactive_mode.h"
#include "commands/command_system.h"
#include "utilities/config_manager.h"
#include "utilities/version.h"
#include "commands/command_registry.h"
#include "commands/extract_command.h"
#include "commands/thermo_command.h"
#include "commands/checker_command.h"
#include "commands/high_level_command.h"
#include "commands/extract_au_command.h"
#include "commands/extract_coords_command.h"
#include "commands/create_input_command.h"
#include "commands/ivcoord_command.h"
#include "commands/rmsd_command.h"
#include "commands/marcus_command.h"
#include <iostream>

/**
 * @brief Main entry point for the ComChemKit application
 *
 * The main function handles the complete application lifecycle:
 * 1. Sets up signal handlers for graceful shutdown
 * 2. Initializes the configuration system
 * 3. Parses command-line arguments and options
 * 4. Dispatches to the appropriate command handler
 * 5. Handles exceptions and provides appropriate exit codes
 *
 * @param argc Number of command-line arguments
 * @param argv Array of command-line argument strings
 *
 * @return Exit code: 0 for success, non-zero for various error conditions
 *
 * @section Exit Codes
 * - 0: Successful execution
 * - 1: General error (exceptions, unknown commands, etc.)
 * - Command-specific exit codes may also be returned
 *
 * @section Signal Handling
 * The application installs handlers for SIGINT and SIGTERM to enable graceful
 * shutdown of long-running operations. When these signals are received, the
 * global shutdown flag is set and all threads are notified to terminate cleanly.
 *
 * @section Configuration
 * The configuration system is initialized first, loading settings from:
 * - Default configuration file (.qc_extractor.conf)
 * - User-specified configuration file
 * - Command-line overrides
 *
 * Configuration errors are reported as warnings but don't prevent execution.
 *
 * @section Error Handling
 * All exceptions are caught at the top level to ensure clean termination:
 * - std::exception derived exceptions show the error message
 * - Unknown exceptions show a generic error message
 * - All exceptions result in exit code 1
 *
 * @note This function coordinates the entire application flow and ensures
 *       proper resource cleanup even in error conditions
 */
int main(int argc, char* argv[])
{
    // Initialize configuration system FIRST so commands can access preferences
    if (!g_config_manager.load_config())
    {
        // Configuration loaded with warnings/errors - continue with defaults
        auto errors = g_config_manager.get_load_errors();
        if (!errors.empty())
        {
            std::cerr << "Configuration warnings:" << std::endl;
            for (const auto& error : errors)
            {
                std::cerr << "  " << error << std::endl;
            }
            std::cerr << std::endl;
        }
    }

    // Bootstrap Command Registry
    auto& registry = CommandRegistry::get_instance();
    registry.register_command(std::make_unique<ExtractCommand>());
    registry.register_command(std::make_unique<ThermoCommand>());
    registry.register_command(std::make_unique<CheckerCommand>(CommandType::CHECK_DONE, "check-done", "Check and organize completed calculations"));
    registry.register_command(std::make_unique<CheckerCommand>(CommandType::CHECK_ERRORS, "check-errors", "Check and organize failed calculations"));
    registry.register_command(std::make_unique<CheckerCommand>(CommandType::CHECK_PCM, "check-pcm", "Check and organize PCM failures"));
    registry.register_command(std::make_unique<CheckerCommand>(CommandType::CHECK_IMAGINARY, "check-imaginary", "Check and organize jobs with imaginary frequencies"));
    registry.register_command(std::make_unique<CheckerCommand>(CommandType::CHECK_ALL, "check-all", "Run comprehensive checks for all job types"));
    registry.register_command(std::make_unique<HighLevelCommand>(CommandType::HIGH_LEVEL_KJ, "high-kj", "High-level energies in kJ/mol"));
    registry.register_command(std::make_unique<HighLevelCommand>(CommandType::HIGH_LEVEL_AU, "high-au", "High-level energies in atomic units"));
    registry.register_command(std::make_unique<ExtractAuCommand>());
    registry.register_command(std::make_unique<ExtractCoordsCommand>());
    registry.register_command(std::make_unique<CreateInputCommand>());
    registry.register_command(std::make_unique<IVCoordCommand>());
    registry.register_command(std::make_unique<RmsdCommand>());
    registry.register_command(std::make_unique<MarcusCommand>());

    // Install signal handlers for graceful shutdown
    setup_signal_handlers();

    try
    {
        // Configuration already loaded at startup

        // Check if running without arguments
        bool no_arguments = (argc == 1);


        if (no_arguments)
        {
#ifdef _WIN32
            if (is_standalone_console())
            {
                // Double-clicked in Windows Explorer (sole process on its console)
                print_interactive_welcome();
                return run_interactive_loop();
            }
#endif
            // Invoked from a terminal with no arguments: run default extract command and exit
            std::cout << "Running default EXTRACT command..." << std::endl;
            CommandContext extract_context = CommandParser::parse(1, argv);

            // Show warnings if any
            if (!extract_context.warnings.empty() && !extract_context.quiet)
            {
                for (const auto& warning : extract_context.warnings)
                {
                    std::cerr << warning << std::endl;
                }
                std::cerr << std::endl;
            }

            // Execute EXTRACT and exit
            ICommand* cmd = CommandRegistry::get_instance().get_command("extract");
            int extract_result = cmd ? cmd->execute(extract_context) : 1;

            return extract_result;
        }
        else
        {
#ifdef _WIN32
            // Windows-only option: launch interactive mode via `cck --interactive`
            bool launch_interactive = false;
            bool has_help_flag      = false;
            bool has_quiet_flag     = false;
            for (int i = 1; i < argc; ++i)
            {
                std::string arg = argv[i];
                if (arg == "--interactive")
                {
                    launch_interactive = true;
                }
                else if (arg == "-h" || arg == "--help")
                {
                    has_help_flag = true;
                }
                else if (arg == "-q" || arg == "--quiet")
                {
                    has_quiet_flag = true;
                }
            }
            if (launch_interactive && !has_help_flag)
            {
                if (!has_quiet_flag)
                {
                    print_interactive_welcome();
                }
                return run_interactive_loop();
            }
#endif
            // Parse command and context (will use configuration defaults)
            CommandContext context = CommandParser::parse(argc, argv);

            // Show warnings if any and not in quiet mode
            if (!context.warnings.empty() && !context.quiet)
            {
                for (const auto& warning : context.warnings)
                {
                    std::cerr << warning << std::endl;
                }
                std::cerr << std::endl;
            }

            // Execute based on command type dispatcher
            int command_result = 1;
            std::string cmd_name = CommandParser::get_command_name(context.command);
            ICommand* cmd = CommandRegistry::get_instance().get_command(cmd_name);
            
            if (cmd) {
                command_result = cmd->execute(context);
            } else {
                std::cerr << "Error: Unknown or unregistered command type: " << cmd_name << std::endl;
            }

            return command_result;
        }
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

    return 0;
}
