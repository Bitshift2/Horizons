
/*
    ============================================================
       PREPROCESSOR.C
       Local AI Runtime Diagnostic & Telemetry Engine
       Platform : Windows
       Language : C11
    ============================================================

    Captured mode:
      Preprocessor.exe llamafile.exe -m model.gguf -c 4096 -p "Hello"

    Interactive mode:
      Preprocessor.exe llamafile.exe -m model.gguf -c 4096 -i

    Interactive mode automatically inserts an initial prompt
    if -p is not provided.

    Custom interactive prompt:
      Preprocessor.exe llamafile.exe -m model.gguf -c 4096
      -p "Hello! Let's chat." -i

    Output:
      diagnostics.log
      history.csv

    Build:
      gcc -std=c11 -O2 -Wall -Wextra Preprocessor.c -o Preprocessor.exe -lpsapi
*/

#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <psapi.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdint.h>
#include <ctype.h>

#define SAMPLE_INTERVAL 1000
#define LOG_FILE "diagnostics.log"
#define CSV_FILE "history.csv"
#define COMMAND_CAPACITY 32767
#define LINE_CAPACITY 8192

#define DEFAULT_INITIAL_PROMPT \
    "Hello! Let's start a conversation."

static CRITICAL_SECTION log_lock;
static CRITICAL_SECTION output_lock;

static int help_output_seen = 0;

/* ============================================================
   TIME MANAGEMENT
   ============================================================ */

static void get_timestamp(char *buffer, size_t size)
{
    time_t now = time(NULL);
    struct tm local_time;

    if (localtime_s(&local_time, &now) != 0)
    {
        snprintf(buffer, size, "unknown-time");
        return;
    }

    strftime(buffer, size, "%Y-%m-%d %H:%M:%S", &local_time);
}

/* ============================================================
   LOGGING
   ============================================================ */

static void write_log(const char *type, const char *message)
{
    char timestamp[32];

    get_timestamp(timestamp, sizeof(timestamp));

    EnterCriticalSection(&log_lock);

    FILE *file = fopen(LOG_FILE, "a");

    if (file != NULL)
    {
        fprintf(file, "[%s] [%s] %s\n",
                timestamp, type, message);

        fclose(file);
    }

    LeaveCriticalSection(&log_lock);
}

static void initialize_csv(void)
{
    FILE *file = fopen(CSV_FILE, "a");

    if (file == NULL)
    {
        printf("[WARNING] Could not open %s for writing.\n",
               CSV_FILE);
        return;
    }

    if (fseek(file, 0, SEEK_END) == 0 && ftell(file) == 0)
    {
        fprintf(file,
                "Timestamp,System_CPU_Percent,RAM_Used_MB,"
                "RAM_Total_MB,Model_Working_Set_MB,"
                "Model_Private_MB\n");
    }

    fclose(file);
}

/* ============================================================
   CASE-INSENSITIVE SEARCH
   ============================================================ */

static int contains_text(const char *text, const char *pattern)
{
    if (text == NULL || pattern == NULL)
        return 0;

    size_t pattern_length = strlen(pattern);

    if (pattern_length == 0)
        return 1;

    for (; *text != '\0'; text++)
    {
        size_t i = 0;

        while (i < pattern_length &&
               text[i] != '\0' &&
               tolower((unsigned char)text[i]) ==
               tolower((unsigned char)pattern[i]))
        {
            i++;
        }

        if (i == pattern_length)
            return 1;
    }

    return 0;
}

/* ============================================================
   ERROR INTELLIGENCE
   ============================================================ */

