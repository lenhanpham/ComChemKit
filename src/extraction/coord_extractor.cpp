/**
 * @file coord_extractor.cpp
 * @brief High-throughput backward-chunked coordinate extraction for Gaussian log files
 * @author Le Nhan Pham
 * @date 2025
 *
 * Extracts the final complete Cartesian orientation block from Gaussian log files
 * by reading backward from EOF in 128 KB chunks using std::string_view (avoiding
 * full-file loads on Opt+Freq and NoSymm jobs), determines job completion status
 * from the trailing 4 KB in the same file open, and writes buffered XYZ files
 * directly into status-specific output directories.
 */

#include "extraction/coord_extractor.h"
#include "job_management/job_checker.h"
#include "utilities/utils.h"
#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
#include <unordered_set>
#include <vector>

extern std::atomic<bool> g_shutdown_requested;

namespace
{
    /// Backward scan chunk size (128 KB).
    constexpr size_t BACKWARD_CHUNK_BYTES = 128 * 1024;

    /// Overlap across chunk boundaries so orientation headers are never split.
    constexpr size_t CHUNK_OVERLAP_BYTES = 64;

    /// Initial tail window for 10-line status detection (4 KB holds ~55 Gaussian lines).
    constexpr std::streamoff STATUS_TAIL_BYTES = 4096;

    /// Number of trailing lines checked for "Normal termination of Gaussian".
    constexpr size_t STATUS_TAIL_LINES = 10;

    struct AtomCoord
    {
        int    atomic_num;
        double x;
        double y;
        double z;
    };

    inline bool parse_int_sv(std::string_view tok, int& out) noexcept
    {
        if (tok.empty())
        {
            return false;
        }
        int val = 0;
        auto [ptr, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), val);
        if (ec == std::errc{} && ptr == tok.data() + tok.size())
        {
            out = val;
            return true;
        }
        return false;
    }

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
                double val = 0.0;
                auto [ptr, ec] = std::from_chars(clean.data(), clean.data() + clean.size(), val);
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
        char*  endptr   = nullptr;
        double val      = std::strtod(buf, &endptr);
        if (endptr == buf + tok.size() && std::isfinite(val))
        {
            out = val;
            return true;
        }
        return false;
    }

    /**
     * @brief Parse one Gaussian orientation coordinate line: "center atomic_num type x y z".
     */
    inline bool parse_coord_line(std::string_view line, AtomCoord& out) noexcept
    {
        std::string_view toks[6];
        size_t           pos   = 0;
        const size_t     n     = line.size();
        int              count = 0;

        while (pos < n && count < 6)
        {
            while (pos < n && (line[pos] == ' ' || line[pos] == '\t' || line[pos] == '\r'))
            {
                ++pos;
            }
            if (pos >= n)
            {
                break;
            }
            const size_t start = pos;
            while (pos < n && line[pos] != ' ' && line[pos] != '\t' && line[pos] != '\r')
            {
                ++pos;
            }
            toks[count++] = line.substr(start, pos - start);
        }

        if (count < 6)
        {
            return false;
        }

        int center = 0;
        int type   = 0;
        return parse_int_sv(toks[0], center) && parse_int_sv(toks[1], out.atomic_num) &&
               parse_int_sv(toks[2], type) && parse_double_sv(toks[3], out.x) && parse_double_sv(toks[4], out.y) &&
               parse_double_sv(toks[5], out.z);
    }

    /**
     * @brief Extract the last `max_lines` lines from a trailing byte window.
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
     * @brief Determine completion status from the last 10 lines of an already-open binary stream.
     */
    JobStatus detect_status_from_open_file(std::ifstream&     file,
                                           std::streamoff     file_size,
                                           const std::string& log_file)
    {
        char                 tail_buf[STATUS_TAIL_BYTES];
        const std::streamoff tail_len    = std::min<std::streamoff>(file_size, STATUS_TAIL_BYTES);
        const std::streamoff tail_offset = file_size - tail_len;

        file.clear();
        file.seekg(tail_offset, std::ios::beg);
        file.read(tail_buf, tail_len);
        const auto got = static_cast<size_t>(file.gcount());

        std::string_view tail_slice;
        if (slice_last_n_lines(std::string_view(tail_buf, got), tail_offset == 0, STATUS_TAIL_LINES, tail_slice))
        {
            return (tail_slice.find("Normal termination of Gaussian") != std::string_view::npos)
                       ? JobStatus::COMPLETED
                       : JobStatus::RUNNING;
        }

        // Rare fallback when 10 lines exceed 4 KB
        const std::string fallback = Utils::read_file_unified(log_file, FileReadMode::TAIL, STATUS_TAIL_LINES);
        return (fallback.find("Normal termination of Gaussian") != std::string::npos) ? JobStatus::COMPLETED
                                                                                     : JobStatus::RUNNING;
    }

    /**
     * @brief Parse a complete Gaussian orientation table starting at `header_offset`.
     *
     * Expects 5 header lines (orientation title + 4 table header lines), followed by
     * one or more coordinate lines terminated by a "----" separator line. Returns false
     * if the table is truncated (e.g. a running job caught mid-write at EOF), allowing
     * the caller to continue scanning backward to the previous complete orientation.
     */
    bool try_parse_orientation_at(std::ifstream&          file,
                                  std::streamoff          header_offset,
                                  std::vector<AtomCoord>& atoms,
                                  std::string&            last_error)
    {
        atoms.clear();
        file.clear();
        file.seekg(header_offset, std::ios::beg);

        std::string line;
        for (int skip = 0; skip < 5; ++skip)
        {
            if (!std::getline(file, line))
            {
                last_error = "No end delimiter found for orientation section";
                return false;
            }
        }

        while (std::getline(file, line))
        {
            if (line.find("----") != std::string::npos)
            {
                if (atoms.empty())
                {
                    last_error = "Invalid number of atoms";
                    return false;
                }
                return true;
            }

            AtomCoord atom{};
            if (!parse_coord_line(line, atom))
            {
                last_error = "Failed to parse coordinate line: " + line;
                atoms.clear();
                return false;
            }
            atoms.push_back(atom);
        }

        last_error = "No end delimiter found for orientation section";
        atoms.clear();
        return false;
    }

}  // namespace

