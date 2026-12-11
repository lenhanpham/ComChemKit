/**
 * @file file_io.h
 * @brief High-performance universal file reading and chunked streaming primitives
 * @author Le Nhan Pham
 * @date 2026
 *
 * This header defines the shared, zero-overhead file I/O primitives used across
 * ComChemKit extraction, high-level energy, coordinate, and job-checking modules:
 * - Utils::read_file_unified()            — Direct FULL read, fast single-read TAIL, or SMART mode
 * - Utils::read_tail_from_stream()        — Tail-line reader for an already-open binary stream
 * - Utils::read_tail_lines()              — Convenience wrapper for reading the last N lines
 * - Utils::stream_lines_forward()         — Forward 128 KB chunked std::string_view line streamer
 * - Utils::stream_line_chunks_backward()  — Backward 128 KB line-aligned chunk streamer with exact file offsets
 * - Utils::file_contains_pattern_backward() — Backward 128 KB literal substring search with boundary overlap
 *
 * All streaming templates reuse thread_local buffers (zero per-file heap allocation
 * across worker threads) and inline caller callbacks at compile time without
 * std::function overhead.
 */

#ifndef UTILITIES_FILE_IO_H
#define UTILITIES_FILE_IO_H

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

/**
 * @enum FileReadMode
 * @brief Specifies the mode for reading file content in Utils::read_file_unified()
 */
enum class FileReadMode
{
    FULL,  ///< Read entire file directly into a pre-sized string
    TAIL,  ///< Read last N lines of file via backward seeking
    SMART  ///< Read last N lines; fall back to full file if pattern not found
};

namespace Utils
{
    inline constexpr size_t DEFAULT_STREAM_CHUNK_BYTES = 128 * 1024;   ///< 128 KB L2-friendly streaming chunk
    inline constexpr size_t DEFAULT_TAIL_WINDOW_BYTES  = 4096;         ///< 4 KB single-read window for <= 20 tail lines
    inline constexpr size_t MAX_LINE_CARRY_BYTES       = 1024 * 1024;  ///< 1 MB cap for malformed lines without '\n'

    /**
     * @brief Read the last N lines from an already-open binary input stream
     * @param file Open binary std::ifstream (stream position will be modified)
     * @param file_size Total byte size of the file
     * @param tail_lines Number of trailing lines to return (default: 10)
     * @return String containing up to the last @p tail_lines lines
     *
     * Uses a single backward read for typical line lengths and falls back to
     * linear O(N) chunk collection for unusually long lines.
     */
    std::string read_tail_from_stream(std::ifstream& file, std::streamoff file_size, size_t tail_lines = 10);

    /**
     * @brief Read the last N lines of a file efficiently
     * @param file_path Path to the file
     * @param tail_lines Number of trailing lines to return (default: 10)
     * @return String containing up to the last @p tail_lines lines
     * @throws std::runtime_error if the file cannot be opened
     */
    std::string read_tail_lines(const std::string& file_path, size_t tail_lines = 10);

    /**
     * @brief Read file content with specified mode (FULL, TAIL, or SMART)
     * @param file_path Path to the file
     * @param mode Reading mode (FULL, TAIL, or SMART)
     * @param tail_lines Number of lines to read from end (for TAIL or SMART mode)
     * @param pattern Optional literal pattern for SMART mode fallback (if empty, no fallback)
     * @return File content as string
     * @throws std::runtime_error if the file cannot be opened
     */
    std::string read_file_unified(const std::string& file_path,
                                  FileReadMode       mode,
                                  size_t             tail_lines = 0,
                                  const std::string& pattern    = "");

    /**
     * @brief Stream-scan a file backward in chunks to check whether a literal pattern exists
     * @param file_path Path to the file to scan
     * @param pattern Literal byte sequence to search for
     * @param chunk_size Chunk size in bytes (default: 128 KB)
     * @return true if @p pattern occurs anywhere in the file, false otherwise
     * @throws std::runtime_error if the file cannot be opened
     *
     * Searches backward from EOF with (pattern.size() - 1) byte boundary overlap
     * so patterns near EOF match on the first read while patterns straddling chunk
     * boundaries are guaranteed to be found.
     */
    bool file_contains_pattern_backward(const std::string& file_path,
                                        std::string_view   pattern,
                                        size_t             chunk_size = DEFAULT_STREAM_CHUNK_BYTES);

