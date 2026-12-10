/**
 * @file high_level_energy.cpp
 * @brief High-throughput single-pass implementation of high-level energy calculations
 * @author Le Nhan Pham
 * @date 2025
 *
 * Implements single-pass 128 KB chunked std::string_view streaming and lock-free
 * dynamic work-stealing for high-kj, high-au, and extract-au calculations.
 */

#include "high_level/high_level_energy.h"
#include "extraction/qc_extractor.h"
#include "thermo/thermo.h"
#include "utilities/metadata.h"
#include "utilities/utils.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#if HAS_EXECUTION_POLICIES
    #include <execution>
#endif

extern std::atomic<bool> g_shutdown_requested;

#ifdef _WIN32
    #define WIN32_LEAN_AND_MEAN
    #include <windows.h>
#else
    #include <sys/sysinfo.h>
    #include <unistd.h>
#endif

namespace
{
    /// Per-thread sequential read chunk size (128 KB minimizes read() syscalls while staying L2-resident).
    constexpr size_t STREAM_CHUNK_BYTES = 128 * 1024;

    /// Backward read window for EOF status extraction on multi-chunk files (4 KB holds ~55 Gaussian lines).
    constexpr std::streamoff TAIL_WINDOW_BYTES = 4096;

    /// Number of trailing lines inspected for job termination status.
    constexpr size_t STATUS_TAIL_LINES = 10;

    /**
     * @brief Strip leading ASCII spaces and horizontal tabs from a string_view.
     */
    inline std::string_view ltrim_sv(std::string_view sv) noexcept
    {
        size_t i = 0;
        while (i < sv.size() && (sv[i] == ' ' || sv[i] == '\t'))
        {
            ++i;
        }
        return sv.substr(i);
    }

    /**
     * @brief Fast prefix check on string_view without exceptions.
     */
    inline bool starts_with_sv(std::string_view sv, std::string_view prefix) noexcept
    {
        return sv.size() >= prefix.size() && std::memcmp(sv.data(), prefix.data(), prefix.size()) == 0;
    }

    /**
     * @brief Parse a floating-point token from a string_view with zero heap allocations.
     *
     * Uses C++17 std::from_chars when floating-point charconv is supported by the
     * standard library, falling back to a 64-byte stack buffer + std::strtod for
     * older cluster toolchains (e.g. GCC 9/10) or Fortran 'D'/'d' exponents.
     *
     * @param tok Whitespace-trimmed numeric token.
     * @param out Parsed finite double value on success.
     * @return true if the entire token parsed to a finite double, false otherwise.
     */
    inline bool parse_double_sv(std::string_view tok, double& out) noexcept
    {
        if (tok.empty() || tok.size() >= 63)
        {
            return false;
        }

#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
        if (tok.find_first_of("Dd") == std::string_view::npos)
        {
            std::string_view clean = tok;
            if (clean.front() == '+')
            {
                clean.remove_prefix(1);
            }
            if (!clean.empty())
            {
                double val        = 0.0;
                auto [ptr, ec]    = std::from_chars(clean.data(), clean.data() + clean.size(), val);
                if (ec == std::errc{} && ptr == clean.data() + clean.size() && std::isfinite(val))
                {
                    out = val;
                    return true;
                }
            }
            return false;
        }
#endif

        char buf[64];
        for (size_t i = 0; i < tok.size(); ++i)
        {
            const char c = tok[i];
            buf[i]       = (c == 'D' || c == 'd') ? 'E' : c;
        }
        buf[tok.size()] = '\0';

        char*  endptr = nullptr;
        double val    = std::strtod(buf, &endptr);
        if (endptr == buf + tok.size() && std::isfinite(val))
        {
            out = val;
            return true;
        }
        return false;
    }

    /**
     * @brief Extract the 1-based Nth whitespace-delimited token from a line and parse it as double.
     *
     * @param line Input line view.
     * @param field_1based 1-based field index (matching awk $N / istringstream token count).
     * @param out Parsed double output.
     * @return true if the token exists and parsed to a finite double.
     */
    inline bool extract_nth_double(std::string_view line, int field_1based, double& out) noexcept
    {
        size_t       pos = 0;
        const size_t n   = line.size();
        int          idx = 0;

        while (pos < n)
        {
            while (pos < n && (line[pos] == ' ' || line[pos] == '\t'))
            {
                ++pos;
            }
            if (pos >= n)
            {
                break;
            }
            const size_t start = pos;
            while (pos < n && line[pos] != ' ' && line[pos] != '\t')
            {
                ++pos;
            }
            if (++idx == field_1based)
            {
                return parse_double_sv(line.substr(start, pos - start), out);
            }
        }
        return false;
    }

    /**
     * @brief Match "Kelvin.\\s+Pressure" without std::regex overhead.
     */
    inline bool has_kelvin_pressure(std::string_view line) noexcept
    {
        const size_t k = line.find("Kelvin.");
        if (k == std::string_view::npos)
        {
            return false;
        }
        size_t p = k + 7;
        if (p >= line.size() || (line[p] != ' ' && line[p] != '\t'))
        {
            return false;
        }
        while (p < line.size() && (line[p] == ' ' || line[p] == '\t'))
        {
            ++p;
        }
        return starts_with_sv(line.substr(p), "Pressure");
    }

    /**
     * @brief Scan a "Frequencies -- ..." line and update the minimum vibrational frequency.
     *
     * Matches the exact token delimiter "--" (ignoring "---" HPModes lines).
     */
    inline void scan_frequencies_line(std::string_view line, double& min_freq, bool& has_freq) noexcept
    {
        size_t       pos             = 0;
        const size_t n               = line.size();
        bool         after_delimiter = false;

        while (pos < n)
        {
            while (pos < n && (line[pos] == ' ' || line[pos] == '\t'))
            {
                ++pos;
            }
            if (pos >= n)
            {
                break;
            }
            const size_t start = pos;
            while (pos < n && line[pos] != ' ' && line[pos] != '\t')
            {
                ++pos;
            }
            const std::string_view tok = line.substr(start, pos - start);
            if (!after_delimiter)
            {
                if (tok == "--")
                {
                    after_delimiter = true;
                }
            }
            else
            {
                double val = 0.0;
                if (parse_double_sv(tok, val))
                {
                    if (!has_freq || val < min_freq)
                    {
                        min_freq = val;
                        has_freq = true;
                    }
                }
            }
        }
    }

    /**
     * @brief Evaluate Gaussian termination status from a string_view containing the last N lines.
     *
     * Replicates determine_job_status() rules:
     * - "Normal" in last N lines -> "DONE"
     * - "Error" (without "Error on", e.g. PCM polarization charge diagnostic) -> "ERROR"
     * - Otherwise -> "UNDONE"
     */
    std::string evaluate_status_from_tail_lines(std::string_view tail_lines)
    {
        if (tail_lines.find("Normal") != std::string_view::npos)
        {
            return "DONE";
        }

        bool   has_error    = false;
        bool   has_error_on = false;
        size_t pos          = 0;
        while (pos < tail_lines.size())
        {
            const size_t nl   = tail_lines.find('\n', pos);
            const size_t end  = (nl == std::string_view::npos) ? tail_lines.size() : nl;
            std::string_view line = tail_lines.substr(pos, end - pos);
            if (!line.empty() && line.back() == '\r')
            {
                line.remove_suffix(1);
            }

            if (line.find("Error") != std::string_view::npos)
            {
                has_error = true;
                if (line.find("Error on") != std::string_view::npos)
                {
                    has_error_on = true;
                }
            }
            if (nl == std::string_view::npos)
            {
                break;
            }
            pos = nl + 1;
        }

        if (has_error && !has_error_on)
        {
            return "ERROR";
        }
        return "UNDONE";
    }

    /**
     * @brief Extract the last `max_lines` lines from a raw byte window.
     *
     * @param window Trailing bytes of the file.
     * @param is_complete_file True if `window` starts at byte 0 of the file.
     * @param max_lines Desired number of trailing lines.
     * @param out_slice Receives the slice spanning the last `max_lines` lines.
     * @return true if `window` contained all `max_lines` lines (or the entire file).
     */
    bool slice_last_n_lines(std::string_view  window,
                            bool              is_complete_file,
                            size_t            max_lines,
                            std::string_view& out_slice) noexcept
    {
        if (window.empty())
        {
            out_slice = window;
            return true;
        }

        std::string_view trimmed = window;
        if (trimmed.back() == '\n')
        {
            trimmed.remove_suffix(1);
        }

        size_t lines_found = 0;
        size_t pos         = trimmed.size();
        while (pos > 0)
        {
            --pos;
            if (trimmed[pos] == '\n')
            {
                if (++lines_found == max_lines)
                {
                    ++pos;
                    out_slice = window.substr(pos);
                    return true;
                }
            }
        }

        if (is_complete_file)
        {
            out_slice = window;
            return true;
        }
        return false;
    }

