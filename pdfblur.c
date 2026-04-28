/*
 * pdfblur.c
 * Small CLI tool that blurs PDF pages using ImageMagick for rasterization
 * and a custom Gaussian blur implementation.
 *
 * Copyright (c) 2026 Umberto Ragone <umberto@ragone.dev>
 * SPDX-License-Identifier: MIT
 */

#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <unistd.h>
#include <stdarg.h>
#include <errno.h>

#ifndef VERSION
#define VERSION "unknown"
#endif

#define TEMP_TEMPLATE "/tmp/pdfblur_XXXXXX"
#define MAX_BLUR_RADIUS 512
#define MAX_OUTPUT_PAGES 999999

static int debug_enabled = 0;

typedef struct
{
    int w, h;
    uint8_t *rgb;
} Image;

typedef struct
{
    const char *convert_cmd;
    const char *identify_cmd;
} ImageMagickTools;

static void die(const char *msg)
{
    perror(msg);
    exit(1);
}

static void *xmalloc(size_t size)
{
    void *ptr = malloc(size);
    if (!ptr)
        die("malloc");
    return ptr;
}

static char *xasprintf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int len = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (len < 0)
    {
        va_end(ap2);
        fprintf(stderr, "Formatting error\n");
        exit(1);
    }

    char *buf = xmalloc((size_t)len + 1);
    vsnprintf(buf, (size_t)len + 1, fmt, ap2);
    va_end(ap2);
    return buf;
}

static char *shell_quote(const char *s)
{
    size_t len = 2;
    for (const char *p = s; *p; p++)
        len += (*p == '\'') ? 4 : 1;

    char *quoted = xmalloc(len + 1);
    char *out = quoted;
    *out++ = '\'';

    for (const char *p = s; *p; p++)
    {
        if (*p == '\'')
        {
            memcpy(out, "'\\''", 4);
            out += 4;
        }
        else
        {
            *out++ = *p;
        }
    }

    *out++ = '\'';
    *out = '\0';
    return quoted;
}

static int parse_int_arg_range(const char *name, const char *value, int min_value, int max_value, int *out)
{
    char *end = NULL;
    errno = 0;
    long parsed = strtol(value, &end, 10);

    if (value[0] == '\0' || end == value || *end != '\0' || errno != 0)
    {
        fprintf(stderr, "%s must be an integer\n", name);
        return 0;
    }

    if (parsed < min_value || parsed > max_value)
    {
        if (max_value == INT32_MAX)
            fprintf(stderr, "%s must be >= %d\n", name, min_value);
        else
            fprintf(stderr, "%s must be between %d and %d\n", name, min_value, max_value);
        return 0;
    }

    *out = (int)parsed;
    return 1;
}

static int parse_int_arg(const char *name, const char *value, int min_value, int *out)
{
    return parse_int_arg_range(name, value, min_value, INT32_MAX, out);
}

static int image_rgb_size(int w, int h, size_t *out)
{
    size_t sw;
    size_t sh;
    size_t pixels;

    if (w <= 0 || h <= 0)
        return 0;

    sw = (size_t)w;
    sh = (size_t)h;

    if (sw > SIZE_MAX / sh)
        return 0;
    pixels = sw * sh;

    if (pixels > SIZE_MAX / 3)
        return 0;

    *out = pixels * 3;
    return 1;
}

static char *build_png_output_path(const char *png_path, int pages_to_process)
{
    if (pages_to_process == 1)
        return xasprintf("%s", png_path);

    const char *dot = strrchr(png_path, '.');
    const char *slash = strrchr(png_path, '/');
    if (dot && (!slash || dot > slash))
    {
        size_t stem_len = (size_t)(dot - png_path);
        return xasprintf("%.*s-%%03d%s", (int)stem_len, png_path, dot);
    }

    return xasprintf("%s-%%03d.png", png_path);
}