CoordExtractor::CoordExtractor(std::shared_ptr<ProcessingContext> ctx, bool quiet) : context(ctx), quiet_mode(quiet) {}

ExtractSummary CoordExtractor::extract_coordinates(const std::vector<std::string>& log_files)
{
    ExtractSummary summary;
    summary.total_files = log_files.size();

    auto start_time = std::chrono::high_resolution_clock::now();

    if (!quiet_mode)
    {
        std::cout << "Found " << log_files.size() << " " << context->extension << " files" << std::endl;
        std::cout << "Extracting coordinates..." << std::endl;
    }

    // Identify conflicting base names (same stem with multiple extensions)
    std::unordered_map<std::string, std::vector<std::string>> base_name_map;
    base_name_map.reserve(log_files.size());
    for (const auto& log_file : log_files)
    {
        std::filesystem::path path(log_file);
        base_name_map[path.stem().string()].push_back(path.extension().string());
    }

    std::unordered_set<std::string> conflicting_base_names;
    for (const auto& [base_name, extensions] : base_name_map)
    {
        if (extensions.size() > 1)
        {
            conflicting_base_names.insert(base_name);
        }
    }

    // Compute destination directory names once before launching workers;
    // directories are created lazily on first write.
    const std::string cwd_name    = get_current_directory_name();
    const std::string final_dir   = cwd_name + "_final_coord";
    const std::string running_dir = cwd_name + "_running_coord";
    std::mutex        dir_mutex;
    bool              final_dir_created   = false;
    bool              running_dir_created = false;

    std::mutex          results_mutex;
    std::atomic<size_t> file_index{0};
    std::atomic<size_t> processed_counter{0};

    unsigned int num_threads = calculateSafeThreadCount(
        context->requested_threads ? context->requested_threads : 0,
        static_cast<unsigned int>(log_files.size()),
        context->job_resources);

    if (!quiet_mode)
    {
        std::cout << "Using " << num_threads << " threads" << std::endl;
    }

    std::vector<std::thread> threads;
    threads.reserve(num_threads);
    for (unsigned int i = 0; i < num_threads; ++i)
    {
        threads.emplace_back([&]() {
            size_t index;
            while ((index = file_index.fetch_add(1, std::memory_order_relaxed)) < log_files.size())
            {
                if (g_shutdown_requested.load(std::memory_order_relaxed))
                {
                    break;
                }

                try
                {
                    auto file_guard = context->file_manager->acquire();
                    if (!file_guard.is_acquired())
                    {
                        continue;
                    }

                    std::string error_msg;
                    auto [success, status] = extract_from_file(log_files[index],
                                                               conflicting_base_names,
                                                               final_dir,
                                                               running_dir,
                                                               dir_mutex,
                                                               final_dir_created,
                                                               running_dir_created,
                                                               error_msg);

                    {
                        std::lock_guard<std::mutex> lock(results_mutex);
                        summary.processed_files++;
                        if (success)
                        {
                            summary.extracted_files++;
                            if (status == JobStatus::COMPLETED)
                            {
                                summary.moved_to_final++;
                            }
                            else
                            {
                                summary.moved_to_running++;
                            }
                        }
                        else
                        {
                            summary.failed_files++;
                            if (!error_msg.empty())
                            {
                                summary.errors.push_back("Error extracting " + log_files[index] + ": " + error_msg);
                            }
                        }
                    }

                    const size_t done = processed_counter.fetch_add(1, std::memory_order_relaxed) + 1;
                    if (!quiet_mode && done % 50 == 0)
                    {
                        std::lock_guard<std::mutex> lock(results_mutex);
                        report_progress(done, summary.total_files);
                    }
                }
                catch (const std::exception& e)
                {
                    std::lock_guard<std::mutex> lock(results_mutex);
                    summary.failed_files++;
                    summary.errors.push_back("Exception extracting " + log_files[index] + ": " + e.what());
                }
            }
        });
    }

    for (auto& thread : threads)
    {
        thread.join();
    }

    if (!quiet_mode && summary.processed_files > 0)
    {
        report_progress(summary.processed_files, summary.total_files);
        std::cout << std::endl;
    }

    auto end_time          = std::chrono::high_resolution_clock::now();
    summary.execution_time = std::chrono::duration<double>(end_time - start_time).count();

    return summary;
}

