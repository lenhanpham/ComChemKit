Developer Guide
===============

This guide is for developers who want to contribute to the ComChemKit project. It covers the codebase structure, development setup, coding standards, and contribution guidelines.

Project Overview
================

Architecture
------------

ComChemKit is a C++17 application designed for high-performance processing of computational chemistry log files. The codebase follows a modular architecture built around the Command Pattern with clear separation of concerns:

.. code-block::

   ├── src/
   │   ├── main.cpp                           # Application entry point
   │   ├── core/                              # Shared runtime infrastructure (zero feature coupling)
   │   │   ├── file_discovery.h / .cpp        # Case-insensitive findLogFiles & safe numeric parsing
   │   │   ├── job_scheduler.h / .cpp         # SLURM / PBS / SGE / LSF resource detection
   │   │   ├── resource_manager.h / .cpp      # ProcessingContext, MemoryMonitor, FileHandleManager, scaling
   │   │   └── signal_handler.h / .cpp        # Global SIGINT/SIGTERM graceful shutdown state
   │   ├── commands/                          # Command Pattern routing & thin CLI handlers
   │   │   ├── icommand.h                     # Base command interface
   │   │   ├── command_helpers.h / .cpp       # Shared log discovery, context setup, & completion footers
   │   │   ├── command_registry.h / .cpp      # Singleton command registry
   │   │   ├── command_system.h / .cpp        # CLI option & context parser
   │   │   ├── checker_command.h / .cpp       # Job status checker (done/errors/pcm/imode/check)
   │   │   ├── create_input_command.h / .cpp  # Input generation (ci)
   │   │   ├── extract_command.h / .cpp       # Default thermodynamic extraction (extract)
   │   │   ├── extract_au_command.h / .cpp    # Single-file component breakdown (extract-au)
   │   │   ├── extract_coords_command.h / .cpp # Coordinate extraction (xyz)
   │   │   ├── high_level_command.h / .cpp    # High-level energies (high-kj/high-au)
   │   │   ├── ivcoord_command.h / .cpp       # Imaginary mode displacement (ivcoord)
   │   │   ├── marcus_command.h / .cpp        # Marcus barrier workflow (marcus)
   │   │   ├── rmsd_command.h / .cpp          # RMSD structure comparison (rmsd)
   │   │   └── thermo_command.h / .cpp        # OpenThermo analysis (thermo)
   │   ├── extraction/
   │   │   ├── coord_extractor.h / .cpp       # Backward-chunked Cartesian coordinate -> XYZ extractor
   │   │   └── qc_extractor.h / .cpp          # Single-pass multi-threaded thermodynamic log extractor
   │   ├── high_level/
   │   │   └── high_level_energy.h / .cpp     # Single-pass streaming high-kj/high-au/extract-au engine
   │   ├── input_gen/
   │   │   ├── create_input.h / .cpp          # Gaussian input generator
   │   │   └── parameter_parser.h / .cpp      # Template parameter file parser
   │   ├── ivcoord/
   │   │   ├── ivcoord_data.h
   │   │   ├── ivcoord_parser_base.h
   │   │   ├── gaussian_ivcoord_parser.h / .cpp
   │   │   └── ivcoord_runner.h / .cpp
   │   ├── marcus/                            # Marcus theory barrier calculations (OSET & EnT)
   │   │   ├── marcus_types.h                 # Shared project, molecule, state & result structs
   │   │   ├── marcus_input_gen.h / .cpp      # Step 1 (opt+freq) & Step 2 (eq/non-eq SP) input gen
   │   │   ├── marcus_calculator.h / .cpp     # Four-point lambda, dG, and barrier calculations
   │   │   ├── marcus_io.h / .cpp             # Directory, manifest & barrier report I/O
   │   │   └── marcus_auto.h / .cpp           # Automatic sequential Gaussian runner
   │   ├── rmsd/                              # Dependency-free RMSD & pairwise matrix module
   │   │   ├── rmsd_types.h
   │   │   ├── elements.h / .cpp
   │   │   ├── linalg.h / .cpp
   │   │   ├── geom.h / .cpp
   │   │   ├── inertia.h / .cpp
   │   │   ├── reorder.h / .cpp
   │   │   ├── reflect.h / .cpp
   │   │   ├── rmsd_io.h / .cpp
   │   │   ├── pipeline.h / .cpp
   │   │   ├── struct_list.h / .cpp
   │   │   └── matrix.h / .cpp
   │   ├── thermo/                            # Integrated OpenThermo thermodynamics engine
   │   │   ├── thermo.h / .cpp                # ThermoInterface bridge to ComChemKit
   │   │   ├── calc.h / .cpp                  # Partition functions & quasi-RRHO treatments
   │   │   ├── loadfile.h / .cpp              # Multi-program QC output loaders
   │   │   ├── symmetry.h / .cpp              # Point-group & rotational symmetry detection
   │   │   ├── atommass.h / .cpp              # Isotope mass tables
   │   │   ├── util.h / .cpp                  # Math & parsing utilities
   │   │   ├── chemsys.h                      # SystemData & molecular state
   │   │   ├── omp_config.h                   # OpenMP thread detection
   │   │   └── help_utils.h / .cpp
   │   ├── job_management/
   │   │   └── job_checker.h / .cpp           # Log status classification & organization
   │   ├── ui/
   │   │   ├── help_utils.h / .cpp            # CLI help menus
   │   │   └── interactive_mode.h / .cpp      # Interactive shell mode
   │   └── utilities/
   │       ├── config_manager.h / .cpp        # Configuration file loader
   │       ├── file_io.h / .cpp               # Universal high-performance file I/O & 128 KB streaming
   │       ├── metadata.h / .cpp              # Program banner & metadata
   │       ├── utils.h / .cpp                 # General utility helpers (re-exports file_io.h)
   │       └── version.h                      # Version constants
   ├── tests/                                 # Automated CTest & fixture suites
   ├── docs/                                  # Sphinx & Breathe/Exhale documentation
   ├── resources/                             # Desktop/Windows resources & quick-start guides
   ├── CMakeLists.txt                         # CMake build & CTest configuration
   ├── Doxyfile                               # Doxygen configuration
   ├── LICENSE                                # Project license
   ├── Makefile                               # Make build system
   └── README.MD                              # User documentation


