/**
 * @file file_discovery.cpp
 * @brief Implementation of core file discovery, size validation, and safe numeric parsing
 * @author Le Nhan Pham
 * @date 2026
 */

#include "core/file_discovery.h"
#include "core/signal_handler.h"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
    bool extension_matches_ci(const std::string& file_ext, const std::string& target_ext) noexcept
    {
        if (file_ext.length() != target_ext.length())
        {
            return false;
        }
        for (size_t i = 0; i < file_ext.length(); ++i)
        {
            if (std::tolower(static_cast<unsigned char>(file_ext[i])) !=
                std::tolower(static_cast<unsigned char>(target_ext[i])))
            {
                return false;
            }
        }
        return true;
    }

    bool matches_any_extension_ci(const std::string& file_ext, const std::vector<std::string>& extensions) noexcept
    {
        for (const auto& ext : extensions)
        {
            if (extension_matches_ci(file_ext, ext))
            {
                return true;
            }
        }
        return false;
    }
}  // namespace

bool safe_stod(const std::string& str, double& result)
{
    try
    {
        size_t pos;
        result = std::stod(str, &pos);
        return pos == str.length();
    }
    catch (const std::exception&)
    {
        return false;
    }
}

bool safe_stoi(const std::string& str, int& result)
{
    try
    {
        size_t pos;
        result = std::stoi(str, &pos);
        return pos == str.length();
    }
    catch (const std::exception&)
    {
        return false;
    }
}

bool safe_stoul(const std::string& str, unsigned long& result)
{
    try
    {
        size_t pos;
        result = std::stoul(str, &pos);
        return pos == str.length();
    }
    catch (const std::exception&)
    {
        return false;
    }
}

bool validateFileSize(const std::string& filename, size_t max_size_mb)
{
    try
    {
        std::filesystem::path file_path(filename);
        if (!std::filesystem::exists(file_path))
        {
            return false;
        }
        auto   file_size = std::filesystem::file_size(file_path);
        size_t max_bytes = max_size_mb * 1024 * 1024;
        return file_size <= max_bytes;
    }
    catch (const std::filesystem::filesystem_error&)
    {
        return false;
    }
}

std::vector<std::string> findLogFiles(const std::vector<std::string>& extensions, size_t max_file_size_mb)
{
    std::vector<std::string> log_files;
    const uintmax_t          max_bytes = static_cast<uintmax_t>(max_file_size_mb) * 1024ULL * 1024ULL;

    try
    {
        for (const auto& entry : std::filesystem::directory_iterator("."))
        {
            if (Core::is_shutdown_requested())
            {
                break;
            }

            if (entry.is_regular_file())
            {
                const std::string file_ext = entry.path().extension().string();
                if (matches_any_extension_ci(file_ext, extensions) && entry.file_size() <= max_bytes)
                {
                    log_files.push_back(entry.path().filename().string());
                }
            }
        }

        std::sort(log_files.begin(), log_files.end());
    }
    catch (const std::filesystem::filesystem_error& e)
    {
        throw std::runtime_error("Error accessing directory: " + std::string(e.what()));
    }

    return log_files;
}

std::vector<std::string>
findLogFiles(const std::vector<std::string>& extensions, size_t max_file_size_mb, size_t batch_size)
{
    if (batch_size == 0)
    {
        return findLogFiles(extensions, max_file_size_mb);
    }

    std::vector<std::string> all_log_files;
    std::vector<std::string> batch_files;
    batch_files.reserve(batch_size);
    const uintmax_t max_bytes = static_cast<uintmax_t>(max_file_size_mb) * 1024ULL * 1024ULL;

    try
    {
        for (const auto& entry : std::filesystem::directory_iterator("."))
        {
            if (Core::is_shutdown_requested())
            {
                break;
            }

            if (entry.is_regular_file())
            {
                const std::string file_ext = entry.path().extension().string();
                if (matches_any_extension_ci(file_ext, extensions) && entry.file_size() <= max_bytes)
                {
                    batch_files.push_back(entry.path().filename().string());

                    if (batch_files.size() >= batch_size)
                    {
                        std::sort(batch_files.begin(), batch_files.end());
                        all_log_files.insert(all_log_files.end(),
                                             std::make_move_iterator(batch_files.begin()),
                                             std::make_move_iterator(batch_files.end()));
                        batch_files.clear();
                    }
                }
            }
        }

        if (!batch_files.empty())
        {
            std::sort(batch_files.begin(), batch_files.end());
            all_log_files.insert(all_log_files.end(),
                                 std::make_move_iterator(batch_files.begin()),
                                 std::make_move_iterator(batch_files.end()));
        }

        std::sort(all_log_files.begin(), all_log_files.end());
    }
    catch (const std::filesystem::filesystem_error& e)
    {
        throw std::runtime_error("Error accessing directory: " + std::string(e.what()));
    }

    return all_log_files;
}

std::vector<std::string> findLogFiles(const std::string& extension, size_t max_file_size_mb)
{
    return findLogFiles(std::vector<std::string>{extension}, max_file_size_mb);
}

std::vector<std::string> findLogFiles(const std::string& extension, size_t max_file_size_mb, size_t batch_size)
{
    return findLogFiles(std::vector<std::string>{extension}, max_file_size_mb, batch_size);
}