static void print_help(const char *progname)
{
    printf("Usage:\n");
    printf("  %s [options] input.pdf output.pdf [dpi] [blur_radius]\n", progname);
    printf("\n");
    printf("Options:\n");
    printf("  -h, --help     Show this help message\n");
    printf("  -v, --version  Show version\n");
    printf("  --debug        Print debug diagnostics and shell commands\n");
    printf("  --page N       Blur only page N (1-based)\n");
    printf("  --dpi N        Rasterize at N DPI\n");
    printf("  --blur N       Apply blur radius N (0-%d)\n", MAX_BLUR_RADIUS);
    printf("  --png PATH     Export blurred PNG too; multi-page writes numbered PNGs\n");
    printf("\n");
    printf("Parameter styles:\n");
    printf("  Positional DPI/blur still supported for backward compatibility.\n");
    printf("  If both positional and flag values are provided, --dpi/--blur win.\n");
    printf("\n");
    printf("Use cases:\n");
    printf("  Blur whole PDF with defaults:\n");
    printf("    %s input.pdf output.pdf\n", progname);
    printf("\n");
    printf("  Blur whole PDF with explicit flags:\n");
    printf("    %s input.pdf output.pdf --dpi 300 --blur 12\n", progname);
    printf("\n");
    printf("  Blur single page only:\n");
    printf("    %s input.pdf output.pdf --page 2 --dpi 150 --blur 8\n", progname);
    printf("\n");
    printf("  Export PDF and PNG:\n");
    printf("    %s input.pdf output.pdf --png output.png --page 1\n", progname);
    printf("\n");
    printf("  Legacy positional DPI/blur:\n");
    printf("    %s input.pdf output.pdf 150 8\n", progname);
    printf("\n");
    printf("  Debug one page run:\n");
    printf("    %s --debug input.pdf output.pdf --page 1 --dpi 150 --blur 8\n", progname);
}

static void print_version(void)
{
    printf("pdfblur %s\n", VERSION);
}

static int exec_cmd(const char *cmd)
{
    const char *quiet_suffix = " >/dev/null 2>&1";

    if (debug_enabled)
    {
        fprintf(stderr, "[debug] %s\n", cmd);
        return system(cmd);
    }

    size_t len = strlen(cmd);
    size_t quiet_len = len + strlen(quiet_suffix) + 1;
    char *quiet_cmd = xmalloc(quiet_len);

    snprintf(quiet_cmd, quiet_len, "%s%s", cmd, quiet_suffix);
    int ret = system(quiet_cmd);
    free(quiet_cmd);
    return ret;
}

static int command_exists(const char *cmd)
{
    char *quoted_cmd = shell_quote(cmd);
    char *check_cmd = xasprintf("command -v %s >/dev/null 2>&1", quoted_cmd);
    int exists = (system(check_cmd) == 0);

    free(quoted_cmd);
    free(check_cmd);
    return exists;
}

/* Detect ImageMagick command shape. IM7 uses `magick`; IM6 commonly uses
 * separate `convert` and `identify` binaries.
 */
static int get_imagemagick_tools(ImageMagickTools *tools)
{
    if (command_exists("magick"))
    {
        tools->convert_cmd = "magick";
        tools->identify_cmd = "magick identify";
        return 1;
    }

    if (command_exists("convert") && command_exists("identify"))
    {
        tools->convert_cmd = "convert";
        tools->identify_cmd = "identify";
        return 1;
    }

    return 0;
}

/* Skip whitespace and comments in PPM header */
static void ppm_skip(FILE *f)
{
    int c;
    while ((c = fgetc(f)) != EOF)
    {
        if (c == '#')
        {
            while ((c = fgetc(f)) != EOF && c != '\n')
                ;
        }
        else if (c != ' ' && c != '\n' && c != '\r' && c != '\t')
        {
            ungetc(c, f);
            break;
        }
    }
}

/* Read a single scaled sample from P3 (ASCII) or P6 (binary) */
static int read_sample(FILE *f, int binary, int maxval)
{
    int val;
    if (binary)
    {
        if (maxval <= 255)
        {
            val = fgetc(f);
            if (val == EOF)
                return -1;
        }
        else
        {
            int hi = fgetc(f);
            int lo = fgetc(f);
            if (hi == EOF || lo == EOF)
                return -1;
            val = (hi << 8) | lo;
        }
    }
    else
    {
        if (fscanf(f, "%d", &val) != 1)
            return -1;
    }
    if (val > maxval)
        val = maxval;
    /* Scale to 8-bit */
    if (maxval == 255)
        return val;
    return (int)((val * 255LL + maxval / 2) / maxval);
}