Core & Feature Modules
----------------------

**Command System (commands/)**
    - Implements the Command Pattern via ``ICommand``, ``CommandRegistry``, and ``CommandParser``
    - Decouples CLI argument parsing and help output from computational backend modules
    - Coordinates graceful shutdown via ``signal_handler`` (``g_shutdown_requested``)

**Extraction Engine (extraction/)**
    - ``qc_extractor.h/.cpp``: Multi-threaded log extractor with ``MemoryMonitor``, ``FileHandleManager`` semaphore, and ``ThreadSafeErrorCollector``
    - ``coord_extractor.h/.cpp``: Backward-seeking coordinate extractor writing XYZ files and organizing by job status

**Interactive Mode (ui/interactive_mode.h/.cpp)**
    - Windows-specific interactive interface
    - Menu-driven command selection
    - Automatic extraction before entering interactive mode

**Input Generation (input_gen/)**
    - ``create_input.h/.cpp``: Generate Gaussian input files from XYZ coordinates for multiple calculation types (SP, OPT, TS, IRC, TD-DFT) and two-section Link1 PCM fix mode (``--fix-pcm``)
    - ``parameter_parser.h/.cpp``: Template parameter file parsing and validation

**High-Level Energy Calculations (high_level/)**
    - ``high_level_energy.h/.cpp``: Combines high-level electronic energies (``./<file>``) with low-level thermal corrections (``../<file>``) for ``high-kj`` and ``high-au``, and supports single-file component breakdown for ``extract-au``
    - Uses lock-free dynamic work-stealing and single-pass 128 KB chunked ``std::string_view`` streaming (zero-regex first-character dispatch, stack/``std::from_chars`` float parsing, in-flight SCRF detection, and EOF tail status extraction)
    - Integrates with ``ThermoInterface`` for custom ``-T``/``-P``/``-conc`` quasi-RRHO recalculations

**Thermodynamics Engine (thermo/)**
    - Integrated OpenThermo module supporting Gaussian, ORCA, GAMESS-US, NWChem, CP2K, VASP, Q-Chem, xTB, and ``.otm`` files
    - Computes RRHO and quasi-RRHO (Harmonic, Truhlar, Grimme, Minenkov, Head-Gordon) thermal corrections and point-group symmetry

**Job Status & Scheduler Management (job_management/)**
    - ``job_checker.h/.cpp``: Comprehensive job status checking and organization (completed, errors, PCM, imaginary frequencies)
    - ``job_scheduler.h/.cpp``: Integrates with SLURM, PBS, SGE, and LSF limits for cluster-safe thread/memory scaling

