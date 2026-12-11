/**
 * @file interactive_mode.h
 * @brief Interactive mode functionality on Windows
 * @author Le Nhan Pham
 * @date 2025
 *
 * This header declares functions for the interactive command-line interface
 * of the ComChemKit application.
 */

#ifndef INTERACTIVE_MODE_H
#define INTERACTIVE_MODE_H

#include <string>

// Forward declarations for command objects if necessary
struct CommandContext;

/**
 * @brief Detect whether the process owns a standalone console window (Windows double-click)
 *
 * On Windows, returns true when this process is the sole process attached to its
 * console (i.e. launched by double-clicking the executable in File Explorer rather
 * than from an existing terminal such as PowerShell, Command Prompt, Windows Terminal,
 * or Git Bash). Always returns false on non-Windows platforms.
 *
 * @return true if running in a standalone console window, false otherwise
 */
bool is_standalone_console();

/**
 * @brief Print the welcome banner shown when entering interactive mode
 */
void print_interactive_welcome();

/**
 * @brief Interactive command loop for ComChemKit interactive mode
 *
 * This function provides an interactive shell where users can enter ComChemKit
 * commands as well as common shell/directory commands. It reads commands from
 * stdin (with TAB completion on Windows) and processes them using the existing
 * command parsing system.
 *
 * @return Exit code when the interactive loop terminates
 */
int run_interactive_loop();

/**
 * @brief Check if a command is a shell command that should be executed directly
 * @param cmd Command string to check
 * @return true if the command is a shell command, false otherwise
 */
bool is_shell_command(const std::string& cmd);

/**
 * @brief Check if a command is a directory-related command
 * @param cmd Command string to check
 * @return true if the command is a directory command, false otherwise
 */
bool is_directory_command(const std::string& cmd);

/**
 * @brief Check if a command is a utility command that needs special handling
 * @param cmd Command string to check
 * @return true if the command is a utility command, false otherwise
 */
bool is_utility_command(const std::string& cmd);

/**
 * @brief Execute a utility command
 * @param cmd The utility command to execute
 * @return Exit code (0 for success, non-zero for failure)
 */
int execute_utility_command(const std::string& cmd);

/**
 * @brief Execute a directory-related command natively
 * @param cmd Command string to execute
 * @return exit code (0 for success, non-zero for failure)
 */
int execute_directory_command(const std::string& cmd);

#endif  // INTERACTIVE_MODE_H