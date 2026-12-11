/**
 * @file test_file_io.cpp
 * @brief Unit tests for src/utilities/file_io.h and src/utilities/file_io.cpp
 */

#include "utilities/file_io.h"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#define CHECK(cond)                                                                                    \
    do                                                                                                 \
    {                                                                                                  \
        if (!(cond))                                                                                   \
        {                                                                                              \
            std::cerr << "CHECK failed at " << __FILE__ << ":" << __LINE__ << ": " << #cond << "\n";   \
            std::exit(1);                                                                              \
        }                                                                                              \
    } while (0)

namespace
{
    std::filesystem::path make_temp_file(const std::string& name, const std::string& content)
    {
        std::filesystem::path p = std::filesystem::temp_directory_path() / ("cck_test_file_io_" + name);
        std::ofstream         out(p, std::ios::binary | std::ios::trunc);
        CHECK(out.is_open());
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.close();
        return p;
    }

    void test_empty_and_missing()
    {
        const auto empty_p = make_temp_file("empty.log", "");
        CHECK(Utils::read_file_unified(empty_p.string(), FileReadMode::FULL).empty());
        CHECK(Utils::read_tail_lines(empty_p.string(), 10).empty());
        CHECK(!Utils::file_contains_pattern_backward(empty_p.string(), "Normal"));
        CHECK(Utils::file_contains_pattern_backward(empty_p.string(), ""));

        size_t line_count = 0;
        Utils::stream_lines_forward(empty_p.string(), [&](std::string_view) { ++line_count; });
        CHECK(line_count == 0);

        size_t chunk_count = 0;
        Utils::stream_line_chunks_backward(empty_p.string(), [&](std::string_view) { ++chunk_count; });
        CHECK(chunk_count == 0);

        bool threw = false;
        try
        {
            (void)Utils::read_tail_lines((empty_p.string() + ".does_not_exist"), 10);
        }
        catch (const std::runtime_error&)
        {
            threw = true;
        }
        CHECK(threw);

        threw = false;
        try
        {
            Utils::stream_lines_forward((empty_p.string() + ".does_not_exist"), [](std::string_view) {});
        }
        catch (const std::runtime_error&)
        {
            threw = true;
        }
        CHECK(threw);

        std::filesystem::remove(empty_p);
    }

    void test_full_tail_smart_and_long_lines()
    {
        std::string data;
        for (int i = 1; i <= 50; ++i)
        {
            data += "Line " + std::to_string(i) + " " + std::string(300, 'a') + "\n";
        }
        const auto p = make_temp_file("long_lines.log", data);

        // FULL mode
        CHECK(Utils::read_file_unified(p.string(), FileReadMode::FULL) == data);

        // TAIL mode exceeding initial 4 KB window (20 lines * ~310 bytes > 4096)
        const std::string tail20 = Utils::read_tail_lines(p.string(), 20);
        CHECK(tail20.find("Line 50 ") != std::string::npos);
        CHECK(tail20.find("Line 31 ") != std::string::npos);
        CHECK(tail20.find("Line 30 ") == std::string::npos);

        // SMART mode: pattern present in tail -> does not return full file
        const std::string smart_hit = Utils::read_file_unified(p.string(), FileReadMode::SMART, 5, "Line 50");
        CHECK(smart_hit.size() < data.size());
        CHECK(smart_hit.find("Line 50 ") != std::string::npos);

        // SMART mode: pattern only at top -> falls back to full file
        const std::string smart_miss = Utils::read_file_unified(p.string(), FileReadMode::SMART, 5, "Line 1 ");
        CHECK(smart_miss == data);

        std::filesystem::remove(p);
    }

    void test_forward_streaming_boundaries_and_crlf()
    {
        // Deliberately split a line right across a small 64-byte chunk boundary, mix LF and CRLF, and omit final '\n'
        const std::string content =
            "First line\r\n"
            "Second line with padding 0123456789abcdefghijklmnopqrstuvwxyz\n"
            "Third_boundary_line_spanning_64_byte_chunk_edge_1234567890\r\n"
            "Final line without newline";
        const auto p = make_temp_file("forward.log", content);

        std::vector<std::string> lines;
        Utils::stream_lines_forward(
            p.string(), [&](std::string_view line) { lines.emplace_back(line); }, 64);

        CHECK(lines.size() == 4);
        CHECK(lines[0] == "First line");
        CHECK(lines[1] == "Second line with padding 0123456789abcdefghijklmnopqrstuvwxyz");
        CHECK(lines[2] == "Third_boundary_line_spanning_64_byte_chunk_edge_1234567890");
        CHECK(lines[3] == "Final line without newline");

        // Early stop on bool callback
        size_t seen = 0;
        Utils::stream_lines_forward(
            p.string(),
            [&](std::string_view) -> bool {
                ++seen;
                return seen < 2;
            },
            64);
        CHECK(seen == 2);

        // max_bytes cap
        std::vector<std::string> capped;
        Utils::stream_lines_forward(
            p.string(), [&](std::string_view line) { capped.emplace_back(line); }, 64, 12);
        CHECK(capped.size() == 1 && capped[0] == "First line");

        std::filesystem::remove(p);
    }

    void test_backward_chunks_offsets_and_pattern()
    {
        // Build a file > 128 KB with markers at exact chunk boundary and near BOF
        std::string       content = "BOF_MARKER_LINE\n";
        const std::string filler(79, 'Z');
        for (int i = 0; i < 400; ++i)
        {
            content += filler + "\n";
        }
        const size_t expected_marker_offset = content.size();
        content += "TARGET_BLOCK_HEADER: 42\n";
        // Add ~131065 bytes so a 128 KB backward chunk boundary cuts right across TARGET_BLOCK_HEADER
        while (content.size() - expected_marker_offset < 131072 + 10)
        {
            content += filler + "\n";
        }

        const auto p = make_temp_file("backward.log", content);

        // Verify backward pattern search across boundary
        CHECK(Utils::file_contains_pattern_backward(p.string(), "TARGET_BLOCK_HEADER: 42"));
        CHECK(Utils::file_contains_pattern_backward(p.string(), "BOF_MARKER_LINE"));
        CHECK(!Utils::file_contains_pattern_backward(p.string(), "NOT_PRESENT_ANYWHERE"));

        // Verify backward line-aligned chunk streaming + exact file_offset
        std::streamoff found_offset = -1;
        Utils::stream_line_chunks_backward(
            p.string(), [&](std::string_view chunk, std::streamoff offset) -> bool {
                const size_t pos = chunk.find("TARGET_BLOCK_HEADER: 42");
                if (pos != std::string_view::npos)
                {
                    found_offset = offset + static_cast<std::streamoff>(pos);
                    return false;
                }
                return true;
            });

        CHECK(found_offset == static_cast<std::streamoff>(expected_marker_offset));

        std::filesystem::remove(p);
    }
}  // namespace

int main()
{
    test_empty_and_missing();
    test_full_tail_smart_and_long_lines();
    test_forward_streaming_boundaries_and_crlf();
    test_backward_chunks_offsets_and_pattern();
    std::cout << "All file_io unit tests passed!\n";
    return 0;
}