    /**
     * @brief Stream lines forward from an already-open binary stream in fixed-size chunks
     * @tparam Callback Callable accepting `std::string_view` and returning either `bool` or `void`
     * @param file Open binary std::ifstream positioned at the desired start offset
     * @param on_line Callback invoked for each complete line (with trailing '\\r' stripped).
     *                If it returns `bool`, returning `false` stops streaming immediately.
     * @param chunk_size Read buffer size in bytes (default: 128 KB)
     * @param max_bytes Optional maximum number of bytes to read from the stream (0 = unlimited)
     *
     * Reuses a `thread_local` read buffer to avoid per-file heap allocations.
     * Correctly stitches lines split across chunk boundaries and yields the final
     * line even when the file does not end with a newline.
     */
    template <typename Callback>
    void stream_lines_forward(std::ifstream& file,
                              Callback&&     on_line,
                              size_t         chunk_size = DEFAULT_STREAM_CHUNK_BYTES,
                              size_t         max_bytes  = 0)
    {
        if (chunk_size == 0)
        {
            chunk_size = DEFAULT_STREAM_CHUNK_BYTES;
        }

        thread_local std::vector<char> chunk_buf;
        if (chunk_buf.size() < chunk_size)
        {
            chunk_buf.resize(chunk_size);
        }

        std::string carry;
        carry.reserve(256);

        auto invoke_line = [&](std::string_view line) -> bool {
            if (!line.empty() && line.back() == '\r')
            {
                line.remove_suffix(1);
            }
            if constexpr (std::is_same_v<std::invoke_result_t<Callback&, std::string_view>, bool>)
            {
                return on_line(line);
            }
            else
            {
                on_line(line);
                return true;
            }
        };

        size_t total_read = 0;
        while (true)
        {
            size_t to_read = chunk_size;
            if (max_bytes > 0)
            {
                if (total_read >= max_bytes)
                {
                    break;
                }
                to_read = std::min(to_read, max_bytes - total_read);
            }

            file.read(chunk_buf.data(), static_cast<std::streamsize>(to_read));
            const auto bytes_read = static_cast<size_t>(file.gcount());
            if (bytes_read == 0)
            {
                break;
            }
            total_read += bytes_read;

            std::string_view view(chunk_buf.data(), bytes_read);
            size_t           pos = 0;

            if (!carry.empty())
            {
                const size_t nl = view.find('\n');
                if (nl == std::string_view::npos)
                {
                    if (carry.size() + view.size() <= MAX_LINE_CARRY_BYTES)
                    {
                        carry.append(view.data(), view.size());
                    }
                    else
                    {
                        carry.append(view.data(), view.size());
                        const bool keep_going = invoke_line(carry);
                        carry.clear();
                        if (!keep_going)
                        {
                            return;
                        }
                    }
                    continue;
                }
                carry.append(view.data(), nl);
                const bool keep_going = invoke_line(carry);
                carry.clear();
                if (!keep_going)
                {
                    return;
                }
                pos = nl + 1;
            }

            while (pos < bytes_read)
            {
                const size_t nl = view.find('\n', pos);
                if (nl == std::string_view::npos)
                {
                    carry.assign(view.data() + pos, bytes_read - pos);
                    break;
                }
                if (!invoke_line(view.substr(pos, nl - pos)))
                {
                    return;
                }
                pos = nl + 1;
            }
        }

        if (!carry.empty())
        {
            invoke_line(carry);
        }
    }

    /**
     * @brief Stream lines forward from a file path in fixed-size chunks
     * @tparam Callback Callable accepting `std::string_view` and returning either `bool` or `void`
     * @param file_path Path to the file to read
     * @param on_line Callback invoked for each complete line (returning `false` stops early)
     * @param chunk_size Read buffer size in bytes (default: 128 KB)
     * @throws std::runtime_error if the file cannot be opened
     */
    template <typename Callback>
    void stream_lines_forward(const std::string& file_path,
                              Callback&&         on_line,
                              size_t             chunk_size = DEFAULT_STREAM_CHUNK_BYTES,
                              size_t             max_bytes  = 0)
    {
        std::ifstream file(file_path, std::ios::binary);
        if (!file.is_open())
        {
            throw std::runtime_error("Cannot open file: " + file_path);
        }
        stream_lines_forward(file, std::forward<Callback>(on_line), chunk_size, max_bytes);
    }