std::pair<bool, JobStatus>
CoordExtractor::extract_from_file(const std::string&                     log_file,
                                  const std::unordered_set<std::string>& conflicting_base_names,
                                  const std::string&                     final_dir,
                                  const std::string&                     running_dir,
                                  std::mutex&                            dir_mutex,
                                  bool&                                  final_dir_created,
                                  bool&                                  running_dir_created,
                                  std::string&                           error_msg)
{
    try
    {
        std::ifstream file(log_file, std::ios::binary | std::ios::ate);
        if (!file.is_open())
        {
            error_msg = "Cannot open file: " + log_file;
            return {false, JobStatus::UNKNOWN};
        }

        const std::streamoff file_size = file.tellg();
        if (file_size <= 0)
        {
            error_msg = "No orientation section found";
            return {false, JobStatus::UNKNOWN};
        }

        // 1. Determine job status from the last 10 lines (no second file open)
        const JobStatus status = detect_status_from_open_file(file, file_size, log_file);

        // 2. Scan backward from EOF in 128 KB chunks for the last complete orientation block.
        //    Matches either "Standard orientation:" or "Input orientation:" (supporting NoSymm
        //    logs without falling back to a full-file read). If the very last block is truncated
        //    (e.g. a running job caught mid-write), continues backward to the previous complete block.
        thread_local std::vector<char> chunk_buf(BACKWARD_CHUNK_BYTES + CHUNK_OVERLAP_BYTES);
        if (chunk_buf.size() < BACKWARD_CHUNK_BYTES + CHUNK_OVERLAP_BYTES)
        {
            chunk_buf.resize(BACKWARD_CHUNK_BYTES + CHUNK_OVERLAP_BYTES);
        }

        std::vector<AtomCoord> atoms;
        bool                   found_complete = false;
        std::string            last_parse_err = "No orientation section found";

        std::streamoff chunk_end = file_size;
        while (chunk_end > 0 && !found_complete)
        {
            if (g_shutdown_requested.load(std::memory_order_relaxed))
            {
                error_msg = "Interrupted by shutdown signal";
                return {false, JobStatus::UNKNOWN};
            }

            const std::streamoff chunk_start =
                std::max<std::streamoff>(0, chunk_end - static_cast<std::streamoff>(BACKWARD_CHUNK_BYTES));
            const std::streamoff window_end =
                std::min<std::streamoff>(file_size, chunk_end + static_cast<std::streamoff>(CHUNK_OVERLAP_BYTES));
            const auto read_len = static_cast<size_t>(window_end - chunk_start);

            file.clear();
            file.seekg(chunk_start, std::ios::beg);
            file.read(chunk_buf.data(), static_cast<std::streamsize>(read_len));
            const auto got = static_cast<size_t>(file.gcount());
            if (got == 0)
            {
                break;
            }

            const std::string_view window(chunk_buf.data(), got);
            size_t                 search_end = window.size();

            while (true)
            {
                const size_t pos_std = window.rfind("Standard orientation:", search_end);
                const size_t pos_inp = window.rfind("Input orientation:", search_end);

                size_t found_pos = std::string_view::npos;
                if (pos_std != std::string_view::npos && pos_inp != std::string_view::npos)
                {
                    found_pos = std::max(pos_std, pos_inp);
                }
                else if (pos_std != std::string_view::npos)
                {
                    found_pos = pos_std;
                }
                else
                {
                    found_pos = pos_inp;
                }

                if (found_pos == std::string_view::npos)
                {
                    break;
                }

                const std::streamoff header_abs_offset = chunk_start + static_cast<std::streamoff>(found_pos);
                if (try_parse_orientation_at(file, header_abs_offset, atoms, last_parse_err))
                {
                    found_complete = true;
                    break;
                }

                if (found_pos == 0)
                {
                    break;
                }
                search_end = found_pos - 1;
            }

            chunk_end = chunk_start;
        }

        file.close();

        if (!found_complete || atoms.empty())
        {
            error_msg = last_parse_err;
            return {false, JobStatus::UNKNOWN};
        }

        // 3. Ensure target status directory exists (created lazily once per status)
        const std::string& target_dir = (status == JobStatus::COMPLETED) ? final_dir : running_dir;
        {
            std::lock_guard<std::mutex> lock(dir_mutex);
            bool&                       created = (status == JobStatus::COMPLETED) ? final_dir_created : running_dir_created;
            if (!created)
            {
                if (!create_target_directory(target_dir))
                {
                    error_msg = "Failed to create target directory: " + target_dir;
                    return {false, JobStatus::UNKNOWN};
                }
                created = true;
            }
        }

        // 4. Format XYZ in memory and write directly to destination in a single buffered write
        const std::string           xyz_name = generate_xyz_filename(log_file, conflicting_base_names);
        const std::filesystem::path dest_path = std::filesystem::path(target_dir) / xyz_name;

        std::string out_buf;
        out_buf.reserve(atoms.size() * 74 + 64);
        out_buf += std::to_string(atoms.size());
        out_buf.push_back('\n');
        out_buf += std::filesystem::path(log_file).stem().string();
        out_buf.push_back('\n');

        char line_buf[128];
        for (const auto& atom : atoms)
        {
            const std::string symbol = get_atomic_symbol(atom.atomic_num);
            const int         len    = std::snprintf(line_buf,
                                              sizeof(line_buf),
                                              "%-10s%20.10f%20.10f%20.10f\n",
                                              symbol.c_str(),
                                              atom.x,
                                              atom.y,
                                              atom.z);
            if (len > 0)
            {
                out_buf.append(line_buf, static_cast<size_t>(len));
            }
        }

        std::ofstream out(dest_path, std::ios::binary);
        if (!out.is_open())
        {
            error_msg = "Failed to open output file: " + dest_path.string();
            return {false, JobStatus::UNKNOWN};
        }
        out.write(out_buf.data(), static_cast<std::streamsize>(out_buf.size()));
        if (!out.good())
        {
            error_msg = "Failed to write output file: " + dest_path.string();
            out.close();
            std::error_code ec;
            std::filesystem::remove(dest_path, ec);
            return {false, JobStatus::UNKNOWN};
        }

        return {true, status};
    }
    catch (const std::exception& e)
    {
        error_msg = e.what();
        return {false, JobStatus::UNKNOWN};
    }
}