    /**
     * @brief Stream a file sequentially in 128 KB chunks and invoke `on_line(std::string_view)` per line.
     *
     * Coordinates file handles via `ProcessingContext::file_manager`, tracks only the
     * actual 128 KB stream buffer in `MemoryMonitor`, and optionally extracts the
     * 10-line EOF termination status without re-opening the file.
     *
     * @tparam LineFn Callable accepting `std::string_view`.
     * @param filename Path to file to read.
     * @param context Optional shared ProcessingContext for handle/memory/error management.
     * @param has_context Whether `context` is active.
     * @param out_tail_status Optional pointer receiving "DONE" / "ERROR" / "UNDONE".
     * @param on_line Callback invoked for every line (CR-stripped).
     * @return true if file opened and streamed, false if file could not be opened.
     */
    template <typename LineFn>
    bool stream_file_lines(const std::string&                        filename,
                           const std::shared_ptr<ProcessingContext>& context,
                           bool                                      has_context,
                           std::string*                              out_tail_status,
                           LineFn&&                                  on_line)
    {
        std::unique_ptr<FileHandleManager::FileGuard> file_guard;
        if (has_context && context && context->file_manager)
        {
            file_guard = std::make_unique<FileHandleManager::FileGuard>(context->file_manager->acquire());
            if (!file_guard->is_acquired())
            {
                if (context->error_collector)
                {
                    context->error_collector->add_warning("No file handles available for: " + filename);
                }
                return false;
            }
        }

        std::ifstream file(filename, std::ios::binary | std::ios::ate);
        if (!file.is_open())
        {
            return false;
        }

        const std::streamoff raw_size = file.tellg();
        if (raw_size < 0)
        {
            return false;
        }
        if (raw_size == 0)
        {
            if (out_tail_status)
            {
                *out_tail_status = "UNDONE";
            }
            return true;
        }
        file.seekg(0, std::ios::beg);

        const size_t max_size_mb =
            (has_context && context) ? context->max_file_size_mb : DEFAULT_MAX_FILE_SIZE_MB;
        const size_t max_bytes = max_size_mb * 1024ULL * 1024ULL;
        size_t       bytes_remaining = static_cast<size_t>(raw_size);
        if (bytes_remaining > max_bytes)
        {
            if (has_context && context && context->error_collector)
            {
                context->error_collector->add_warning(
                    "File too large (" + std::to_string(bytes_remaining / (1024 * 1024)) + "MB > " +
                    std::to_string(max_size_mb) + "MB), truncating: " + filename);
            }
            bytes_remaining = max_bytes;
        }

        struct BufferMemoryGuard
        {
            std::shared_ptr<MemoryMonitor> monitor;
            size_t                         bytes;
            BufferMemoryGuard(std::shared_ptr<MemoryMonitor> m, size_t b) : monitor(std::move(m)), bytes(b)
            {
                if (monitor)
                {
                    monitor->add_usage(bytes);
                }
            }
            ~BufferMemoryGuard()
            {
                if (monitor)
                {
                    monitor->remove_usage(bytes);
                }
            }
        };

        std::shared_ptr<MemoryMonitor> mem_mon =
            (has_context && context) ? context->memory_monitor : nullptr;
        if (mem_mon && !mem_mon->can_allocate(STREAM_CHUNK_BYTES))
        {
            throw std::runtime_error("Insufficient memory to process " + filename);
        }
        BufferMemoryGuard mem_guard(mem_mon, STREAM_CHUNK_BYTES);

        thread_local std::vector<char> buf(STREAM_CHUNK_BYTES);
        if (buf.size() < STREAM_CHUNK_BYTES)
        {
            buf.resize(STREAM_CHUNK_BYTES);
        }

        size_t carry             = 0;
        size_t chunks_read       = 0;
        size_t first_chunk_bytes = 0;

        while (bytes_remaining > 0)
        {
            if (g_shutdown_requested.load(std::memory_order_relaxed))
            {
                throw std::runtime_error("Processing interrupted by shutdown signal");
            }

            if (carry == buf.size())
            {
                buf.resize(buf.size() * 2);
            }

            const size_t space   = buf.size() - carry;
            const size_t to_read = std::min(space, bytes_remaining);
            file.read(buf.data() + carry, static_cast<std::streamsize>(to_read));
            const auto got = static_cast<size_t>(file.gcount());
            if (got == 0)
            {
                break;
            }

            bytes_remaining -= got;
            ++chunks_read;
            const size_t valid = carry + got;
            if (chunks_read == 1)
            {
                first_chunk_bytes = valid;
            }

            const char* data       = buf.data();
            size_t      line_start = 0;
            while (line_start < valid)
            {
                const void* nl_ptr = std::memchr(data + line_start, '\n', valid - line_start);
                if (!nl_ptr)
                {
                    break;
                }
                const size_t nl_pos   = static_cast<size_t>(static_cast<const char*>(nl_ptr) - data);
                size_t       line_len = nl_pos - line_start;
                if (line_len > 0 && data[line_start + line_len - 1] == '\r')
                {
                    --line_len;
                }
                on_line(std::string_view(data + line_start, line_len));
                line_start = nl_pos + 1;
            }

            carry = valid - line_start;
            if (carry > 0 && bytes_remaining > 0 && !file.eof())
            {
                std::memmove(buf.data(), data + line_start, carry);
            }
            else if (carry > 0)
            {
                size_t line_len = carry;
                if (line_len > 0 && data[line_start + line_len - 1] == '\r')
                {
                    --line_len;
                }
                on_line(std::string_view(data + line_start, line_len));
                carry = 0;
            }
        }

        if (carry > 0)
        {
            size_t line_len = carry;
            if (line_len > 0 && buf[line_len - 1] == '\r')
            {
                --line_len;
            }
            on_line(std::string_view(buf.data(), line_len));
            carry = 0;
        }

        if (out_tail_status)
        {
            std::string_view tail_slice;
            if (chunks_read == 1 &&
                slice_last_n_lines(
                    std::string_view(buf.data(), first_chunk_bytes), true, STATUS_TAIL_LINES, tail_slice))
            {
                *out_tail_status = evaluate_status_from_tail_lines(tail_slice);
            }
            else
            {
                const std::streamoff tail_len    = std::min<std::streamoff>(raw_size, TAIL_WINDOW_BYTES);
                const std::streamoff tail_offset = raw_size - tail_len;
                file.clear();
                file.seekg(tail_offset, std::ios::beg);
                file.read(buf.data(), tail_len);
                const auto got_tail = static_cast<size_t>(file.gcount());

                if (slice_last_n_lines(
                        std::string_view(buf.data(), got_tail), tail_offset == 0, STATUS_TAIL_LINES, tail_slice))
                {
                    *out_tail_status = evaluate_status_from_tail_lines(tail_slice);
                }
                else
                {
                    file.close();
                    const std::string fallback_tail =
                        Utils::read_file_unified(filename, FileReadMode::TAIL, STATUS_TAIL_LINES);
                    *out_tail_status = evaluate_status_from_tail_lines(fallback_tail);
                }
            }
        }

        return true;
    }

    /**
     * @brief Identify QC program from the first <= 200 lines of an already-loaded chunk buffer.
     *
     * Mirrors util::deterprog() priority order without an extra file open/rewind.
     */
    std::string identify_program_from_chunk(std::string_view first_chunk,
                                            bool             is_complete_file,
                                            bool&            need_fallback)
    {
        need_fallback = false;
        bool is_xtb = false, is_gau = false, is_orca = false, is_gamess = false;
        bool is_nw = false, is_cp2k = false, is_vasp = false, is_qchem = false;

        size_t pos        = 0;
        int    line_count = 0;
        while (pos < first_chunk.size() && line_count < 200)
        {
            const size_t     nl   = first_chunk.find('\n', pos);
            const size_t     end  = (nl == std::string_view::npos) ? first_chunk.size() : nl;
            std::string_view line = first_chunk.substr(pos, end - pos);

            if (!is_xtb && line.find("generated by the xtb code") != std::string_view::npos)
                is_xtb = true;
            if (!is_gau && (line.find("Gaussian, Inc") != std::string_view::npos ||
                            line.find("Entering Gaussian System") != std::string_view::npos))
                is_gau = true;
            if (!is_orca && line.find("O   R   C   A") != std::string_view::npos)
                is_orca = true;
            if (!is_gamess && line.find("GAMESS") != std::string_view::npos)
                is_gamess = true;
            if (!is_nw && line.find("Northwest Computational Chemistry Package") != std::string_view::npos)
                is_nw = true;
            if (!is_cp2k && line.find("CP2K|") != std::string_view::npos)
                is_cp2k = true;
            if (!is_vasp && line.find("vasp") != std::string_view::npos)
                is_vasp = true;
            if (!is_qchem && line.find("Welcome to Q-Chem") != std::string_view::npos)
                is_qchem = true;

            ++line_count;
            if (nl == std::string_view::npos)
            {
                break;
            }
            pos = nl + 1;
        }

        if (is_xtb)    return "xTB";
        if (is_gau)    return "Gaussian";
        if (is_orca)   return "ORCA";
        if (is_gamess) return "GAMESS-US";
        if (is_nw)     return "NWChem";
        if (is_cp2k)   return "CP2K";
        if (is_vasp)   return "VASP";
        if (is_qchem)  return "Q-Chem";

        if (!is_complete_file && line_count < 200)
        {
            need_fallback = true;
        }
        return "Unknown";
    }

    // Delegate header printing to Metadata module
    void print_header_box(std::ostream& out)
    {
        out << Metadata::header();
    }

}  // namespace

// =============================================================================
// HighLevelEnergyCalculator Implementation
// =============================================================================

HighLevelEnergyCalculator::HighLevelEnergyCalculator(double temp,
                                                     double concentration_m,
                                                     int    sort_column,
                                                     bool   is_au_format)
    : temperature_(temp), concentration_m_(concentration_m), concentration_mol_m3_(concentration_m * 1000.0),
      sort_column_(sort_column), is_au_format_(is_au_format), context_(nullptr), has_context_(false)
{}

HighLevelEnergyCalculator::HighLevelEnergyCalculator(std::shared_ptr<ProcessingContext> context,
                                                     double                             temp,
                                                     double                             concentration_m,
                                                     int                                sort_column,
                                                     bool                               is_au_format)
    : temperature_(temp), concentration_m_(concentration_m), concentration_mol_m3_(concentration_m * 1000.0),
      sort_column_(sort_column), is_au_format_(is_au_format), context_(std::move(context)), has_context_(true)
{
    if (context_)
    {
        if (!validate_processing_context())
        {
            context_->error_collector->add_warning("Processing context validation failed, falling back to basic mode");
            has_context_ = false;
        }
    }
    else
    {
        has_context_ = false;
    }
}

bool HighLevelEnergyCalculator::parse_high_level_file_stream(const std::string& filename, HighLevelEnergyData& data)
{
    bool        found_scf = false;
    std::string status    = "UNDONE";

    const bool ok = stream_file_lines(
        filename, context_, has_context_, &status, [&](std::string_view line) {
            if (!data.has_scrf && line.find("scrf") != std::string_view::npos)
            {
                data.has_scrf = true;
            }

            const std::string_view t = ltrim_sv(line);
            if (t.empty())
            {
                return;
            }

            switch (t.front())
            {
                case 'S':
                    if (starts_with_sv(t, "SCF Done"))
                    {
                        double val = 0.0;
                        if (extract_nth_double(t, 5, val))
                        {
                            data.scf_high = val;
                            found_scf     = true;
                        }
                    }
                    break;
                case 'T':
                    if (starts_with_sv(t, "Total Energy, E(CIS"))
                    {
                        double val = 0.0;
                        if (extract_nth_double(t, 5, val))
                        {
                            data.scf_td_high = val;
                        }
                    }
                    else if (starts_with_sv(t, "Total energy after correction"))
                    {
                        double val = 0.0;
                        if (extract_nth_double(t, 6, val))
                        {
                            data.scf_clr_high = val;
                        }
                    }
                    break;
                case 'A':
                    if (starts_with_sv(t, "After PCM corrections, the energy is"))
                    {
                        double val = 0.0;
                        if (extract_nth_double(t, 7, val))
                        {
                            data.scf_equi_high = val;
                        }
                    }
                    break;
                default:
                    break;
            }
        });

    if (!ok)
    {
        if (has_context_ && context_->error_collector)
        {
            context_->error_collector->add_warning("Cannot read file: " + filename);
        }
        data.status = "UNKNOWN";
        return false;
    }

    if (!found_scf && has_context_ && context_->error_collector)
    {
        context_->error_collector->add_warning("Pattern 'SCF Done' not found in: " + filename);
    }

    data.status = std::move(status);
    return true;
}

bool HighLevelEnergyCalculator::parse_low_level_thermal_stream(const std::string&   parent_file,
                                                               HighLevelEnergyData& data)
{
    bool   found_scf  = false;
    bool   found_zpe  = false;
    bool   found_tc_h = false;
    bool   found_tc_g = false;
    bool   found_tc_e = false;
    bool   has_freq   = false;
    double min_freq   = 0.0;
    double file_temp  = 0.0;

    const bool ok = stream_file_lines(
        parent_file, context_, has_context_, nullptr, [&](std::string_view line) {
            const std::string_view t = ltrim_sv(line);
            if (t.empty())
            {
                return;
            }

            switch (t.front())
            {
                case 'S':
                    if (starts_with_sv(t, "SCF Done"))
                    {
                        double val = 0.0;
                        if (extract_nth_double(t, 5, val))
                        {
                            data.scf_low = val;
                            found_scf    = true;
                        }
                    }
                    break;
                case 'Z':
                    if (starts_with_sv(t, "Zero-point correction"))
                    {
                        double val = 0.0;
                        if (extract_nth_double(t, 3, val))
                        {
                            data.zpe  = val;
                            found_zpe = true;
                        }
                    }
                    break;
                case 'T':
                    if (starts_with_sv(t, "Thermal correction to "))
                    {
                        const std::string_view rest = t.substr(22);
                        if (starts_with_sv(rest, "Enthalpy"))
                        {
                            double val = 0.0;
                            if (extract_nth_double(t, 5, val))
                            {
                                data.tc_enthalpy = val;
                                found_tc_h       = true;
                            }
                        }
                        else if (starts_with_sv(rest, "Gibbs Free Energy"))
                        {
                            double val = 0.0;
                            if (extract_nth_double(t, 7, val))
                            {
                                data.tc_gibbs = val;
                                found_tc_g    = true;
                            }
                        }
                        else if (starts_with_sv(rest, "Energy"))
                        {
                            double val = 0.0;
                            if (extract_nth_double(t, 5, val))
                            {
                                data.tc_energy = val;
                                found_tc_e     = true;
                            }
                        }
                    }
                    else if (starts_with_sv(t, "Total Energy, E(CIS"))
                    {
                        double val = 0.0;
                        if (extract_nth_double(t, 5, val))
                        {
                            data.scf_td_low = val;
                        }
                    }
                    else if (!use_input_temp_ && starts_with_sv(t, "Temperature") && has_kelvin_pressure(t))
                    {
                        double val = 0.0;
                        if (extract_nth_double(t, 2, val))
                        {
                            file_temp = val;
                        }
                    }
                    break;
                case 'F':
                    if (starts_with_sv(t, "Frequencies"))
                    {
                        scan_frequencies_line(t, min_freq, has_freq);
                    }
                    break;
                default:
                    break;
            }
        });

    if (!ok)
    {
        if (has_context_ && context_->error_collector)
        {
            context_->error_collector->add_error("Parent file not found: " + parent_file);
        }
        return false;
    }

    if (has_context_ && context_->error_collector)
    {
        if (!found_scf)
            context_->error_collector->add_warning("Pattern 'SCF Done' not found in: " + parent_file);
        if (!found_zpe)
            context_->error_collector->add_warning("Pattern 'Zero-point correction' not found in: " + parent_file);
        if (!found_tc_h)
            context_->error_collector->add_warning(
                "Pattern 'Thermal correction to Enthalpy' not found in: " + parent_file);
        if (!found_tc_g)
            context_->error_collector->add_warning(
                "Pattern 'Thermal correction to Gibbs Free Energy' not found in: " + parent_file);
        if (!found_tc_e)
            context_->error_collector->add_warning(
                "Pattern 'Thermal correction to Energy' not found in: " + parent_file);

        if (data.zpe == 0.0 && data.tc_enthalpy == 0.0 && data.tc_gibbs == 0.0)
        {
            context_->error_collector->add_warning("No thermal corrections found in: " + parent_file);
        }
    }

    data.final_scf_low    = (data.scf_td_low != 0.0) ? data.scf_td_low : data.scf_low;
    data.lowest_frequency = has_freq ? min_freq : 0.0;

    if (use_input_temp_)
    {
        data.temperature = temperature_;
    }
    else if (file_temp > 0.0 && HighLevelEnergyUtils::validate_temperature(file_temp))
    {
        data.temperature = file_temp;
    }
    else
    {
        data.temperature = temperature_;
        if (has_context_ && context_->error_collector && file_temp > 0.0)
        {
            context_->error_collector->add_warning("Invalid temperature (" + std::to_string(file_temp) +
                                                   ") found in " + parent_file + ", using default");
        }
    }

    return true;
}

