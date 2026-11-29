
#define _XOPEN_SOURCE 700

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <limits.h>
#include <errno.h>

static int copy_file(const char *src, const char *dst) {
    FILE *in = fopen(src, "rb");
    if (!in) {
        perror(src);
        return 1;
    }

    FILE *out = fopen(dst, "wb");
    if (!out) {
        perror(dst);
        fclose(in);
        return 1;
    }

    char buffer[8192];
    size_t n;
    int failed = 0;

    while ((n = fread(buffer, 1, sizeof(buffer), in)) > 0) {
        if (fwrite(buffer, 1, n, out) != n) {
            failed = 1;
            break;
        }
    }

    if (ferror(in))
        failed = 1;

    fclose(in);

    if (fclose(out) != 0)
        failed = 1;

    return failed;
}

static int run_command(char *const args[], const char *directory) {
    pid_t pid = fork();

    if (pid < 0) {
        perror("fork");
        return 1;
    }

    if (pid == 0) {
        if (chdir(directory) != 0) {
            perror("chdir");
            _exit(1);
        }

        execvp(args[0], args);
        perror(args[0]);
        _exit(127);
    }

    int status;

    if (waitpid(pid, &status, 0) < 0) {
        perror("waitpid");
        return 1;
    }

    return !WIFEXITED(status) || WEXITSTATUS(status) != 0;
}

/* Resolve an explicit path or search PATH for python0. */
static int find_python(const char *requested,
                       char *result,
                       size_t result_size) {
    if (strchr(requested, '/')) {
        if (!realpath(requested, result)) {
            perror(requested);
            return 1;
        }

        return access(result, X_OK) != 0;
    }

    const char *path = getenv("PATH");

    if (!path)
        return 1;

    char *copy = strdup(path);

    if (!copy)
        return 1;

    char *saveptr = NULL;
    char *entry = strtok_r(copy, ":", &saveptr);

    while (entry) {
        char candidate[PATH_MAX];

        snprintf(candidate, sizeof(candidate),
                 "%s/%s", *entry ? entry : ".", requested);

        if (access(candidate, X_OK) == 0 &&
            realpath(candidate, result)) {
            free(copy);
            return 0;
        }

        entry = strtok_r(NULL, ":", &saveptr);
    }

    free(copy);
    return 1;
}

static const char *launcher_code =
"#include <stdio.h>\n"
"#include <stdlib.h>\n"
"#include <unistd.h>\n"
"#include <fcntl.h>\n"
"#include <string.h>\n"
"#include <sys/stat.h>\n"
"#include <sys/wait.h>\n"
"#include <limits.h>\n"
"#include <errno.h>\n"
"\n"
"extern unsigned char _binary_payload_python_start[];\n"
"extern unsigned char _binary_payload_python_end[];\n"
"extern unsigned char _binary_payload_script_start[];\n"
"extern unsigned char _binary_payload_script_end[];\n"
"\n"
"static int write_file(const char *path, unsigned char *data, size_t size, mode_t mode) {\n"
"    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);\n"
"    if (fd < 0) return 1;\n"
"    size_t offset = 0;\n"
"    while (offset < size) {\n"
"        ssize_t n = write(fd, data + offset, size - offset);\n"
"        if (n <= 0) { close(fd); return 1; }\n"
"        offset += (size_t)n;\n"
"    }\n"
"    close(fd);\n"
"    return 0;\n"
"}\n"
"\n"
"int main(int argc, char **argv) {\n"
"    char directory[] = \"/tmp/pyinstaller09-XXXXXX\";\n"
"    if (!mkdtemp(directory)) { perror(\"mkdtemp\"); return 1; }\n"
"    char interpreter[PATH_MAX], script[PATH_MAX];\n"
"    snprintf(interpreter, sizeof(interpreter), \"%s/python0\", directory);\n"
"    snprintf(script, sizeof(script), \"%s/program.py\", directory);\n"
"    size_t python_size = _binary_payload_python_end - _binary_payload_python_start;\n"
"    size_t script_size = _binary_payload_script_end - _binary_payload_script_start;\n"
"    if (write_file(interpreter, _binary_payload_python_start, python_size, 0700) ||\n"
"        write_file(script, _binary_payload_script_start, script_size, 0600)) {\n"
"        fprintf(stderr, \"Failed to extract application.\\n\");\n"
"        unlink(interpreter); unlink(script); rmdir(directory); return 1;\n"
"    }\n"
"    char **args = calloc((size_t)argc + 2, sizeof(char *));\n"
"    if (!args) { perror(\"calloc\"); unlink(interpreter); unlink(script); rmdir(directory); return 1; }\n"
"    args[0] = interpreter;\n"
"    args[1] = script;\n"
"    for (int i = 1; i < argc; i++) args[i + 1] = argv[i];\n"
"    args[argc + 1] = NULL;\n"
"    pid_t pid = fork();\n"
"    if (pid < 0) { perror(\"fork\"); return 1; }\n"
"    if (pid == 0) { execv(interpreter, args); perror(\"execv\"); _exit(127); }\n"
"    int status;\n"
"    pid_t result;\n"
"    do { result = waitpid(pid, &status, 0); } while (result < 0 && errno == EINTR);\n"
"    if (result < 0) { perror(\"waitpid\"); return 1; }\n"
"    unlink(interpreter); unlink(script); rmdir(directory); free(args);\n"
"    if (WIFEXITED(status)) return WEXITSTATUS(status);\n"
"    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);\n"
"    return 1;\n"
"}\n";