**IVCoord Module (ivcoord/)**
    - Displace molecular geometry along imaginary normal modes (QRC method)
    - Abstract parser interface (``IIVCoordParser``) for extensibility to multiple QC programs
    - Gaussian implementation (``GaussianIVCoordParser``): parses last orientation block and first imaginary frequency displacement vectors
    - Runner (``IVCoordRunner``): applies displacement, writes ``_p.xyz`` / ``_m.xyz`` output files
    - Output organised in ``<parent_basename>_ivcoord/`` directories

**RMSD Module (rmsd/)**
    - Port of the Rust ``rmsd`` tool: RMSD between XYZ/PDB structures, pair and matrix modes
    - Zero-dependency C++ math (``linalg``: cyclic-Jacobi eigen + eigen-based SVD3, no LAPACK)
    - ``geom`` (centroid, Kabsch plain/weighted, Horn quaternion), ``inertia`` (COM, tensor, principal axis)
    - ``reorder`` (built-in Munkres Hungarian, distance, inertia-hungarian, brute), ``reflect`` (48 swap x reflection trials)
    - ``rmsd_io`` (XYZ/PDB readers incl. ``.gz`` via zlib, XYZ writer), ``pipeline`` (filter -> center -> reorder/reflect -> RMSD), ``struct_list`` + ``matrix`` (parallel pairwise CSV, resume, ``--rows`` chunking, ``--merge-csv``)
    - Threads/memory reuse the extract scheme (``calculateSafeThreadCount`` / ``calculateSafeMemoryLimit``); fixtures + ``test_rmsd.sh`` in ``tests/rmsd/``

**Marcus Theory Module (marcus/)**
    - Four-point Marcus barrier calculations for Outer-Sphere Single Electron Transfer (OSET) and Energy Transfer (EnT)
    - ``marcus_types.h``: Shared ``MarcusProject``, ``MarcusMolecule``, ``MarcusState``, ``TddftOptions``, and ``MarcusResult`` data structures
    - ``marcus_input_gen.h/.cpp``: Generates Step 1 (``opt_freq``, ``NonEq=write``) and Step 2 (equilibrium and non-equilibrium cross-state single-point, ``ExternalIteration,NonEq=read``) Gaussian inputs with DFT and TD-DFT route resolution
    - ``marcus_calculator.h/.cpp``: Extracts two-level electronic/thermal energies (including ``After PCM``, ``CIS/TDA``, ``TD-HF/TD-DFT``, and ``ThermoInterface`` recalculation), computes reorganization energies (:math:`\lambda_D`, :math:`\lambda_A`, :math:`\lambda`), driving force (:math:`\Delta G`), and symmetric/asymmetric activation barriers
    - ``marcus_io.h/.cpp``: Manages ``<project>_step_1/`` and ``<project>_step_2/`` directories, checkpoint/input manifests, and formatted barrier reports
    - ``marcus_auto.h/.cpp``: Automatic workflow (``run_automatic``) executing Step 1 and Step 2 Gaussian jobs sequentially inside a cluster allocation

**Universal File I/O Submodule (utilities/file_io.h/.cpp)**
    - Shared zero-overhead file reading and streaming primitives used by ``qc_extractor``, ``coord_extractor``, ``high_level_energy``, and ``job_checker``
    - Reuses ``thread_local`` 128 KB buffers and compiles callbacks inline with zero ``std::function`` overhead
    - Recommended API selection for new modules:

      .. list-table::
         :header-rows: 1
         :widths: 45 55

         * - Use Case
           - Recommended ``Utils::`` API
         * - Last *N* lines (status, error, termination)
           - ``Utils::read_tail_lines`` / ``Utils::read_tail_from_stream``
         * - Full-log single-pass line extraction (energies, thermo)
           - ``Utils::stream_lines_forward``
         * - Latest block near EOF (geometries, final frequencies)
           - ``Utils::stream_line_chunks_backward``
         * - Boolean substring presence anywhere in file
           - ``Utils::file_contains_pattern_backward``
         * - Small file loaded completely (``.xyz``, ``.inp``, config)
           - ``Utils::read_file_unified(..., FileReadMode::FULL)``

Key Design Principles
---------------------

**Modularity**
   - Each module has a single responsibility
   - Clear interfaces between components
   - Easy to test and maintain

**Performance**
   - Multi-threaded processing
   - Memory-efficient algorithms
   - Cluster-aware resource management