bool HighLevelEnergyCalculator::parse_single_file_stream(const std::string& filename, HighLevelEnergyData& data)
{
    bool        found_scf  = false;
    bool        found_zpe  = false;
    bool        found_tc_h = false;
    bool        found_tc_g = false;
    bool        found_tc_e = false;
    bool        has_freq   = false;
    double      min_freq   = 0.0;
    double      file_temp  = 0.0;
    std::string status     = "UNDONE";

    const bool ok = stream_file_lines(
        filename, context_, has_context_, &status, [&](std::string_view line) {
            if (!data.has_scrf && line.find("scrf") != std::string_view::npos)
            {
                data.has_scrf = true;
            }

            const std::string_view t = ltrim_sv(line);
            if (t.empty())
            {
                return;
            }

            switch (t.front())
            {
                case 'S':
                    if (starts_with_sv(t, "SCF Done"))
                    {
                        double val = 0.0;
                        if (extract_nth_double(t, 5, val))
                        {
                            data.scf_high = val;
                            data.scf_low  = val;
                            found_scf     = true;
                        }
                    }
                    break;
                case 'A':
                    if (starts_with_sv(t, "After PCM corrections, the energy is"))
                    {
                        double val = 0.0;
                        if (extract_nth_double(t, 7, val))
                        {
                            data.scf_equi_high = val;
                        }
                    }
                    break;
                case 'Z':
                    if (starts_with_sv(t, "Zero-point correction"))
                    {
                        double val = 0.0;
                        if (extract_nth_double(t, 3, val))
                        {
                            data.zpe  = val;
                            found_zpe = true;
                        }
                    }
                    break;
                case 'T':
                    if (starts_with_sv(t, "Thermal correction to "))
                    {
                        const std::string_view rest = t.substr(22);
                        if (starts_with_sv(rest, "Enthalpy"))
                        {
                            double val = 0.0;
                            if (extract_nth_double(t, 5, val))
                            {
                                data.tc_enthalpy = val;
                                found_tc_h       = true;
                            }
                        }
                        else if (starts_with_sv(rest, "Gibbs Free Energy"))
                        {
                            double val = 0.0;
                            if (extract_nth_double(t, 7, val))
                            {
                                data.tc_gibbs = val;
                                found_tc_g    = true;
                            }
                        }
                        else if (starts_with_sv(rest, "Energy"))
                        {
                            double val = 0.0;
                            if (extract_nth_double(t, 5, val))
                            {
                                data.tc_energy = val;
                                found_tc_e     = true;
                            }
                        }
                    }
                    else if (starts_with_sv(t, "Total Energy, E(CIS"))
                    {
                        double val = 0.0;
                        if (extract_nth_double(t, 5, val))
                        {
                            data.scf_td_high = val;
                            data.scf_td_low  = val;
                        }
                    }
                    else if (starts_with_sv(t, "Total energy after correction"))
                    {
                        double val = 0.0;
                        if (extract_nth_double(t, 6, val))
                        {
                            data.scf_clr_high = val;
                        }
                    }
                    else if (!use_input_temp_ && starts_with_sv(t, "Temperature") && has_kelvin_pressure(t))
                    {
                        double val = 0.0;
                        if (extract_nth_double(t, 2, val))
                        {
                            file_temp = val;
                        }
                    }
                    break;
                case 'F':
                    if (starts_with_sv(t, "Frequencies"))
                    {
                        scan_frequencies_line(t, min_freq, has_freq);
                    }
                    break;
                default:
                    break;
            }
        });

    if (!ok)
    {
        if (has_context_ && context_->error_collector)
        {
            context_->error_collector->add_error("Parent file not found: " + filename);
        }
        data.status = "ERROR";
        return false;
    }

    if (has_context_ && context_->error_collector)
    {
        if (!found_scf)
            context_->error_collector->add_warning("Pattern 'SCF Done' not found in: " + filename);
        if (!found_zpe)
            context_->error_collector->add_warning("Pattern 'Zero-point correction' not found in: " + filename);
        if (!found_tc_h)
            context_->error_collector->add_warning(
                "Pattern 'Thermal correction to Enthalpy' not found in: " + filename);
        if (!found_tc_g)
            context_->error_collector->add_warning(
                "Pattern 'Thermal correction to Gibbs Free Energy' not found in: " + filename);
        if (!found_tc_e)
            context_->error_collector->add_warning(
                "Pattern 'Thermal correction to Energy' not found in: " + filename);

        if (data.zpe == 0.0 && data.tc_enthalpy == 0.0 && data.tc_gibbs == 0.0)
        {
            context_->error_collector->add_warning("No thermal corrections found in: " + filename);
        }
    }

    data.lowest_frequency = has_freq ? min_freq : 0.0;
    data.status           = std::move(status);

    if (use_input_temp_)
    {
        data.temperature = temperature_;
    }
    else if (file_temp > 0.0 && HighLevelEnergyUtils::validate_temperature(file_temp))
    {
        data.temperature = file_temp;
    }
    else
    {
        data.temperature = temperature_;
        if (has_context_ && context_->error_collector && file_temp > 0.0)
        {
            context_->error_collector->add_warning("Invalid temperature (" + std::to_string(file_temp) +
                                                   ") found in " + filename + ", using default");
        }
    }

    return true;
}

HighLevelEnergyData HighLevelEnergyCalculator::calculate_high_level_energy(const std::string& high_level_file)
{
    HighLevelEnergyData data(high_level_file);
    data.temperature = temperature_;

    try
    {
        // Pass 1: Single-pass stream over high-level electronic energy file (./<file>)
        parse_high_level_file_stream(high_level_file, data);

        // Priority order: equilibrium PCM > CLR > CIS/TD > SCF Done
        if (data.scf_equi_high != 0.0)
        {
            data.final_scf_high = data.scf_equi_high;
        }
        else if (data.scf_clr_high != 0.0)
        {
            data.final_scf_high = data.scf_clr_high;
        }
        else if (data.scf_td_high != 0.0)
        {
            data.final_scf_high = data.scf_td_high;
        }
        else
        {
            data.final_scf_high = data.scf_high;
        }

        // Pass 2: Extract low-level thermal data + lowest frequency from parent directory (../<file>).
        // Invoke OpenThermo recalculation when -T, -P, or -conc was specified by the user.
        const std::string parent_file      = get_parent_file(high_level_file);
        const bool        used_thermo_path = (use_input_temp_ || use_input_pressure_ || use_input_concentration_);
        if (used_thermo_path)
        {
            if (!extract_low_level_thermal_data_thermo(parent_file, data))
            {
                throw std::runtime_error("Failed to extract thermal data from " + parent_file);
            }
        }
        else
        {
            if (!parse_low_level_thermal_stream(parent_file, data))
            {
                throw std::runtime_error("Failed to extract thermal data from " + parent_file);
            }
        }

        // Derived thermodynamic quantities
        data.tc_only          = calculate_thermal_only(data.tc_energy, data.zpe);
        data.ts_value         = data.tc_enthalpy - data.tc_gibbs;
        data.enthalpy_hartree = data.final_scf_high + data.tc_enthalpy;
        data.gibbs_hartree    = data.final_scf_high + data.tc_gibbs;

        if (data.has_scrf)
        {
            data.phase_correction        = calculate_phase_correction(data.temperature, concentration_mol_m3_);
            data.gibbs_hartree_corrected = data.gibbs_hartree + data.phase_correction;
            data.phase_corr_applied      = true;
        }
        else
        {
            data.gibbs_hartree_corrected = data.gibbs_hartree;
            data.phase_corr_applied      = false;
        }

        data.gibbs_kj_mol = data.gibbs_hartree_corrected * HARTREE_TO_KJ_MOL;
        data.gibbs_ev     = data.gibbs_hartree_corrected * HARTREE_TO_EV;

        if (has_context_ && !HighLevelEnergyUtils::validate_energy_data(data))
        {
            if (context_->error_collector)
            {
                context_->error_collector->add_warning("Energy data validation failed for " + high_level_file);
            }
        }
    }
    catch (const std::exception& e)
    {
        if (has_context_ && context_->error_collector)
        {
            context_->error_collector->add_error("Error processing " + high_level_file + ": " + e.what());
        }
        else
        {
            std::cerr << "Error processing " << high_level_file << ": " << e.what() << std::endl;
        }
        data.status = "ERROR";
    }

    return data;
}