    /**
     * @brief Stream line-aligned chunks backward from EOF toward BOF on an already-open binary stream
     * @tparam Callback Callable accepting either `(std::string_view chunk, std::streamoff file_offset)`
     *                  or `(std::string_view chunk)`, returning either `bool` or `void`
     * @param file Open binary std::ifstream
     * @param file_size Total byte size of the file
     * @param on_chunk Callback invoked for each line-aligned chunk from EOF backward.
     *                 `file_offset` is the exact byte offset in the file of `chunk[0]`.
     *                 If returning `bool`, returning `false` stops scanning immediately.
     * @param chunk_size Chunk read size in bytes (default: 128 KB)
     *
     * Partial leading lines at the start of each chunk are carried to the next earlier
     * chunk so every yielded `std::string_view` contains complete lines only.
     */
    template <typename Callback>
    void stream_line_chunks_backward(std::ifstream& file,
                                     std::streamoff file_size,
                                     Callback&&     on_chunk,
                                     size_t         chunk_size = DEFAULT_STREAM_CHUNK_BYTES)
    {
        if (file_size <= 0)
        {
            return;
        }
        if (chunk_size == 0)
        {
            chunk_size = DEFAULT_STREAM_CHUNK_BYTES;
        }

        auto invoke_chunk = [&](std::string_view sv, std::streamoff file_offset) -> bool {
            if constexpr (std::is_invocable_v<Callback&, std::string_view, std::streamoff>)
            {
                if constexpr (std::is_same_v<std::invoke_result_t<Callback&, std::string_view, std::streamoff>, bool>)
                {
                    return on_chunk(sv, file_offset);
                }
                else
                {
                    on_chunk(sv, file_offset);
                    return true;
                }
            }
            else
            {
                if constexpr (std::is_same_v<std::invoke_result_t<Callback&, std::string_view>, bool>)
                {
                    return on_chunk(sv);
                }
                else
                {
                    on_chunk(sv);
                    return true;
                }
            }
        };

        thread_local std::vector<char> chunk_buf;
        if (chunk_buf.size() < chunk_size)
        {
            chunk_buf.resize(chunk_size);
        }

        std::string    tail_fragment;
        std::streamoff pos = file_size;

        while (pos > 0)
        {
            const std::streamoff read_pos  = std::max<std::streamoff>(0, pos - static_cast<std::streamoff>(chunk_size));
            const auto           chunk_len = static_cast<size_t>(pos - read_pos);

            if (chunk_buf.size() < chunk_len + tail_fragment.size())
            {
                chunk_buf.resize(chunk_len + tail_fragment.size());
            }

            file.clear();
            file.seekg(read_pos, std::ios::beg);
            file.read(chunk_buf.data(), static_cast<std::streamsize>(chunk_len));
            const auto actually_read = static_cast<size_t>(file.gcount());

            if (!tail_fragment.empty())
            {
                std::memcpy(chunk_buf.data() + actually_read, tail_fragment.data(), tail_fragment.size());
            }

            const size_t           total_len = actually_read + tail_fragment.size();
            const std::string_view full_view(chunk_buf.data(), total_len);

            if (read_pos == 0)
            {
                invoke_chunk(full_view, 0);
                return;
            }

            const size_t first_nl = full_view.find('\n');
            if (first_nl == std::string_view::npos)
            {
                if (total_len <= MAX_LINE_CARRY_BYTES)
                {
                    tail_fragment.assign(full_view.data(), full_view.size());
                }
                else
                {
                    if (!invoke_chunk(full_view, read_pos))
                    {
                        return;
                    }
                    tail_fragment.clear();
                }
            }
            else
            {
                const std::string_view complete_slice = full_view.substr(first_nl + 1);
                const std::streamoff   slice_offset   = read_pos + static_cast<std::streamoff>(first_nl + 1);
                if (!invoke_chunk(complete_slice, slice_offset))
                {
                    return;
                }
                tail_fragment.assign(full_view.data(), first_nl);
            }

            pos = read_pos;
        }

        if (!tail_fragment.empty())
        {
            invoke_chunk(tail_fragment, 0);
        }
    }

    /**
     * @brief Stream line-aligned chunks backward from EOF toward BOF for a file path
     * @tparam Callback Callable accepting `(std::string_view, std::streamoff)` or `(std::string_view)`
     * @param file_path Path to the file to scan
     * @param on_chunk Callback invoked for each line-aligned chunk (returning `false` stops early)
     * @param chunk_size Chunk read size in bytes (default: 128 KB)
     * @throws std::runtime_error if the file cannot be opened
     */
    template <typename Callback>
    void stream_line_chunks_backward(const std::string& file_path,
                                     Callback&&         on_chunk,
                                     size_t             chunk_size = DEFAULT_STREAM_CHUNK_BYTES)
    {
        std::ifstream file(file_path, std::ios::binary | std::ios::ate);
        if (!file.is_open())
        {
            throw std::runtime_error("Cannot open file: " + file_path);
        }
        const std::streamoff file_size = file.tellg();
        stream_line_chunks_backward(file, file_size, std::forward<Callback>(on_chunk), chunk_size);
    }

}  // namespace Utils

#endif  // UTILITIES_FILE_IO_H
