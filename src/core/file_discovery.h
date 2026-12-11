/**
 * @file file_discovery.h
 * @brief Core file discovery, file size validation, and safe numeric parsing utilities
 * @author Le Nhan Pham
 * @date 2026
 */

#ifndef CORE_FILE_DISCOVERY_H
#define CORE_FILE_DISCOVERY_H

#include "core/resource_manager.h"
#include <cstddef>
#include <string>
#include <vector>

/**
 * @brief Find all regular files in the current directory matching @p extension (case-insensitive)
 * @param extension Extension including leading dot (e.g., ".log", ".out")
 * @param max_file_size_mb Maximum individual file size in megabytes
 * @return Sorted vector of matching filenames in the current directory
 */
std::vector<std::string> findLogFiles(const std::string& extension, size_t max_file_size_mb = DEFAULT_MAX_FILE_SIZE_MB);

/**
 * @brief Batch-sorted variant of findLogFiles() for very large directories
 */
std::vector<std::string> findLogFiles(const std::string& extension, size_t max_file_size_mb, size_t batch_size);

/**
 * @brief Find all regular files in the current directory matching any extension in @p extensions
 */
std::vector<std::string> findLogFiles(const std::vector<std::string>& extensions, size_t max_file_size_mb);

/**
 * @brief Batch-sorted multi-extension variant of findLogFiles()
 */
std::vector<std::string>
findLogFiles(const std::vector<std::string>& extensions, size_t max_file_size_mb, size_t batch_size);

/**
 * @brief Validate that a file exists and its size does not exceed @p max_size_mb
 */
bool validateFileSize(const std::string& filename, size_t max_size_mb = DEFAULT_MAX_FILE_SIZE_MB);

/**
 * @brief Strict string-to-double conversion (rejects partial matches and throws nothing)
 */
bool safe_stod(const std::string& str, double& result);

/**
 * @brief Strict string-to-int conversion (rejects partial matches and throws nothing)
 */
bool safe_stoi(const std::string& str, int& result);

/**
 * @brief Strict string-to-unsigned-long conversion (rejects partial matches and throws nothing)
 */
bool safe_stoul(const std::string& str, unsigned long& result);

#endif  // CORE_FILE_DISCOVERY_H
