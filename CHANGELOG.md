# Changelog

## 0.2.0

### Changed
- Fixed exit codes: failures now return non-zero.
- Fixed ImageMagick fallback on Linux and macOS.
- `--png` no longer blocks PDF output if PNG export fails.
- Unknown flags now error out cleanly.
- `--blur` now capped at `512` to avoid overflow and runaway kernel sizes.
- Multi-page output naming is stable for large page counts.
- Page-count and PPM read path is hardened against short reads and invalid data.
- Output and error text is clearer.

### Fixed
- Missing POSIX prototypes on stricter C toolchains.
- Build warnings and errors on Linux and Raspberry Pi OS.
- Silent page drops on raster read failure.
- Incorrect `convert identify` fallback path.

### Docs
- README now lists Raspberry Pi OS and Linux dependencies.
- README now matches actual error behavior and fallback requirements.

## 0.1.0

- Initial release.
