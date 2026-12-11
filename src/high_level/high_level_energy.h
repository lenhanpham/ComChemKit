/**
 * @file high_level_energy.h
 * @brief High-level energy calculations with thermal corrections for Gaussian calculations
 * @author Le Nhan Pham
 * @date 2025
 *
 * This header provides a complete system for combining high-level electronic energies
 * with low-level thermal corrections to calculate accurate thermodynamic properties.
 * The system implements a two-level approach where high-level single-point energies
 * are combined with thermal corrections from lower-level optimizations and frequency
 * calculations.
 *
 * @section Methodology
 * The high-level energy approach follows this computational strategy:
 * 1. High-level directory: Single-point energy calculations at higher theory level
 * 2. Parent directory: Geometry optimization and frequency calculations at lower level
 * 3. Combination: High-level electronic energy + low-level thermal corrections
 * 4. Corrections: Phase corrections for concentration and temperature effects
 *
 * @section Performance Architecture
 * - Single-pass 128 KB chunked std::string_view file streaming (zero full-file heap copies)
 * - Lock-free dynamic work-stealing across worker threads
 * - Zero-regex first-character line dispatch and stack/charconv float parsing
 * - In-flight SCRF detection and EOF tail termination status extraction
 */

#ifndef HIGH_LEVEL_ENERGY_H
#define HIGH_LEVEL_ENERGY_H

#include "core/file_discovery.h"
#include "core/resource_manager.h"
#include "core/signal_handler.h"
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <ostream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

// Conditional include for parallel execution policies
#ifdef __has_include
    #if __has_include(<execution>)
        #define HAS_EXECUTION_POLICIES 1
    #else
        #define HAS_EXECUTION_POLICIES 0
    #endif
#else
    #if defined(__INTEL_COMPILER) && __INTEL_COMPILER >= 1900
        #include <execution>
        #define HAS_EXECUTION_POLICIES 1
    #elif defined(__GNUC__) && __GNUC__ >= 9
        #include <execution>
        #define HAS_EXECUTION_POLICIES 1
    #elif defined(_MSC_VER) && _MSC_VER >= 1914
        #include <execution>
        #define HAS_EXECUTION_POLICIES 1
    #else
        #define HAS_EXECUTION_POLICIES 0
    #endif
#endif

/**
 * @defgroup HighLevelConstants Physical Constants for High-Level Calculations
 * @brief Fundamental constants used in high-level energy calculations and conversions
 * @{
 */

/**
 * @brief Universal gas constant in J/(K*mol) (2018 CODATA value)
 */
constexpr double R_CONSTANT = 8.314462618;

/**
 * @brief Standard atmospheric pressure in N/m^2 (exactly 1 atm)
 */
constexpr double PO_CONSTANT = 101325.0;

/**
 * @brief Boltzmann constant in Hartree/K
 */
constexpr double KB_CONSTANT = 0.000003166811563;

/**
 * @brief Conversion factor from Hartree to kJ/mol
 */
constexpr double HARTREE_TO_KJ_MOL = 2625.5002;

/**
 * @brief Conversion factor from Hartree to eV
 */
constexpr double HARTREE_TO_EV = 27.211396641308;

/**
 * @brief Phase correction factor for concentration effects (J->kJ->Hartree prefactor)
 */
constexpr double PHASE_CORR_FACTOR = 0.0003808798033989866;

/** @} */  // end of HighLevelConstants group

/**
 * @struct HighLevelEnergyData
 * @brief Complete energy data container for high-level calculations
 *
 * Holds all energy components and calculated thermodynamic properties for a single
 * high-level energy calculation (or single-file extract-au calculation).
 */
struct HighLevelEnergyData
{
    std::string filename;  ///< Original log file name

