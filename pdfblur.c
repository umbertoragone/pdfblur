/*
 * pdfblur.c
 * Small CLI tool that blurs PDF pages using ImageMagick for rasterization
 * and a custom Gaussian blur implementation.
 *
 * Copyright (c) 2026 Umberto Ragone <umberto@ragone.dev>
 * SPDX-License-Identifier: MIT
 */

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

static int debug_enabled = 0;

typedef struct
{
    int w, h;
    uint8_t *rgb;
} Image;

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

static int parse_int_arg(const char *name, const char *value, int min_value, int *out)
{
    char *end = NULL;
    errno = 0;
    long parsed = strtol(value, &end, 10);

    if (value[0] == '\0' || end == value || *end != '\0' || errno != 0)
    {
        fprintf(stderr, "%s must be an integer\n", name);
        return 0;
    }

    if (parsed < min_value || parsed > INT32_MAX)
    {
        fprintf(stderr, "%s must be >= %d\n", name, min_value);
        return 0;
    }

    *out = (int)parsed;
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
    printf("  --blur N       Apply blur radius N\n");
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

/* Detect ImageMagick version */
static const char *get_magick_cmd(void)
{
    if (system("which magick >/dev/null 2>&1") == 0)
    {
        return "magick";
    }

    if (system("which convert >/dev/null 2>&1") == 0)
    {
        return "convert";
    }

    return NULL;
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
        }
        else
        {
            int hi = fgetc(f);
            int lo = fgetc(f);
            val = (hi << 8) | lo;
        }
    }
    else
    {
        if (fscanf(f, "%d", &val) != 1)
            return -1;
    }
    if (val < 0)
        val = 0;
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
    if (fscanf(f, "%d", &maxval) != 1 || maxval <= 0)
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

    if (w <= 0 || h <= 0 || w > 50000 || h > 50000)
    {
        fprintf(stderr, "Invalid dimensions: %dx%d\n", w, h);
        fclose(f);
        return NULL;
    }

    Image *img = xmalloc(sizeof(Image));
    img->w = w;
    img->h = h;
    img->rgb = xmalloc((size_t)w * h * 3);

    size_t expected = (size_t)w * h * 3;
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

static int count_pdf_pages(const char *magick, const char *input_path)
{
    char *quoted_input = shell_quote(input_path);
    char *cmd = xasprintf("%s identify -ping %s 2>/dev/null | wc -l",
                          magick, quoted_input);
    free(quoted_input);

    FILE *pf = popen(cmd, "r");
    free(cmd);
    if (!pf)
        return -1;

    int num_pages = -1;
    if (fscanf(pf, "%d", &num_pages) != 1)
        num_pages = -1;

    pclose(pf);
    return num_pages;
}

static void write_ppm(const char *path, Image *img)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        die("fopen");
    fprintf(f, "P6\n%d %d\n255\n", img->w, img->h);
    fwrite(img->rgb, 1, (size_t)img->w * img->h * 3, f);
    fclose(f);
}

/* === GAUSSIAN BLUR (correct separable implementation) === */

static void blur_horizontal(uint8_t *src, uint8_t *dst, int w, int h, int radius)
{
    if (radius <= 0)
    {
        memcpy(dst, src, (size_t)w * h * 3);
        return;
    }

    double sigma = radius / 3.0;
    int size = 2 * radius + 1;
    double *kernel = xmalloc(size * sizeof(double));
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
                    val += src[(y * w + px) * 3 + c] * kernel[k + radius];
                }
                dst[(y * w + x) * 3 + c] = (uint8_t)fmin(val + 0.5, 255.0);
            }
        }
    }
    free(kernel);
}

static void blur_vertical(uint8_t *src, uint8_t *dst, int w, int h, int radius)
{
    if (radius <= 0)
    {
        memcpy(dst, src, (size_t)w * h * 3);
        return;
    }

    double sigma = radius / 3.0;
    int size = 2 * radius + 1;
    double *kernel = xmalloc(size * sizeof(double));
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
                    val += src[(py * w + x) * 3 + c] * kernel[k + radius];
                }
                dst[(y * w + x) * 3 + c] = (uint8_t)fmin(val + 0.5, 255.0);
            }
        }
    }
    free(kernel);
}

