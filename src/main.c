#define _POSIX_C_SOURCE 200809L

#include "commands.h"
#include "model.h"
#include "plan.h"
#include "registry.h"
#include "setup.h"
#include "sync.h"
#include "util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void print_usage(FILE *out)
{
    fprintf(out,
            "kpm %s - package/workspace manager for the k* kernel libraries\n"
            "\n"
            "Usage:\n"
            "  kpm [-C DIR] <command> [options]\n"
            "\n"
            "Commands:\n"
            "  init [DIR]\n"
            "      Create a kb hello kpm workspace in DIR (default: current directory).\n"
            "      Generates sources and a linker script; no Makefile or run.sh.\n"
            "  add NAME [--source SPEC] [--no-deps]\n"
            "      Add a package to the current workspace. Without --source, the\n"
            "      registry is queried and dependencies are added as well.\n"
            "  sync [--update] [--allow-dirty]\n"
            "      Pin package sources, generate artifacts, verify hashes and\n"
            "      install them into the workspace vendor directory.\n"
            "  plan [--target NAME]\n"
            "      Print compile and link commands without executing them.\n"
            "  build [--target NAME]\n"
            "      Build the selected target (default: workspace default).\n"
            "  clean [--target NAME]\n"
            "      Remove build graph outputs for one target, or all targets.\n"
            "  setup [options]\n"
            "      First-time setup: host musl toolchain, QEMU and shell PATH.\n"
            "  run [--target NAME]\n"
            "      Run the selected target.\n"
            "  test-matrix\n"
            "      Build and run every target in the workspace.\n"
            "  tree\n"
            "      Print the locked package dependency tree.\n"
            "  list\n"
            "      List packages in the configured registry.\n"
            "  explain NAME\n"
            "      Explain a package from the configured registry (alias: info).\n"
            "  doctor\n"
            "      Check the lockfile, target configs and vendored artifacts.\n"
            "  help\n"
            "      Show this help.\n"
            "  version\n"
            "      Show the kpm version.\n"
            "\n"
            "Global options:\n"
            "  -C DIR        Change to DIR before looking for kpm.toml.\n"
            "  -h, --help    Show this help.\n"
            "  -V, --version Show the kpm version.\n",
            KPM_VERSION);
}

static int usage_error(const char *message)
{
    if (message != NULL)
        fprintf(stderr, "kpm: %s\n", message);
    fprintf(stderr, "Try 'kpm --help' for usage.\n");
    return 2;
}