    /**
     * @defgroup HighLevelEnergies High-Level Electronic Energies
     * @brief Electronic energies from high-level single-point calculations
     * @{
     */
    double scf_high      = 0.0;  ///< SCF Done energy from high-level calculation
    double scf_td_high   = 0.0;  ///< CIS/TD-DFT energy from high-level calculation
    double scf_equi_high = 0.0;  ///< PCM equilibrium corrected energy
    double scf_clr_high  = 0.0;  ///< CLR (Conductor-like screening) corrected energy
    /** @} */

    /**
     * @defgroup LowLevelThermal Low-Level Thermal Data
     * @brief Thermal corrections from low-level optimization and frequency calculations
     * @{
     */
    double scf_low       = 0.0;  ///< Low-level SCF energy for reference
    double scf_td_low    = 0.0;  ///< Low-level CIS energy for reference
    double zpe           = 0.0;  ///< Zero-point energy correction
    double tc_enthalpy   = 0.0;  ///< Thermal correction to enthalpy
    double tc_gibbs      = 0.0;  ///< Thermal correction to Gibbs free energy
    double tc_energy     = 0.0;  ///< Thermal correction to internal energy
    double entropy_total = 0.0;  ///< Total entropy (retained for struct layout compatibility)
    /** @} */

    /**
     * @defgroup CalculatedValues Calculated Intermediate Values
     * @brief Intermediate values calculated during processing
     * @{
     */
    double tc_only        = 0.0;  ///< Thermal correction excluding zero-point energy
    double ts_value       = 0.0;  ///< Temperature * entropy term (tc_enthalpy - tc_gibbs)
    double final_scf_high = 0.0;  ///< Final high-level electronic energy (best available)
    double final_scf_low  = 0.0;  ///< Final low-level electronic energy (for comparison)
    /** @} */

    /**
     * @defgroup ThermodynamicQuantities Final Thermodynamic Quantities
     * @brief Final calculated thermodynamic properties
     * @{
     */
    double enthalpy_hartree        = 0.0;  ///< Enthalpy: H = E_high + TC_H (Hartree)
    double gibbs_hartree           = 0.0;  ///< Gibbs free energy: G = E_high + TC_G (Hartree)
    double gibbs_hartree_corrected = 0.0;  ///< Gibbs free energy with phase correction (Hartree)
    double gibbs_kj_mol            = 0.0;  ///< Gibbs free energy in kJ/mol
    double gibbs_ev                = 0.0;  ///< Gibbs free energy in eV
    /** @} */

    /**
     * @defgroup AdditionalData Additional Metadata and Status
     * @brief Additional calculation data and status information
     * @{
     */
    double      lowest_frequency   = 0.0;        ///< Lowest vibrational frequency (cm^-1)
    double      temperature        = 298.15;     ///< Temperature for calculation (K)
    double      phase_correction   = 0.0;        ///< Applied phase correction term (Hartree)
    bool        has_scrf           = false;      ///< Whether calculation includes SCRF (solvent)
    bool        phase_corr_applied = false;      ///< Whether phase correction was applied
    std::string status             = "UNKNOWN";  ///< Job completion status (DONE, ERROR, UNDONE)
    /** @} */

    /**
     * @brief Default constructor for container operations
     */
    HighLevelEnergyData() = default;

    /**
     * @brief Constructor with filename initialization
     * @param fname Name of the log file for this calculation
     */
    explicit HighLevelEnergyData(const std::string& fname) : filename(fname) {}
};

/**
 * @class HighLevelEnergyCalculator
 * @brief High-throughput high-level energy calculation and analysis engine
 *
 * Combines high-level electronic energies from the current directory with
 * low-level thermal corrections from the parent directory (`../`)—or processes
 * both from a single file in `extract-au` mode—using lock-free dynamic work
 * stealing and single-pass chunked file streaming.
 */
class HighLevelEnergyCalculator
{
public:
    /**
     * @brief Constructor with temperature and concentration specification
     * @param temp Temperature for thermodynamic calculations (K, default: 298.15)
     * @param concentration_m Concentration in mol/L for phase corrections (default: 1.0)
     * @param sort_column 1-based visual column index for output sorting (default: 2)
     * @param is_au_format True for high-au 10-column layout, false for high-kj 7-column layout
     */
    HighLevelEnergyCalculator(double temp            = 298.15,
                              double concentration_m = 1.0,
                              int    sort_column     = 2,
                              bool   is_au_format    = false);

