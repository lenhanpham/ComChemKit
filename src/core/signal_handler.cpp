/**
 * @file signal_handler.cpp
 * @brief Implementation of global OS signal handlers and shutdown flags
 * @author Le Nhan Pham
 * @date 2026
 */

#include "core/signal_handler.h"
#include <atomic>
#include <csignal>

std::atomic<bool>           g_shutdown_requested{false};
volatile std::sig_atomic_t  g_shutdown_signal = 0;

namespace
{
    void signal_handler_func(int signal)
    {
        g_shutdown_signal = signal;
        g_shutdown_requested.store(true);
    }
}  // namespace

void setup_signal_handlers()
{
    std::signal(SIGINT, signal_handler_func);
    std::signal(SIGTERM, signal_handler_func);
}