static const char *translate_error(const char *line)
{
    if (contains_text(line, "out of memory") ||
        contains_text(line, "bad_alloc"))
        return "MEMORY ERROR: Insufficient memory.";

    if (contains_text(line, "failed to load") ||
        contains_text(line, "failed to open") ||
        contains_text(line, "cannot open"))
        return "FILE ERROR: A required file could not be loaded.";

    if (contains_text(line, "unknown argument"))
        return "ARGUMENT ERROR: Unsupported command-line option.";

    if (contains_text(line, "cuda error") ||
        contains_text(line, "cuda failure"))
        return "GPU ERROR: A CUDA operation failed.";

    if (contains_text(line, "not enough memory") ||
        contains_text(line, "failed to allocate"))
        return "MEMORY ERROR: Memory allocation failed.";

    if (contains_text(line, "unsupported architecture"))
        return "COMPATIBILITY ERROR: Unsupported model architecture.";

    if (contains_text(line, "permission denied"))
        return "PERMISSION ERROR: Required access was denied.";

    if (contains_text(line, "segmentation fault") ||
        contains_text(line, "access violation"))
        return "MEMORY ACCESS ERROR: Invalid memory access was reported.";

    if (contains_text(line, "fatal error") ||
        contains_text(line, "[error]") ||
        contains_text(line, "error:"))
        return "GENERAL ERROR: Inspect the original diagnostic message.";

    if (contains_text(line, "warning:") ||
        contains_text(line, "[warning]"))
        return "WARNING: A potentially unusual condition was reported.";

    return NULL;
}

/* ============================================================
   OUTPUT CAPTURE
   ============================================================ */

typedef struct
{
    HANDLE pipe;
} ReaderData;

static void process_line(const char *line)
{
    if (line == NULL || line[0] == '\0')
        return;

    write_log("MODEL", line);

    /*
       Help output is not a runtime failure.
       Avoid translating descriptive text as an error.
    */

    if (contains_text(line, "agentic CLI") ||
        contains_text(line, "Usage:"))
    {
        help_output_seen = 1;
    }

    if (help_output_seen)
        return;

    const char *translation = translate_error(line);

    if (translation != NULL)
    {
        EnterCriticalSection(&output_lock);

        printf("\n\n[!] DIAGNOSTIC ALERT\n");
        printf("    %s\n", translation);
        printf("    Original: %s\n\n", line);

        fflush(stdout);

        LeaveCriticalSection(&output_lock);

        write_log("TRANSLATION", translation);
    }
}

static unsigned __stdcall read_output(void *argument)
{
    ReaderData *data = (ReaderData *)argument;

    char buffer[1024];
    char line[LINE_CAPACITY];

    DWORD bytes_read = 0;
    size_t position = 0;

    for (;;)
    {
        BOOL success = ReadFile(
            data->pipe,
            buffer,
            (DWORD)sizeof(buffer),
            &bytes_read,
            NULL
        );

        if (!success || bytes_read == 0)
            break;

        EnterCriticalSection(&output_lock);

        fwrite(buffer, 1, bytes_read, stdout);
        fflush(stdout);

        LeaveCriticalSection(&output_lock);

        for (DWORD i = 0; i < bytes_read; i++)
        {
            char ch = buffer[i];

            if (ch == '\n')
            {
                line[position] = '\0';

                if (position > 0)
                    process_line(line);

                position = 0;
            }
            else if (ch != '\r')
            {
                if (position < LINE_CAPACITY - 1)
                {
                    line[position++] = ch;
                }
                else
                {
                    line[position] = '\0';
                    process_line(line);
                    position = 0;
                }
            }
        }
    }

    if (position > 0)
    {
        line[position] = '\0';
        process_line(line);
    }

    return 0;
}

/* ============================================================
   CPU MONITOR
   ============================================================ */

static ULONGLONG filetime_value(FILETIME ft)
{
    return ((ULONGLONG)ft.dwHighDateTime << 32) |
           (ULONGLONG)ft.dwLowDateTime;
}

/*
   Measures SYSTEM-WIDE CPU usage.
*/