std::string CoordExtractor::get_atomic_symbol(int atomic_num)
{
    static const std::vector<std::string> symbols = {
        "",   "H",  "He", "Li", "Be", "B",  "C",  "N",  "O",  "F",  "Ne", "Na", "Mg", "Al", "Si", "P",  "S",
        "Cl", "Ar", "K",  "Ca", "Sc", "Ti", "V",  "Cr", "Mn", "Fe", "Co", "Ni", "Cu", "Zn", "Ga", "Ge", "As",
        "Se", "Br", "Kr", "Rb", "Sr", "Y",  "Zr", "Nb", "Mo", "Tc", "Ru", "Rh", "Pd", "Ag", "Cd", "In", "Sn",
        "Sb", "Te", "I",  "Xe", "Cs", "Ba", "La", "Ce", "Pr", "Nd", "Pm", "Sm", "Eu", "Gd", "Tb", "Dy", "Ho",
        "Er", "Tm", "Yb", "Lu", "Hf", "Ta", "W",  "Re", "Os", "Ir", "Pt", "Au", "Hg", "Tl", "Pb", "Bi", "Po",
        "At", "Rn", "Fr", "Ra", "Ac", "Th", "Pa", "U",  "Np", "Pu", "Am", "Cm", "Bk", "Cf", "Es", "Fm", "Md",
        "No", "Lr", "Rf", "Db", "Sg", "Bh", "Hs", "Mt", "Ds", "Rg", "Cn", "Nh", "Fl", "Mc", "Lv", "Ts", "Og"};

    if (atomic_num >= 1 && atomic_num < static_cast<int>(symbols.size()))
    {
        return symbols[atomic_num];
    }
    return "X";
}