HighLevelEnergyData HighLevelEnergyCalculator::calculate_single_file_energy(const std::string& file)
{
    HighLevelEnergyData data(file);
    data.temperature = temperature_;

    try
    {
        // Fast program identification from chunk #1 (avoids extra file open + 9x rewind)
        std::string prog = "Unknown";
        const bool  force_thermo = (use_input_temp_ || use_input_concentration_ || use_input_pressure_);

        if (!force_thermo)
        {
            // Open once to peek chunk #1 for non-Gaussian detection; if Gaussian, stream directly
            std::ifstream peek_file(file, std::ios::binary | std::ios::ate);
            if (!peek_file.is_open())
            {
                throw std::runtime_error("Cannot open file: " + file);
            }
            const std::streamoff fsize = peek_file.tellg();
            peek_file.seekg(0, std::ios::beg);
            constexpr size_t PEEK_BYTES = 16 * 1024;
            char             peek_buf[PEEK_BYTES];
            const size_t     to_read = (fsize > 0) ? std::min<size_t>(static_cast<size_t>(fsize), PEEK_BYTES) : 0;
            peek_file.read(peek_buf, static_cast<std::streamsize>(to_read));
            const auto got = static_cast<size_t>(peek_file.gcount());
            peek_file.close();

            bool need_fallback = false;
            prog               = identify_program_from_chunk(
                std::string_view(peek_buf, got), fsize >= 0 && static_cast<size_t>(fsize) == got, need_fallback);
            if (need_fallback)
            {
                prog = ThermoInterface::identify_program(file);
            }
        }
        else
        {
            prog = ThermoInterface::identify_program(file);
        }

        const bool used_thermo_path = (force_thermo || prog != "Gaussian");

        if (used_thermo_path)
        {
            if (prog == "Gaussian")
            {
                parse_high_level_file_stream(file, data);
            }
            if (!extract_low_level_thermal_data_thermo(file, data))
            {
                throw std::runtime_error("Failed to extract thermal data from " + file);
            }
            if (prog != "Gaussian")
            {
                data.scf_high = data.scf_low;
                data.status   = "DONE";
            }
        }
        else
        {
            // Fused single-pass scan: extracts electronic, thermal, LowFQ, SCRF, and status in 1 pass
            if (!parse_single_file_stream(file, data))
            {
                throw std::runtime_error("Failed to extract thermal data from " + file);
            }
        }

        if (data.scf_equi_high != 0.0)
        {
            data.final_scf_high = data.scf_equi_high;
        }
        else if (data.scf_clr_high != 0.0)
        {
            data.final_scf_high = data.scf_clr_high;
        }
        else if (data.scf_td_high != 0.0)
        {
            data.final_scf_high = data.scf_td_high;
        }
        else
        {
            data.final_scf_high = data.scf_high;
        }

        data.final_scf_low = data.final_scf_high;

        data.tc_only          = calculate_thermal_only(data.tc_energy, data.zpe);
        data.ts_value         = data.tc_enthalpy - data.tc_gibbs;
        data.enthalpy_hartree = data.final_scf_high + data.tc_enthalpy;
        data.gibbs_hartree    = data.final_scf_high + data.tc_gibbs;

        if (data.has_scrf)
        {
            data.phase_correction        = calculate_phase_correction(data.temperature, concentration_mol_m3_);
            data.gibbs_hartree_corrected = data.gibbs_hartree + data.phase_correction;
            data.phase_corr_applied      = true;
        }
        else
        {
            data.gibbs_hartree_corrected = data.gibbs_hartree;
            data.phase_corr_applied      = false;
        }

        data.gibbs_kj_mol = data.gibbs_hartree_corrected * HARTREE_TO_KJ_MOL;
        data.gibbs_ev     = data.gibbs_hartree_corrected * HARTREE_TO_EV;

        if (has_context_ && !HighLevelEnergyUtils::validate_energy_data(data))
        {
            if (context_->error_collector)
            {
                context_->error_collector->add_warning("Energy data validation failed for " + file);
            }
        }
    }
    catch (const std::exception& e)
    {
        if (has_context_ && context_->error_collector)
        {
            context_->error_collector->add_error("Error processing " + file + ": " + e.what());
        }
        else
        {
            std::cerr << "Error processing " << file << ": " << e.what() << std::endl;
        }
        data.status = "ERROR";
    }

    return data;
}

std::vector<HighLevelEnergyData> HighLevelEnergyCalculator::process_directory(const std::string& extension)
{
    std::vector<HighLevelEnergyData> results;

    try
    {
        const std::string& effective_extension = has_context_ ? context_->extension : extension;
        const size_t       effective_max_file_size_mb =
            has_context_ ? context_->max_file_size_mb : DEFAULT_MAX_FILE_SIZE_MB;

        std::vector<std::string> log_files;
        const bool               is_log_ext =
            (effective_extension.length() == 4 &&
             std::tolower(static_cast<unsigned char>(effective_extension[1])) == 'l' &&
             std::tolower(static_cast<unsigned char>(effective_extension[2])) == 'o' &&
             std::tolower(static_cast<unsigned char>(effective_extension[3])) == 'g');

        if (is_log_ext)
        {
            // findLogFiles() performs case-insensitive extension matching
            const std::vector<std::string> extensions = {".log", ".out"};
            log_files                                 = findLogFiles(extensions, effective_max_file_size_mb);
        }
        else
        {
            log_files = findLogFiles(effective_extension, effective_max_file_size_mb);
        }

        results.reserve(log_files.size());
        for (const auto& file : log_files)
        {
            if (g_shutdown_requested.load(std::memory_order_relaxed))
            {
                break;
            }
            results.push_back(is_extract_au_format_ ? calculate_single_file_energy(file)
                                                    : calculate_high_level_energy(file));
        }

        std::sort(results.begin(), results.end(), [this](const HighLevelEnergyData& a, const HighLevelEnergyData& b) {
            return compare_results(a, b, sort_column_);
        });
    }
    catch (const std::exception& e)
    {
        if (has_context_ && context_->error_collector)
        {
            context_->error_collector->add_error("Error processing directory: " + std::string(e.what()));
        }
        else
        {
            std::cerr << "Error processing directory: " << e.what() << std::endl;
        }
    }

    return results;
}

std::vector<HighLevelEnergyData> HighLevelEnergyCalculator::process_directory_parallel(const std::string& extension,
                                                                                       unsigned int       thread_count,
                                                                                       bool               quiet)
{
    std::vector<HighLevelEnergyData> results;

    try
    {
        const std::string& effective_extension = has_context_ ? context_->extension : extension;
        const size_t       effective_max_file_size_mb =
            has_context_ ? context_->max_file_size_mb : DEFAULT_MAX_FILE_SIZE_MB;

        std::vector<std::string> filtered_files;
        const bool               is_log_ext =
            (effective_extension.length() == 4 &&
             std::tolower(static_cast<unsigned char>(effective_extension[1])) == 'l' &&
             std::tolower(static_cast<unsigned char>(effective_extension[2])) == 'o' &&
             std::tolower(static_cast<unsigned char>(effective_extension[3])) == 'g');

        if (is_log_ext)
        {
            const std::vector<std::string> extensions = {".log", ".out"};
            filtered_files                            = findLogFiles(extensions, effective_max_file_size_mb);
        }
        else
        {
            filtered_files = findLogFiles(effective_extension, effective_max_file_size_mb);
        }

        if (filtered_files.empty())
        {
            if (has_context_ && context_->error_collector)
            {
                context_->error_collector->add_warning("No files found with extension: " + effective_extension);
            }
            return results;
        }

        if (thread_count == 0)
        {
            const size_t available_memory =
                has_context_ ? context_->memory_monitor->get_max_usage() / (1024 * 1024) : 1024;
            thread_count = calculate_optimal_threads(filtered_files.size(), available_memory);
        }

        const size_t memory_limit_mb =
            (has_context_ && context_->memory_monitor) ? context_->memory_monitor->get_max_usage() / (1024 * 1024) : 0;

        return process_files_with_thread_pool(filtered_files, thread_count, memory_limit_mb, quiet);
    }
    catch (const std::exception& e)
    {
        if (has_context_ && context_->error_collector)
        {
            context_->error_collector->add_error("Error in parallel processing: " + std::string(e.what()));
        }
        else
        {
            std::cerr << "Error in parallel processing: " << e.what() << std::endl;
        }
        return results;
    }
}

std::vector<HighLevelEnergyData>
HighLevelEnergyCalculator::process_files_with_limits(const std::vector<std::string>& files,
                                                     unsigned int                    thread_count,
                                                     size_t                          memory_limit_mb,
                                                     bool                            quiet)
{
    std::vector<HighLevelEnergyData> results;
    if (files.empty())
    {
        return results;
    }

    if (memory_limit_mb == 0 && has_context_ && context_->memory_monitor)
    {
        memory_limit_mb = context_->memory_monitor->get_max_usage() / (1024 * 1024);
    }
    else if (memory_limit_mb == 0)
    {
        memory_limit_mb = 512;
    }

    const unsigned int hw_threads = std::max(1u, std::thread::hardware_concurrency());
    thread_count                  = std::min(thread_count, hw_threads);
    thread_count                  = std::min(thread_count, static_cast<unsigned int>(files.size()));

    if (thread_count <= 1 || files.size() <= 1)
    {
        results.reserve(files.size());
        for (const auto& file : files)
        {
            if (g_shutdown_requested.load(std::memory_order_relaxed))
            {
                break;
            }
            try
            {
                results.push_back(is_extract_au_format_ ? calculate_single_file_energy(file)
                                                        : calculate_high_level_energy(file));
            }
            catch (const std::exception& e)
            {
                if (has_context_ && context_->error_collector)
                {
                    context_->error_collector->add_error("Failed to process " + file + ": " + e.what());
                }
            }
        }

        std::sort(results.begin(), results.end(), [this](const HighLevelEnergyData& a, const HighLevelEnergyData& b) {
            return compare_results(a, b, sort_column_);
        });
        return results;
    }

    // Unified lock-free dynamic work-stealing execution for all dataset sizes
    return process_files_with_thread_pool(files, thread_count, memory_limit_mb, quiet);
}

// =============================================================================
// Output Formatting Implementations
// =============================================================================

void HighLevelEnergyCalculator::print_gibbs_format(const std::vector<HighLevelEnergyData>& results,
                                                   bool                                    quiet,
                                                   std::ostream*                           output_file)
{
    print_gibbs_format_dynamic(results, quiet, output_file);
}

void HighLevelEnergyCalculator::print_components_format(const std::vector<HighLevelEnergyData>& results,
                                                        bool                                    quiet,
                                                        std::ostream*                           output_file)
{
    print_components_format_dynamic(results, quiet, output_file);
}

void HighLevelEnergyCalculator::print_gibbs_csv_format(const std::vector<HighLevelEnergyData>& results,
                                                       bool                                    quiet,
                                                       std::ostream*                           output_file)
{
    if (quiet && !output_file)
    {
        return;
    }

    std::ostream& out = output_file ? *output_file : std::cout;
    print_header_box(out);

    if (!quiet && !results.empty())
    {
        print_summary_info(get_parent_file(results[0].filename), output_file, results[0].temperature);
    }

    out << "Output,G kJ/mol,G a.u,G eV,LowFQ,Status,PhCorr\n";

    for (const auto& data : results)
    {
        const char* phase_corr = data.phase_corr_applied ? "YES" : "NO";

        out << "\"" << data.filename << "\"," << std::fixed << std::setprecision(6) << data.gibbs_kj_mol << ","
            << std::fixed << std::setprecision(6) << data.gibbs_hartree_corrected << "," << std::fixed
            << std::setprecision(6) << data.gibbs_ev << "," << std::fixed << std::setprecision(2)
            << data.lowest_frequency << "," << data.status << "," << phase_corr << "\n";
    }
}

void HighLevelEnergyCalculator::print_components_csv_format(const std::vector<HighLevelEnergyData>& results,
                                                            bool                                    quiet,
                                                            std::ostream*                           output_file)
{
    if (quiet && !output_file)
    {
        return;
    }

    std::ostream& out = output_file ? *output_file : std::cout;
    print_header_box(out);

    if (!quiet && !results.empty())
    {
        print_summary_info(get_parent_file(results[0].filename), output_file, results[0].temperature);
    }

    out << "Output,E high a.u,E low a.u,ZPE a.u,TC a.u,TS a.u,H a.u,G a.u,LowFQ,PhaseCorr\n";

    for (const auto& data : results)
    {
        const char* phase_corr = data.phase_corr_applied ? "YES" : "NO";

        out << "\"" << data.filename << "\"," << std::fixed << std::setprecision(6) << data.final_scf_high << ","
            << std::fixed << std::setprecision(6) << data.final_scf_low << "," << std::fixed << std::setprecision(6)
            << data.zpe << "," << std::fixed << std::setprecision(6) << data.tc_only << "," << std::fixed
            << std::setprecision(6) << data.ts_value << "," << std::fixed << std::setprecision(6)
            << data.enthalpy_hartree << "," << std::fixed << std::setprecision(6) << data.gibbs_hartree_corrected << ","
            << std::fixed << std::setprecision(2) << data.lowest_frequency << "," << phase_corr << "\n";
    }
}