static int parse_build_or_run(int argc, char **argv, int first,
                              const char **target)
{
    for (int i = first; i < argc; i++) {
        const char *arg = argv[i];

        if (strcmp(arg, "--target") == 0) {
            if (i + 1 >= argc || *target != NULL)
                return -1;
            *target = argv[++i];
        } else if (strncmp(arg, "--target=", 9U) == 0) {
            if (*target != NULL || arg[9] == '\0')
                return -1;
            *target = arg + 9;
        } else {
            return -1;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    int index = 1;
    const char *command;
    KpWorkspace workspace;

    while (index < argc) {
        if (strcmp(argv[index], "-C") == 0) {
            if (index + 1 >= argc)
                return usage_error("-C requires a directory");
            if (chdir(argv[index + 1]) != 0)
                kp_die("cannot change directory to '%s': %s",
                       argv[index + 1], strerror(errno));
            index += 2;
        } else if (strcmp(argv[index], "-h") == 0 ||
                   strcmp(argv[index], "--help") == 0) {
            print_usage(stdout);
            return 0;
        } else if (strcmp(argv[index], "-V") == 0 ||
                   strcmp(argv[index], "--version") == 0) {
            printf("kpm %s\n", KPM_VERSION);
            return 0;
        } else if (argv[index][0] == '-') {
            return usage_error("unknown global option");
        } else {
            break;
        }
    }
    if (index >= argc) {
        if (isatty(STDIN_FILENO) && isatty(STDOUT_FILENO) &&
            !kp_setup_is_configured()) {
            int rc;

            printf("kpm: no setup configuration found; starting first-time setup\n");
            rc = kp_cmd_setup(0, NULL);

            if (rc != 0)
                return rc;
            print_usage(stdout);
            return 0;
        }
        return usage_error("missing command");
    }
    command = argv[index++];
    if (strcmp(command, "help") == 0) {
        print_usage(stdout);
        return 0;
    }
    if (strcmp(command, "version") == 0) {
        printf("kpm %s\n", KPM_VERSION);
        return 0;
    }
    /* Internal helper used by shell completion. */
    if (strcmp(command, "__targets") == 0) {
        if (index != argc)
            return usage_error("__targets takes no options");
        kp_workspace_load(".", &workspace);
        for (size_t i = 0; i < workspace.target_count; i++)
            printf("%s\n", workspace.targets[i].name);
        kp_workspace_free(&workspace);
        return 0;
    }

    if (strcmp(command, "setup") == 0)
        return kp_cmd_setup(argc - index, argv + index);
    if (strcmp(command, "init") == 0) {
        const char *destination = NULL;

        if (index < argc)
            destination = argv[index++];
        if (index != argc)
            return usage_error("init takes at most one directory");
        return kp_cmd_init(destination);
    }
    if (strcmp(command, "add") == 0) {
        const char *name = NULL;
        const char *source = NULL;
        bool no_deps = false;
        int rc;

        for (int i = index; i < argc; i++) {
            if (strcmp(argv[i], "--source") == 0) {
                if (i + 1 >= argc || source != NULL)
                    return usage_error("add --source requires one argument");
                source = argv[++i];
            } else if (strncmp(argv[i], "--source=", 9U) == 0) {
                if (source != NULL || argv[i][9] == '\0')
                    return usage_error("add --source requires one argument");
                source = argv[i] + 9;
            } else if (strcmp(argv[i], "--no-deps") == 0) {
                no_deps = true;
            } else if (argv[i][0] == '-') {
                return usage_error("unknown add option");
            } else if (name == NULL) {
                name = argv[i];
            } else {
                return usage_error("add takes exactly one package name");
            }
        }
        if (name == NULL)
            return usage_error("add requires a package name");
        kp_workspace_load(".", &workspace);
        rc = kp_cmd_add(&workspace, name, source, no_deps);
        kp_workspace_free(&workspace);
        return rc;
    }
    if (strcmp(command, "sync") == 0) {
        bool update = false;
        bool allow_dirty = false;

        for (int i = index; i < argc; i++) {
            if (strcmp(argv[i], "--update") == 0)
                update = true;
            else if (strcmp(argv[i], "--allow-dirty") == 0)
                allow_dirty = true;
            else
                return usage_error("unknown sync option");
        }
        kp_workspace_load(".", &workspace);
        kp_sync(&workspace, update, allow_dirty);
        kp_workspace_free(&workspace);
        return 0;
    }
    if (strcmp(command, "plan") == 0 || strcmp(command, "build") == 0 ||
        strcmp(command, "run") == 0 || strcmp(command, "clean") == 0) {
        const char *target = NULL;
        int rc;

        if (parse_build_or_run(argc, argv, index, &target) != 0)
            return usage_error("invalid plan/build/clean/run options");
        kp_workspace_load(".", &workspace);
        if (strcmp(command, "plan") == 0)
            rc = kp_cmd_plan(&workspace, target);
        else if (strcmp(command, "build") == 0)
            rc = kp_cmd_build(&workspace, target);
        else if (strcmp(command, "clean") == 0)
            rc = kp_cmd_clean(&workspace, target);
        else
            rc = kp_cmd_run(&workspace, target);
        kp_workspace_free(&workspace);
        return rc;
    }
    if (strcmp(command, "test-matrix") == 0) {
        int rc;

        if (index != argc)
            return usage_error("test-matrix takes no options");
        kp_workspace_load(".", &workspace);
        rc = kp_cmd_test_matrix(&workspace);
        kp_workspace_free(&workspace);
        return rc;
    }
    if (strcmp(command, "tree") == 0) {
        int rc;

        if (index != argc)
            return usage_error("tree takes no options");
        kp_workspace_load(".", &workspace);
        rc = kp_cmd_tree(&workspace);
        kp_workspace_free(&workspace);
        return rc;
    }
    if (strcmp(command, "doctor") == 0) {
        int rc;

        if (index != argc)
            return usage_error("doctor takes no options");
        kp_workspace_load(".", &workspace);
        rc = kp_cmd_doctor(&workspace);
        kp_workspace_free(&workspace);
        return rc;
    }
    if (strcmp(command, "list") == 0) {
        int rc;

        if (index != argc)
            return usage_error("list takes no options");
        kp_workspace_load(".", &workspace);
        rc = kp_cmd_list(&workspace);
        kp_workspace_free(&workspace);
        return rc;
    }
    if (strcmp(command, "explain") == 0 || strcmp(command, "info") == 0) {
        const char *name;
        int rc;

        if (index + 1 != argc)
            return usage_error("explain requires exactly one package name");
        name = argv[index];
        kp_workspace_load(".", &workspace);
        rc = kp_cmd_explain(&workspace, name);
        kp_workspace_free(&workspace);
        return rc;
    }
    {
        char message[256];

        snprintf(message, sizeof(message), "unknown command '%s'", command);
        return usage_error(message);
    }
}
