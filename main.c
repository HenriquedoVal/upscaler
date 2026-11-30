#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <wchar.h>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <io.h>
#include <fcntl.h>

#define ARENA_IMPLEMENTATION
#define ARENA_NO_ZERO_MEMORY
#include "arena.h"

#define DYNARR_IMPLEMENTATION
#include "dynarr.h"


typedef unsigned long long u64;


bool is_dir(const wchar_t *path)
{
    DWORD attr = GetFileAttributesW(path);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        if (GetLastError() != ERROR_FILE_NOT_FOUND) abort();
        return false;
    }

    return attr & FILE_ATTRIBUTE_DIRECTORY;
}


void renew_temp(const wchar_t *temp_dir)
{
    BOOL b;
    if (!is_dir(temp_dir)) {
        b = CreateDirectoryW(temp_dir, NULL);
        assert(b);
        return;
    }

    wchar_t temp_glob[MAX_PATH];
    int w = swprintf(temp_glob, MAX_PATH, L"%s\\*", temp_dir);
    assert(w > 0 && w < MAX_PATH);

    WIN32_FIND_DATAW data;
    HANDLE find = FindFirstFileW(temp_glob, &data);
    if (find == INVALID_HANDLE_VALUE) {
        if (GetLastError() != ERROR_FILE_NOT_FOUND) abort();
        return;
    }

    do {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_ARCHIVE) == 0) continue;

        wchar_t path[MAX_PATH];
        w = swprintf(path, MAX_PATH, L"%s\\%s", temp_dir, data.cFileName);
        assert(w > 0 && w < MAX_PATH);
        b = DeleteFileW(path);
        assert(b);

    } while (FindNextFileW(find, &data));
    b = FindClose(find);
    assert(b);
}


DynArr save_dir(const wchar_t *dirpath)
{
    DynArr ret = dynarr_init(sizeof(wchar_t *));

    wchar_t dirpath_glob[MAX_PATH];
    int w = swprintf(dirpath_glob, MAX_PATH, L"%s\\*.png", dirpath);
    assert(w > 0 && w < MAX_PATH);

    WIN32_FIND_DATAW data;
    HANDLE find = FindFirstFileW(dirpath_glob, &data);
    if (find == INVALID_HANDLE_VALUE) {
        if (GetLastError() != ERROR_FILE_NOT_FOUND) abort();
        return ret;
    }

    do {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_ARCHIVE) == 0) continue;

        wchar_t *copy = arena_twcsdup(data.cFileName);
        assert(wcscmp(copy, data.cFileName) == 0);

        wchar_t **str = dynarr_append(&ret, &copy);
        assert(str);
        assert(*str);
        assert(*str == copy);

    } while (FindNextFileW(find, &data));
    BOOL b = FindClose(find);
    assert(b);

    return ret;
}


bool saved_dir_contains(DynArr *dir, const wchar_t *filename)
{
    for (unsigned i = 0; i < dir->count; ++i) {
        wchar_t **str = dynarr_at(dir, i);
        if (wcscmp(*str, filename) == 0) return true;
    }
    return false;
}


void make_link(const wchar_t *filename, const wchar_t *temp_dir, const wchar_t *dump_dir)
{
    wchar_t buf[MAX_PATH];
    int w = swprintf(buf, MAX_PATH, L"%s\\%s", dump_dir, filename);
    assert(w > 0 && w < MAX_PATH);

    wchar_t target[MAX_PATH];
    DWORD d = GetFullPathNameW(buf, MAX_PATH, target, NULL);
    assert(d > 0 && d < MAX_PATH);

    wchar_t name[MAX_PATH];
    w = swprintf(name, MAX_PATH, L"%s\\%s", temp_dir, filename);
    assert(w > 0 && w < MAX_PATH);

    BOOLEAN b = CreateSymbolicLinkW(name, target, SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE);
    if (!b) {
        printf("upscaler: error: could not create symbolic link\n");
        abort();
    }
}


#define ETA_BUFFER_SIZE 10

void set_duration(u64 duration, char out[ETA_BUFFER_SIZE])
{
    u64 h, m, s;
    s = duration / 1000;
    m = s / 60;
    h = m / 60;

    if (h >= 100) {
        snprintf(out, ETA_BUFFER_SIZE, "---");
        return;
    }

    if (h) {
        snprintf(out, ETA_BUFFER_SIZE, "%lluh%llum", h, m%60);
        return;
    }

    if (m) {
        snprintf(out, ETA_BUFFER_SIZE, "%llum%llus", m, s%60);
        return;
    }

    snprintf(out, ETA_BUFFER_SIZE, "%.1fs", (float)duration/1000);
}


#define TERM_ESC 27

