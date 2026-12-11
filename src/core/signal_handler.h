/**
 * @file signal_handler.h
 * @brief Global OS signal handling and graceful shutdown state for ComChemKit
 * @author Le Nhan Pham
 * @date 2026
 *
 * Centralizes graceful shutdown signaling (SIGINT / SIGTERM) so all modules
 * can check shutdown status via `Core::is_shutdown_requested()` or
 * `g_shutdown_requested` without repeating `extern` declarations.
 */

#ifndef CORE_SIGNAL_HANDLER_H
#define CORE_SIGNAL_HANDLER_H

#include <atomic>
#include <csignal>

/// Global flag set asynchronously when SIGINT or SIGTERM is received.
extern std::atomic<bool> g_shutdown_requested;

/// Signal number captured by the OS signal handler (0 if no signal received).
extern volatile std::sig_atomic_t g_shutdown_signal;

namespace Core
{
    /**
     * @brief Check whether a graceful shutdown has been requested (lock-free relaxed read)
     * @return true if SIGINT or SIGTERM has been received, false otherwise
     */
    inline bool is_shutdown_requested() noexcept
    {
        return g_shutdown_requested.load(std::memory_order_relaxed);
    }
}  // namespace Core

/**
 * @brief Register OS signal handlers for graceful shutdown (SIGINT and SIGTERM)
 */
void setup_signal_handlers();

#endif  // CORE_SIGNAL_HANDLER_H