static Image *read_ppm(const char *path)
{
    FILE *f = fopen(path, "rb");
    size_t rgb_size;
    if (!f)
    {
        fprintf(stderr, "Cannot open: %s\n", path);
        return NULL;
    }

    ppm_skip(f);

    char magic[3];
    if (fscanf(f, "%2s", magic) != 1)
    {
        fprintf(stderr, "Cannot read magic from %s\n", path);
        fclose(f);
        return NULL;
    }

    int is_p6 = (strcmp(magic, "P6") == 0);
    int is_p3 = (strcmp(magic, "P3") == 0);

    if (!is_p6 && !is_p3)
    {
        fprintf(stderr, "Invalid PPM magic in %s: got %s (expected P3 or P6)\n", path, magic);
        fclose(f);
        return NULL;
    }

    int w, h, maxval;

    ppm_skip(f);
    if (fscanf(f, "%d", &w) != 1)
    {
        fprintf(stderr, "Invalid width in %s\n", path);
        fclose(f);
        return NULL;
    }

    ppm_skip(f);
    if (fscanf(f, "%d", &h) != 1)
    {
        fprintf(stderr, "Invalid height in %s\n", path);
        fclose(f);
        return NULL;
    }

    ppm_skip(f);
    if (fscanf(f, "%d", &maxval) != 1 || maxval <= 0 || maxval > 65535)
    {
        fprintf(stderr, "Invalid maxval in %s\n", path);
        fclose(f);
        return NULL;
    }

    /* Single whitespace after maxval */
    fgetc(f);

    if (debug_enabled)
    {
        fprintf(stderr, "[debug] PPM header: %s %dx%d, maxval=%d\n", magic, w, h, maxval);
    }

    if (w <= 0 || h <= 0 || w > 50000 || h > 50000 || !image_rgb_size(w, h, &rgb_size))
    {
        fprintf(stderr, "Invalid dimensions: %dx%d\n", w, h);
        fclose(f);
        return NULL;
    }

    Image *img = xmalloc(sizeof(Image));
    img->w = w;
    img->h = h;
    img->rgb = xmalloc(rgb_size);

    size_t expected = rgb_size;
    size_t got = 0;

    for (size_t i = 0; i < expected; i++)
    {
        int val = read_sample(f, is_p6, maxval);
        if (val < 0)
        {
            fprintf(stderr, "Short read: %zu/%zu bytes (feof=%d, ferror=%d)\n",
                    got, expected, feof(f), ferror(f));
            free(img->rgb);
            free(img);
            fclose(f);
            return NULL;
        }
        img->rgb[i] = (uint8_t)val;
        got++;
    }

    fclose(f);
    return img;
}

static int count_pdf_pages(const char *identify_cmd, const char *input_path)
{
    char *quoted_input = shell_quote(input_path);
    char *cmd = xasprintf("%s -ping %s 2>/dev/null",
                          identify_cmd, quoted_input);
    free(quoted_input);

    FILE *pf = popen(cmd, "r");
    free(cmd);
    if (!pf)
        return -1;

    int num_pages = 0;
    int saw_output = 0;
    int last = '\n';
    int c;
    while ((c = fgetc(pf)) != EOF)
    {
        saw_output = 1;
        if (c == '\n')
            num_pages++;
        last = c;
    }
    if (saw_output && last != '\n')
        num_pages++;

    if (pclose(pf) != 0)
        return -1;
    return num_pages;
}

static void write_ppm(const char *path, Image *img)
{
    size_t rgb_size;
    FILE *f = fopen(path, "wb");
    if (!f)
        die("fopen");
    if (!image_rgb_size(img->w, img->h, &rgb_size))
    {
        fclose(f);
        fprintf(stderr, "Invalid dimensions: %dx%d\n", img->w, img->h);
        exit(1);
    }
    fprintf(f, "P6\n%d %d\n255\n", img->w, img->h);
    if (fwrite(img->rgb, 1, rgb_size, f) != rgb_size)
    {
        fclose(f);
        die("fwrite");
    }
    fclose(f);
}

/* === GAUSSIAN BLUR (correct separable implementation) === */

static void blur_horizontal(uint8_t *src, uint8_t *dst, int w, int h, int radius)
{
    size_t rgb_size;
    if (radius <= 0)
    {
        if (!image_rgb_size(w, h, &rgb_size))
            return;
        memcpy(dst, src, rgb_size);
        return;
    }

    double sigma = radius / 3.0;
    int size = 2 * radius + 1;
    double *kernel = xmalloc((size_t)size * sizeof(double));
    double sum = 0;

    for (int i = -radius; i <= radius; i++)
    {
        kernel[i + radius] = exp(-(i * i) / (2.0 * sigma * sigma));
        sum += kernel[i + radius];
    }
    for (int i = 0; i < size; i++)
        kernel[i] /= sum;

    for (int y = 0; y < h; y++)
    {
        for (int x = 0; x < w; x++)
        {
            for (int c = 0; c < 3; c++)
            {
                double val = 0;
                for (int k = -radius; k <= radius; k++)
                {
                    int px = x + k;
                    if (px < 0)
                        px = 0;
                    if (px >= w)
                        px = w - 1;
                    val += src[((size_t)y * (size_t)w + (size_t)px) * 3 + (size_t)c] * kernel[k + radius];
                }
                dst[((size_t)y * (size_t)w + (size_t)x) * 3 + (size_t)c] = (uint8_t)fmin(val + 0.5, 255.0);
            }
        }
    }
    free(kernel);
}