static double get_system_cpu_usage(void)
{
    static ULONGLONG previous_idle = 0;
    static ULONGLONG previous_kernel = 0;
    static ULONGLONG previous_user = 0;

    FILETIME idle;
    FILETIME kernel;
    FILETIME user;

    if (!GetSystemTimes(&idle, &kernel, &user))
        return -1.0;

    ULONGLONG current_idle = filetime_value(idle);
    ULONGLONG current_kernel = filetime_value(kernel);
    ULONGLONG current_user = filetime_value(user);

    if (previous_kernel == 0)
    {
        previous_idle = current_idle;
        previous_kernel = current_kernel;
        previous_user = current_user;

        return 0.0;
    }

    ULONGLONG idle_delta = current_idle - previous_idle;
    ULONGLONG kernel_delta = current_kernel - previous_kernel;
    ULONGLONG user_delta = current_user - previous_user;

    ULONGLONG total = kernel_delta + user_delta;

    previous_idle = current_idle;
    previous_kernel = current_kernel;
    previous_user = current_user;

    if (total == 0 || idle_delta > total)
        return 0.0;

    return 100.0 * (double)(total - idle_delta) /
           (double)total;
}

/* ============================================================
   RESOURCE MONITOR
   ============================================================ */

/*
   show_console:
      1 = print telemetry in terminal (captured mode)
      0 = log telemetry only (interactive mode)

   Interactive mode must not have monitoring messages
   printed over the user's conversation.
*/

static void monitor_resources(HANDLE process, int show_console)
{
    MEMORYSTATUSEX memory;
    PROCESS_MEMORY_COUNTERS_EX counters;

    ZeroMemory(&memory, sizeof(memory));
    ZeroMemory(&counters, sizeof(counters));

    memory.dwLength = sizeof(memory);
    counters.cb = sizeof(counters);

    if (!GlobalMemoryStatusEx(&memory))
    {
        write_log("WARNING", "GlobalMemoryStatusEx failed.");
        return;
    }

    double process_ram = 0.0;
    double private_ram = 0.0;

    if (GetProcessMemoryInfo(
            process,
            (PROCESS_MEMORY_COUNTERS *)&counters,
            sizeof(counters)))
    {
        process_ram =
            (double)counters.WorkingSetSize / (1024.0 * 1024.0);

        private_ram =
            (double)counters.PrivateUsage / (1024.0 * 1024.0);
    }

    double cpu = get_system_cpu_usage();

    double ram_used =
        (double)(memory.ullTotalPhys - memory.ullAvailPhys) /
        (1024.0 * 1024.0);

    double ram_total =
        (double)memory.ullTotalPhys /
        (1024.0 * 1024.0);

    char timestamp[32];
    char telemetry[512];

    get_timestamp(timestamp, sizeof(timestamp));

    snprintf(
        telemetry,
        sizeof(telemetry),
        "SYSTEM CPU: %.1f%% | RAM: %.0f / %.0f MB | MODEL: %.0f MB | PRIVATE: %.0f MB",
        cpu,
        ram_used,
        ram_total,
        process_ram,
        private_ram
    );

    if (show_console)
    {
        EnterCriticalSection(&output_lock);

        printf("\n[MONITOR] %s\n", telemetry);
        fflush(stdout);

        LeaveCriticalSection(&output_lock);
    }

    write_log("TELEMETRY", telemetry);

    FILE *csv = fopen(CSV_FILE, "a");

    if (csv != NULL)
    {
        fprintf(csv,
                "%s,%.2f,%.2f,%.2f,%.2f,%.2f\n",
                timestamp,
                cpu,
                ram_used,
                ram_total,
                process_ram,
                private_ram);

        fclose(csv);
    }
}

/* ============================================================
   WINDOWS COMMAND-LINE BUILDER
   ============================================================ */

static int append_char(
    char *buffer,
    size_t capacity,
    size_t *used,
    char ch)
{
    if (*used >= capacity - 1)
        return 0;

    buffer[(*used)++] = ch;
    buffer[*used] = '\0';

    return 1;
}

static int append_repeated(
    char *buffer,
    size_t capacity,
    size_t *used,
    char ch,
    size_t count)
{
    for (size_t i = 0; i < count; i++)
    {
        if (!append_char(buffer, capacity, used, ch))
            return 0;
    }

    return 1;
}

/*
   Windows CRT argument quoting.
*/

