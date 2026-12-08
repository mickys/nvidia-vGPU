/* SPDX-License-Identifier: MIT */
#define _XOPEN_SOURCE 700
#include <limits.h>
#include <sys/stat.h>

#include "ctest.h"
#include "test_umd_sweep_cases.h"

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))
#define COMPILER "osvgpu-shader-compiler.dll"
#define UMD "osvgpu-wddm-umd.dll"

enum { REPLAY_TIMEOUT = 120, SETUP_TIMEOUT = 180, MAX_RUNNER_WORDS = 32 };

typedef struct {
    char text[PATH_MAX];
} path;

static path build, work, compiler, tess, d3dcompiler, rgba8_4x_off_umd;
static path generate, fixtures, stage, rgba8_4x_off_stage, tessellation, logs;
static char **runner;
static size_t runner_count;

static path join(path directory, const char *name)
{
    path result;
    int length = snprintf(result.text, sizeof(result.text), "%s/%s", directory.text, name);
    CHECK(length > 0 && (size_t)length < sizeof(result.text));
    return result;
}

static int resolve(const char *name, path *result)
{
    if (realpath(name, result->text))
        return 1;
    fprintf(stderr, "cannot resolve %s: %s\n", name, strerror(errno));
    return 0;
}

static path windows_path(path source)
{
    path result;
    int length = snprintf(result.text, sizeof(result.text), "Z:%s", source.text);
    CHECK(length > 0 && (size_t)length < sizeof(result.text));
    for (char *p = result.text; *p; ++p)
        if (*p == '/')
            *p = '\\';
    return result;
}

static void ensure_directory(path directory)
{
    if (mkdir(directory.text, 0700) == 0)
        return;
    struct stat status;
    CHECKF(errno == EEXIST && stat(directory.text, &status) == 0 && S_ISDIR(status.st_mode),
           "cannot create directory %.200s: %.60s", directory.text, strerror(errno));
}

static void execute(path directory, const char *const *argv, int log_fd, const char *log_name)
{
    pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        int input = open("/dev/null", O_RDONLY);
        if (input < 0 || dup2(input, STDIN_FILENO) < 0 || chdir(directory.text) < 0 ||
            dup2(log_fd, STDOUT_FILENO) < 0 || dup2(log_fd, STDERR_FILENO) < 0)
            _exit(126);
        if (input != STDIN_FILENO)
            close(input);
        execvp(argv[0], (char *const *)argv);
        perror(argv[0]);
        _exit(127);
    }
    int status;
    pid_t done;
    do {
        done = waitpid(child, &status, 0);
    } while (done < 0 && errno == EINTR);
    CHECKF(done == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
           "%.40s failed (wait status %d); see %.220s", argv[0],
           done == child ? status : -1, log_name);
}

static void copy(path from, path to, int log_fd)
{
    const char *argv[] = { "cp", "--", from.text, to.text, NULL };
    execute(work, argv, log_fd, join(logs, "fixtures.log").text);
}

static void run_windows(path directory, const char *program, const char *const *arguments,
                        int log_fd, path log)
{
    const char *argv[MAX_RUNNER_WORDS + 12];
    size_t count = 0;
    for (size_t i = 0; i < runner_count; ++i)
        argv[count++] = runner[i];
    path executable = join(directory, program);
    argv[count++] = executable.text;
    while (*arguments) {
        CHECK(count + 1 < COUNT(argv));
        argv[count++] = *arguments++;
    }
    argv[count] = NULL;
    execute(directory, argv, log_fd, log.text);
}

static const char *const runtime[] = {
    "libvkd3d-shader-1.dll", "libgcc_s_seh-1.dll", "libwinpthread-1.dll",
};
static const char *const geometry[] = { "ps_main", "vs_main", "gs_4_0-plain" };
static const char *const shader_files[] = {
    "geometry-passthrough.hlsl", "tessellation-triangle.hlsl", "array-query.hlsl", "array-sample.hlsl",
};

static path shader_file(path directory, const char *name, const char *extension)
{
    char filename[64];
    int length = snprintf(filename, sizeof(filename), "%s.%s", name, extension);
    CHECK(length > 0 && (size_t)length < sizeof(filename));
    return join(directory, filename);
}