void HighLevelEnergyCalculator::print_extract_au_csv_format(const std::vector<HighLevelEnergyData>& results,
                                                            bool                                    quiet,
                                                            std::ostream*                           output_file)
{
    if (quiet && !output_file)
    {
        return;
    }

    std::ostream& out = output_file ? *output_file : std::cout;
    print_header_box(out);

    if (!quiet && !results.empty())
    {
        print_summary_info(results[0].filename, output_file, results[0].temperature);
    }

    out << "Output,E a.u,ZPE a.u,TC a.u,TS a.u,H a.u,G a.u,LowFQ,PhaseCorr\n";

    for (const auto& data : results)
    {
        const char* phase_corr = data.phase_corr_applied ? "YES" : "NO";

        out << "\"" << data.filename << "\"," << std::fixed << std::setprecision(6) << data.final_scf_high << ","
            << std::fixed << std::setprecision(6) << data.zpe << "," << std::fixed << std::setprecision(6)
            << data.tc_only << "," << std::fixed << std::setprecision(6) << data.ts_value << "," << std::fixed
            << std::setprecision(6) << data.enthalpy_hartree << "," << std::fixed << std::setprecision(6)
            << data.gibbs_hartree_corrected << "," << std::fixed << std::setprecision(2) << data.lowest_frequency << ","
            << phase_corr << "\n";
    }
}

// =============================================================================
// Extraction & Thermo Helpers
// =============================================================================

double HighLevelEnergyCalculator::extract_value_from_file(const std::string& filename,
                                                          const std::string& pattern,
                                                          int                field_index,
                                                          int                occurrence,
                                                          bool               warn_if_missing)
{
    try
    {
        // Unescape literal regex escapes used by legacy callers (e.g. "E\\(CIS")
        std::string needle;
        needle.reserve(pattern.size());
        bool is_kelvin_pressure = (pattern == "Kelvin\\.\\s+Pressure");
        if (!is_kelvin_pressure)
        {
            for (size_t i = 0; i < pattern.size(); ++i)
            {
                if (pattern[i] == '\\' && i + 1 < pattern.size() &&
                    (pattern[i + 1] == '(' || pattern[i + 1] == ')' || pattern[i + 1] == '.'))
                {
                    ++i;
                }
                needle.push_back(pattern[i]);
            }
        }

        int    match_count = 0;
        double target_val  = 0.0;
        bool   has_target  = false;

        const bool ok = stream_file_lines(
            filename, context_, has_context_, nullptr, [&](std::string_view line) {
                const bool matched = is_kelvin_pressure ? has_kelvin_pressure(line)
                                                        : (line.find(needle) != std::string_view::npos);
                if (!matched)
                {
                    return;
                }
                ++match_count;
                if (occurrence == -1 || match_count == occurrence)
                {
                    double val = 0.0;
                    if (extract_nth_double(line, field_index, val))
                    {
                        target_val = val;
                        has_target = true;
                    }
                }
            });

        if (!ok)
        {
            if (has_context_ && context_->error_collector)
            {
                context_->error_collector->add_warning("Cannot read file: " + filename);
            }
            return 0.0;
        }

        if (match_count == 0)
        {
            if (warn_if_missing && has_context_ && context_->error_collector)
            {
                context_->error_collector->add_warning("Pattern '" + pattern + "' not found in: " + filename);
            }
            return 0.0;
        }

        return has_target ? target_val : 0.0;
    }
    catch (const std::exception& e)
    {
        if (has_context_ && context_->error_collector)
        {
            context_->error_collector->add_error("Error extracting value from " + filename + ": " + e.what());
        }
    }

    return 0.0;
}

bool HighLevelEnergyCalculator::extract_low_level_thermal_data(const std::string&   parent_file,
                                                               HighLevelEnergyData& data)
{
    return parse_low_level_thermal_stream(parent_file, data);
}

bool HighLevelEnergyCalculator::extract_low_level_thermal_data_thermo(const std::string&   parent_file,
                                                                      HighLevelEnergyData& data)
{
    const double pressure = has_context_ ? context_->base_pressure : 1.0;

    double      scf_au = 0.0, corrG_au = 0.0, corrH_au = 0.0, zpe_au = 0.0, lf_cm = 0.0;
    int         nfreq = 0;
    std::string prog_name;

    const bool ok = ThermoInterface::extract_basic_properties(
        parent_file, temperature_, pressure,
        scf_au, corrG_au, corrH_au, zpe_au, lf_cm, nfreq, prog_name,
        low_vib_method_, ravib_);

    if (!ok || (nfreq == 0 && prog_name == "Gaussian"))
    {
        if (has_context_ && context_->error_collector)
        {
            context_->error_collector->add_warning(
                "Thermo-module recalculation failed for " + parent_file +
                "; falling back to values read from file");
        }
        return parse_low_level_thermal_stream(parent_file, data);
    }

    if (nfreq == 0)
    {
        // Valid non-Gaussian energy-only file (e.g. ORCA single-point without frequencies)
        data.scf_low       = scf_au;
        data.final_scf_low = scf_au;
        data.temperature   = temperature_;
        return true;
    }

    data.scf_low          = scf_au;
    data.zpe              = zpe_au;
    data.tc_enthalpy      = corrH_au;
    data.tc_gibbs         = corrG_au;
    data.lowest_frequency = lf_cm;

    // U_corr = H_corr - RT (ideal gas relation)
    data.tc_energy = corrH_au - (R_CONSTANT / (HARTREE_TO_KJ_MOL * 1000.0)) * temperature_;

    // Low-level CIS/TD energy is only reported in high-au (E low a.u column);
    // skip scanning parent_file in high-kj and extract-au modes.
    if (is_au_format_ && !is_extract_au_format_ && prog_name == "Gaussian")
    {
        stream_file_lines(parent_file, context_, has_context_, nullptr, [&](std::string_view line) {
            const std::string_view t = ltrim_sv(line);
            if (starts_with_sv(t, "Total Energy, E(CIS"))
            {
                double val = 0.0;
                if (extract_nth_double(t, 5, val))
                {
                    data.scf_td_low = val;
                }
            }
        });
    }

    data.final_scf_low = (data.scf_td_low != 0.0) ? data.scf_td_low : data.scf_low;
    data.temperature   = temperature_;
    return true;
}

double HighLevelEnergyCalculator::calculate_phase_correction(double temp, double concentration_mol_m3) const noexcept
{
    const double rt    = R_CONSTANT * temp;
    const double ratio = concentration_mol_m3 * rt / PO_CONSTANT;
    return rt * std::log(ratio) * PHASE_CORR_FACTOR / 1000.0;
}

double HighLevelEnergyCalculator::calculate_thermal_only(double tc_with_zpe, double zpe) const noexcept
{
    return tc_with_zpe - zpe;
}

double HighLevelEnergyCalculator::calculate_ts_value(double entropy_total, double temp) const noexcept
{
    return entropy_total * temp / 627509.6080305927;
}

double HighLevelEnergyCalculator::extract_lowest_frequency(const std::string& parent_file)
{
    double min_freq = 0.0;
    bool   has_freq = false;
    stream_file_lines(parent_file, context_, has_context_, nullptr, [&](std::string_view line) {
        const std::string_view t = ltrim_sv(line);
        if (starts_with_sv(t, "Frequencies"))
        {
            scan_frequencies_line(t, min_freq, has_freq);
        }
    });
    return has_freq ? min_freq : 0.0;
}

std::string HighLevelEnergyCalculator::determine_job_status(const std::string& filename)
{
    try
    {
        const std::string tail_content = read_file_tail(filename, static_cast<int>(STATUS_TAIL_LINES));
        return evaluate_status_from_tail_lines(tail_content);
    }
    catch (const std::exception&)
    {
        return "UNKNOWN";
    }
}

std::string HighLevelEnergyCalculator::get_parent_file(const std::string& high_level_file) const
{
    return "../" + high_level_file;
}

bool HighLevelEnergyCalculator::file_exists(const std::string& filename) const
{
    return std::filesystem::exists(filename);
}

std::string HighLevelEnergyCalculator::read_file_content(const std::string& filename)
{
    return safe_read_file(filename);
}

std::string HighLevelEnergyCalculator::read_file_tail(const std::string& filename, int lines)
{
    if (lines <= 0)
    {
        return "";
    }
    return Utils::read_file_unified(filename, FileReadMode::TAIL, static_cast<size_t>(lines));
}

// =============================================================================
// Table Headers & Dynamic Column Widths
// =============================================================================

void HighLevelEnergyCalculator::print_gibbs_header(std::ostream* output_file)
{
    std::ostream& out = output_file ? *output_file : std::cout;

    out << std::setw(52) << "Output" << std::setw(18) << "G kJ/mol" << std::setw(15) << "G a.u" << std::setw(15)
        << "G eV" << std::setw(12) << "LowFQ" << std::setw(8) << "Status" << std::setw(8) << "PhCorr" << std::endl;

    out << std::setw(52) << "-----------" << std::setw(18) << "----------" << std::setw(15) << "---------"
        << std::setw(15) << "----------" << std::setw(12) << "-----" << std::setw(8) << "------" << std::setw(8)
        << "------" << std::endl;
}

void HighLevelEnergyCalculator::print_components_header(std::ostream* output_file)
{
    std::ostream& out = output_file ? *output_file : std::cout;

    out << std::setw(53) << "Output" << std::setw(15) << "E high a.u" << std::setw(15) << "E low a.u"
        << std::setw(10) << "ZPE a.u" << std::setw(10) << "TC a.u" << std::setw(10) << "TS a.u" << std::setw(15)
        << "H a.u" << std::setw(15) << "G a.u" << std::setw(10) << "LowFQ" << std::setw(11) << "PhaseCorr" << std::endl;

    out << std::setw(53) << "-----------" << std::setw(15) << "----------" << std::setw(15) << "----------"
        << std::setw(10) << "------" << std::setw(10) << "-------" << std::setw(10) << "------" << std::setw(15)
        << "------" << std::setw(15) << "------" << std::setw(10) << "------" << std::setw(11) << "------" << std::endl;
}

std::string HighLevelEnergyCalculator::format_filename(const std::string& filename, int max_length)
{
    if (static_cast<int>(filename.length()) <= max_length)
    {
        return filename;
    }
    const int start_pos = static_cast<int>(filename.length()) - max_length;
    return filename.substr(static_cast<size_t>(start_pos));
}

void HighLevelEnergyCalculator::print_summary_info(const std::string& last_parent_file,
                                                   std::ostream*      output_file,
                                                   double             cached_temp)
{
    std::ostream& out = output_file ? *output_file : std::cout;

    try
    {
        double last_temp = temperature_;
        if (use_input_temp_)
        {
            out << "User-specified temperature: " << std::fixed << std::setprecision(3) << last_temp << " K"
                << std::endl;
        }
        else
        {
            if (cached_temp > 0.0)
            {
                last_temp = cached_temp;
            }
            else
            {
                last_temp = extract_value_from_file(last_parent_file, "Kelvin\\.\\s+Pressure", 2, -1, false);
                if (last_temp == 0.0)
                {
                    last_temp = temperature_;
                }
            }
            out << "Temperature read from " << last_parent_file << ": " << std::fixed << std::setprecision(3)
                << last_temp << " K. Make sure that temperature has been used in your input." << std::endl;
        }

        const double last_phase_corr = calculate_phase_correction(last_temp, concentration_mol_m3_);

        out << "The concentration for phase correction: " << concentration_m_ << " M or " << concentration_mol_m3_
            << " mol/m3" << std::endl;
        out << "Last Gibbs free correction for phase changing from 1 atm to " << concentration_m_ << " M: "
            << std::fixed << std::setprecision(6) << last_phase_corr << " au" << std::endl;
        if (use_input_temp_ || use_input_pressure_ || use_input_concentration_)
        {
            out << "Low-frequency vibrational treatment: " << low_vib_method_ << std::endl;
            out << "Quasi-RRHO crossover frequency (ravib): " << std::fixed << std::setprecision(1) << ravib_
                << " cm-1" << std::endl;
        }
    }
    catch (const std::exception& e)
    {
        out << "Error printing summary: " << e.what() << std::endl;
    }
}