BOOL ctrl_c_handler(DWORD ctrl_type)
{
    switch (ctrl_type) {
        case CTRL_C_EVENT:
            printf("%c[?25h", TERM_ESC);  // show cursor
            ExitProcess(EXIT_FAILURE);
        default:
            return FALSE;
    }
}


#define PIPE_BUFFER_SIZE 1024

void print_ncnn_progress(HANDLE pipe_read_end, unsigned files_qtt)
{
    printf("%c[?25l", TERM_ESC);  // hide cursor

    char buffer[PIPE_BUFFER_SIZE];
    DWORD read;
    OVERLAPPED o = {0};

    unsigned percent = 0, done = 0;

    char spinner[] = { '/', '-', '\\', '|' };
    int spinner_idx = 0;

    char eta_str[ETA_BUFFER_SIZE];
    set_duration(0xffffffff, eta_str);

    wchar_t origin[MAX_PATH];
    char dest[MAX_PATH];
    char *scanf_fmt = "%ls -> %s done";

    u64 start = GetTickCount64();
    bool waiting_for_async_read = false;
    while (true) {
        bool breakout = false;

        if (!waiting_for_async_read) {
            while (ReadFile(pipe_read_end, buffer, PIPE_BUFFER_SIZE, &read, &o)) {
                buffer[read] = 0;

                if (sscanf_s(buffer, scanf_fmt, origin, MAX_PATH, dest, MAX_PATH) == 2) {
                    done++;
                    u64 average_time_per_file = (GetTickCount64() - start)/done;
                    u64 remaining_files = files_qtt - done;
                    u64 eta_value = average_time_per_file * remaining_files;
                    set_duration(eta_value, eta_str);
                }
            }

            DWORD last_error = GetLastError();
            switch (last_error) {
                case ERROR_BROKEN_PIPE:
                    breakout = true;
                    break;
                case ERROR_IO_PENDING:
                    waiting_for_async_read = true;
                    break;
                default:
                    printf("GetLastError() == %lu\n", last_error);
                    assert(0 && "unhandled");
                    abort();
            }
        }

        if (waiting_for_async_read) {
            if (GetOverlappedResult(pipe_read_end, &o, &read, false)) {
                buffer[read] = 0;

                if (sscanf_s(buffer, scanf_fmt, origin, MAX_PATH, dest, MAX_PATH) == 2) {
                    done++;
                    u64 average_time_per_file = (GetTickCount64() - start)/done;
                    u64 remaining_files = files_qtt - done;
                    u64 eta_value = average_time_per_file * remaining_files;
                    set_duration(eta_value, eta_str);
                }
                waiting_for_async_read = false;

            } else {
                DWORD last_error = GetLastError();
                switch (last_error) {
                    case ERROR_BROKEN_PIPE:
                        breakout = true;
                        break;
                    // This is "incomplete", up there is "pending"
                    case ERROR_IO_INCOMPLETE:
                        waiting_for_async_read = true;
                        break;
                    default:
                        printf("GetLastError() == %lu\n", last_error);
                        assert(0 && "unhandled");
                        abort();
                }
            }
        }

        percent = 100.f * done / files_qtt;
        char elapsed_str[ETA_BUFFER_SIZE];
        set_duration(GetTickCount64() - start, elapsed_str);
        char spinner_c = spinner[spinner_idx++ % _countof(spinner)];
        printf(
            "\rupscaler: info: %u files, %u%%, ETA: %s, elapsed: %s  %c%10s",
            done, percent, eta_str, elapsed_str, spinner_c, "");

        if (breakout) break;
        Sleep(250);
    }

    printf("%c[?25h\n", TERM_ESC);
    if (done != files_qtt)
        printf("upscaler: warning: counted %u files upscaled\n", done);
}


void free_saved_dir(DynArr *saved_dir)
{
    dynarr_free(saved_dir);
    arena_tfree();
}


#define CMDLINE_SIZE 128

