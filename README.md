# pdfblur

Small CLI tool to blur PDF pages by rasterizing them with ImageMagick, applying a Gaussian blur in C, then exporting back to PDF.

Current backend: `pdfblur.c`

## Why

Use `pdfblur` when you need to visually blur one page or an entire PDF and export the result back as a PDF from a simple command-line tool.

## Features

- Blur entire PDF or single page
- Preserve page orientation
- Preserve cropped page size when PDF uses `CropBox`
- Support multi-page PDFs
- Optional PNG export alongside PDF
- Support mixed CLI styles:
  - positional `dpi` / `blur_radius`
  - flags `--dpi` / `--blur`
- Optional debug output with `--debug`

## Requirements

- C compiler (`cc`)
- ImageMagick
  - `magick` preferred
  - `convert` and `identify` supported as fallback
- Ghostscript or another ImageMagick PDF delegate, depending on your platform/package
- POSIX-like shell environment (`sh`, `rm`, `/tmp`)

## Install ImageMagick


Ubuntu / Debian:

```sh
sudo apt update
sudo apt install build-essential imagemagick ghostscript
```

Raspberry Pi OS:

```sh
sudo apt update
sudo apt install build-essential imagemagick ghostscript
```

Fedora:

```sh
sudo dnf install ImageMagick ghostscript
```

Arch Linux:

```sh
sudo pacman -S imagemagick ghostscript
```

macOS with Homebrew:

```sh
brew install imagemagick ghostscript
```

## Build

```sh
make
```

Install to `/usr/local/bin`:

```sh
make install
```

Remove binary:

```sh
make uninstall
```

## Usage

```sh
./pdfblur [options] input.pdf output.pdf [dpi] [blur_radius]
```

### Options

- `-h`, `--help` Show help
- `-v`, `--version` Show version
- `--page N` Blur only page `N` of input PDF, with `1` as first page
- `--dpi N` Rasterize at `N` DPI
- `--blur N` Apply blur radius `N` from `0` to `512`
- `--png PATH` Export blurred PNG too
- `--debug` Print debug diagnostics and shell commands

## Examples

Blur whole PDF with defaults:

```sh
./pdfblur input.pdf output.pdf
```

Defaults: all pages, PDF output only, `--dpi 150`, `--blur 8`.

Blur whole PDF with explicit flags:

```sh
./pdfblur input.pdf output.pdf --dpi 300 --blur 12
```

Blur only page 2:

```sh
./pdfblur input.pdf output.pdf --page 2 --dpi 150 --blur 8
```

Blur one page and export PNG too:

```sh
./pdfblur input.pdf output.pdf --page 2 --png blurred.png --dpi 150 --blur 8
```

Legacy positional style:

```sh
./pdfblur input.pdf output.pdf 150 8
```

Mix positional and flags:

```sh
./pdfblur input.pdf output.pdf 150 8 --page 3 --dpi 200 --blur 10
```

If both positional values and flags are given, `--dpi` and `--blur` win.

Debug run:

```sh
./pdfblur --debug input.pdf output.pdf --page 1 --dpi 150 --blur 8
```

Show version:

```sh
./pdfblur --version
```

## PNG Export

- `--png output.png` with a single page writes exactly `output.png`
- `--png output.png` with multiple pages writes numbered files like `output-001.png`, `output-002.png`, ...
- PDF output is written before optional PNG export, so a PNG export failure does not prevent PDF creation

## Normal Output

Default run prints:

```text
Rasterizing at 150 DPI...
Blurring 1 page(s) with radius 8...
Done: output.pdf
```

`--debug` adds extra diagnostics to stderr.

## Quality And Performance

- `72 DPI` good for fast previews and lightweight output
- `150 DPI` good default for general use
- `300 DPI` better for print-quality output

Please note:
- higher DPI increases RAM usage, temp disk usage, runtime, and output size
- higher blur radius increases processing time

## Error Behavior

Common failures:

- invalid `--dpi`, `--blur`, or `--page` values exit with an error
- unknown options exit with an error
- `--page` outside document page range exits with an error
- missing ImageMagick prints a clear install message
- unreadable or invalid PDFs fail during page counting or rasterization
- ImageMagick PDF delegate or policy problems fail during page counting or rasterization

Examples:

```text
ImageMagick is not installed. Install `magick` or both `convert` and `identify`, then try again.
```

```text
--page 99 out of range (PDF has 11 page(s))
```

## How It Works

1. Count pages in input PDF
2. Rasterize each page with ImageMagick
3. Apply Gaussian blur in C on raster data
4. Rebuild output PDF from blurred pages

## Notes

- Page numbering for `--page` is 1-based
- `--blur 0` is allowed and disables blur
- `--blur` must be between `0` and `512`
- `--dpi` must be greater than `0`
- Tool rasterizes PDF pages, so output is image-based PDF, not vector PDF
- PNG export uses the same blurred raster pages used for PDF output
- Quality and output size depend on chosen DPI

## Limitations

- This implementation is raster-based, so vector text and shapes are not preserved as vectors
- Very large PDFs or high DPI values can use significant memory and temporary disk space
- Output PDF compression and color handling depend on ImageMagick

## Issues

If you find a bug, unexpected output, or a PDF that fails to process correctly, open a GitHub issue and include:

- your command line
- your platform and ImageMagick version
- whether the problem happens with `--debug`
- ideally, a sample PDF if it can be shared

## Contributing

Small fixes, bug reports, repro cases, and portability improvements are welcome. If you send a patch or pull request, try to keep changes focused and include a short explanation of what was tested.
