# HDCBCT

Windows desktop application for detector acquisition, X-ray source control, and motion control.

## Repository scope

This repository contains the application source, Visual Studio project files, selected project Markdown records, and calibration workflow/analysis scripts. It excludes acquired and reconstructed image data, active calibration-template payloads, runtime logs, vendor SDK files and licenses, generated builds, and the separate demo application.

Selected text configuration files under `workdir` are retained as project inputs. The machine-specific `workdir/config.ini`, which contains local device identifiers and network endpoints, remains local and is ignored.

## Build dependencies

The current Visual Studio project targets x64 and depends on locally installed components that are not included here:

- Visual Studio 2019 / MSVC v142
- Qt 5.15.2 for MSVC 2019 x64, including Qt SerialPort
- ITK 5.3 and the configured RTK libraries
- CUDA 11.5
- The licensed iRay Mammo SDK and ZMotion SDK, including their headers, import libraries, and runtime files

The checked-in project settings still contain paths from the original development machine. Configure those paths and provision vendor dependencies locally before building. Do not commit SDK licenses, device configuration, calibration files, logs, or acquired image data.

Hardware operation must follow the detector and X-ray source vendor procedures and the site's approved safety controls.