**Safety**
   - Comprehensive error handling
   - Resource cleanup on failures
   - Graceful shutdown handling

**Usability**
   - Intuitive command-line interface
   - Extensive help system
   - Configuration file support

Development Setup
=================

Prerequisites
-------------

**Required Tools:**

- **C++ Compiler**: GCC 10+, Intel oneAPI, or Clang 10+
- **Build System**: Make (included with most Linux distributions)
- **Documentation**: Sphinx (for building documentation)
- **Git**: Version control system

**Optional Tools:**

- **CMake**: Alternative build system
- **Doxygen**: API documentation generation
- **Valgrind**: Memory debugging
- **Clang-Tidy**: Code analysis

Getting the Source Code
-----------------------

.. code-block:: bash

   # Clone the repository
   git clone https://github.com/lenhanpham/ComChemKit.git
   cd ComChemKit

   # Create a development branch
   git checkout -b feature/your-feature-name

Building for Development
------------------------

**Debug Build:**

.. code-block:: bash

   # Build with debug symbols and safety checks
   make debug

   # Or with CMake
   mkdir build && cd build
   cmake -DCMAKE_BUILD_TYPE=Debug ..
   make

**Release Build:**

.. code-block:: bash

   # Optimized release build
   make release

   # Or with CMake
   mkdir build && cd build
   cmake -DCMAKE_BUILD_TYPE=Release ..
   make

**Development Build with All Features:**

.. code-block:: bash

   # Full development build
   make -j $(nproc)

Testing
-------

**Running Tests (CMake / CTest):**

.. code-block:: bash

   # Configure and build Release binary
   cmake -B build -DCMAKE_BUILD_TYPE=Release
   cmake --build build -j $(nproc)

   # Run registered CTest integration suites (marcus_report, marcus_auto, high_level)
   ctest --test-dir build --output-on-failure

   # Run an individual Python test suite directly
   CCK_BINARY=build/bin/cck python3 tests/high_level/test_high_level.py -v
   CCK_BINARY=build/bin/cck python3 tests/marcus/test_report.py -v

**AddressSanitizer & Make Quick Test:**

.. code-block:: bash

   # Build with AddressSanitizer via CMake
   cmake -B build-asan -DCMAKE_BUILD_TYPE=Debug -DENABLE_ASAN=ON
   cmake --build build-asan -j $(nproc)
   CCK_BINARY=build-asan/bin/cck python3 tests/high_level/test_high_level.py -v

   # Or use Makefile targets
   make debug
   make test

Code Quality Tools
------------------

**Static Analysis:**

.. code-block:: bash

   # Run clang-tidy
   clang-tidy src/commands/*.cpp -- -std=c++17 -Isrc

   # Run cppcheck
   cppcheck --enable=all --std=c++17 src/

**Code Formatting:**

.. code-block:: bash

   # Format code with clang-format
   find src/ -name "*.cpp" -o -name "*.h" | xargs clang-format -i

   # Check formatting
   find src/ -name "*.cpp" -o -name "*.h" | xargs clang-format --dry-run -Werror

Documentation
-------------

**Building Documentation:**

.. code-block:: bash

   # Install Sphinx
   pip install sphinx sphinx-rtd-theme

   # Build HTML documentation
   cd docs
   make html

   # View documentation
   firefox _build/html/index.html

**API Documentation:**

.. code-block:: bash

   # Generate Doxygen documentation
   doxygen Doxyfile

   # View API docs
   firefox doxygen/html/index.html

Coding Standards
================

Code Style
----------

**Naming Conventions:**

.. code-block:: cpp

   // Classes and structs
   class CommandParser;
   struct CommandContext;

   // Functions and methods
   void parse_command_line(int argc, char* argv[]);
   CommandContext create_context();

   // Variables
   int thread_count;
   std::string output_file;

   // Constants
   const int DEFAULT_THREAD_COUNT = 4;
   const std::string CONFIG_FILE_NAME = ".ComChemKit.conf";

   // Member variables (with m_ prefix)
   class MyClass {
   private:
       int m_thread_count;
       std::string m_config_file;
   };

**File Organization:**

- **Headers (.h)**: Class declarations, function prototypes, constants
- **Implementations (.cpp)**: Function definitions, implementation details
- **One class per file** when possible
- **Related functionality grouped** in modules

Documentation Standards
-----------------------

**Doxygen Comments:**

.. code-block:: cpp

   /**
    * @brief Brief description of the function/class
    *
    * Detailed description explaining what the function does,
    * its parameters, return values, and any important notes.
    *
    * @param param1 Description of first parameter
    * @param param2 Description of second parameter
    * @return Description of return value
    *
    * @section Usage Example
    * @code
    * // Example usage
    * int result = my_function(param1, param2);
    * @endcode
    *
    * @note Important notes about usage or limitations
    * @warning Warnings about potential issues
    * @see Related functions or classes
    */
   int my_function(int param1, const std::string& param2);