static void build_fixtures(int log_fd)
{
    static const struct {
        unsigned source;
        const char *name, *entry, *profile, *mode;
    } hlsl[] = {
        { 0, "vs_main", "vs_main", "vs_4_0", NULL },
        { 0, "ps_main", "ps_main", "ps_4_0", NULL },
        { 0, "gs_4_0-plain", "main", "gs_4_0", NULL },
        { 1, "vertex", "vertex", "vs_5_0", NULL },
        { 1, "pixel", "pixel", "ps_5_0", NULL },
        { 1, "hull", "hull", "hs_5_0", NULL },
        { 1, "domain", "domain", "ds_5_0", NULL },
        { 2, "ps_array_size", "ps_array_size", "ps_4_0", "--array-query" },
        { 2, "ps_array_size_sample", "ps_array_size_sample", "ps_4_0", "--array-query-sample" },
        { 3, "ps_level", "ps_level", "ps_4_0", "--array-level" },
        { 3, "ps_load", "ps_load", "ps_4_0", "--array-load" },
    };
    path log = join(logs, "fixtures.log");
    const char *overrides = getenv("WINEDLLOVERRIDES");
    char dll_overrides[4096];
    int length = snprintf(dll_overrides, sizeof(dll_overrides), "%s%sd3dcompiler_47=n",
                          overrides ? overrides : "", overrides && *overrides ? ";" : "");
    CHECK(length > 0 && (size_t)length < sizeof(dll_overrides));
    CHECK(setenv("WINEDLLOVERRIDES", dll_overrides, 1) == 0);

    for (size_t i = 0; i < COUNT(hlsl); ++i) {
        path dxbc = shader_file(generate, hlsl[i].name, "dxbc");
        const char *args[] = { "d3dcompiler_47.dll", shader_files[hlsl[i].source],
                               hlsl[i].entry, hlsl[i].profile, strrchr(dxbc.text, '/') + 1, NULL };
        run_windows(generate, "hlsl_to_dxbc.exe", args, log_fd, log);
        if (hlsl[i].source == 1) {
            copy(dxbc, shader_file(tessellation, hlsl[i].name, "dxbc"), log_fd);
        } else {
            path code = shader_file(generate, hlsl[i].name, "code");
            path sph = shader_file(generate, hlsl[i].name, "sph");
            const char *probe[] = { COMPILER, args[4], strrchr(code.text, '/') + 1,
                                    strrchr(sph.text, '/') + 1, hlsl[i].mode, NULL };
            run_windows(generate, "compiler-abi-probe.exe", probe, log_fd, log);
            if (hlsl[i].source == 0) {
                copy(dxbc, shader_file(fixtures, hlsl[i].name, "dxbc"), log_fd);
                copy(code, shader_file(fixtures, hlsl[i].name, "code"), log_fd);
                copy(sph, shader_file(fixtures, hlsl[i].name, "sph"), log_fd);
            }
        }
    }
    const char *args[] = { "tessellation-compiler.dll", "hull.dxbc", "domain.dxbc", NULL };
    run_windows(generate, "tessellation_fixtures.exe", args, log_fd, log);
    const char *const outputs[] = { "hull.sph", "hull.code", "domain.sph", "domain.code" };
    for (size_t i = 0; i < COUNT(outputs); ++i)
        copy(join(generate, outputs[i]), join(tessellation, outputs[i]), log_fd);
}

static void print_input(path input, path log)
{
    path scratch = join(work, "input-hash.XXXXXX");
    int fd = mkstemp(scratch.text);
    CHECK(fd >= 0);
    CHECK(unlink(scratch.text) == 0);
    FILE *hash = fdopen(fd, "r+");
    CHECK(hash);
    const char *argv[] = { "sha256sum", "--zero", "--", input.text, NULL };
    execute(work, argv, fileno(hash), log.text);
    rewind(hash);
    char digest[65] = { 0 };
    CHECK(fread(digest, 1, sizeof(digest) - 1, hash) == sizeof(digest) - 1);
    CHECK(fclose(hash) == 0);
    printf("input %s %s\n", digest, input.text);
}

static void print_inputs(void)
{
    path log = join(logs, "fixtures.log");
    print_input(join(compiler, COMPILER), log);
    print_input(tess, log);
    print_input(d3dcompiler, log);

    /* Python sorts geometry filenames and uses a fixed tessellation order. */
    static const char *const geometry_names[] = { "gs_4_0-plain", "ps_main", "vs_main" };
    static const char *const geometry_ext[] = { "code", "dxbc", "sph" };
    for (size_t i = 0; i < COUNT(geometry_names); ++i)
        for (size_t j = 0; j < COUNT(geometry_ext); ++j)
            print_input(shader_file(fixtures, geometry_names[i], geometry_ext[j]), log);

    static const char *const tess_names[] = {
        "hull.dxbc", "hull.sph", "hull.code", "domain.dxbc", "domain.sph", "domain.code",
        "vertex.dxbc", "pixel.dxbc",
    };
    for (size_t i = 0; i < COUNT(tess_names); ++i)
        print_input(join(tessellation, tess_names[i]), log);
}

