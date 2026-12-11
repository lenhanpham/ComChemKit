/**
 * @file utils.h
 * @brief Universial functions and classes for all modules
 * @author Le Nhan Pham
 * @date 2025
 *
 * This header defines all universial functions, classes and other objects
 * used that can be used in all modules multiple times.
 */


#ifndef UTILS_H
#define UTILS_H

#include "utilities/file_io.h"
#include <filesystem>
#include <string>

/**
 * @namespace Utils
 * @brief Universal utility functions shared across modules
 *
 * File reading and streaming primitives (`FileReadMode`, `read_file_unified`,
 * `read_tail_lines`, `read_tail_from_stream`, `stream_lines_forward`,
 * `stream_line_chunks_backward`, `file_contains_pattern_backward`) are defined
 * in utilities/file_io.h and re-exported here for convenience.
 */
namespace Utils
{

    /**
     * @brief Generate a unique filename with timestamp suffix if file already exists
     * @param base_path Base file path
     * @return Unique file path (original if doesn't exist, or with timestamp suffix)
     */
    std::filesystem::path generate_unique_filename(const std::filesystem::path& base_path);

}  // namespace Utils

#endif  // UTILS_H