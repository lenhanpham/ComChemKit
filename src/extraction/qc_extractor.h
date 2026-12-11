/**
 * @file qc_extractor.h
 * @brief Extraction engine and result structures for quantum chemistry log file processing
 * @author Le Nhan Pham
 * @date 2025
 *
 * Defines the thermodynamic extraction data structures (`Result`), physical constants
 * (`R`, `Po`, `kB`), single-file extraction (`extract`), sorting (`compareResults`),
 * and multi-threaded batch orchestration (`processAndOutputResults`).
 *
 * Shared runtime infrastructure (`ProcessingContext`, `MemoryMonitor`, `FileHandleManager`,
 * `ThreadSafeErrorCollector`, `findLogFiles`, `calculateSafeThreadCount`,
 * `calculateSafeMemoryLimit`, `g_shutdown_requested`) lives in `src/core/`.
 */

#ifndef QC_EXTRACTOR_H
#define QC_EXTRACTOR_H

#include "core/file_discovery.h"
#include "core/job_scheduler.h"
#include "core/resource_manager.h"
#include "core/signal_handler.h"
#include <string>
#include <vector>

/**
 * @defgroup PhysicsConstants Physical Constants
 * @brief Fundamental physical constants used in thermodynamic calculations
 * @{
 */
extern const double R;   ///< Universal gas constant: 8.314462618 J/(K*mol)
extern const double Po;  ///< Standard atmospheric pressure: 101325.0 N/m^2 (1 atm)
extern const double kB;  ///< Boltzmann constant: 3.166811563e-6 Hartree/K
/** @} */

/**
 * @struct Result
 * @brief Extracted thermodynamic and electronic structure data for a single log file
 */
struct Result
{
    std::string file_name;         ///< Original log file name (without path)
    double      etgkj;             ///< Electronic + thermal energy in kJ/mol
    double      lf;                ///< Lowest vibrational frequency (cm^-1)
    double      GibbsFreeHartree;  ///< Gibbs free energy in Hartree (with corrections)
    double      nucleare;          ///< Nuclear repulsion energy in Hartree
    double      scf;               ///< Final SCF energy in Hartree
    double      zpe;               ///< Zero-point energy correction in Hartree
    std::string status;            ///< Job termination status ("DONE", "ERROR", "UNDONE")
    std::string phaseCorr;         ///< Phase correction applied ("YES" or "NO")
    int         copyright_count;   ///< Number of Gaussian copyright notices (job round count)
};

/**
 * @brief Compare two Result structures for sorting by 1-based column index
 */
bool compareResults(const Result& a, const Result& b, int column);

/**
 * @brief Extract thermodynamic data from a single quantum chemistry log file
 */
Result extract(const std::string& file_name_param, const ProcessingContext& context);

/**
 * @brief Process multiple log files in parallel and output formatted results
 */
void processAndOutputResults(double                          temp,
                             double                          pressure,
                             int                             C,
                             int                             column,
                             const std::string&              extension,
                             bool                            quiet,
                             const std::string&              format,
                             bool                            use_input_temp,
                             bool                            use_input_pressure,
                             bool                            use_input_concentration,
                             unsigned int                    requested_threads,
                             size_t                          max_file_size_mb,
                             size_t                          memory_limit_mb,
                             const std::vector<std::string>& warnings,
                             const JobResources&             job_resources  = JobResources{},
                             size_t                          batch_size     = 0,
                             const std::string&              low_vib_method = "grimme",
                             double                          ravib          = 100.0);

#endif  // QC_EXTRACTOR_H