static void prepare(void)
{
    ensure_directory(logs);
    int fd = open(join(logs, "fixtures.log").text, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    CHECK(fd >= 0);
    ensure_directory(generate);
    ensure_directory(fixtures);
    ensure_directory(stage);
    ensure_directory(rgba8_4x_off_stage);
    ensure_directory(tessellation);
    for (size_t i = 0; i < COUNT(runtime); ++i) {
        path dll = join(compiler, runtime[i]);
        copy(dll, join(generate, runtime[i]), fd);
        copy(dll, join(stage, runtime[i]), fd);
        copy(dll, join(rgba8_4x_off_stage, runtime[i]), fd);
        copy(dll, join(tessellation, runtime[i]), fd);
    }
    const char *const tools[] = { "hlsl_to_dxbc.exe", "compiler-abi-probe.exe", "tessellation_fixtures.exe" };
    for (size_t i = 0; i < COUNT(tools); ++i)
        copy(join(build, tools[i]), join(generate, tools[i]), fd);
    path shaders;
    CHECK(resolve("tests/shaders", &shaders));
    for (size_t i = 0; i < COUNT(shader_files); ++i)
        copy(join(shaders, shader_files[i]), join(generate, shader_files[i]), fd);

    path compiler_dll = join(compiler, COMPILER);
    copy(compiler_dll, join(generate, COMPILER), fd);
    copy(compiler_dll, join(stage, COMPILER), fd);
    copy(compiler_dll, join(rgba8_4x_off_stage, COMPILER), fd);
    copy(tess, join(tessellation, COMPILER), fd);
    copy(tess, join(generate, "tessellation-compiler.dll"), fd);
    copy(d3dcompiler, join(generate, "d3dcompiler_47.dll"), fd);
    copy(join(build, UMD), join(stage, UMD), fd);
    copy(rgba8_4x_off_umd, join(rgba8_4x_off_stage, UMD), fd);
    copy(join(build, "test_umd_tessellation.exe"), join(tessellation, "test_umd_tessellation.exe"), fd);

#define STAGE(binary) copy(join(build, #binary ".exe"), join(stage, #binary ".exe"), fd);
    UMD_PLAIN(STAGE)
    UMD_SPECIAL(STAGE)
    UMD_CAPTURE(STAGE)
#undef STAGE

    build_fixtures(fd);
    CHECK(close(fd) == 0);
    print_inputs();
}

static void replay(const char *name, path directory, const char *binary,
                   const char *const *arguments, int array)
{
    path log = shader_file(logs, name, "log");
    int fd = open(log.text, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    CHECKF(fd >= 0, "cannot open log %.260s", log.text);
    if (array) {
        CHECK(setenv("OSVGPU_TEST_TILED_ARRAY", "1", 1) == 0);
        CHECK(setenv("OSVGPU_TEST_ARRAY_SAMPLE", "1", 1) == 0);
    }
    run_windows(directory, binary, arguments, fd, log);
    CHECK(close(fd) == 0);
    if (array) {
        /* Scan incrementally so an unusually verbose replay cannot exhaust RAM. */
        static const char marker[] = "array sample=1 ";
        FILE *file = fopen(log.text, "r");
        CHECK(file);
        char window[sizeof(marker) - 1];
        size_t filled = fread(window, 1, sizeof(window), file);
        int found = 0;
        while (filled == sizeof(window)) {
            if (memcmp(window, marker, sizeof(window)) == 0) {
                found = 1;
                break;
            }
            int ch = fgetc(file);
            if (ch == EOF)
                break;
            memmove(window, window + 1, sizeof(window) - 1);
            window[sizeof(window) - 1] = (char)ch;
        }
        CHECK(fclose(file) == 0);
        CHECKF(found, "array draws not run; see %.260s", log.text);
    }
}

#define DEFINE_PLAIN(binary) \
    static void binary(void) { replay(#binary, stage, #binary ".exe", \
                                      (const char *const[]){ NULL }, 0); }
UMD_PLAIN(DEFINE_PLAIN)
#undef DEFINE_PLAIN

static void ownership(const char *name, const char *binary)
{
    const char *const types[] = { "dxbc", "sph", "code" };
    path paths[COUNT(geometry) * COUNT(types)];
    const char *args[COUNT(paths) + 1];
    size_t n = 0;
    for (size_t i = 0; i < COUNT(geometry); ++i)
        for (size_t j = 0; j < COUNT(types); ++j) {
            paths[n] = windows_path(shader_file(fixtures, geometry[i], types[j]));
            args[n] = paths[n].text;
            ++n;
        }
    args[n] = NULL;
    replay(name, stage, binary, args, 0);
}

static void test_umd_shader_ownership(void)
{
    ownership("test_umd_shader_ownership", "test_umd_shader_ownership.exe");
}

static void test_umd_shader_ownership_geometry(void)
{
    ownership("test_umd_shader_ownership_geometry", "test_umd_shader_ownership_geometry.exe");
}

static void test_umd_tessellation(void)
{
    replay("test_umd_tessellation", tessellation, "test_umd_tessellation.exe",
           (const char *const[]){ NULL }, 0);
}

static void test_umd_spirv(void)
{
    path dll = windows_path(join(stage, UMD));
    replay("test_umd_spirv", stage, "test_umd_spirv.exe", (const char *const[]){ dll.text, NULL }, 0);
}

static void test_capture_program_compile(void)
{
    path dll = windows_path(join(stage, COMPILER));
    replay("test_capture_program_compile", stage, "test_capture_program_compile.exe",
           (const char *const[]){ dll.text, NULL }, 0);
}

enum draw_kind { draw_plain, draw_dll, draw_array, draw_rgba8_4x_off, draw_geometry };

static void draw(const char *name, const char *mode, enum draw_kind kind)
{
    const char *args[5] = { mode, NULL };
    path paths[3];

    if (kind == draw_geometry) {
        paths[0] = windows_path(shader_file(fixtures, "vs_main", "dxbc"));
        paths[1] = windows_path(shader_file(fixtures, "gs_4_0-plain", "dxbc"));
        paths[2] = windows_path(shader_file(fixtures, "ps_main", "dxbc"));
        for (size_t i = 0; i < COUNT(paths); ++i)
            args[i + 1] = paths[i].text;
    } else if (kind != draw_plain) {
        paths[0] = windows_path(join(kind == draw_rgba8_4x_off ? rgba8_4x_off_stage : stage, UMD));
        args[1] = paths[0].text;
    }
    replay(name, stage, "test_umd_draw.exe", args, kind == draw_array);
}

#define DRAW_FUNCTION(id, mode, kind) \
    static void id(void) { draw("test_umd_draw" mode, mode, draw_##kind); }
UMD_MODES(DRAW_FUNCTION)
#undef DRAW_FUNCTION

#define CASE(binary) { #binary, binary, REPLAY_TIMEOUT },
#define DRAW_CASE(id, mode, kind) { "test_umd_draw" mode, id, REPLAY_TIMEOUT },
static const ctest_case replays[] = {
    UMD_PLAIN(CASE)
    UMD_SPECIAL(CASE)
    UMD_CAPTURE(CASE)
    UMD_MODES(DRAW_CASE)
};
#undef CASE
#undef DRAW_CASE

static void record(const char *verdict)
{
    path pending = join(work, "result.tmp");
    path result = join(work, "result");
    FILE *file = fopen(pending.text, "w");
    CHECK(file);
    CHECK(fprintf(file, "%s\n", verdict) > 0);
    CHECK(fclose(file) == 0);
    CHECK(rename(pending.text, result.text) == 0);
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--list"))
        return ctest_main("run_umd_sweep", replays, COUNT(replays), argc, argv);
    if (argc < 8 || argc - 7 > MAX_RUNNER_WORDS) {
        fprintf(stderr, "usage: %s BUILD RGBA8_4X_OFF_UMD WORK COMPILER TESS_COMPILER D3DCOMPILER RUNNER [ARG...]\n",
                argv[0]);
        return 2;
    }
    if (!resolve(argv[3], &work))
        return 2;
    if (unlink(join(work, "result").text) != 0 && errno != ENOENT) {
        perror("remove previous sweep result");
        return 2;
    }
    if (!resolve(argv[1], &build) || !resolve(argv[2], &rgba8_4x_off_umd) ||
        !resolve(argv[4], &compiler) || !resolve(argv[5], &tess) ||
        !resolve(argv[6], &d3dcompiler))
        return 2;
    runner = argv + 7;
    runner_count = (size_t)(argc - 7);
    generate = join(work, "generate");
    fixtures = join(work, "geometry");
    stage = join(work, "stage");
    rgba8_4x_off_stage = join(work, "rgba8-4x-off");
    tessellation = join(work, "tessellation");
    logs = join(work, "logs");

    /* Leave the result absent if preparation fails, like the Python sweep. */
    const ctest_case setup = { "build_fixtures", prepare, SETUP_TIMEOUT };
    if (ctest_main("run_umd_sweep_fixtures", &setup, 1, 1, argv)) {
        fprintf(stderr, "sweep could not prepare fixtures; see %s/fixtures.log\n", logs.text);
        return 2;
    }
    int status = ctest_main("run_umd_sweep", replays, COUNT(replays), 1, argv);
    record(status ? "failed" : "passed");
    return status;
}