    /**
     * @brief Constructor with processing context for coordinated resource management
     * @param context Shared processing context with memory, file-handle, and error managers
     * @param temp Temperature for thermodynamic calculations (K, default: 298.15)
     * @param concentration_m Concentration in mol/L for phase corrections (default: 1.0)
     * @param sort_column 1-based visual column index for output sorting (default: 2)
     * @param is_au_format True for high-au 10-column layout, false for high-kj 7-column layout
     */
    HighLevelEnergyCalculator(std::shared_ptr<ProcessingContext> context,
                              double                             temp            = 298.15,
                              double                             concentration_m = 1.0,
                              int                                sort_column     = 2,
                              bool                               is_au_format    = false);

    /**
     * @defgroup MainCalculation Main Calculation Functions
     * @brief Primary functions for high-level and single-file energy calculations
     * @{
     */

    /**
     * @brief Calculate high-level energy for a single compound pair (./<file> + ../<file>)
     * @param high_level_file Path to high-level calculation log file
     * @return HighLevelEnergyData with complete energy analysis
     */
    HighLevelEnergyData calculate_high_level_energy(const std::string& high_level_file);

    /**
     * @brief Calculate single-file energy with component breakdown (extract-au)
     * @param file Path to log file containing both electronic energy and thermal data
     * @return HighLevelEnergyData with complete energy analysis
     */
    HighLevelEnergyData calculate_single_file_energy(const std::string& file);

    /**
     * @brief Process entire directory sequentially
     * @param extension File extension to process (default: ".log")
     * @return Sorted vector of HighLevelEnergyData for all processed files
     */
    std::vector<HighLevelEnergyData> process_directory(const std::string& extension = ".log");

    /**
     * @brief Process entire directory in parallel
     * @param extension File extension to process (default: ".log")
     * @param thread_count Number of worker threads (0 = auto-detect)
     * @param quiet Suppress progress and diagnostic output
     * @return Sorted vector of HighLevelEnergyData for all processed files
     */
    std::vector<HighLevelEnergyData> process_directory_parallel(const std::string& extension    = ".log",
                                                                unsigned int       thread_count = 0,
                                                                bool               quiet        = false);

    /**
     * @brief Process an explicit list of pre-discovered files (sequentially or in parallel)
     * @param files Vector of specific log filenames to process
     * @param thread_count Number of worker threads to use
     * @param memory_limit_mb Memory limit in MB (0 = auto-calculate)
     * @param quiet Suppress progress and diagnostic output
     * @return Sorted vector of HighLevelEnergyData for processed files
     */
    std::vector<HighLevelEnergyData> process_files_with_limits(const std::vector<std::string>& files,
                                                               unsigned int                    thread_count,
                                                               size_t                          memory_limit_mb = 0,
                                                               bool                            quiet           = false);

    /** @} */  // end of MainCalculation group

    /**
     * @defgroup OutputFunctions Output Formatting Functions
     * @brief Functions for formatting and displaying calculation results
     * @{
     */

    /**
     * @brief Print results in Gibbs free energy focused format (high-kj)
     * @param results Vector of calculation results to display
     * @param quiet Suppress console output when output_file is nullptr
     * @param output_file Optional file stream for output (nullptr = std::cout)
     */
    void print_gibbs_format(const std::vector<HighLevelEnergyData>& results,
                            bool                                    quiet       = false,
                            std::ostream*                           output_file = nullptr);

    /**
     * @brief Print results with detailed energy component breakdown (high-au)
     * @param results Vector of calculation results to display
     * @param quiet Suppress console output when output_file is nullptr
     * @param output_file Optional file stream for output (nullptr = std::cout)
     */
    void print_components_format(const std::vector<HighLevelEnergyData>& results,
                                 bool                                    quiet       = false,
                                 std::ostream*                           output_file = nullptr);