std::string CoordExtractor::generate_xyz_filename(const std::string&                     log_file,
                                                  const std::unordered_set<std::string>& conflicting_base_names)
{
    std::filesystem::path path(log_file);
    std::string           stem      = path.stem().string();
    std::string           extension = path.extension().string();

    if (conflicting_base_names.find(stem) != conflicting_base_names.end())
    {
        return stem + extension + ".xyz";
    }
    return stem + ".xyz";
}

bool CoordExtractor::move_xyz_file(const std::string& xyz_file, JobStatus status, std::string& error_msg)
{
    try
    {
        std::string dir_suffix = (status == JobStatus::COMPLETED) ? "_final_coord" : "_running_coord";
        std::string target_dir = get_current_directory_name() + dir_suffix;

        if (!create_target_directory(target_dir))
        {
            error_msg = "Failed to create target directory: " + target_dir;
            return false;
        }

        std::filesystem::path src  = xyz_file;
        std::filesystem::path dest = std::filesystem::path(target_dir) / src.filename();

        std::filesystem::rename(src, dest);
        return true;
    }
    catch (const std::exception& e)
    {
        error_msg = "Failed to move " + xyz_file + ": " + e.what();
        return false;
    }
}

bool CoordExtractor::create_target_directory(const std::string& target_dir)
{
    try
    {
        if (!std::filesystem::exists(target_dir))
        {
            std::filesystem::create_directory(target_dir);
        }
        return true;
    }
    catch (const std::exception& e)
    {
        log_error("Failed to create directory " + target_dir + ": " + e.what());
        return false;
    }
}

std::string CoordExtractor::get_current_directory_name()
{
    return std::filesystem::current_path().filename().string();
}

void CoordExtractor::report_progress(size_t current, size_t total)
{
    if (quiet_mode)
        return;

    double percentage = (static_cast<double>(current) / total) * 100.0;
    std::cout << "\rExtracting: " << current << "/" << total << " files (" << std::fixed << std::setprecision(0)
              << percentage << "%)" << std::flush;
}

void CoordExtractor::print_summary(const ExtractSummary& summary, const std::string& operation)
{
    if (quiet_mode)
        return;

    std::cout << "\n" << operation << " completed:" << std::endl;
    std::cout << "Files processed: " << summary.processed_files << "/" << summary.total_files << std::endl;
    std::cout << "Files extracted: " << summary.extracted_files << std::endl;
    std::cout << "Moved to final: " << summary.moved_to_final << std::endl;
    std::cout << "Moved to running: " << summary.moved_to_running << std::endl;
    std::cout << "Files failed: " << summary.failed_files << std::endl;
    std::cout << "Total execution time: " << std::fixed << std::setprecision(3) << summary.execution_time << " seconds"
              << std::endl;

    if (!summary.errors.empty())
    {
        std::cout << "\nErrors encountered:" << std::endl;
        for (const auto& error : summary.errors)
        {
            std::cout << "  " << error << std::endl;
        }
    }
}

void CoordExtractor::log_message(const std::string& message)
{
    if (!quiet_mode)
    {
        std::cout << message << std::endl;
    }
}

void CoordExtractor::log_error(const std::string& error)
{
    context->error_collector->add_error(error);
}
