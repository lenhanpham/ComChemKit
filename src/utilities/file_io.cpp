/**
 * @file file_io.cpp
 * @brief Implementation of universal high-performance file reading and scanning primitives
 */

#include "utilities/file_io.h"
#include <algorithm>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace Utils
{
    namespace
    {
        std::string read_entire_stream(std::ifstream& file, std::streamoff file_size)
        {
            if (file_size <= 0)
            {
                return "";
            }
            std::string content(static_cast<size_t>(file_size), '\0');
            file.clear();
            file.seekg(0, std::ios::beg);
            file.read(&content[0], static_cast<std::streamsize>(file_size));
            content.resize(static_cast<size_t>(file.gcount()));
            return content;
        }

        std::string slice_tail_lines(const std::string& buf, size_t tail_lines)
        {
            if (buf.empty() || tail_lines == 0)
            {
                return "";
            }

            size_t start_pos = buf.length();
            // Skip a single trailing newline so N lines means N full lines (matching POSIX `tail -n N`)
            if (buf.back() == '\n')
            {
                --start_pos;
            }

            size_t newlines_to_find = tail_lines;
            while (start_pos > 0 && newlines_to_find > 0)
            {
                --start_pos;
                if (buf[start_pos] == '\n')
                {
                    --newlines_to_find;
                }
            }

            if (newlines_to_find == 0 && buf[start_pos] == '\n')
            {
                return buf.substr(start_pos + 1);
            }
            return buf;
        }
    }  // namespace

    std::string read_tail_from_stream(std::ifstream& file, std::streamoff file_size, size_t tail_lines)
    {
        if (file_size <= 0 || tail_lines == 0)
        {
            return "";
        }

        // Fast single-read path sized for typical Gaussian/QC output line lengths (~80-160 bytes)
        const size_t initial_window =
            (tail_lines <= 20) ? DEFAULT_TAIL_WINDOW_BYTES : std::max<size_t>(16384, tail_lines * 160);

        std::streamoff       pos            = file_size;
        const std::streamoff first_read_pos = std::max<std::streamoff>(0, pos - static_cast<std::streamoff>(initial_window));
        const auto           first_chunk_len = static_cast<size_t>(pos - first_read_pos);

        std::string first_chunk(first_chunk_len, '\0');
        file.clear();
        file.seekg(first_read_pos, std::ios::beg);
        file.read(&first_chunk[0], static_cast<std::streamsize>(first_chunk_len));
        first_chunk.resize(static_cast<size_t>(file.gcount()));

        size_t lines_found = static_cast<size_t>(std::count(first_chunk.begin(), first_chunk.end(), '\n'));
        pos                = first_read_pos;

        if (pos == 0 || lines_found >= tail_lines + 1)
        {
            return slice_tail_lines(first_chunk, tail_lines);
        }

        // Slow path for unusually long lines: collect chunks in reverse, concatenate once (O(N))
        std::vector<std::string> chunks;
        chunks.push_back(std::move(first_chunk));
        size_t                   total_bytes      = chunks.back().size();
        constexpr size_t         EXTRA_CHUNK_SIZE = 16384;

        while (pos > 0 && lines_found < tail_lines + 1)
        {
            const std::streamoff read_pos  = std::max<std::streamoff>(0, pos - static_cast<std::streamoff>(EXTRA_CHUNK_SIZE));
            const auto           chunk_len = static_cast<size_t>(pos - read_pos);

            std::string chunk(chunk_len, '\0');
            file.clear();
            file.seekg(read_pos, std::ios::beg);
            file.read(&chunk[0], static_cast<std::streamsize>(chunk_len));
            chunk.resize(static_cast<size_t>(file.gcount()));

            lines_found += static_cast<size_t>(std::count(chunk.begin(), chunk.end(), '\n'));
            total_bytes += chunk.size();
            chunks.push_back(std::move(chunk));
            pos = read_pos;
        }

        std::string accumulated;
        accumulated.reserve(total_bytes);
        for (auto it = chunks.rbegin(); it != chunks.rend(); ++it)
        {
            accumulated.append(*it);
        }

        return slice_tail_lines(accumulated, tail_lines);
    }

    std::string read_tail_lines(const std::string& file_path, size_t tail_lines)
    {
        return read_file_unified(file_path, FileReadMode::TAIL, tail_lines);
    }

    std::string read_file_unified(const std::string& file_path,
                                  FileReadMode       mode,
                                  size_t             tail_lines,
                                  const std::string& pattern)
    {
        std::ifstream file(file_path, std::ios::binary | std::ios::ate);
        if (!file.is_open())
        {
            throw std::runtime_error("Cannot open file: " + file_path);
        }

        const std::streamoff file_size = file.tellg();
        if (file_size <= 0)
        {
            return "";
        }

        if (mode == FileReadMode::FULL)
        {
            return read_entire_stream(file, file_size);
        }

        if (mode == FileReadMode::TAIL || mode == FileReadMode::SMART)
        {
            if (tail_lines == 0)
            {
                return "";
            }

            std::string result = read_tail_from_stream(file, file_size, tail_lines);

            // For SMART mode, fall back to direct full read only if pattern is missing from tail
            if (mode == FileReadMode::SMART && !pattern.empty() && result.find(pattern) == std::string::npos)
            {
                result = read_entire_stream(file, file_size);
            }

            return result;
        }

        return read_entire_stream(file, file_size);
    }

    bool file_contains_pattern_backward(const std::string& file_path, std::string_view pattern, size_t chunk_size)
    {
        if (pattern.empty())
        {
            return true;
        }
        if (chunk_size == 0)
        {
            chunk_size = DEFAULT_STREAM_CHUNK_BYTES;
        }

        std::ifstream file(file_path, std::ios::binary | std::ios::ate);
        if (!file.is_open())
        {
            throw std::runtime_error("Cannot open file: " + file_path);
        }

        const std::streamoff file_size = file.tellg();
        if (file_size <= 0 || static_cast<size_t>(file_size) < pattern.size())
        {
            return false;
        }

        const size_t                   overlap = pattern.size() - 1;
        thread_local std::vector<char> buffer;
        if (buffer.size() < chunk_size + overlap)
        {
            buffer.resize(chunk_size + overlap);
        }

        std::string    carry;
        std::streamoff pos = file_size;

        while (pos > 0)
        {
            const std::streamoff read_pos  = std::max<std::streamoff>(0, pos - static_cast<std::streamoff>(chunk_size));
            const auto           chunk_len = static_cast<size_t>(pos - read_pos);

            file.clear();
            file.seekg(read_pos, std::ios::beg);
            file.read(buffer.data(), static_cast<std::streamsize>(chunk_len));
            const auto actually_read = static_cast<size_t>(file.gcount());

            if (!carry.empty())
            {
                std::memcpy(buffer.data() + actually_read, carry.data(), carry.size());
            }

            const std::string_view sv(buffer.data(), actually_read + carry.size());
            if (sv.find(pattern) != std::string_view::npos)
            {
                return true;
            }

            const size_t next_carry = std::min(overlap, actually_read);
            carry.assign(buffer.data(), next_carry);
            pos = read_pos;
        }

        return false;
    }

}  // namespace Utils