static void blur_vertical(uint8_t *src, uint8_t *dst, int w, int h, int radius)
{
    size_t rgb_size;
    if (radius <= 0)
    {
        if (!image_rgb_size(w, h, &rgb_size))
            return;
        memcpy(dst, src, rgb_size);
        return;
    }

    double sigma = radius / 3.0;
    int size = 2 * radius + 1;
    double *kernel = xmalloc((size_t)size * sizeof(double));
    double sum = 0;

    for (int i = -radius; i <= radius; i++)
    {
        kernel[i + radius] = exp(-(i * i) / (2.0 * sigma * sigma));
        sum += kernel[i + radius];
    }
    for (int i = 0; i < size; i++)
        kernel[i] /= sum;

    for (int y = 0; y < h; y++)
    {
        for (int x = 0; x < w; x++)
        {
            for (int c = 0; c < 3; c++)
            {
                double val = 0;
                for (int k = -radius; k <= radius; k++)
                {
                    int py = y + k;
                    if (py < 0)
                        py = 0;
                    if (py >= h)
                        py = h - 1;
                    val += src[((size_t)py * (size_t)w + (size_t)x) * 3 + (size_t)c] * kernel[k + radius];
                }
                dst[((size_t)y * (size_t)w + (size_t)x) * 3 + (size_t)c] = (uint8_t)fmin(val + 0.5, 255.0);
            }
        }
    }
    free(kernel);
}

static void blur_image(Image *img, int radius)
{
    size_t rgb_size;
    if (radius <= 0)
        return;

    if (!image_rgb_size(img->w, img->h, &rgb_size))
    {
        fprintf(stderr, "Invalid dimensions: %dx%d\n", img->w, img->h);
        exit(1);
    }

    uint8_t *tmp = xmalloc(rgb_size);

    blur_horizontal(img->rgb, tmp, img->w, img->h, radius);
    blur_vertical(tmp, img->rgb, img->w, img->h, radius);

    free(tmp);
}

/* === MAIN === */