std::vector<int>
HighLevelEnergyCalculator::calculate_gibbs_column_widths(const std::vector<HighLevelEnergyData>& results)
{
    std::vector<int> widths(7);

    size_t longest_name = std::string_view("Output").size();
    for (const auto& data : results)
    {
        longest_name = std::max(longest_name, data.filename.size());
    }
    widths[0] = static_cast<int>(longest_name) + 1;
    widths[1] = 15;  // "G kJ/mol"
    widths[2] = 12;  // "G a.u"
    widths[3] = 12;  // "G eV"
    widths[4] = 10;  // "LowFQ"
    widths[5] = 8;   // "Status"
    widths[6] = 8;   // "PhCorr"

    char buffer[64];
    for (const auto& data : results)
    {
        int len = std::snprintf(buffer, sizeof(buffer), "%.6f", data.gibbs_kj_mol);
        widths[1] = std::max(widths[1], len + 3);

        len       = std::snprintf(buffer, sizeof(buffer), "%.6f", data.gibbs_hartree_corrected);
        widths[2] = std::max(widths[2], len + 3);

        len       = std::snprintf(buffer, sizeof(buffer), "%.6f", data.gibbs_ev);
        widths[3] = std::max(widths[3], len + 3);

        len       = std::snprintf(buffer, sizeof(buffer), "%.4f", data.lowest_frequency);
        widths[4] = std::max(widths[4], len + 3);

        widths[5] = std::max(widths[5], static_cast<int>(data.status.length()) + 3);

        const int phase_len = data.phase_corr_applied ? 3 : 2;
        widths[6]           = std::max(widths[6], phase_len + 3);
    }

    return widths;
}

std::vector<int>
HighLevelEnergyCalculator::calculate_components_column_widths(const std::vector<HighLevelEnergyData>& results)
{
    std::vector<int> widths(10);

    size_t longest_name = std::string_view("Output").size();
    for (const auto& data : results)
    {
        longest_name = std::max(longest_name, data.filename.size());
    }
    widths[0] = static_cast<int>(longest_name) + 1;
    widths[1] = 15;  // "E high a.u"
    widths[2] = 15;  // "E low a.u"
    widths[3] = 10;  // "ZPE a.u"
    widths[4] = 10;  // "TC a.u"
    widths[5] = 10;  // "TS a.u"
    widths[6] = 15;  // "H a.u"
    widths[7] = 15;  // "G a.u"
    widths[8] = 10;  // "LowFQ"
    widths[9] = 11;  // "PhaseCorr"

    char buffer[64];
    for (const auto& data : results)
    {
        int len   = std::snprintf(buffer, sizeof(buffer), "%.8f", data.final_scf_high);
        widths[1] = std::max(widths[1], len + 3);

        len       = std::snprintf(buffer, sizeof(buffer), "%.8f", data.final_scf_low);
        widths[2] = std::max(widths[2], len + 3);

        len       = std::snprintf(buffer, sizeof(buffer), "%.6f", data.zpe);
        widths[3] = std::max(widths[3], len + 3);

        len       = std::snprintf(buffer, sizeof(buffer), "%.6f", data.tc_only);
        widths[4] = std::max(widths[4], len + 3);

        len       = std::snprintf(buffer, sizeof(buffer), "%.6f", data.ts_value);
        widths[5] = std::max(widths[5], len + 3);

        len       = std::snprintf(buffer, sizeof(buffer), "%.6f", data.enthalpy_hartree);
        widths[6] = std::max(widths[6], len + 3);

        len       = std::snprintf(buffer, sizeof(buffer), "%.6f", data.gibbs_hartree_corrected);
        widths[7] = std::max(widths[7], len + 3);

        len       = std::snprintf(buffer, sizeof(buffer), "%.4f", data.lowest_frequency);
        widths[8] = std::max(widths[8], len + 3);

        const int phase_len = data.phase_corr_applied ? 3 : 2;
        widths[9]           = std::max(widths[9], phase_len + 3);
    }

    return widths;
}

void HighLevelEnergyCalculator::print_gibbs_header_dynamic(const std::vector<int>& column_widths,
                                                           std::ostream*           output_file)
{
    std::ostream& out = output_file ? *output_file : std::cout;

    out << std::setw(column_widths[0]) << std::left << "Output" << std::setw(column_widths[1]) << std::right
        << "G kJ/mol" << std::setw(column_widths[2]) << "G a.u" << std::setw(column_widths[3]) << "G eV"
        << std::setw(column_widths[4]) << "LowFQ" << std::setw(column_widths[5]) << "Status"
        << std::setw(column_widths[6]) << "PhCorr" << std::endl;

    out << std::setw(column_widths[0]) << std::left << std::string(column_widths[0] - 1, '-')
        << std::setw(column_widths[1]) << std::right << std::string(column_widths[1] - 3, '-')
        << std::setw(column_widths[2]) << std::string(column_widths[2] - 3, '-') << std::setw(column_widths[3])
        << std::string(column_widths[3] - 3, '-') << std::setw(column_widths[4])
        << std::string(column_widths[4] - 3, '-') << std::setw(column_widths[5])
        << std::string(column_widths[5] - 3, '-') << std::setw(column_widths[6])
        << std::string(column_widths[6] - 3, '-') << std::endl;
}

void HighLevelEnergyCalculator::print_components_header_dynamic(const std::vector<int>& column_widths,
                                                                std::ostream*           output_file)
{
    std::ostream& out = output_file ? *output_file : std::cout;

    out << std::setw(column_widths[0]) << std::left << "Output" << std::setw(column_widths[1]) << std::right
        << "E high a.u" << std::setw(column_widths[2]) << "E low a.u" << std::setw(column_widths[3]) << "ZPE a.u"
        << std::setw(column_widths[4]) << "TC a.u" << std::setw(column_widths[5]) << "TS a.u"
        << std::setw(column_widths[6]) << "H a.u" << std::setw(column_widths[7]) << "G a.u"
        << std::setw(column_widths[8]) << "LowFQ" << std::setw(column_widths[9]) << "PhaseCorr" << std::endl;

    out << std::setw(column_widths[0]) << std::left << std::string(column_widths[0] - 1, '-')
        << std::setw(column_widths[1]) << std::right << std::string(column_widths[1] - 3, '-')
        << std::setw(column_widths[2]) << std::string(column_widths[2] - 3, '-') << std::setw(column_widths[3])
        << std::string(column_widths[3] - 3, '-') << std::setw(column_widths[4])
        << std::string(column_widths[4] - 3, '-') << std::setw(column_widths[5])
        << std::string(column_widths[5] - 3, '-') << std::setw(column_widths[6])
        << std::string(column_widths[6] - 3, '-') << std::setw(column_widths[7])
        << std::string(column_widths[7] - 3, '-') << std::setw(column_widths[8])
        << std::string(column_widths[8] - 3, '-') << std::setw(column_widths[9])
        << std::string(column_widths[9] - 3, '-') << std::endl;
}

std::vector<int>
HighLevelEnergyCalculator::calculate_extract_au_column_widths(const std::vector<HighLevelEnergyData>& results)
{
    std::vector<int> widths(9);

    size_t longest_name = std::string_view("Output").size();
    for (const auto& data : results)
    {
        longest_name = std::max(longest_name, data.filename.size());
    }
    widths[0] = static_cast<int>(longest_name) + 1;
    widths[1] = 15;  // "E a.u"
    widths[2] = 10;  // "ZPE a.u"
    widths[3] = 10;  // "TC a.u"
    widths[4] = 10;  // "TS a.u"
    widths[5] = 15;  // "H a.u"
    widths[6] = 15;  // "G a.u"
    widths[7] = 10;  // "LowFQ"
    widths[8] = 11;  // "PhaseCorr"

    char buffer[64];
    for (const auto& data : results)
    {
        int len   = std::snprintf(buffer, sizeof(buffer), "%.8f", data.final_scf_high);
        widths[1] = std::max(widths[1], len + 3);

        len       = std::snprintf(buffer, sizeof(buffer), "%.6f", data.zpe);
        widths[2] = std::max(widths[2], len + 3);

        len       = std::snprintf(buffer, sizeof(buffer), "%.6f", data.tc_only);
        widths[3] = std::max(widths[3], len + 3);

        len       = std::snprintf(buffer, sizeof(buffer), "%.6f", data.ts_value);
        widths[4] = std::max(widths[4], len + 3);

        len       = std::snprintf(buffer, sizeof(buffer), "%.6f", data.enthalpy_hartree);
        widths[5] = std::max(widths[5], len + 3);

        len       = std::snprintf(buffer, sizeof(buffer), "%.6f", data.gibbs_hartree_corrected);
        widths[6] = std::max(widths[6], len + 3);

        len       = std::snprintf(buffer, sizeof(buffer), "%.4f", data.lowest_frequency);
        widths[7] = std::max(widths[7], len + 3);

        const int phase_len = data.phase_corr_applied ? 3 : 2;
        widths[8]           = std::max(widths[8], phase_len + 3);
    }

    return widths;
}

void HighLevelEnergyCalculator::print_extract_au_header_dynamic(const std::vector<int>& column_widths,
                                                                std::ostream*           output_file)
{
    std::ostream& out = output_file ? *output_file : std::cout;

    out << std::setw(column_widths[0]) << std::left << "Output" << std::setw(column_widths[1]) << std::right << "E a.u"
        << std::setw(column_widths[2]) << "ZPE a.u" << std::setw(column_widths[3]) << "TC a.u"
        << std::setw(column_widths[4]) << "TS a.u" << std::setw(column_widths[5]) << "H a.u"
        << std::setw(column_widths[6]) << "G a.u" << std::setw(column_widths[7]) << "LowFQ"
        << std::setw(column_widths[8]) << "PhaseCorr" << std::endl;

    out << std::setw(column_widths[0]) << std::left << std::string(column_widths[0] - 1, '-')
        << std::setw(column_widths[1]) << std::right << std::string(column_widths[1] - 3, '-')
        << std::setw(column_widths[2]) << std::string(column_widths[2] - 3, '-') << std::setw(column_widths[3])
        << std::string(column_widths[3] - 3, '-') << std::setw(column_widths[4])
        << std::string(column_widths[4] - 3, '-') << std::setw(column_widths[5])
        << std::string(column_widths[5] - 3, '-') << std::setw(column_widths[6])
        << std::string(column_widths[6] - 3, '-') << std::setw(column_widths[7])
        << std::string(column_widths[7] - 3, '-') << std::setw(column_widths[8])
        << std::string(column_widths[8] - 3, '-') << std::endl;
}

void HighLevelEnergyCalculator::print_extract_au_format_dynamic(const std::vector<HighLevelEnergyData>& results,
                                                                bool                                    quiet,
                                                                std::ostream*                           output_file)
{
    if (quiet && !output_file)
    {
        return;
    }

    std::ostream& out = output_file ? *output_file : std::cout;
    print_header_box(out);

    if (!quiet && !results.empty())
    {
        print_summary_info(results[0].filename, output_file, results[0].temperature);
    }

    const auto column_widths = calculate_extract_au_column_widths(results);
    print_extract_au_header_dynamic(column_widths, output_file);

    for (const auto& data : results)
    {
        const char* phase_corr = data.phase_corr_applied ? "YES" : "NO";

        out << std::setw(column_widths[0]) << std::left << data.filename << std::setw(column_widths[1]) << std::right
            << std::fixed << std::setprecision(6) << data.final_scf_high << std::setw(column_widths[2]) << std::fixed
            << std::setprecision(6) << data.zpe << std::setw(column_widths[3]) << std::fixed << std::setprecision(6)
            << data.tc_only << std::setw(column_widths[4]) << std::fixed << std::setprecision(6) << data.ts_value
            << std::setw(column_widths[5]) << std::fixed << std::setprecision(6) << data.enthalpy_hartree
            << std::setw(column_widths[6]) << std::fixed << std::setprecision(6) << data.gibbs_hartree_corrected
            << std::setw(column_widths[7]) << std::fixed << std::setprecision(4) << data.lowest_frequency
            << std::setw(column_widths[8]) << phase_corr << std::endl;
    }
}