**Inline Comments:**

.. code-block:: cpp

   // Use comments for complex logic
   if (condition) {
       // Explain why this condition is important
       do_something();
   }

   // Use TODO comments for future improvements
   // TODO: Optimize this loop for better performance

Error Handling
--------------

**Exception Safety:**

.. code-block:: cpp

   try {
       // Operation that might fail
       process_files(file_list);
   } catch (const std::invalid_argument& e) {
       // Handle invalid arguments
       std::cerr << "Invalid argument: " << e.what() << std::endl;
       return 1;
   } catch (const std::runtime_error& e) {
       // Handle runtime errors
       std::cerr << "Runtime error: " << e.what() << std::endl;
       return 2;
   } catch (const std::exception& e) {
       // Handle all other exceptions
       std::cerr << "Unexpected error: " << e.what() << std::endl;
       return 3;
   }

**Return Codes:**

.. code-block:: cpp

   /**
    * @return 0 on success
    * @return 1 on general error
    * @return 2 on invalid arguments
    * @return 3 on resource unavailable
    * @return 4 on operation interrupted
    */
   int process_data(const std::string& input_file);

Memory Management
-----------------

**RAII Pattern:**

.. code-block:: cpp

   class FileProcessor {
   public:
       FileProcessor(const std::string& filename)
           : m_file(filename) {
           if (!m_file.is_open()) {
               throw std::runtime_error("Failed to open file");
           }
       }

       ~FileProcessor() {
           // Automatic cleanup
           if (m_file.is_open()) {
               m_file.close();
           }
       }

   private:
       std::ifstream m_file;
   };

**Smart Pointers:**

.. code-block:: cpp

   // Use unique_ptr for exclusive ownership
   std::unique_ptr<CommandContext> context = std::make_unique<CommandContext>();

   // Use shared_ptr for shared ownership
   std::shared_ptr<ConfigManager> config = std::make_shared<ConfigManager>();

Thread Safety
-------------

**Thread-Safe Classes:**

.. code-block:: cpp

   class ThreadSafeCounter {
   public:
       void increment() {
           std::lock_guard<std::mutex> lock(m_mutex);
           ++m_count;
       }

       int get_count() const {
           std::lock_guard<std::mutex> lock(m_mutex);
           return m_count;
       }

   private:
       mutable std::mutex m_mutex;
       int m_count{0};
   };

**Threading Guidelines:**

- Document thread safety guarantees
- Use appropriate synchronization primitives
- Avoid global mutable state
- Test concurrent access patterns

Contributing
============

Development Workflow
--------------------

**1. Choose an Issue:**

.. code-block:: bash

   # Check available issues
   # Visit: https://github.com/lenhanpham/ComChemKit

**2. Create a Branch:**

.. code-block:: bash

   # Create and switch to feature branch
   git checkout -b feature/descriptive-name

   # Or for bug fixes
   git checkout -b bugfix/issue-number-description

**3. Make Changes:**

.. code-block:: bash

   # Make your changes following coding standards
   # Add tests for new functionality
   # Update documentation as needed

**4. Test Your Changes:**

.. code-block:: bash

   # Build and test
   make debug
   make test

   # Run code quality checks
   make lint

**5. Commit Your Changes:**

.. code-block:: bash

   # Stage your changes
   git add .

   # Commit with descriptive message
   git commit -m "feat: add new feature description

   - What was changed
   - Why it was changed
   - How it was tested"

**6. Push and Create Pull Request:**

.. code-block:: bash

   # Push your branch
   git push origin feature/your-feature-name

   # Create pull request on GitHub

Pull Request Guidelines
-----------------------

**PR Title Format:**

.. code-block::

   type(scope): description

   Types: feat, fix, docs, style, refactor, test, chore

**PR Description Template:**