int main(int argc, char **argv) {

    const char *python_requested = "python0";
    const char *script = NULL;
    const char *custom_name = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--python") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "--python requires a path\n");
                return 1;
            }

            python_requested = argv[i];
        }
        else if (argv[i][0] == '-') {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        }
        else if (!script) {
            script = argv[i];
        }
        else {
            fprintf(stderr, "Unexpected argument: %s\n", argv[i]);
            return 1;
        }
    }

    if (!script) {
        printf("PyInstaller09 v0.4\n");
        printf("Usage: pyinstaller09 [options] <script.py>\n");
        printf("Options:\n");
        printf("  --python PATH   Select Python interpreter\n");
        return 1;
    }


    char python[PATH_MAX];

    if (find_python(python_requested,
                    python, sizeof(python))) {
        fprintf(stderr, "Cannot find executable: %s\n",
                python_requested);
        return 1;
    }

    struct stat info;

    if (stat(script, &info) != 0 || !S_ISREG(info.st_mode)) {
        fprintf(stderr, "Script not found: %s\n", script);
        return 1;
    }

    char cwd[PATH_MAX];

    if (!getcwd(cwd, sizeof(cwd))) {
        perror("getcwd");
        return 1;
    }

    const char *filename = strrchr(script, '/');
    filename = filename ? filename + 1 : script;

    char appname[256];
    snprintf(appname, sizeof(appname), "%s", filename);

    char *extension = strrchr(appname, '.');

    *extension = '\0';

    if (mkdir("dist", 0755) != 0 && errno != EEXIST) {
        perror("mkdir dist");
        return 1;
    }

    char output[PATH_MAX];

    snprintf(output, sizeof(output),
             "%s/dist/%s", cwd, appname);

    char build_template[] = "/tmp/pyinstaller09-build-XXXXXX";
    char *build = mkdtemp(build_template);

    char launcher_path[PATH_MAX];

    snprintf(launcher_path, sizeof(launcher_path),
            "%s/launcher.c", build);

    FILE *launcher_file = fopen(launcher_path, "w");

    if (!launcher_file) {
        perror("launcher.c");
        return 1;
    }

    if (fputs(launcher_code, launcher_file) == EOF) {
        perror("Writing launcher source");
        fclose(launcher_file);
        return 1;
    }

    fclose(launcher_file);

    if (!build) {
        perror("mkdtemp");
        return 1;
    }

    char python_copy[PATH_MAX];
    char script_copy[PATH_MAX];

    snprintf(python_copy, sizeof(python_copy),
             "%s/payload_python", build);

    snprintf(script_copy, sizeof(script_copy),
             "%s/payload_script", build);

    printf("[1/5] Copying interpreter: %s\n", python);

    if (copy_file(python, python_copy))
        return 1;

    printf("[2/5] Copying script...\n");

    if (copy_file(script, script_copy))
        return 1;

    char *python_ld[] = {
        "ld", "-r", "-b", "binary",
        "payload_python", "-o", "python_blob.o", NULL
    };

    printf("[3/5] Embedding interpreter...\n");

    if (run_command(python_ld, build))
        return 1;

    char *script_ld[] = {
        "ld", "-r", "-b", "binary",
        "payload_script", "-o", "script_blob.o", NULL
    };

    printf("[4/5] Embedding script...\n");

    if (run_command(script_ld, build))
        return 1;

    char *gcc_args[] = {
        "gcc", "-O2", "-Wall", "-Wextra",
        launcher_path,
        "python_blob.o",
        "script_blob.o",
        "-o", output,
        NULL
    };

    printf("[5/5] Linking executable...\n");

    if (run_command(gcc_args, build))
        return 1;

    chmod(output, 0755);

    unlink(python_copy);
    unlink(script_copy);

    char path[PATH_MAX];

    snprintf(path, sizeof(path), "%s/python_blob.o", build);
    unlink(path);

    snprintf(path, sizeof(path), "%s/script_blob.o", build);
    unlink(path);

    rmdir(build);
    unlink(launcher_path);
    printf("\nSuccessfully created executable!\n");
    printf("Interpreter: %s\n", python);
    printf("Output: %s\n", output);

    return 0;
}