void HighLevelEnergyCalculator::print_gibbs_format_dynamic(const std::vector<HighLevelEnergyData>& results,
                                                           bool                                    quiet,
                                                           std::ostream*                           output_file)
{
    if (quiet && !output_file)
    {
        return;
    }

    std::ostream& out = output_file ? *output_file : std::cout;
    print_header_box(out);

    if (!quiet && !results.empty())
    {
        print_summary_info(get_parent_file(results[0].filename), output_file, results[0].temperature);
    }

    const auto column_widths = calculate_gibbs_column_widths(results);
    print_gibbs_header_dynamic(column_widths, output_file);

    for (const auto& data : results)
    {
        const char* phase_corr = data.phase_corr_applied ? "YES" : "NO";

        out << std::setw(column_widths[0]) << std::left << data.filename << std::setw(column_widths[1]) << std::right
            << std::fixed << std::setprecision(6) << data.gibbs_kj_mol << std::setw(column_widths[2]) << std::fixed
            << std::setprecision(6) << data.gibbs_hartree_corrected << std::setw(column_widths[3]) << std::fixed
            << std::setprecision(6) << data.gibbs_ev << std::setw(column_widths[4]) << std::fixed
            << std::setprecision(4) << data.lowest_frequency << std::setw(column_widths[5]) << data.status
            << std::setw(column_widths[6]) << phase_corr << std::endl;
    }
}

void HighLevelEnergyCalculator::print_components_format_dynamic(const std::vector<HighLevelEnergyData>& results,
                                                                bool                                    quiet,
                                                                std::ostream*                           output_file)
{
    if (quiet && !output_file)
    {
        return;
    }

    std::ostream& out = output_file ? *output_file : std::cout;
    print_header_box(out);

    if (!quiet && !results.empty())
    {
        print_summary_info(get_parent_file(results[0].filename), output_file, results[0].temperature);
    }

    const auto column_widths = calculate_components_column_widths(results);
    print_components_header_dynamic(column_widths, output_file);

    for (const auto& data : results)
    {
        const char* phase_corr = data.phase_corr_applied ? "YES" : "NO";

        out << std::setw(column_widths[0]) << std::left << data.filename << std::setw(column_widths[1]) << std::right
            << std::fixed << std::setprecision(6) << data.final_scf_high << std::setw(column_widths[2]) << std::fixed
            << std::setprecision(6) << data.final_scf_low << std::setw(column_widths[3]) << std::fixed
            << std::setprecision(6) << data.zpe << std::setw(column_widths[4]) << std::fixed << std::setprecision(6)
            << data.tc_only << std::setw(column_widths[5]) << std::fixed << std::setprecision(6) << data.ts_value
            << std::setw(column_widths[6]) << std::fixed << std::setprecision(6) << data.enthalpy_hartree
            << std::setw(column_widths[7]) << std::fixed << std::setprecision(6) << data.gibbs_hartree_corrected
            << std::setw(column_widths[8]) << std::fixed << std::setprecision(4) << data.lowest_frequency
            << std::setw(column_widths[9]) << phase_corr << std::endl;
    }
}

void HighLevelEnergyCalculator::print_gibbs_format_static(const std::vector<HighLevelEnergyData>& results,
                                                          bool                                    quiet,
                                                          std::ostream*                           output_file)
{
    if (quiet && !output_file)
    {
        return;
    }

    std::ostream& out = output_file ? *output_file : std::cout;
    print_header_box(out);

    if (!quiet && !results.empty())
    {
        print_summary_info(get_parent_file(results[0].filename), output_file, results[0].temperature);
    }

    print_gibbs_header(output_file);

    for (const auto& data : results)
    {
        const char* phase_corr = data.phase_corr_applied ? "YES" : "NO";

        out << std::setw(52) << std::left << data.filename << std::setw(18) << std::right << std::fixed
            << std::setprecision(6) << data.gibbs_kj_mol << std::setw(15) << std::fixed << std::setprecision(6)
            << data.gibbs_hartree_corrected << std::setw(15) << std::fixed << std::setprecision(6) << data.gibbs_ev
            << std::setw(12) << std::fixed << std::setprecision(4) << data.lowest_frequency << std::setw(8)
            << data.status << std::setw(8) << phase_corr << std::endl;
    }
}

void HighLevelEnergyCalculator::print_components_format_static(const std::vector<HighLevelEnergyData>& results,
                                                               bool                                    quiet,
                                                               std::ostream*                           output_file)
{
    if (quiet && !output_file)
    {
        return;
    }

    std::ostream& out = output_file ? *output_file : std::cout;
    print_header_box(out);

    if (!quiet && !results.empty())
    {
        print_summary_info(get_parent_file(results[0].filename), output_file, results[0].temperature);
    }

    print_components_header(output_file);

    for (const auto& data : results)
    {
        const char* phase_corr = data.phase_corr_applied ? "YES" : "NO";

        out << std::setw(53) << std::left << data.filename << std::setw(15) << std::right << std::fixed
            << std::setprecision(6) << data.final_scf_high << std::setw(15) << std::fixed << std::setprecision(6)
            << data.final_scf_low << std::setw(10) << std::fixed << std::setprecision(6) << data.zpe << std::setw(10)
            << std::fixed << std::setprecision(6) << data.tc_only << std::setw(10) << std::fixed
            << std::setprecision(6) << data.ts_value << std::setw(15) << std::fixed << std::setprecision(6)
            << data.enthalpy_hartree << std::setw(15) << std::fixed << std::setprecision(6)
            << data.gibbs_hartree_corrected << std::setw(11) << std::fixed << std::setprecision(4)
            << data.lowest_frequency << std::setw(10) << phase_corr << std::endl;
    }
}

// =============================================================================
// Parallel Processing & Resource Helpers
// =============================================================================

unsigned int HighLevelEnergyCalculator::calculate_optimal_threads(size_t file_count, size_t available_memory)
{
    unsigned int max_threads = std::thread::hardware_concurrency();
    if (max_threads == 0)
    {
        max_threads = 4;
    }

    const unsigned int memory_limited_threads = static_cast<unsigned int>(std::max<size_t>(1, available_memory / 8));
    const unsigned int file_limited_threads =
        static_cast<unsigned int>(std::min(file_count, static_cast<size_t>(max_threads)));

    const unsigned int optimal = std::min({max_threads, memory_limited_threads, file_limited_threads});
    return std::max(1u, optimal);
}

std::vector<std::string> HighLevelEnergyCalculator::validate_and_prepare_files(const std::vector<std::string>& files)
{
    std::vector<std::string> validated_files;
    validated_files.reserve(files.size());

    const size_t max_file_size_bytes =
        (has_context_ ? context_->max_file_size_mb : DEFAULT_MAX_FILE_SIZE_MB) * 1024ULL * 1024ULL;

    for (const auto& file : files)
    {
        try
        {
            std::error_code ec;
            const auto      sz = std::filesystem::file_size(file, ec);
            if (ec)
            {
                if (has_context_ && context_->error_collector)
                {
                    context_->error_collector->add_warning("File not found: " + file);
                }
                continue;
            }

            if (sz > max_file_size_bytes)
            {
                if (has_context_ && context_->error_collector)
                {
                    context_->error_collector->add_warning(
                        "File too large (" + std::to_string(sz / (1024 * 1024)) + "MB > " +
                        std::to_string(max_file_size_bytes / (1024 * 1024)) + "MB), skipping: " + file);
                }
                continue;
            }

            validated_files.push_back(file);
        }
        catch (const std::exception& e)
        {
            if (has_context_ && context_->error_collector)
            {
                context_->error_collector->add_warning("File validation failed for " + file + ": " + e.what());
            }
        }
    }

    return validated_files;
}

bool HighLevelEnergyCalculator::monitor_progress(size_t                                total_files,
                                                 const std::atomic<size_t>&            progress_counter,
                                                 std::chrono::steady_clock::time_point start_time,
                                                 bool                                  quiet)
{
    const size_t completed = progress_counter.load(std::memory_order_relaxed);

    if (!quiet && total_files > 0)
    {
        const auto   current_time = std::chrono::steady_clock::now();
        const double elapsed_s    = std::chrono::duration<double>(current_time - start_time).count();
        const double percentage   = (static_cast<double>(completed) / static_cast<double>(total_files)) * 100.0;
        const double rate         = (completed > 0 && elapsed_s > 0.0) ? static_cast<double>(completed) / elapsed_s : 0.0;
        const long   eta_s        = (rate > 0.0) ? static_cast<long>((total_files - completed) / rate) : 0L;

        std::lock_guard<std::mutex> lock(console_mutex_);
        std::cout << "Processed " << completed << "/" << total_files << " files (" << std::fixed
                  << std::setprecision(1) << percentage << "%), ETA: " << eta_s << " s\n";
    }

    if (has_context_ && context_->memory_monitor)
    {
        const auto current_usage = context_->memory_monitor->get_current_usage();
        const auto max_usage     = context_->memory_monitor->get_max_usage();
        if (current_usage > max_usage * 9 / 10 && context_->error_collector)
        {
            context_->error_collector->add_warning(
                "High memory usage detected: " + std::to_string(current_usage / (1024 * 1024)) + "MB");
        }
    }

    return completed < total_files;
}

std::string HighLevelEnergyCalculator::safe_read_file(const std::string& filename, size_t max_size_mb)
{
    std::string content;

    try
    {
        std::error_code ec;
        auto            file_size = std::filesystem::file_size(filename, ec);
        if (ec)
        {
            if (has_context_ && context_->error_collector)
            {
                context_->error_collector->add_error("File not found: " + filename);
            }
            return content;
        }

        const size_t effective_max_size_mb = has_context_ ? context_->max_file_size_mb : max_size_mb;
        const size_t max_size_bytes        = effective_max_size_mb * 1024ULL * 1024ULL;
        if (file_size > max_size_bytes)
        {
            if (has_context_ && context_->error_collector)
            {
                context_->error_collector->add_warning("File too large (" + std::to_string(file_size / (1024 * 1024)) +
                                                       "MB > " + std::to_string(effective_max_size_mb) +
                                                       "MB), truncating: " + filename);
            }
            file_size = max_size_bytes;
        }

        if (has_context_ && context_->memory_monitor && !context_->memory_monitor->can_allocate(file_size))
        {
            if (context_->error_collector)
            {
                context_->error_collector->add_error("Insufficient memory to read file: " + filename);
            }
            return content;
        }

        std::unique_ptr<FileHandleManager::FileGuard> file_guard;
        if (has_context_ && context_->file_manager)
        {
            file_guard = std::make_unique<FileHandleManager::FileGuard>(context_->file_manager->acquire());
            if (!file_guard->is_acquired())
            {
                if (context_->error_collector)
                {
                    context_->error_collector->add_warning("No file handles available for: " + filename);
                }
                return content;
            }
        }

        std::ifstream file(filename, std::ios::binary);
        if (file.is_open())
        {
            content.resize(static_cast<size_t>(file_size));
            file.read(content.data(), static_cast<std::streamsize>(file_size));
            content.resize(static_cast<size_t>(file.gcount()));
        }
    }
    catch (const std::exception& e)
    {
        if (has_context_ && context_->error_collector)
        {
            context_->error_collector->add_error("Failed to read file " + filename + ": " + e.what());
        }
        content.clear();
    }

    return content;
}

double HighLevelEnergyCalculator::safe_parse_energy(const std::string& value_str, const std::string& context_info)
{
    double val = 0.0;
    if (!parse_double_sv(value_str, val))
    {
        if (!value_str.empty() && has_context_ && context_->error_collector)
        {
            context_->error_collector->add_error("Failed to parse energy '" + value_str + "' in " + context_info);
        }
        return 0.0;
    }

    if (std::abs(val) > 10000.0 && has_context_ && context_->error_collector)
    {
        context_->error_collector->add_warning("Unusually large energy value (" + std::to_string(val) + ") in " +
                                               context_info);
    }
    return val;
}