    /**
     * @brief Print results in CSV format optimized for Gibbs energies (high-kj -f csv)
     * @param results Vector of calculation results to display
     * @param quiet Suppress console output when output_file is nullptr
     * @param output_file Optional file stream for output (nullptr = std::cout)
     */
    void print_gibbs_csv_format(const std::vector<HighLevelEnergyData>& results,
                                bool                                    quiet       = false,
                                std::ostream*                           output_file = nullptr);

    /**
     * @brief Print results in CSV format with detailed energy components (high-au -f csv)
     * @param results Vector of calculation results to display
     * @param quiet Suppress console output when output_file is nullptr
     * @param output_file Optional file stream for output (nullptr = std::cout)
     */
    void print_components_csv_format(const std::vector<HighLevelEnergyData>& results,
                                     bool                                    quiet       = false,
                                     std::ostream*                           output_file = nullptr);

    /** @} */  // end of OutputFunctions group

    /**
     * @defgroup Configuration Configuration Management
     * @brief Functions for managing calculator parameters
     * @{
     */

    /**
     * @brief Set temperature for thermodynamic calculations
     * @param temp Temperature in Kelvin
     */
    void set_temperature(double temp) noexcept
    {
        temperature_ = temp;
    }

    /**
     * @brief Set whether the user explicitly specified -T/-t/--temp
     * @param flag True if user provided temperature override; false to read per-file temperature
     */
    void set_use_input_temp(bool flag) noexcept
    {
        use_input_temp_ = flag;
    }

    /**
     * @brief Set whether the user explicitly specified -c/-conc
     * @param flag True if user provided concentration override
     */
    void set_use_input_concentration(bool flag) noexcept
    {
        use_input_concentration_ = flag;
    }

    /**
     * @brief Set whether the user explicitly specified -P/-p/--pressure
     * @param flag True if user provided pressure override
     */
    void set_use_input_pressure(bool flag) noexcept
    {
        use_input_pressure_ = flag;
    }

    /**
     * @brief Set low-frequency vibrational treatment for the thermo module
     * @param method Method name: "harmonic", "truhlar", "grimme", "minenkov", or "headgordon"
     */
    void set_low_vib_method(const std::string& method)
    {
        low_vib_method_ = method;
    }

    /**
     * @brief Set crossover frequency for quasi-RRHO methods (cm^-1)
     * @param v Frequency threshold in cm^-1 (default: 100.0)
     */
    void set_ravib(double v) noexcept
    {
        ravib_ = v;
    }

    /**
     * @brief Set concentration for phase corrections
     * @param conc_m Concentration in mol/L (molarity)
     */
    void set_concentration(double conc_m) noexcept
    {
        concentration_m_      = conc_m;
        concentration_mol_m3_ = conc_m * 1000.0;
    }

    /**
     * @brief Get current temperature setting
     * @return Temperature in Kelvin
     */
    double get_temperature() const noexcept
    {
        return temperature_;
    }

    /**
     * @brief Get current concentration setting
     * @return Concentration in mol/L
     */
    double get_concentration_m() const noexcept
    {
        return concentration_m_;
    }

    /**
     * @brief Set sort column for results ordering (1-10)
     * @param column 1-based visual column number
     */
    void set_sort_column(int column) noexcept
    {
        if (column >= 1 && column <= 10)
        {
            sort_column_ = column;
        }
    }

    /**
     * @brief Enable/disable extract-au 9-column mapping for sorting and processing
     * @param flag True to sort and process with the 9-column extract-au layout
     */
    void set_extract_au_format(bool flag) noexcept
    {
        is_extract_au_format_ = flag;
    }

    /**
     * @brief Check whether extract-au column mapping is active
     * @return True when sorting uses the 9-column extract-au layout
     */
    bool get_extract_au_format() const noexcept
    {
        return is_extract_au_format_;
    }