static void blur_image(Image *img, int radius)
{
    if (radius <= 0)
        return;

    uint8_t *tmp = xmalloc((size_t)img->w * img->h * 3);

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
    const char *input_path = NULL;
    const char *output_path = NULL;
    const char *png_path = NULL;
    const char *dpi_arg = NULL;
    const char *radius_arg = NULL;

    for (int argi = 1; argi < argc; argi++)
    {
        if (strcmp(argv[argi], "-h") == 0 || strcmp(argv[argi], "--help") == 0)
        {
            print_help(argv[0]);
            return 0;
        }

        if (strcmp(argv[argi], "-v") == 0 || strcmp(argv[argi], "--version") == 0)
        {
            print_version();
            return 0;
        }

        if (strcmp(argv[argi], "--debug") == 0)
        {
            debug_enabled = 1;
            continue;
        }

        if (strcmp(argv[argi], "--page") == 0)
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

        if (strcmp(argv[argi], "--dpi") == 0)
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

        if (strcmp(argv[argi], "--blur") == 0)
        {
            if (argi + 1 >= argc)
            {
                fprintf(stderr, "Missing value for --blur\n");
                return 1;
            }

            if (!parse_int_arg("--blur", argv[argi + 1], 0, &radius))
                return 1;
            argi++;
            continue;
        }

        if (strcmp(argv[argi], "--png") == 0)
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
    if (radius_arg && !parse_int_arg("blur_radius", radius_arg, 0, &radius))
        return 1;

    for (int argi = 1; argi < argc; argi++)
    {
        if (strcmp(argv[argi], "--dpi") == 0 && argi + 1 < argc &&
            !parse_int_arg("--dpi", argv[argi + 1], 1, &dpi))
            return 1;
        if (strcmp(argv[argi], "--blur") == 0 && argi + 1 < argc &&
            !parse_int_arg("--blur", argv[argi + 1], 0, &radius))
            return 1;
    }

    const char *magick = get_magick_cmd();
    if (!magick)
    {
        fprintf(stderr, "ImageMagick is not installed. Install `magick` or `convert` and try again.\n");
        return 1;
    }

    if (debug_enabled)
    {
        fprintf(stderr, "[debug] Using ImageMagick: %s\n", magick);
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
    int num_pages = count_pdf_pages(magick, input_path);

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

    for (int i = 0; i < pages_to_process; i++)
    {
        int source_page = first_page + i;
        char *page_spec = xasprintf("%s[%d]", input_path, source_page);
        char *quoted_page_spec = shell_quote(page_spec);
        char *cmd = xasprintf(
            "%s -density %d -define pdf:use-cropbox=true %s -auto-orient +repage -flatten -compress none %s/page_%03d.ppm 2>&1",
            magick, dpi, quoted_page_spec, quoted_tmpdir, i);

        int ret = exec_cmd(cmd);
        free(cmd);

        if (ret != 0)
        {
            /* Fallback for older ImageMagick without -auto-orient */
            cmd = xasprintf(
                "%s -density %d -define pdf:use-cropbox=true %s +repage -flatten -compress none %s/page_%03d.ppm 2>&1",
                magick, dpi, quoted_page_spec, quoted_tmpdir, i);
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

        cmd = xasprintf("head -c 40 %s/page_000.ppm | xxd | head -3", quoted_tmpdir);
        exec_cmd(cmd);
        free(cmd);
    }

    printf("Blurring %d page(s) with radius %d...\n", pages_to_process, radius);

    /* Step 2: Blur each page */
    int blurred_count = 0;
    for (int i = 0; i < pages_to_process; i++)
    {
        char *inpath = xasprintf("%s/page_%03d.ppm", tmpdir, i);
        char *outpath = xasprintf("%s/blur_%03d.ppm", tmpdir, i);

        Image *img = read_ppm(inpath);
        if (!img)
        {
            fprintf(stderr, "Warning: could not read page %d\n", i + 1);
            free(inpath);
            free(outpath);
            continue;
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

    if (blurred_count == 0)
    {
        fprintf(stderr, "No pages were successfully blurred\n");
        goto cleanup;
    }

    /* Step 3: Convert back to PDF */
    if (png_path)
    {
        char *png_output = build_png_output_path(png_path, pages_to_process);
        char *quoted_png_output = shell_quote(png_output);
        char *png_cmd = xasprintf(
            "%s %s/blur_*.ppm -scene 1 %s",
            magick, quoted_tmpdir, quoted_png_output);
        if (exec_cmd(png_cmd) != 0)
        {
            free(png_cmd);
            free(quoted_png_output);
            free(png_output);
            fprintf(stderr, "Failed to create PNG output\n");
            goto cleanup;
        }
        free(png_cmd);
        free(quoted_png_output);
        free(png_output);
    }

    char *cmd = xasprintf(
        "%s %s/blur_*.ppm -set units PixelsPerInch -density %d -compress zip %s",
        magick, quoted_tmpdir, dpi, quoted_output);
    if (exec_cmd(cmd) != 0)
    {
        free(cmd);
        fprintf(stderr, "Failed to create output PDF\n");
        goto cleanup;
    }
    free(cmd);

    printf("Done: %s\n", output_path);

cleanup:
    {
        char *cleanup_cmd = xasprintf("rm -rf %s", quoted_tmpdir);
        exec_cmd(cleanup_cmd);
        free(cleanup_cmd);
        free(quoted_output);
        free(quoted_tmpdir);
        return 0;
    }
}