int main(int argc, char **argv)
{
    int selected_page = -1;
    int dpi = 150;
    int radius = 8;
    int exit_status = 1;
    int options_done = 0;
    const char *input_path = NULL;
    const char *output_path = NULL;
    const char *png_path = NULL;
    const char *dpi_arg = NULL;
    const char *radius_arg = NULL;
    ImageMagickTools tools;

    for (int argi = 1; argi < argc; argi++)
    {
        if (!options_done && strcmp(argv[argi], "--") == 0)
        {
            options_done = 1;
            continue;
        }

        if (!options_done && (strcmp(argv[argi], "-h") == 0 || strcmp(argv[argi], "--help") == 0))
        {
            print_help(argv[0]);
            return 0;
        }

        if (!options_done && (strcmp(argv[argi], "-v") == 0 || strcmp(argv[argi], "--version") == 0))
        {
            print_version();
            return 0;
        }

        if (!options_done && strcmp(argv[argi], "--debug") == 0)
        {
            debug_enabled = 1;
            continue;
        }

        if (!options_done && strcmp(argv[argi], "--page") == 0)
        {
            if (argi + 1 >= argc)
            {
                fprintf(stderr, "Missing value for --page\n");
                return 1;
            }

            if (!parse_int_arg("--page", argv[argi + 1], 1, &selected_page))
                return 1;

            argi++;
            continue;
        }

        if (!options_done && strcmp(argv[argi], "--dpi") == 0)
        {
            if (argi + 1 >= argc)
            {
                fprintf(stderr, "Missing value for --dpi\n");
                return 1;
            }

            if (!parse_int_arg("--dpi", argv[argi + 1], 1, &dpi))
                return 1;
            argi++;
            continue;
        }

        if (!options_done && strcmp(argv[argi], "--blur") == 0)
        {
            if (argi + 1 >= argc)
            {
                fprintf(stderr, "Missing value for --blur\n");
                return 1;
            }

            if (!parse_int_arg_range("--blur", argv[argi + 1], 0, MAX_BLUR_RADIUS, &radius))
                return 1;
            argi++;
            continue;
        }

        if (!options_done && strcmp(argv[argi], "--png") == 0)
        {
            if (argi + 1 >= argc)
            {
                fprintf(stderr, "Missing value for --png\n");
                return 1;
            }

            png_path = argv[argi + 1];
            argi++;
            continue;
        }

        if (!options_done && argv[argi][0] == '-')
        {
            fprintf(stderr, "Unexpected option: %s\n", argv[argi]);
            return 1;
        }

        if (!input_path)
        {
            input_path = argv[argi];
            continue;
        }

        if (!output_path)
        {
            output_path = argv[argi];
            continue;
        }

        if (!dpi_arg)
        {
            dpi_arg = argv[argi];
            continue;
        }

        if (!radius_arg)
        {
            radius_arg = argv[argi];
            continue;
        }

        fprintf(stderr, "Unexpected argument: %s\n", argv[argi]);
        return 1;
    }

    if (!input_path || !output_path)
    {
        fprintf(stderr, "Usage: %s [--debug] [--page N] input.pdf output.pdf [dpi] [blur_radius]\n", argv[0]);
        return 1;
    }

    if (dpi_arg && !parse_int_arg("dpi", dpi_arg, 1, &dpi))
        return 1;
    if (radius_arg && !parse_int_arg_range("blur_radius", radius_arg, 0, MAX_BLUR_RADIUS, &radius))
        return 1;

    int second_options_done = 0;
    for (int argi = 1; argi < argc; argi++)
    {
        if (strcmp(argv[argi], "--") == 0)
        {
            second_options_done = 1;
            continue;
        }
        if (second_options_done)
            continue;

        if (strcmp(argv[argi], "--dpi") == 0 && argi + 1 < argc &&
            !parse_int_arg("--dpi", argv[argi + 1], 1, &dpi))
            return 1;
        if (strcmp(argv[argi], "--blur") == 0 && argi + 1 < argc &&
            !parse_int_arg_range("--blur", argv[argi + 1], 0, MAX_BLUR_RADIUS, &radius))
            return 1;
    }

    if (!get_imagemagick_tools(&tools))
    {
        fprintf(stderr, "ImageMagick is not installed. Install `magick` or both `convert` and `identify`, then try again.\n");
        return 1;
    }

    if (debug_enabled)
    {
        fprintf(stderr, "[debug] Using ImageMagick convert command: %s\n", tools.convert_cmd);
        fprintf(stderr, "[debug] Using ImageMagick identify command: %s\n", tools.identify_cmd);
    }

    char tmpdir[256];
    strcpy(tmpdir, TEMP_TEMPLATE);
    if (!mkdtemp(tmpdir))
        die("mkdtemp failed");
    if (debug_enabled)
    {
        fprintf(stderr, "[debug] Temp dir: %s\n", tmpdir);
    }

    char *quoted_output = shell_quote(output_path);
    char *quoted_tmpdir = shell_quote(tmpdir);
    int num_pages = count_pdf_pages(tools.identify_cmd, input_path);

    if (num_pages < 1)
    {
        fprintf(stderr, "Could not determine PDF page count\n");
        goto cleanup;
    }

    if (selected_page > num_pages)
    {
        fprintf(stderr, "--page %d out of range (PDF has %d page(s))\n", selected_page, num_pages);
        goto cleanup;
    }

    int first_page = 0;
    int pages_to_process = num_pages;

    if (selected_page > 0)
    {
        first_page = selected_page - 1;
        pages_to_process = 1;
    }

    if (pages_to_process > MAX_OUTPUT_PAGES)
    {
        fprintf(stderr, "PDF has too many pages to process at once (max %d)\n", MAX_OUTPUT_PAGES);
        goto cleanup;
    }

    if (debug_enabled)
    {
        fprintf(stderr, "[debug] Detected %d page(s)\n", num_pages);
        if (selected_page > 0)
        {
            fprintf(stderr, "[debug] Processing page %d only\n", selected_page);
        }
    }

    /* Step 1: Convert PDF pages to PPM
     * -density BEFORE input to set rasterization resolution
     * -define pdf:use-cropbox=true to rasterize visible page box, not full media box
     * -auto-orient +repage AFTER input to handle rotation metadata
     * -flatten to remove layers/alpha
     */
    printf("Rasterizing at %d DPI...\n", dpi);
    fflush(stdout);

    for (int i = 0; i < pages_to_process; i++)
    {
        int source_page = first_page + i;
        char *page_spec = xasprintf("%s[%d]", input_path, source_page);
        char *quoted_page_spec = shell_quote(page_spec);
        char *cmd = xasprintf(
            "%s -density %d -define pdf:use-cropbox=true %s -auto-orient +repage -flatten -compress none %s/page_%06d.ppm 2>&1",
            tools.convert_cmd, dpi, quoted_page_spec, quoted_tmpdir, i);

        int ret = exec_cmd(cmd);
        free(cmd);

        if (ret != 0)
        {
            /* Fallback for older ImageMagick without -auto-orient */
            cmd = xasprintf(
                "%s -density %d -define pdf:use-cropbox=true %s +repage -flatten -compress none %s/page_%06d.ppm 2>&1",
                tools.convert_cmd, dpi, quoted_page_spec, quoted_tmpdir, i);
            ret = exec_cmd(cmd);
            free(cmd);
        }
        free(page_spec);
        free(quoted_page_spec);

        if (ret != 0)
        {
            fprintf(stderr, "Rasterization failed on page %d\n", source_page + 1);
            goto cleanup;
        }
    }

    if (debug_enabled)
    {
        char *cmd = xasprintf("ls -la %s/", quoted_tmpdir);
        exec_cmd(cmd);
        free(cmd);

        cmd = xasprintf("head -c 40 %s/page_000000.ppm | xxd | head -3", quoted_tmpdir);
        exec_cmd(cmd);
        free(cmd);
    }

    printf("Blurring %d page(s) with radius %d...\n", pages_to_process, radius);
    fflush(stdout);

    /* Step 2: Blur each page */
    int blurred_count = 0;
    for (int i = 0; i < pages_to_process; i++)
    {
        char *inpath = xasprintf("%s/page_%06d.ppm", tmpdir, i);
        char *outpath = xasprintf("%s/blur_%06d.ppm", tmpdir, i);

        Image *img = read_ppm(inpath);
        if (!img)
        {
            fprintf(stderr, "Could not read rasterized page %d\n", first_page + i + 1);
            free(inpath);
            free(outpath);
            goto cleanup;
        }

        if (debug_enabled)
        {
            fprintf(stderr, "[debug] Page %d: %dx%d\n", i + 1, img->w, img->h);
        }
        blur_image(img, radius);
        write_ppm(outpath, img);
        blurred_count++;

        free(img->rgb);
        free(img);
        free(inpath);
        free(outpath);
    }

    if (blurred_count != pages_to_process)
    {
        fprintf(stderr, "Only %d of %d page(s) were successfully blurred\n", blurred_count, pages_to_process);
        goto cleanup;
    }

    /* Step 3: Convert back to PDF */
    char *cmd = xasprintf(
        "%s %s/blur_*.ppm -set units PixelsPerInch -density %d -compress zip %s",
        tools.convert_cmd, quoted_tmpdir, dpi, quoted_output);
    if (exec_cmd(cmd) != 0)
    {
        free(cmd);
        fprintf(stderr, "Failed to create output PDF\n");
        goto cleanup;
    }
    free(cmd);

    if (png_path)
    {
        char *png_output = build_png_output_path(png_path, pages_to_process);
        char *quoted_png_output = shell_quote(png_output);
        char *png_cmd = xasprintf(
            "%s %s/blur_*.ppm -scene 1 %s",
            tools.convert_cmd, quoted_tmpdir, quoted_png_output);
        if (exec_cmd(png_cmd) != 0)
        {
            free(png_cmd);
            free(quoted_png_output);
            free(png_output);
            fprintf(stderr, "Failed to create PNG output (PDF output was created: %s)\n", output_path);
            goto cleanup;
        }
        free(png_cmd);
        free(quoted_png_output);
        free(png_output);
    }

    printf("Done: %s\n", output_path);
    fflush(stdout);
    exit_status = 0;

cleanup:
{
    char *cleanup_cmd = xasprintf("rm -rf %s", quoted_tmpdir);
    exec_cmd(cleanup_cmd);
    free(cleanup_cmd);
    free(quoted_output);
    free(quoted_tmpdir);
    return exit_status;
}
}