bool HighLevelEnergyCalculator::validate_processing_context()
{
    if (!context_ || !context_->memory_monitor || !context_->file_manager || !context_->error_collector)
    {
        return false;
    }

    try
    {
        auto test_guard = context_->file_manager->acquire();
        return test_guard.is_acquired() && context_->memory_monitor->can_allocate(1024);
    }
    catch (const std::exception&)
    {
        return false;
    }
}

bool HighLevelEnergyCalculator::compare_results(const HighLevelEnergyData& a,
                                                const HighLevelEnergyData& b,
                                                int                        column) const
{
    if (is_extract_au_format_)
    {
        switch (column)
        {
            case 1:
                return a.filename < b.filename;
            case 2:
                return a.final_scf_high < b.final_scf_high;
            case 3:
                return a.zpe < b.zpe;
            case 4:
                return a.tc_only < b.tc_only;
            case 5:
                return a.ts_value < b.ts_value;
            case 6:
                return a.enthalpy_hartree < b.enthalpy_hartree;
            case 7:
                return a.gibbs_hartree_corrected < b.gibbs_hartree_corrected;
            case 8:
                return a.lowest_frequency < b.lowest_frequency;
            case 9:
                return a.phase_corr_applied > b.phase_corr_applied;
            default:
                return a.final_scf_high < b.final_scf_high;
        }
    }

    if (is_au_format_)
    {
        switch (column)
        {
            case 1:
                return a.filename < b.filename;
            case 2:
                return a.final_scf_high < b.final_scf_high;
            case 3:
                return a.final_scf_low < b.final_scf_low;
            case 4:
                return a.zpe < b.zpe;
            case 5:
                return a.tc_only < b.tc_only;
            case 6:
                return a.ts_value < b.ts_value;
            case 7:
                return a.enthalpy_hartree < b.enthalpy_hartree;
            case 8:
                return a.gibbs_hartree_corrected < b.gibbs_hartree_corrected;
            case 9:
                return a.lowest_frequency < b.lowest_frequency;
            case 10:
                return a.phase_corr_applied > b.phase_corr_applied;
            default:
                return a.gibbs_hartree_corrected < b.gibbs_hartree_corrected;
        }
    }

    switch (column)
    {
        case 1:
            return a.filename < b.filename;
        case 2:
            return a.gibbs_kj_mol < b.gibbs_kj_mol;
        case 3:
            return a.gibbs_hartree_corrected < b.gibbs_hartree_corrected;
        case 4:
            return a.gibbs_ev < b.gibbs_ev;
        case 5:
            return a.lowest_frequency < b.lowest_frequency;
        case 6:
            return a.status < b.status;
        case 7:
            return a.phase_corr_applied > b.phase_corr_applied;
        default:
            return a.gibbs_kj_mol < b.gibbs_kj_mol;
    }
}

std::vector<HighLevelEnergyData>
HighLevelEnergyCalculator::process_files_with_thread_pool(const std::vector<std::string>& files,
                                                          unsigned int                    thread_count,
                                                          size_t                          memory_limit_mb,
                                                          bool                            quiet)
{
    std::vector<HighLevelEnergyData> results;
    if (files.empty())
    {
        return results;
    }

    if (memory_limit_mb == 0)
    {
        if (has_context_ && context_->memory_monitor)
        {
            memory_limit_mb = context_->memory_monitor->get_max_usage() / (1024 * 1024);
        }
        else
        {
            memory_limit_mb = 2048;
        }
    }

    const unsigned int hw_threads = std::max(1u, std::thread::hardware_concurrency());
    thread_count                  = std::min(thread_count, hw_threads);
    thread_count                  = std::min(thread_count, static_cast<unsigned int>(files.size()));
    thread_count                  = std::max(1u, thread_count);

    if (!quiet)
    {
        std::cout << "Processing " << files.size() << " files with " << thread_count
                  << " threads (Memory limit: " << memory_limit_mb << " MB)" << std::endl;
    }

    std::atomic<size_t> file_index{0};
    std::atomic<size_t> progress_counter{0};
    results.resize(files.size());
    const auto start_time = std::chrono::steady_clock::now();

    auto worker = [&]() {
        for (;;)
        {
            if (g_shutdown_requested.load(std::memory_order_relaxed))
            {
                break;
            }

            const size_t idx = file_index.fetch_add(1, std::memory_order_relaxed);
            if (idx >= files.size())
            {
                break;
            }

            try
            {
                results[idx] = is_extract_au_format_ ? calculate_single_file_energy(files[idx])
                                                     : calculate_high_level_energy(files[idx]);
            }
            catch (const std::exception& e)
            {
                if (has_context_ && context_->error_collector)
                {
                    context_->error_collector->add_error("Failed to process " + files[idx] + ": " + e.what());
                }
                results[idx]        = HighLevelEnergyData(files[idx]);
                results[idx].status = "ERROR";
            }
            progress_counter.fetch_add(1, std::memory_order_relaxed);
        }
    };

    std::atomic<bool>        should_stop{false};
    std::condition_variable  monitor_cv;
    std::mutex               monitor_cv_mutex;
    std::thread              monitor_thread;

    if (!quiet && files.size() > 5)
    {
        monitor_thread = std::thread([&]() {
            std::unique_lock<std::mutex> lk(monitor_cv_mutex);
            while (!should_stop.load(std::memory_order_relaxed) &&
                   !g_shutdown_requested.load(std::memory_order_relaxed) &&
                   progress_counter.load(std::memory_order_relaxed) < files.size())
            {
                if (monitor_cv.wait_for(lk, std::chrono::milliseconds(500), [&]() {
                        return should_stop.load(std::memory_order_relaxed) ||
                               g_shutdown_requested.load(std::memory_order_relaxed);
                    }))
                {
                    break;
                }
                monitor_progress(files.size(), progress_counter, start_time, quiet);
            }
        });
    }

    std::vector<std::thread> workers;
    workers.reserve(thread_count);
    for (unsigned int i = 0; i < thread_count; ++i)
    {
        workers.emplace_back(worker);
    }

    for (auto& w : workers)
    {
        if (w.joinable())
        {
            w.join();
        }
    }

    {
        std::lock_guard<std::mutex> lk(monitor_cv_mutex);
        should_stop.store(true, std::memory_order_relaxed);
    }
    monitor_cv.notify_all();
    if (monitor_thread.joinable())
    {
        monitor_thread.join();
    }

    results.erase(std::remove_if(results.begin(),
                                 results.end(),
                                 [](const HighLevelEnergyData& data) {
                                     return data.filename.empty();
                                 }),
                  results.end());

#if defined(__cpp_lib_execution) && HAS_EXECUTION_POLICIES
    if (results.size() > 100)
    {
        std::sort(std::execution::par,
                  results.begin(),
                  results.end(),
                  [this](const HighLevelEnergyData& a, const HighLevelEnergyData& b) {
                      return compare_results(a, b, sort_column_);
                  });
    }
    else
#endif
    {
        std::sort(results.begin(), results.end(), [this](const HighLevelEnergyData& a, const HighLevelEnergyData& b) {
            return compare_results(a, b, sort_column_);
        });
    }

    if (!quiet)
    {
        const auto end_time = std::chrono::steady_clock::now();
        const auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end_time - start_time);
        std::cout << "Completed processing " << results.size() << " files in " << duration.count() << " ms"
                  << std::endl;
    }

    return results;
}

std::unordered_map<std::string, std::string>
HighLevelEnergyCalculator::batch_read_files(const std::vector<std::string>& filenames)
{
    std::unordered_map<std::string, std::string> file_contents;
    file_contents.reserve(filenames.size());

    for (const auto& filename : filenames)
    {
        std::string content = safe_read_file(filename);
        if (!content.empty())
        {
            file_contents.emplace(filename, std::move(content));
        }
    }

    return file_contents;
}

HighLevelEnergyData HighLevelEnergyCalculator::process_single_file_enhanced(const std::string& filename,
                                                                            const std::string& /*file_content*/)
{
    return calculate_high_level_energy(filename);
}

// =============================================================================
// HighLevelEnergyUtils Namespace Implementations
// =============================================================================

namespace HighLevelEnergyUtils
{
    std::string get_current_directory_name()
    {
        try
        {
            return std::filesystem::current_path().filename().string();
        }
        catch (const std::exception&)
        {
            return "unknown";
        }
    }

    bool is_valid_high_level_directory()
    {
        return is_valid_high_level_directory(".log", DEFAULT_MAX_FILE_SIZE_MB);
    }

    bool is_valid_high_level_directory(const std::string& extension, size_t max_file_size_mb)
    {
        if (!std::filesystem::exists("../"))
        {
            return false;
        }
        const bool is_log_ext =
            (extension.length() == 4 && std::tolower(static_cast<unsigned char>(extension[1])) == 'l' &&
             std::tolower(static_cast<unsigned char>(extension[2])) == 'o' &&
             std::tolower(static_cast<unsigned char>(extension[3])) == 'g');

        if (is_log_ext)
        {
            const std::vector<std::string> extensions = {".log", ".out"};
            return !findLogFiles(extensions, max_file_size_mb).empty();
        }
        return !findLogFiles(extension, max_file_size_mb).empty();
    }

    double parse_energy_value(const std::string& line, int field_index)
    {
        double val = 0.0;
        return extract_nth_double(line, field_index, val) ? val : 0.0;
    }

    std::vector<double> extract_frequencies(const std::string& content)
    {
        std::vector<double> frequencies;
        std::string_view    sv(content);
        size_t              pos = 0;

        while (pos < sv.size())
        {
            const size_t     nl   = sv.find('\n', pos);
            const size_t     end  = (nl == std::string_view::npos) ? sv.size() : nl;
            std::string_view line = ltrim_sv(sv.substr(pos, end - pos));
            if (!line.empty() && line.back() == '\r')
            {
                line.remove_suffix(1);
            }

            if (starts_with_sv(line, "Frequencies"))
            {
                size_t       p               = 0;
                const size_t n               = line.size();
                bool         after_delimiter = false;
                while (p < n)
                {
                    while (p < n && (line[p] == ' ' || line[p] == '\t'))
                    {
                        ++p;
                    }
                    if (p >= n)
                    {
                        break;
                    }
                    const size_t s = p;
                    while (p < n && line[p] != ' ' && line[p] != '\t')
                    {
                        ++p;
                    }
                    const std::string_view tok = line.substr(s, p - s);
                    if (!after_delimiter)
                    {
                        if (tok == "--")
                        {
                            after_delimiter = true;
                        }
                    }
                    else
                    {
                        double val = 0.0;
                        if (parse_double_sv(tok, val))
                        {
                            frequencies.push_back(val);
                        }
                    }
                }
            }

            if (nl == std::string_view::npos)
            {
                break;
            }
            pos = nl + 1;
        }

        return frequencies;
    }

    double find_lowest_frequency(const std::vector<double>& frequencies)
    {
        if (frequencies.empty())
        {
            return 0.0;
        }
        return *std::min_element(frequencies.begin(), frequencies.end());
    }

    double hartree_to_kj_mol(double hartree)
    {
        return hartree * HARTREE_TO_KJ_MOL;
    }

    double hartree_to_ev(double hartree)
    {
        return hartree * HARTREE_TO_EV;
    }

    bool validate_temperature(double temp)
    {
        return temp > 0.0 && temp < 10000.0;
    }

    bool validate_concentration(double conc)
    {
        return conc > 0.0 && conc < 1000.0;
    }

    bool validate_energy_data(const HighLevelEnergyData& data)
    {
        return !data.filename.empty() && data.final_scf_high != 0.0 && data.temperature > 0.0;
    }

}  // namespace HighLevelEnergyUtils