.. code-block::

   ## Description
   Brief description of the changes

   ## Type of Change
   - [ ] Bug fix
   - [ ] New feature
   - [ ] Breaking change
   - [ ] Documentation update

   ## Testing
   - [ ] Unit tests added/updated
   - [ ] Integration tests added/updated
   - [ ] Manual testing performed

   ## Checklist
   - [ ] Code follows style guidelines
   - [ ] Documentation updated
   - [ ] Tests pass
   - [ ] No breaking changes

Code Review Process
-------------------

**Review Checklist:**

- [ ] Code follows established patterns
- [ ] Appropriate error handling
- [ ] Thread safety considerations
- [ ] Performance implications
- [ ] Documentation updated
- [ ] Tests included
- [ ] No security vulnerabilities

**Review Comments:**

- Be constructive and specific
- Suggest improvements, don't just point out problems
- Reference coding standards when applicable
- Acknowledge good practices

Testing Guidelines
==================

Unit Testing
------------

**Test Structure:**

.. code-block:: cpp

   #include <gtest/gtest.h>
   #include "commands/command_system.h"

   class CommandParserTest : public ::testing::Test {
   protected:
       void SetUp() override {
           // Setup code
       }

       void TearDown() override {
           // Cleanup code
       }
   };

   TEST_F(CommandParserTest, ParseExtractCommand) {
       // Test extract command parsing
       char* argv[] = {"cck", "extract", "-t", "300"};
       CommandContext context = CommandParser::parse(4, argv);

       EXPECT_EQ(context.command, CommandType::EXTRACT);
       EXPECT_EQ(context.temp, 300.0);
   }

**Running Tests:**

.. code-block:: bash

   # Run all tests
   make test

   # Run specific test
   ./test_runner --gtest_filter=CommandParserTest.ParseExtractCommand

   # Run with coverage
   make coverage

Integration Testing
-------------------

**End-to-End Tests:**

.. code-block:: bash

   # Test complete workflows
   ./test_integration.sh

   # Test with sample data
   ./cck -f test_data/ --output test_results/

Performance Testing
-------------------

**Benchmarking:**

.. code-block:: bash

   # Run performance benchmarks
   make benchmark

   # Profile application
   valgrind --tool=callgrind ./cck [args]

   # Memory profiling
   valgrind --tool=massif ./cck [args]

Continuous Integration
======================

CI/CD Pipeline
--------------

**Automated Testing:**

- **Build**: Compile on multiple platforms (Linux, Windows)
- **Test**: Run unit and integration tests
- **Lint**: Code quality checks
- **Docs**: Build documentation
- **Release**: Automated releases

**GitHub Actions Workflow:**

.. code-block:: yaml

   name: CI
   on: [push, pull_request]
   jobs:
     build:
       runs-on: ubuntu-latest
       steps:
         - uses: actions/checkout@v2
         - name: Build
           run: make -j 4
         - name: Test
           run: make test
         - name: Lint
           run: make lint

Release Process
===============

Version Numbering
-----------------

**Semantic Versioning:**

.. code-block::

   MAJOR.MINOR.PATCH

   - MAJOR: Breaking changes
   - MINOR: New features (backward compatible)
   - PATCH: Bug fixes (backward compatible)

**Release Checklist:**

- [ ] Update version in version.h
- [ ] Update CHANGELOG.md
- [ ] Update documentation
- [ ] Create release branch
- [ ] Run full test suite
- [ ] Create GitHub release
- [ ] Update package repositories

**Release Commands:**

.. code-block:: bash

   # Create release branch
   git checkout -b release/v1.2.3

   # Update version
   echo "1.2.3" > VERSION

   # Commit and tag
   git add VERSION
   git commit -m "Release v1.2.3"
   git tag -a v1.2.3 -m "Release v1.2.3"

   # Push release
   git push origin release/v1.2.3
   git push origin v1.2.3

Support and Communication
=========================

**Communication Channels:**

- **GitHub Issues**: Bug reports and feature requests
- **GitHub Discussions**: General questions and discussions
- **Pull Request Comments**: Code review discussions

**Getting Help:**

- Check existing issues and documentation first
- Use descriptive titles for issues
- Provide minimal reproducible examples
- Include system information and versions

**Community Guidelines:**

- Be respectful and constructive
- Help newcomers learn and contribute
- Follow the code of conduct
- Acknowledge contributions from others

This developer guide provides comprehensive information for contributing to the ComChemKit project. Following these guidelines ensures high-quality, maintainable code that benefits the entire community.