    /**
     * @brief Get current sort column setting
     * @return 1-based sort column number
     */
    int get_sort_column() const noexcept
    {
        return sort_column_;
    }

    /** @} */  // end of Configuration group

    /**
     * @defgroup DynamicOutputFormatting Dynamic Output Formatting
     * @brief Advanced formatting functions with dynamic column sizing
     * @{
     */

    /**
     * @brief Print results in Gibbs format with dynamic column widths
     * @param results Vector of calculation results to display
     * @param quiet Suppress console output when output_file is nullptr
     * @param output_file Optional file stream for output
     */
    void print_gibbs_format_dynamic(const std::vector<HighLevelEnergyData>& results,
                                    bool                                    quiet       = false,
                                    std::ostream*                           output_file = nullptr);

    /**
     * @brief Print results in components format with dynamic column widths
     * @param results Vector of calculation results to display
     * @param quiet Suppress console output when output_file is nullptr
     * @param output_file Optional file stream for output
     */
    void print_components_format_dynamic(const std::vector<HighLevelEnergyData>& results,
                                         bool                                    quiet       = false,
                                         std::ostream*                           output_file = nullptr);

    /**
     * @brief Print results in extract-au format with dynamic column widths
     * @param results Vector of calculation results to display
     * @param quiet Suppress console output when output_file is nullptr
     * @param output_file Optional file stream for output
     */
    void print_extract_au_format_dynamic(const std::vector<HighLevelEnergyData>& results,
                                         bool                                    quiet       = false,
                                         std::ostream*                           output_file = nullptr);

    /**
     * @brief Print results in extract-au CSV format
     * @param results Vector of calculation results to display
     * @param quiet Suppress console output when output_file is nullptr
     * @param output_file Optional file stream for output
     */
    void print_extract_au_csv_format(const std::vector<HighLevelEnergyData>& results,
                                     bool                                    quiet       = false,
                                     std::ostream*                           output_file = nullptr);

    /**
     * @brief Public wrapper around compare_results for single-file processing
     * @param a First data entry
     * @param b Second data entry
     * @param column Column number to sort by
     * @return true if a should come before b in sorted order
     */
    bool compare_results_public(const HighLevelEnergyData& a, const HighLevelEnergyData& b, int column) const
    {
        return compare_results(a, b, column);
    }

    /**
     * @brief Print results in Gibbs format with static column widths
     * @param results Vector of calculation results to display
     * @param quiet Suppress console output when output_file is nullptr
     * @param output_file Optional file stream for output
     */
    void print_gibbs_format_static(const std::vector<HighLevelEnergyData>& results,
                                   bool                                    quiet       = false,
                                   std::ostream*                           output_file = nullptr);

    /**
     * @brief Print results in components format with static column widths
     * @param results Vector of calculation results to display
     * @param quiet Suppress console output when output_file is nullptr
     * @param output_file Optional file stream for output
     */
    void print_components_format_static(const std::vector<HighLevelEnergyData>& results,
                                        bool                                    quiet       = false,
                                        std::ostream*                           output_file = nullptr);

    /** @} */  // end of DynamicOutputFormatting group

private:
    double      temperature_;                       ///< Temperature for calculations (K)
    double      concentration_m_;                   ///< Concentration in mol/L
    double      concentration_mol_m3_;              ///< Concentration in mol/m^3
    int         sort_column_;                       ///< Column for sorting results (visual column numbers)
    bool        is_au_format_;                      ///< Whether using AU format (affects column mapping)
    bool        use_input_temp_          = false;   ///< True when user explicitly specified -T/-t/--temp
    bool        use_input_concentration_ = false;   ///< True when user explicitly specified -c/-conc
    bool        use_input_pressure_      = false;   ///< True when user explicitly specified -P/-p/--pressure
    bool        is_extract_au_format_    = false;   ///< True when sorting/printing uses 9-col extract-au layout
    std::string low_vib_method_          = "grimme";  ///< Low-frequency treatment passed to thermo module
    double      ravib_                   = 100.0;   ///< Crossover frequency for quasi-RRHO methods (cm^-1)

