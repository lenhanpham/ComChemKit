#include "utilities/utils.h"
#include <chrono>
#include <filesystem>
#include <iomanip>
#include <sstream>

namespace Utils
{

    std::filesystem::path generate_unique_filename(const std::filesystem::path& base_path)
    {
        if (!std::filesystem::exists(base_path))
        {
            return base_path;
        }

        // Get current timestamp
        auto now    = std::chrono::system_clock::now();
        auto time_t = std::chrono::system_clock::to_time_t(now);
        auto tm     = *std::localtime(&time_t);

        // Format timestamp as YYYYMMDD_HHMMSS
        std::ostringstream timestamp;
        timestamp << std::put_time(&tm, "%Y%m%d_%H%M%S");

        // Create new filename with timestamp suffix
        std::filesystem::path parent_path = base_path.parent_path();
        std::string           stem        = base_path.stem().string();
        std::string           extension   = base_path.extension().string();

        std::filesystem::path new_path = parent_path / (stem + "_" + timestamp.str() + extension);

        return new_path;
    }

}  // namespace Utils