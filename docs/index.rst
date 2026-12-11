.. ComChemKit documentation master file, created by
    sphinx-quickstart on Thu Sep 05 12:00:00 2025.
    You can adapt this file completely to your liking, but it should at least
    contain the root `toctree` directive.

ComChemKit User Manual
======================

**ComChemKit** is a high-performance, cluster-safe program designed to extract data from computational chemistry outputs and to create inputs. It runs in parallel with comprehensive safety features to prevent system overload and ensure stable operation in shared computing environments.

.. image:: _static/im.jpg
    :alt: ComChemKit Results
    :align: center
    :scale: 75%

Overview
--------

ComChemKit provides a comprehensive suite of tools for computational chemistry workflows:

* **Parallel Processing**: Efficiently processes multiple Gaussian output files simultaneously
* **Job Management**: Check and organize completed, failed, and problematic calculations
* **Energy Calculations**: Extract thermodynamic data and calculate high-level energies
* **Coordinate Processing**: Extract and organize molecular coordinates
* **Input Generation**: Create Gaussian input files from XYZ coordinate files
* **Imaginary Mode Displacement**: Displace geometries along imaginary normal modes (QRC) to generate reactant/product guesses from transition states
* **RMSD Calculation**: Compare molecular structures (XYZ/PDB) with optimal alignment, atom reordering, reflection search, and pairwise matrix mode
* **Marcus Theory Barrier Calculations**: Marcus barrier calculations for OSET and EnT using the four-point method, with full thermochemical parameter support
* **Input prarameters template**: Generate and reuse parameter templates for different calculation types
* **Windows interactive mode**: Windows users can use all features plus popular linux commands in the interactive mode 

Key Features
------------

 **Scientific Capabilities**
   - Extract thermodynamic properties (Gibbs free energy, enthalpy, entropy)
   - Check and organize job statuses (completed, failed, errors)
   - Calculate high-level energies combining different theory levels
   - Process coordinates and generate input files
    - Compare structures via RMSD (pairwise values and matrices)

 **Performance & Safety**
   - Multi-threaded processing with automatic resource detection
   - Cluster-aware operation (SLURM, PBS, SGE, LSF)
   - Memory management with automatic limits
   - Graceful shutdown handling

 **Workflow Integration**
   - Command-line interface with extensive options
   - Configuration file support for defaults
   - Template system for reproducible calculations
   - Interactive mode for Windows users

Getting Started
---------------

New to ComChemKit? Start here:

1. :doc:`installation` - Install the software on your system
2. :doc:`usage` - Learn how to use all features with examples
3. :doc:`api` - Technical API documentation

Quick Start
-----------

.. code-block:: bash

   # Basic usage - extract data from all .log files
   cck

   # Check job status and organize files
   cck done     # Move completed jobs
   cck errors   # Move failed jobs

   # Generate input files from XYZ coordinates
   cck ci --calc-type opt_freq

Contents
--------

.. toctree::
   :maxdepth: 2
   :caption: User Guide:

   installation
   usage

.. toctree::
   :maxdepth: 2
   :caption: Developer Guide:

   developer

.. toctree::
   :maxdepth: 2
   :caption: API Reference:

   api/api

Indices and Tables
==================

* :ref:`genindex`
* :ref:`modindex`
* :ref:`search`

Support & Contributing
======================

For bug reports, feature requests, or safety concerns:

- - **Issues**: `GitHub Issues <https://github.com/lenhanpham/ComChemKit/issues>`_
- **Documentation**: This user manual
- **Help**: Use ``cck --help`` for command-line help

License
=======

ComChemKit is released under the MIT License. See the LICENSE file for details.

Version Information
===================

Current Version: |version_tag_bold|

- **v0.000.1**: Initial release featuring parallel data extraction, computational chemistry input generation, and thermo module for multi-program thermodynamic calculations
- **v0.000.2**: Updated version with new calculation types and improvements in create input functionality
- **v0.000.3**: Fix errors in create input functionality
- **v0.000.4**: Update concentration correction message
- **v0.000.5**: Thermal correction for high-level of theory
- **v0.000.6**: Print low-frequency vibrational treatment info in results
- **v0.000.7**: Add support for fixing PCM solvation discontinuity error
- **v0.000.8**: Support extracting coordinates with displacement of imaginary modes from geometrical optimization containing imaginary modes
- **v0.1.1**: Improved accuracy of symmetry submodule and fixed bugs in CI module
- **v0.1.2**: Meaningful modredundant parameter keywords for frozen bonds
- **v0.1.3**: New feature: calculation of RMSD to compare two geomtrical structures 
- **v0.1.4**: New feature: extract-au and tabulate energy components in au like extract (opt freq) 
- **v0.1.5**: Fixed bugs in the module rmsd  
- **v0.1.6**: Support single electron transfer and energy transfer barrier calculations using four-point methods  
- **v0.1.7**: Enchance the performance of high_level module 
- **v0.1.8**: Enchance the performance of all other modules 
.. note::
    This documentation is for ComChemKit |version_tag|. For older versions, please refer to the archived documentation.