static int append_quoted_argument(
    char *buffer,
    size_t capacity,
    size_t *used,
    const char *argument)
{
    if (!append_char(buffer, capacity, used, '"'))
        return 0;

    const char *p = argument;

    while (1)
    {
        size_t slashes = 0;

        while (*p == '\\')
        {
            slashes++;
            p++;
        }

        if (*p == '"')
        {
            if (!append_repeated(
                    buffer, capacity, used, '\\',
                    slashes * 2 + 1))
                return 0;

            if (!append_char(buffer, capacity, used, '"'))
                return 0;

            p++;
        }
        else if (*p == '\0')
        {
            if (!append_repeated(
                    buffer, capacity, used, '\\',
                    slashes * 2))
                return 0;

            break;
        }
        else
        {
            if (!append_repeated(
                    buffer, capacity, used, '\\', slashes))
                return 0;

            if (!append_char(buffer, capacity, used, *p))
                return 0;

            p++;
        }
    }

    return append_char(buffer, capacity, used, '"');
}

static int append_command_argument(
    char *command,
    size_t capacity,
    size_t *used,
    const char *argument)
{
    if (*used > 0)
    {
        if (!append_char(command, capacity, used, ' '))
            return 0;
    }

    return append_quoted_argument(
        command,
        capacity,
        used,
        argument
    );
}

/* ============================================================
   COMMAND-LINE OPTION DETECTION
   ============================================================ */

static int option_takes_value(const char *argument)
{
    return strcmp(argument, "-m") == 0 ||
           strcmp(argument, "-p") == 0 ||
           strcmp(argument, "-s") == 0 ||
           strcmp(argument, "-c") == 0 ||
           strcmp(argument, "--ctx-size") == 0 ||
           strcmp(argument, "--system-file") == 0 ||
           strcmp(argument, "--session") == 0 ||
           strcmp(argument, "--trace") == 0 ||
           strcmp(argument, "--tools") == 0 ||
           strcmp(argument, "--tools-runtime") == 0 ||
           strcmp(argument, "--searxng-url") == 0 ||
           strcmp(argument, "--max-iterations") == 0;
}

static int is_interactive_mode(int argc, char **argv)
{
    for (int i = 2; i < argc; i++)
    {
        if (option_takes_value(argv[i]))
        {
            i++;
            continue;
        }

        if (strcmp(argv[i], "-i") == 0 ||
            strcmp(argv[i], "--interactive") == 0)
        {
            return 1;
        }
    }

    return 0;
}

/*
   Returns:
      1 = valid -p argument exists
      0 = no -p argument
     -1 = -p is missing its value
*/

static int has_prompt_argument(int argc, char **argv)
{
    for (int i = 2; i < argc; i++)
    {
        if (strcmp(argv[i], "-p") == 0)
        {
            if (i + 1 >= argc)
                return -1;

            return 1;
        }

        if (option_takes_value(argv[i]))
            i++;
    }

    return 0;
}

/* ============================================================
   COMMAND BUILDER
   ============================================================ */

/*
   If interactive mode has no -p argument, insert:

      -p "Hello! Let's start a conversation."

   immediately before -i.

   A user-provided -p argument is preserved unchanged.
*/

static char *build_command(
    int argc,
    char **argv,
    int interactive,
    int inject_prompt)
{
    char *command = (char *)calloc(COMMAND_CAPACITY, 1);

    if (command == NULL)
        return NULL;

    size_t used = 0;
    int prompt_inserted = 0;

    for (int i = 1; i < argc; i++)
    {
        if (interactive &&
            inject_prompt &&
            !prompt_inserted &&
            (strcmp(argv[i], "-i") == 0 ||
             strcmp(argv[i], "--interactive") == 0))
        {
            if (!append_command_argument(
                    command,
                    COMMAND_CAPACITY,
                    &used,
                    "-p") ||
                !append_command_argument(
                    command,
                    COMMAND_CAPACITY,
                    &used,
                    DEFAULT_INITIAL_PROMPT))
            {
                free(command);
                return NULL;
            }

            prompt_inserted = 1;
        }

        if (!append_command_argument(
                command,
                COMMAND_CAPACITY,
                &used,
                argv[i]))
        {
            free(command);
            return NULL;
        }
    }

    return command;
}