    std::shared_ptr<ProcessingContext> context_;       ///< Shared processing context with resource managers
    bool                               has_context_;   ///< Whether enhanced context is available
    mutable std::mutex                 console_mutex_; ///< Guards progress monitor console output

    /**
     * @defgroup StreamParsers Single-Pass Streaming Parsers
     * @brief Zero-allocation single-pass log file parsers
     * @{
     */

    /**
     * @brief Stream-parse a high-level single-point log file in one sequential pass
     * @param filename Path to the high-level log file
     * @param data Output structure populated with electronic energies, has_scrf, and status
     * @return true if file was opened and scanned successfully, false otherwise
     */
    bool parse_high_level_file_stream(const std::string& filename, HighLevelEnergyData& data);

    /**
     * @brief Stream-parse a low-level parent opt+freq log file in one sequential pass
     * @param parent_file Path to parent directory log file (../<file>)
     * @param data Output structure populated with low-level SCF/TD, thermal corrections, T, and LowFQ
     * @return true if parent file exists and was scanned successfully, false otherwise
     */
    bool parse_low_level_thermal_stream(const std::string& parent_file, HighLevelEnergyData& data);

    /**
     * @brief Stream-parse both electronic and thermal properties from a single file in one pass
     * @param filename Path to single-file Gaussian log
     * @param data Output structure populated with all energy, thermal, frequency, SCRF, and status fields
     * @return true if file was opened and scanned successfully, false otherwise
     */
    bool parse_single_file_stream(const std::string& filename, HighLevelEnergyData& data);

    /** @} */  // end of StreamParsers group

    /**
     * @defgroup EnergyExtraction Energy Extraction Helper Functions
     * @brief Helper functions for extracting energy and thermal values
     * @{
     */

    /**
     * @brief Extract specific energy value from log file using streaming substring/pattern match
     * @param filename Path to log file
     * @param pattern Search pattern to locate energy line
     * @param field_index 1-based token index in matched line
     * @param occurrence Which occurrence to use (-1 for last, 1-based otherwise)
     * @param warn_if_missing Record warning in error collector if pattern is absent
     * @return Extracted energy value, or 0.0 if not found
     */
    double extract_value_from_file(const std::string& filename,
                                   const std::string& pattern,
                                   int                field_index,
                                   int                occurrence      = -1,
                                   bool               warn_if_missing = true);

    /**
     * @brief Extract thermal correction data from low-level calculation (single-pass wrapper)
     * @param parent_file Path to parent directory log file
     * @param data Reference to HighLevelEnergyData to populate
     * @return true if thermal data successfully extracted, false otherwise
     */
    bool extract_low_level_thermal_data(const std::string& parent_file, HighLevelEnergyData& data);

    /**
     * @brief Extract and recalculate thermal corrections via the OpenThermo module
     * @param parent_file Path to parent directory log file containing frequencies
     * @param data Reference to HighLevelEnergyData to populate
     * @return true if successful, false on failure
     */
    bool extract_low_level_thermal_data_thermo(const std::string& parent_file, HighLevelEnergyData& data);

    /** @} */  // end of EnergyExtraction group

    /**
     * @defgroup CalculationHelpers Calculation Helper Functions
     * @brief Private functions for thermodynamic calculations and corrections
     * @{
     */

    double      calculate_phase_correction(double temp, double concentration_mol_m3) const noexcept;
    double      calculate_thermal_only(double tc_with_zpe, double zpe) const noexcept;
    double      calculate_ts_value(double entropy_total, double temp) const noexcept;
    double      extract_lowest_frequency(const std::string& parent_file);
    std::string determine_job_status(const std::string& filename);

    /** @} */  // end of CalculationHelpers group

    /**
     * @defgroup FileUtilities File System Utility Functions
     * @brief Private functions for file operations and path management
     * @{
     */