bool run_ncnn_upscaler(const wchar_t *temp_dir, const wchar_t *load_dir, unsigned files_qtt)
{
    wchar_t currdir[MAX_PATH];
    DWORD d = GetCurrentDirectoryW(MAX_PATH, currdir);
    assert(d > 0 && d < MAX_PATH);

    wchar_t exe_path[MAX_PATH];
    d = GetModuleFileNameW(GetModuleHandleW(NULL), exe_path, MAX_PATH);
    assert(d > 0 && d < MAX_PATH);

    wchar_t *last_backslash = wcsrchr(exe_path, '\\');
    assert(last_backslash);
    *last_backslash = 0;

    BOOL b = SetCurrentDirectoryW(exe_path);
    assert(b);

    wchar_t cmdline[CMDLINE_SIZE];
    int w = swprintf(
        cmdline, CMDLINE_SIZE, L".\\realesrgan-ncnn-vulkan.exe"
        L" -i %s -o %s -n realesrgan-x4plus-anime -v",
        temp_dir, load_dir
    );
    assert(w > 0 && w < CMDLINE_SIZE);

    SECURITY_ATTRIBUTES sa = { .nLength = sizeof(sa), .bInheritHandle = true };
    const wchar_t *pipe_name = L"\\\\.\\pipe\\upscalerpipe";
    HANDLE pipe_read_end = CreateNamedPipeW(
        pipe_name,
        PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE,  // type = byte
        1,  // max instances
        PIPE_BUFFER_SIZE,
        PIPE_BUFFER_SIZE,
        0,  // default timeout: 50ms
        &sa);
    if (pipe_read_end == INVALID_HANDLE_VALUE) {
        printf("upscaler: error: could not create pipe\n");
        return false;
    }

    HANDLE pipe_write_end = CreateFileW(
        pipe_name,
        GENERIC_WRITE,
        0,  // no sharing
        &sa,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        NULL);
    if (pipe_write_end == INVALID_HANDLE_VALUE) {
        printf("upscaler: error: could not open pipe write end\n");
        return false;
    }

    STARTUPINFOW si = {
        .cb = sizeof(si),
        .dwFlags = STARTF_USESTDHANDLES,
        .hStdError = pipe_write_end
    };
    PROCESS_INFORMATION pi;
    b = CreateProcessW(NULL, cmdline, NULL, NULL, true, BELOW_NORMAL_PRIORITY_CLASS, NULL, NULL, &si, &pi);
    if (!b) return false;

    b = CloseHandle(pipe_write_end);
    assert(b);

    print_ncnn_progress(pipe_read_end, files_qtt);

    d = WaitForSingleObject(pi.hProcess, INFINITE);
    assert(d == WAIT_OBJECT_0);

    DWORD exit_code;
    b = GetExitCodeProcess(pi.hProcess, &exit_code);
    assert(b);
    printf("upscaler: info: ncnn finished with exit code %lu\n", exit_code);

    b = CloseHandle(pipe_read_end);
    assert(b);
    b = CloseHandle(pi.hProcess);
    assert(b);
    b = CloseHandle(pi.hThread);
    assert(b);

    b = SetCurrentDirectoryW(currdir);
    assert(b);
    return true;
}


bool upscale(const wchar_t *dump_dir, const wchar_t *load_dir, const wchar_t *temp_dir)
{
    renew_temp(temp_dir);

    wchar_t dump_glob[MAX_PATH];
    int w = swprintf(dump_glob, MAX_PATH, L"%s\\*.png", dump_dir);
    assert(w > 0 && w < MAX_PATH);

    WIN32_FIND_DATAW data;
    HANDLE find = FindFirstFileW(dump_glob, &data);
    if (find == INVALID_HANDLE_VALUE) {
        if (GetLastError() != ERROR_FILE_NOT_FOUND) abort();
        printf("upscaler: info: dump dir is empty\n");
        return true;
    }

    DynArr load_saved_dir = save_dir(load_dir);
    int dump_count = 0;
    unsigned needs_upscaling = 0;
    do {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_ARCHIVE) == 0) continue;

        dump_count++;
        if (!saved_dir_contains(&load_saved_dir, data.cFileName)) {
            make_link(data.cFileName, temp_dir, dump_dir);
            needs_upscaling++;
        }

    } while (FindNextFileW(find, &data));
    BOOL b = FindClose(find);
    assert(b);

    printf("upscaler: info: "
           "dump dir: %u files, load dir: %i files, "
           "upscaling %u files\n", dump_count, load_saved_dir.count, needs_upscaling);

    free_saved_dir(&load_saved_dir);

    if (!needs_upscaling) return true;
    if (!run_ncnn_upscaler(temp_dir, load_dir, needs_upscaling)) return false;

    return true;
}


int wmain(int argc, wchar_t **argv)
{
    if (argc != 3) {
        printf("upscaler: error: usage: upscaler <dump_dir> <load_dir>\n");
        return 1;
    }

    const wchar_t *dump_dir = argv[1];
    const wchar_t *load_dir = argv[2];
    if (!is_dir(dump_dir) || !is_dir(load_dir)) return 1;

    wchar_t temp_dir[MAX_PATH];
    DWORD d = GetTempPathW(MAX_PATH, temp_dir);
    assert(d > 0 && d < MAX_PATH);
    errno_t err = wcscat_s(temp_dir, MAX_PATH, L"upscaler_temp");
    assert(!err);

    BOOL b = SetConsoleCtrlHandler(ctrl_c_handler, true);
    assert(b);

    if (!upscale(dump_dir, load_dir, temp_dir)) return 1;

    return 0;
}