/* ============================================================
   PROCESS MONITORING
   ============================================================ */

static int wait_for_process(HANDLE process, int interactive)
{
    for (;;)
    {
        DWORD result = WaitForSingleObject(
            process,
            SAMPLE_INTERVAL
        );

        if (result == WAIT_OBJECT_0)
            return 1;

        if (result == WAIT_TIMEOUT)
        {
            monitor_resources(process, !interactive);
            continue;
        }

        if (result == WAIT_FAILED)
        {
            DWORD error = GetLastError();

            char message[256];

            snprintf(
                message,
                sizeof(message),
                "WaitForSingleObject failed. Windows error: %lu",
                error
            );

            write_log("FATAL", message);

            if (!TerminateProcess(process, 1))
            {
                DWORD terminate_error = GetLastError();

                snprintf(
                    message,
                    sizeof(message),
                    "TerminateProcess failed. Windows error: %lu",
                    terminate_error
                );

                write_log("FATAL", message);
            }

            WaitForSingleObject(process, INFINITE);

            return 0;
        }
    }
}

/* ============================================================
   MAIN
   ============================================================ */

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        printf("Usage:\n\n");

        printf("Captured mode:\n");
        printf("Preprocessor.exe llamafile.exe -m model.gguf -c 4096 -p \"Hello\"\n\n");

        printf("Interactive mode:\n");
        printf("Preprocessor.exe llamafile.exe -m model.gguf -c 4096 -i\n");

        return 1;
    }

    InitializeCriticalSection(&log_lock);
    InitializeCriticalSection(&output_lock);

    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    int interactive = is_interactive_mode(argc, argv);

    int prompt_status = has_prompt_argument(argc, argv);

    if (prompt_status == -1)
    {
        printf("[FATAL] The -p option requires a prompt value.\n");

        DeleteCriticalSection(&output_lock);
        DeleteCriticalSection(&log_lock);

        return 1;
    }

    int inject_prompt = interactive && prompt_status == 0;

    printf("\n");
    printf("====================================================\n");
    printf("       PRE_PROCESSOR // DIAGNOSTIC ENGINE\n");
    printf("====================================================\n");

    printf(" [SYSTEM] Initializing telemetry...\n");
    printf(" [SYSTEM] Initializing error intelligence...\n");
    printf(" [SYSTEM] Preparing process manager...\n");

    if (interactive)
        printf(" [SYSTEM] Execution mode: INTERACTIVE\n");
    else
        printf(" [SYSTEM] Execution mode: CAPTURED\n");

    if (inject_prompt)
    {
        printf(" [SYSTEM] Automatic initial prompt enabled.\n");
    }

    printf("\n");

    initialize_csv();

    char *command = build_command(
        argc,
        argv,
        interactive,
        inject_prompt
    );

    if (command == NULL)
    {
        printf("[FATAL] Command-line construction failed.\n");

        write_log("FATAL", "Command-line construction failed.");

        DeleteCriticalSection(&output_lock);
        DeleteCriticalSection(&log_lock);

        return 1;
    }

    char application_path[COMMAND_CAPACITY];

    DWORD path_length = GetFullPathNameA(
        argv[1],
        COMMAND_CAPACITY,
        application_path,
        NULL
    );

    if (path_length == 0 ||
        path_length >= COMMAND_CAPACITY)
    {
        DWORD error = GetLastError();

        printf("[FATAL] Could not resolve executable path. Error: %lu\n",
               error);

        write_log("FATAL", "Could not resolve executable path.");

        free(command);

        DeleteCriticalSection(&output_lock);
        DeleteCriticalSection(&log_lock);

        return 1;
    }

    STARTUPINFOA startup;
    PROCESS_INFORMATION process_info;

    ZeroMemory(&startup, sizeof(startup));
    ZeroMemory(&process_info, sizeof(process_info));

    startup.cb = sizeof(startup);

    HANDLE read_pipe = NULL;
    HANDLE write_pipe = NULL;

    HANDLE child_stdin = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE child_stdout = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE child_stderr = GetStdHandle(STD_ERROR_HANDLE);

    SECURITY_ATTRIBUTES security;

    ZeroMemory(&security, sizeof(security));

    security.nLength = sizeof(security);
    security.bInheritHandle = TRUE;

    DWORD creation_flags = 0;
    BOOL inherit_handles = TRUE;

    /* ========================================================
       INTERACTIVE MODE
       ======================================================== */

    if (interactive)
    {
        /*
           Pass the parent console handles directly.

           Do not redirect stdout or stderr into a pipe:
           the model needs an interactive terminal.
        */

        if (child_stdin == NULL ||
            child_stdin == INVALID_HANDLE_VALUE ||
            child_stdout == NULL ||
            child_stdout == INVALID_HANDLE_VALUE ||
            child_stderr == NULL ||
            child_stderr == INVALID_HANDLE_VALUE)
        {
            printf("[FATAL] Valid console standard handles are unavailable.\n");

            write_log(
                "FATAL",
                "Interactive standard handles unavailable."
            );

            free(command);

            DeleteCriticalSection(&output_lock);
            DeleteCriticalSection(&log_lock);

            return 1;
        }

        startup.dwFlags = STARTF_USESTDHANDLES;

        startup.hStdInput = child_stdin;
        startup.hStdOutput = child_stdout;
        startup.hStdError = child_stderr;
    }

    /* ========================================================
       CAPTURED MODE
       ======================================================== */

    else
    {
        if (!CreatePipe(
                &read_pipe,
                &write_pipe,
                &security,
                0))
        {
            DWORD error = GetLastError();

            printf("[FATAL] Pipe creation failed: %lu\n", error);

            write_log("FATAL", "Output pipe creation failed.");

            free(command);

            DeleteCriticalSection(&output_lock);
            DeleteCriticalSection(&log_lock);

            return 1;
        }

        if (!SetHandleInformation(
                read_pipe,
                HANDLE_FLAG_INHERIT,
                0))
        {
            DWORD error = GetLastError();

            printf("[FATAL] Could not protect pipe read handle: %lu\n",
                   error);

            write_log("FATAL", "Could not protect pipe read handle.");

            CloseHandle(read_pipe);
            CloseHandle(write_pipe);

            free(command);

            DeleteCriticalSection(&output_lock);
            DeleteCriticalSection(&log_lock);

            return 1;
        }

        startup.dwFlags = STARTF_USESTDHANDLES;

        startup.hStdInput = child_stdin;
        startup.hStdOutput = write_pipe;
        startup.hStdError = write_pipe;

        creation_flags = CREATE_NO_WINDOW;
    }

    /* ========================================================
       CREATE MODEL PROCESS
       ======================================================== */

    BOOL created = CreateProcessA(
        application_path,
        command,
        NULL,
        NULL,
        inherit_handles,
        creation_flags,
        NULL,
        NULL,
        &startup,
        &process_info
    );

    DWORD creation_error =
        created ? ERROR_SUCCESS : GetLastError();

    free(command);

    if (write_pipe != NULL)
    {
        CloseHandle(write_pipe);
        write_pipe = NULL;
    }

    if (!created)
    {
        printf("[FATAL] Process creation failed: %lu\n",
               creation_error);

        char message[256];

        snprintf(
            message,
            sizeof(message),
            "CreateProcessA failed. Windows error: %lu",
            creation_error
        );

        write_log("FATAL", message);

        if (read_pipe != NULL)
            CloseHandle(read_pipe);

        DeleteCriticalSection(&output_lock);
        DeleteCriticalSection(&log_lock);

        return 1;
    }

    write_log(
        "SESSION",
        interactive
            ? "Interactive model process started."
            : "Captured model process started."
    );

    printf("[OK] Model process launched.\n");

    if (interactive)
    {
        printf("[OK] Console inherited by model process.\n");
        printf("[OK] Resource monitoring active.\n");
        printf("[INFO] Interactive telemetry is being logged silently.\n\n");
    }
    else
    {
        printf("[OK] Output capture active.\n");
        printf("[OK] Resource monitoring active.\n\n");
    }

    /* ========================================================
       OUTPUT READER THREAD
       ======================================================== */

    HANDLE reader_handle = NULL;
    ReaderData reader_data;

    if (!interactive)
    {
        reader_data.pipe = read_pipe;

        uintptr_t thread = _beginthreadex(
            NULL,
            0,
            read_output,
            &reader_data,
            0,
            NULL
        );

        if (thread == 0)
        {
            printf("[FATAL] Output reader thread creation failed.\n");

            write_log(
                "FATAL",
                "Output reader thread creation failed."
            );

            if (!TerminateProcess(process_info.hProcess, 1))
            {
                write_log(
                    "WARNING",
                    "Could not terminate process after reader failure."
                );
            }

            WaitForSingleObject(
                process_info.hProcess,
                INFINITE
            );

            CloseHandle(read_pipe);
            CloseHandle(process_info.hThread);
            CloseHandle(process_info.hProcess);

            DeleteCriticalSection(&output_lock);
            DeleteCriticalSection(&log_lock);

            return 1;
        }

        reader_handle = (HANDLE)thread;
    }

    /* ========================================================
       WAIT AND MONITOR
       ======================================================== */

    int wait_success = wait_for_process(
        process_info.hProcess,
        interactive
    );

    /*
       Wait for captured output to finish processing.
    */

    if (reader_handle != NULL)
    {
        WaitForSingleObject(
            reader_handle,
            INFINITE
        );
    }

    DWORD exit_code = 0;

    BOOL exit_code_valid = GetExitCodeProcess(
        process_info.hProcess,
        &exit_code
    );

    /* ========================================================
       SESSION REPORT
       ======================================================== */

    printf("\n\n");

    printf("====================================================\n");
    printf("             SESSION TERMINATED\n");
    printf("====================================================\n");

    if (!wait_success)
    {
        printf(" Status            : MONITORING FAILURE\n");

        write_log(
            "FATAL",
            "Process monitoring ended after a wait failure."
        );
    }

    if (!exit_code_valid)
    {
        DWORD error = GetLastError();

        printf(" Could not retrieve process exit code.\n");
        printf(" Windows error: %lu\n", error);

        write_log(
            "FATAL",
            "Could not retrieve process exit code."
        );
    }
    else
    {
        printf(" Process exit code : %lu\n", exit_code);

        if (exit_code == 0)
        {
            printf(" Status            : SUCCESS\n");

            write_log(
                "SESSION",
                "Model exited successfully."
            );
        }
        else
        {
            printf(" Status            : NON-ZERO EXIT CODE\n");

            switch (exit_code)
            {
                case 1:
                    printf(" Interpretation    : Possible usage error.\n");
                    break;

                case 2:
                    printf(" Interpretation    : Agent or inference error.\n");
                    break;

                case 3:
                    printf(" Interpretation    : Other runtime error.\n");
                    break;

                case 4:
                    printf(" Interpretation    : Maximum iteration limit reached.\n");
                    break;

                default:
                    printf(" Interpretation    : Inspect diagnostics.log.\n");
                    break;
            }

            write_log(
                "SESSION",
                "Model exited with a non-zero status."
            );
        }
    }

    printf("\n Logs saved to:\n");
    printf("  > %s\n", LOG_FILE);
    printf("  > %s\n", CSV_FILE);

    /* ========================================================
       CLEANUP
       ======================================================== */

    if (reader_handle != NULL)
        CloseHandle(reader_handle);

    if (read_pipe != NULL)
        CloseHandle(read_pipe);

    CloseHandle(process_info.hThread);
    CloseHandle(process_info.hProcess);

    DeleteCriticalSection(&output_lock);
    DeleteCriticalSection(&log_lock);

    return (!wait_success ||
            !exit_code_valid ||
            exit_code != 0)
        ? 1
        : 0;
}