    std::string get_parent_file(const std::string& high_level_file) const;
    bool        file_exists(const std::string& filename) const;
    std::string read_file_content(const std::string& filename);
    std::string read_file_tail(const std::string& filename, int lines = 10);

    /** @} */  // end of FileUtilities group

    /**
     * @defgroup OutputFormatting Output Formatting Helper Functions
     * @brief Private functions for formatting output display
     * @{
     */

    void        print_gibbs_header(std::ostream* output_file = nullptr);
    void        print_components_header(std::ostream* output_file = nullptr);
    std::string format_filename(const std::string& filename, int max_length = 53);
    void        print_summary_info(const std::string& last_parent_file,
                                   std::ostream*      output_file = nullptr,
                                   double             cached_temp = -1.0);

    std::vector<int> calculate_gibbs_column_widths(const std::vector<HighLevelEnergyData>& results);
    std::vector<int> calculate_components_column_widths(const std::vector<HighLevelEnergyData>& results);
    std::vector<int> calculate_extract_au_column_widths(const std::vector<HighLevelEnergyData>& results);
    void print_gibbs_header_dynamic(const std::vector<int>& column_widths, std::ostream* output_file = nullptr);
    void print_components_header_dynamic(const std::vector<int>& column_widths, std::ostream* output_file = nullptr);
    void print_extract_au_header_dynamic(const std::vector<int>& column_widths, std::ostream* output_file = nullptr);

    /** @} */  // end of OutputFormatting group

    /**
     * @defgroup ParallelProcessing Parallel Processing Functions
     * @brief Private functions for lock-free parallel file processing
     * @{
     */

    bool compare_results(const HighLevelEnergyData& a, const HighLevelEnergyData& b, int column) const;

    std::vector<HighLevelEnergyData> process_files_with_thread_pool(const std::vector<std::string>& files,
                                                                    unsigned int                    thread_count,
                                                                    size_t                          memory_limit_mb,
                                                                    bool                            quiet);

    std::unordered_map<std::string, std::string> batch_read_files(const std::vector<std::string>& filenames);
    HighLevelEnergyData process_single_file_enhanced(const std::string& filename,
                                                     const std::string& file_content = "");
    unsigned int             calculate_optimal_threads(size_t file_count, size_t available_memory);
    std::vector<std::string> validate_and_prepare_files(const std::vector<std::string>& files);
    bool                     monitor_progress(size_t                                total_files,
                                              const std::atomic<size_t>&            progress_counter,
                                              std::chrono::steady_clock::time_point start_time,
                                              bool                                  quiet = false);

    /** @} */  // end of ParallelProcessing group

    /**
     * @defgroup SafetyHelpers Safety and Validation Helpers
     * @brief Private functions for safety checks and validation
     * @{
     */

    std::string safe_read_file(const std::string& filename, size_t max_size_mb = DEFAULT_MAX_FILE_SIZE_MB);
    double      safe_parse_energy(const std::string& value_str, const std::string& context_info);
    bool        validate_processing_context();

    /** @} */  // end of SafetyHelpers group
};

/**
 * @namespace HighLevelEnergyUtils
 * @brief Utility functions supporting high-level energy calculations
 */
namespace HighLevelEnergyUtils
{
    std::string         get_current_directory_name();
    bool                is_valid_high_level_directory();
    bool                is_valid_high_level_directory(const std::string& extension, size_t max_file_size_mb);
    double              parse_energy_value(const std::string& line, int field_index);
    std::vector<double> extract_frequencies(const std::string& content);
    double              find_lowest_frequency(const std::vector<double>& frequencies);
    double              hartree_to_kj_mol(double hartree);
    double              hartree_to_ev(double hartree);
    bool                validate_temperature(double temp);
    bool                validate_concentration(double conc);
    bool                validate_energy_data(const HighLevelEnergyData& data);
}  // namespace HighLevelEnergyUtils

#endif  // HIGH_LEVEL_ENERGY_H
