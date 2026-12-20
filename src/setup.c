#define _POSIX_C_SOURCE 200809L

#include "setup.h"

#include "toml.h"
#include "util.h"

#include <errno.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

typedef struct {
    const char *name;
    const char *triplet;
    const char *gcc;
    const char *qemu;
    const char *apt_package;
} SetupArch;

static const SetupArch setup_archs[] = {
    {"x86_64", "x86_64-linux-musl-cross", "x86_64-linux-musl-gcc",
     "qemu-system-x86_64", "qemu-system-x86"},
    {"aarch64", "aarch64-linux-musl-cross", "aarch64-linux-musl-gcc",
     "qemu-system-aarch64", "qemu-system-arm"},
    {"riscv64", "riscv64-linux-musl-cross", "riscv64-linux-musl-gcc",
     "qemu-system-riscv64", "qemu-system-misc"},
};

static const size_t setup_arch_count =
    sizeof(setup_archs) / sizeof(setup_archs[0]);

typedef struct {
    char *home;
    char *config_dir;
    char *config_path;
    char *env_path;
    char *cache_dir;
    char *toolchain_dir;
    char *toolchain_source;
    char *shell_rc;
    char *default_shell_rc;
    KpStrVec toolchains;
    int qemu_mode;   /* -1 ask, 0 skip, 1 apt */
    int write_env;   /* -1 ask, 0 no, 1 yes */
    bool yes;
    bool interactive;
} SetupOptions;

typedef struct {
    char *cache_dir;
    char *shell_rc;
    KpStrVec toolchains;
    bool toolchains_present;
    int write_env;
} SetupConfig;

static const SetupArch *setup_find_arch(const char *name)
{
    for (size_t i = 0U; i < setup_arch_count; i++) {
        if (strcmp(setup_archs[i].name, name) == 0)
            return &setup_archs[i];
    }
    return NULL;
}

static const SetupArch *setup_host_arch(void)
{
#if defined(__x86_64__) || defined(_M_X64)
    return setup_find_arch("x86_64");
#elif defined(__aarch64__)
    return setup_find_arch("aarch64");
#elif defined(__riscv) && defined(__riscv_xlen) && (__riscv_xlen == 64)
    return setup_find_arch("riscv64");
#else
    return NULL;
#endif
}

/* 未知主机架构时仍给出一个保守的默认值，方便用户至少完成一次安装。 */
static const SetupArch *setup_default_arch(void)
{
    const SetupArch *host = setup_host_arch();

    return host != NULL ? host : &setup_archs[0];
}

static char *setup_home_dir(void)
{
    const char *home = getenv("HOME");
    struct passwd *pw;

    if (home != NULL && home[0] != '\0')
        return kp_strdup(home);
    pw = getpwuid(getuid());
    if (pw != NULL && pw->pw_dir != NULL && pw->pw_dir[0] != '\0')
        return kp_strdup(pw->pw_dir);
    kp_die("cannot determine home directory; set HOME");
}

static bool setup_executable_path(char **path_out)
{
    char buffer[4096];
    ssize_t len = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1U);

    if (len < 0 || (size_t)len >= sizeof(buffer))
        return false;
    buffer[len] = '\0';
    *path_out = kp_strdup(buffer);
    return true;
}

static char *setup_default_shell_rc(const char *home)
{
    const char *shell = getenv("SHELL");
    const char *name = shell != NULL ? strrchr(shell, '/') : NULL;

    if (name != NULL)
        name++;
    else
        name = shell;
    if (name != NULL && strcmp(name, "zsh") == 0)
        return kp_path_join(home, ".zshrc");
    if (name != NULL && strcmp(name, "bash") == 0)
        return kp_path_join(home, ".bashrc");
    return kp_path_join(home, ".profile");
}

static char *setup_config_dir(const char *home)
{
    const char *override = getenv("KPM_CONFIG_DIR");
    const char *xdg = getenv("XDG_CONFIG_HOME");

    if (override != NULL && override[0] != '\0')
        return kp_strdup(override);
    if (xdg != NULL && xdg[0] != '\0') {
        char *base = kp_path_join(xdg, "kpm");
        return base;
    }
    return kp_path_join(home, ".config/kpm");
}

static char *setup_default_cache(const char *home, const SetupConfig *config)
{
    const char *env = getenv("KPM_CACHE_DIR");
    const char *xdg = getenv("XDG_CACHE_HOME");
    char *base;

    if (env != NULL && env[0] != '\0')
        return kp_strdup(env);
    if (config->cache_dir != NULL)
        return kp_strdup(config->cache_dir);
    if (xdg != NULL && xdg[0] != '\0')
        return kp_path_join(xdg, "kpm");
    base = kp_path_join(home, ".cache/kpm");
    return base;
}

static char *setup_expand_path(const SetupOptions *options, const char *path)
{
    if (path[0] != '~')
        return kp_strdup(path);
    if (path[1] == '\0')
        return kp_strdup(options->home);
    if (path[1] == '/') {
        char *suffix = kp_path_join(options->home, path + 2);
        return suffix;
    }
    return kp_strdup(path);
}

static char *setup_abs_dir(const SetupOptions *options, const char *path,
                           const char *label)
{
    char *expanded = setup_expand_path(options, path);
    char *real;

    if (expanded[0] == '\0')
        kp_die("%s must not be empty", label);
    if (kp_mkdir_p(expanded) != 0)
        kp_die("cannot create %s '%s': %s", label, expanded, strerror(errno));
    real = kp_realpath_owned(expanded);
    if (real == NULL)
        kp_die("cannot resolve %s '%s': %s", label, expanded, strerror(errno));
    free(expanded);
    return real;
}

static void setup_read_config(const char *path, SetupConfig *config)
{
    TomlDoc doc;
    char error[256];
    const TomlEntry *entry;

    memset(config, 0, sizeof(*config));
    config->write_env = -1;
    kp_strvec_init(&config->toolchains);
    if (!kp_path_exists(path))
        return;
    if (toml_parse_file(path, &doc, error, sizeof(error)) != 0)
        kp_die("%s: %s", path, error);
    entry = toml_get(&doc, "setup", -1, "cache_dir");
    if (entry != NULL && entry->value.type == TOML_STRING)
        config->cache_dir = kp_strdup(entry->value.string);
    entry = toml_get(&doc, "setup", -1, "shell_rc");
    if (entry != NULL && entry->value.type == TOML_STRING)
        config->shell_rc = kp_strdup(entry->value.string);
    entry = toml_get(&doc, "setup", -1, "write_env");
    if (entry != NULL && entry->value.type == TOML_BOOL)
        config->write_env = entry->value.boolean ? 1 : 0;
    entry = toml_get(&doc, "setup", -1, "toolchains");
    if (entry != NULL && entry->value.type == TOML_ARRAY) {
        config->toolchains_present = true;
        for (size_t i = 0U; i < entry->value.count; i++) {
            if (entry->value.items[i].type == TOML_STRING &&
                setup_find_arch(entry->value.items[i].string) != NULL)
                kp_strvec_push(&config->toolchains,
                               entry->value.items[i].string);
        }
    }
    toml_free(&doc);
}

static void setup_config_free(SetupConfig *config)
{
    free(config->cache_dir);
    free(config->shell_rc);
    kp_strvec_free(&config->toolchains);
}

static bool setup_prompt_yes_no(const char *question, bool default_yes)
{
    char line[256];

    for (;;) {
        printf("%s [%s]: ", question, default_yes ? "Y/n" : "y/N");
        fflush(stdout);
        if (fgets(line, sizeof(line), stdin) == NULL)
            return default_yes;
        if (strcmp(line, "\n") == 0 || strcmp(line, "\r\n") == 0 ||
            strcmp(line, "\r") == 0)
            return default_yes;
        if (line[0] == 'y' || line[0] == 'Y')
            return true;
        if (line[0] == 'n' || line[0] == 'N')
            return false;
        printf("Please answer y or n.\n");
    }
}

static char *setup_prompt_text(const char *label, const char *default_value)
{
    char line[4096];
    size_t len;

    printf("%s [%s]: ", label, default_value != NULL ? default_value : "");
    fflush(stdout);
    if (fgets(line, sizeof(line), stdin) == NULL)
        return kp_strdup(default_value != NULL ? default_value : "");
    len = strlen(line);
    while (len > 0U && (line[len - 1U] == '\n' || line[len - 1U] == '\r'))
        line[--len] = '\0';
    if (len == 0U)
        return kp_strdup(default_value != NULL ? default_value : "");
    return kp_strdup(line);
}

static void setup_clear_toolchains(SetupOptions *options)
{
    kp_strvec_free(&options->toolchains);
    kp_strvec_init(&options->toolchains);
}

static void setup_add_toolchain(SetupOptions *options, const char *name)
{
    if (!kp_strvec_contains(&options->toolchains, name))
        kp_strvec_push(&options->toolchains, name);
}

static void setup_parse_toolchains(SetupOptions *options, const char *spec)
{
    char *copy = kp_strdup(spec);
    char *save = NULL;
    char *token;

    setup_clear_toolchains(options);
    if (strcmp(spec, "none") == 0 || spec[0] == '\0')
        goto done;
    if (strcmp(spec, "all") == 0) {
        for (size_t i = 0U; i < setup_arch_count; i++)
            setup_add_toolchain(options, setup_archs[i].name);
        goto done;
    }
    for (token = strtok_r(copy, ",", &save); token != NULL;
         token = strtok_r(NULL, ",", &save)) {
        char *trimmed = kp_trim_owned(kp_strdup(token));
        const SetupArch *arch;

        if (trimmed[0] == '\0') {
            free(trimmed);
            continue;
        }
        if (strcmp(trimmed, "host") == 0) {
            arch = setup_default_arch();
        } else {
            arch = setup_find_arch(trimmed);
        }
        if (arch == NULL)
            kp_die("unknown toolchain architecture '%s'", trimmed);
        setup_add_toolchain(options, arch->name);
        free(trimmed);
    }
done:
    free(copy);
}

static char *setup_join_toolchains(const KpStrVec *toolchains)
{
    KpStr out;

    kp_str_init(&out);
    for (size_t i = 0U; i < toolchains->len; i++) {
        if (i != 0U)
            kp_str_putc(&out, ',');
        kp_str_puts(&out, toolchains->items[i]);
    }
    return kp_str_take(&out);
}

static bool setup_program_in_path(const char *name)
{
    const char *path = getenv("PATH");
    char *copy;
    char *save = NULL;
    char *dir;
    bool found = false;

    if (strchr(name, '/') != NULL)
        return access(name, X_OK) == 0;
    copy = kp_strdup(path != NULL && path[0] != '\0' ? path : "/usr/bin:/bin");
    for (dir = strtok_r(copy, ":", &save); dir != NULL;
         dir = strtok_r(NULL, ":", &save)) {
        char *candidate = kp_path_join(dir, name);

        if (access(candidate, X_OK) == 0) {
            found = true;
            free(candidate);
            break;
        }
        free(candidate);
    }
    free(copy);
    return found;
}

static bool setup_apt_available(void)
{
    if (!setup_program_in_path("apt-get"))
        return false;
    if (geteuid() == 0)
        return true;
    return setup_program_in_path("sudo");
}

static bool setup_report_missing_host_tools(void)
{
    static const char *const tools[] = {
        "git", "curl", "tar", "gzip", "cc", "ar", "objcopy", "make", "python3",
    };
    bool missing = false;

    for (size_t i = 0U; i < sizeof(tools) / sizeof(tools[0]); i++) {
        if (setup_program_in_path(tools[i]))
            continue;
        if (!missing)
            fprintf(stderr, "kpm: warning: missing host tools:");
        fprintf(stderr, " %s", tools[i]);
        missing = true;
    }
    if (!missing)
        return true;
    fprintf(stderr, "\n");
    fprintf(stderr,
            "kpm: install on Debian/Ubuntu: sudo apt-get install -y "
            "build-essential python3 git curl ca-certificates\n");
    return false;
}

static void setup_shell_quote(KpStr *out, const char *value)
{
    kp_str_putc(out, '\'');
    for (const char *cursor = value; *cursor != '\0'; cursor++) {
        if (*cursor == '\'')
            kp_str_puts(out, "'\\''");
        else
            kp_str_putc(out, *cursor);
    }
    kp_str_putc(out, '\'');
}

static void setup_toml_quote(KpStr *out, const char *value)
{
    kp_str_putc(out, '"');
    for (const char *cursor = value; *cursor != '\0'; cursor++) {
        if (*cursor == '"' || *cursor == '\\')
            kp_str_putc(out, '\\');
        if (*cursor == '\n')
            kp_str_puts(out, "\\n");
        else if (*cursor == '\t')
            kp_str_puts(out, "\\t");
        else if (*cursor == '\r')
            kp_str_puts(out, "\\r");
        else
            kp_str_putc(out, *cursor);
    }
    kp_str_putc(out, '"');
}

static void setup_download(SetupOptions *options, const SetupArch *arch,
                           char **tarball_out)
{
    char *downloads = kp_path_join(options->cache_dir, "downloads");
    KpStr name;
    char *tarball;
    KpStr url;
    KpStr part;
    int rc;

    kp_str_init(&name);
    kp_str_puts(&name, arch->triplet);
    kp_str_puts(&name, ".tgz");
    tarball = kp_path_join(downloads, name.data);
    kp_str_free(&name);
    if (kp_path_exists(tarball)) {
        *tarball_out = tarball;
        free(downloads);
        return;
    }
    if (!setup_program_in_path("curl"))
        kp_die("curl is required to download the %s musl toolchain", arch->name);
    if (kp_mkdir_p(downloads) != 0)
        kp_die("cannot create download cache '%s': %s", downloads,
               strerror(errno));
    kp_str_init(&url);
    kp_str_printf(&url, "https://musl.cc/%s.tgz", arch->triplet);
    kp_str_init(&part);
    kp_str_puts(&part, tarball);
    kp_str_puts(&part, ".part");
    unlink(part.data);
    printf("kpm: downloading %s\n", url.data);
    {
        char *argv[] = {"curl", "-fL", "--retry", "2", "-o", part.data,
                        url.data, NULL};
        rc = kp_run(NULL, argv, NULL, 0U, NULL);
    }
    if (rc != 0) {
        unlink(part.data);
        kp_die("failed to download %s", url.data);
    }
    if (rename(part.data, tarball) != 0)
        kp_die("cannot store %s: %s", tarball, strerror(errno));
    kp_str_free(&url);
    kp_str_free(&part);
    free(downloads);
    *tarball_out = tarball;
}

static char *setup_toolchain_tarball(SetupOptions *options,
                                     const SetupArch *arch)
{
    if (options->toolchain_source != NULL) {
        KpStr name;
        char *path;

        kp_str_init(&name);
        kp_str_puts(&name, arch->triplet);
        kp_str_puts(&name, ".tgz");
        path = kp_path_join(options->toolchain_source, name.data);
        kp_str_free(&name);
        if (!kp_path_exists(path))
            kp_die("missing local toolchain archive '%s'", path);
        return path;
    } else {
        char *tarball = NULL;
        setup_download(options, arch, &tarball);
        return tarball;
    }
}

static void setup_install_toolchain(SetupOptions *options,
                                    const SetupArch *arch)
{
    char *install_dir = kp_path_join(options->toolchain_dir, arch->triplet);
    char *gcc_name = kp_path_join("bin", arch->gcc);
    char *compiler = kp_path_join(install_dir, gcc_name);
    char *tarball;
    char *argv[6];

    if (access(compiler, X_OK) == 0) {
        printf("kpm: toolchain %s already installed at %s\n", arch->name,
               install_dir);
        free(compiler);
        free(gcc_name);
        free(install_dir);
        return;
    }
    if (!setup_program_in_path("tar") || !setup_program_in_path("gzip"))
        kp_die("tar and gzip are required to unpack the %s toolchain",
               arch->name);
    tarball = setup_toolchain_tarball(options, arch);
    if (kp_path_exists(install_dir) && kp_rm_rf(install_dir) != 0)
        kp_die("cannot remove incomplete toolchain '%s': %s", install_dir,
               strerror(errno));
    if (kp_mkdir_p(options->toolchain_dir) != 0)
        kp_die("cannot create toolchain directory '%s': %s",
               options->toolchain_dir, strerror(errno));
    argv[0] = "tar";
    argv[1] = "-xzf";
    argv[2] = tarball;
    argv[3] = "-C";
    argv[4] = options->toolchain_dir;
    argv[5] = NULL;
    printf("kpm: installing %s musl toolchain\n", arch->name);
    if (kp_run(NULL, argv, NULL, 0U, NULL) != 0)
        kp_die("failed to extract %s", tarball);
    if (access(compiler, X_OK) != 0)
        kp_die("toolchain %s did not provide %s", arch->name, compiler);
    printf("kpm: toolchain %s installed at %s\n", arch->name, install_dir);
    free(tarball);
    free(compiler);
    free(gcc_name);
    free(install_dir);
}

static bool setup_install_qemu_with_apt(const KpStrVec *packages)
{
    char *argv[16];
    size_t n = 0U;
    bool need_sudo = geteuid() != 0;
    int update_rc;
    int install_rc;

    if (!setup_program_in_path("apt-get")) {
        fprintf(stderr, "kpm: apt-get not found; skip QEMU installation\n");
        return false;
    }
    if (need_sudo && !setup_program_in_path("sudo")) {
        fprintf(stderr, "kpm: sudo not found; skip QEMU installation\n");
        return false;
    }
    if (need_sudo)
        argv[n++] = "sudo";
    argv[n++] = "apt-get";
    argv[n++] = "update";
    argv[n] = NULL;
    printf("kpm: running apt-get update\n");
    update_rc = kp_run(NULL, argv, NULL, 0U, NULL);
    n = 0U;
    if (need_sudo)
        argv[n++] = "sudo";
    argv[n++] = "apt-get";
    argv[n++] = "install";
    argv[n++] = "-y";
    for (size_t i = 0U; i < packages->len; i++)
        argv[n++] = packages->items[i];
    argv[n] = NULL;
    printf("kpm: installing QEMU via apt-get\n");
    install_rc = kp_run(NULL, argv, NULL, 0U, NULL);
    return update_rc == 0 && install_rc == 0;
}

static bool setup_ensure_qemu(SetupOptions *options)
{
    KpStrVec packages;
    KpStrVec missing_bins;
    bool missing = false;
    bool installed;

    kp_strvec_init(&packages);
    kp_strvec_init(&missing_bins);
    if (options->toolchains.len == 0U) {
        printf("kpm: no toolchains selected; skipping QEMU\n");
        kp_strvec_free(&packages);
        kp_strvec_free(&missing_bins);
        return true;
    }
    for (size_t i = 0U; i < options->toolchains.len; i++) {
        const SetupArch *arch = setup_find_arch(options->toolchains.items[i]);

        if (arch == NULL)
            continue;
        if (!setup_program_in_path(arch->qemu)) {
            missing = true;
            kp_strvec_push_owned(&missing_bins, kp_strdup(arch->qemu));
            if (!kp_strvec_contains(&packages, arch->apt_package))
                kp_strvec_push(&packages, arch->apt_package);
        }
    }
    if (!missing) {
        printf("kpm: QEMU is already available for selected architectures\n");
        kp_strvec_free(&packages);
        kp_strvec_free(&missing_bins);
        return true;
    }
    for (size_t i = 0U; i < missing_bins.len; i++)
        printf("kpm: missing QEMU binary: %s\n", missing_bins.items[i]);
    if (packages.len > 0U) {
        printf("kpm: required apt packages:");
        for (size_t i = 0U; i < packages.len; i++)
            printf(" %s", packages.items[i]);
        printf("\n");
    }
    if (options->qemu_mode < 0) {
        if (options->interactive) {
            if (!setup_apt_available()) {
                fprintf(stderr,
                        "kpm: apt-get/sudo not available; install missing QEMU manually:\n");
                fprintf(stderr, "kpm:   sudo apt-get update && sudo apt-get install -y");
                for (size_t i = 0U; i < packages.len; i++)
                    fprintf(stderr, " %s", packages.items[i]);
                fprintf(stderr, "\n");
                options->qemu_mode = 0;
            } else {
                options->qemu_mode = setup_prompt_yes_no(
                    "Install missing QEMU packages with apt-get?", true) ? 1 : 0;
            }
        } else if (options->yes) {
            options->qemu_mode = 1;
        } else {
            options->qemu_mode = 0;
        }
    }
    if (options->qemu_mode == 0) {
        printf("kpm: skipped QEMU installation\n");
        kp_strvec_free(&packages);
        kp_strvec_free(&missing_bins);
        return true;
    }
    if (!setup_apt_available()) {
        fprintf(stderr,
                "kpm: apt-get/sudo not available; cannot install QEMU automatically\n");
        fprintf(stderr, "kpm: install manually: sudo apt-get install -y");
        for (size_t i = 0U; i < packages.len; i++)
            fprintf(stderr, " %s", packages.items[i]);
        fprintf(stderr, "\n");
        kp_strvec_free(&packages);
        kp_strvec_free(&missing_bins);
        return false;
    }
    installed = setup_install_qemu_with_apt(&packages);
    if (installed) {
        for (size_t i = 0U; i < missing_bins.len; i++) {
            if (!setup_program_in_path(missing_bins.items[i])) {
                installed = false;
                break;
            }
        }
    }
    kp_strvec_free(&packages);
    kp_strvec_free(&missing_bins);
    if (!installed) {
        fprintf(stderr, "kpm: QEMU installation failed or was incomplete\n");
        return false;
    }
    return true;
}

static void setup_write_config(const SetupOptions *options)
{
    KpStr out;
    char *dir = kp_dirname_owned(options->config_path);

    if (kp_mkdir_p(dir) != 0)
        kp_die("cannot create config directory '%s': %s", dir, strerror(errno));
    kp_str_init(&out);
    kp_str_puts(&out, "# Generated by kpm setup.\n\n[setup]\n");
    kp_str_puts(&out, "cache_dir = ");
    setup_toml_quote(&out, options->cache_dir);
    kp_str_putc(&out, '\n');
    kp_str_puts(&out, "toolchain_dir = ");
    setup_toml_quote(&out, options->toolchain_dir);
    kp_str_putc(&out, '\n');
    kp_str_puts(&out, "toolchains = [");
    for (size_t i = 0U; i < options->toolchains.len; i++) {
        if (i != 0U)
            kp_str_puts(&out, ", ");
        setup_toml_quote(&out, options->toolchains.items[i]);
    }
    kp_str_puts(&out, "]\n");
    if (options->shell_rc != NULL) {
        kp_str_puts(&out, "shell_rc = ");
        setup_toml_quote(&out, options->shell_rc);
        kp_str_putc(&out, '\n');
    }
    kp_str_printf(&out, "write_env = %s\n",
                  options->write_env == 1 ? "true" : "false");
    if (kp_write_file_atomic(options->config_path, out.data, out.len) != 0)
        kp_die("cannot write %s: %s", options->config_path, strerror(errno));
    free(dir);
    kp_str_free(&out);
}

static void setup_write_env(SetupOptions *options)
{
    KpStr content;
    char *exe = NULL;
    char *exe_dir = NULL;
    char *rc_dir;

    kp_str_init(&content);
    kp_str_puts(&content,
                "# Generated by kpm setup. Source this file from your shell profile.\n");
    kp_str_puts(&content, "export KPM_CACHE_DIR=");
    setup_shell_quote(&content, options->cache_dir);
    kp_str_putc(&content, '\n');
    kp_str_puts(&content, "export KPM_TOOLCHAIN_DIR=");
    setup_shell_quote(&content, options->toolchain_dir);
    kp_str_putc(&content, '\n');
    kp_str_puts(&content,
                "_kpm_path_add() {\n"
                "    case \":$PATH:\" in\n"
                "        *\":$1:\"*) ;;\n"
                "        *) PATH=\"$1:$PATH\" ;;\n"
                "    esac\n"
                "}\n");
    if (setup_executable_path(&exe)) {
        exe_dir = kp_dirname_owned(exe);
        kp_str_puts(&content, "_kpm_path_add ");
        setup_shell_quote(&content, exe_dir);
        kp_str_putc(&content, '\n');
    }
    for (size_t i = 0U; i < options->toolchains.len; i++) {
        const SetupArch *arch = setup_find_arch(options->toolchains.items[i]);
        char *bin;
        KpStr line;

        if (arch == NULL)
            continue;
        kp_str_init(&line);
        kp_str_puts(&line, options->toolchain_dir);
        kp_str_putc(&line, '/');
        kp_str_puts(&line, arch->triplet);
        kp_str_puts(&line, "/bin");
        bin = kp_str_take(&line);
        kp_str_puts(&content, "_kpm_path_add ");
        setup_shell_quote(&content, bin);
        kp_str_putc(&content, '\n');
        free(bin);
    }
    kp_str_puts(&content,
                "unset -f _kpm_path_add\n"
                "export PATH\n");
    if (kp_mkdir_p(options->config_dir) != 0)
        kp_die("cannot create config directory '%s': %s", options->config_dir,
               strerror(errno));
    if (kp_write_file_atomic(options->env_path, content.data, content.len) != 0)
        kp_die("cannot write %s: %s", options->env_path, strerror(errno));
    if (options->shell_rc != NULL) {
        char *data = NULL;
        size_t data_len = 0U;
        bool exists = kp_path_exists(options->shell_rc);
        KpStr rc;

        kp_str_init(&rc);
        if (exists) {
            if (kp_read_file(options->shell_rc, &data, &data_len) != 0)
                kp_die("cannot read %s: %s", options->shell_rc,
                       strerror(errno));
            kp_str_append(&rc, data, data_len);
            if (data_len > 0U && data[data_len - 1U] != '\n')
                kp_str_putc(&rc, '\n');
        }
        if (data == NULL || strstr(data, options->env_path) == NULL) {
            kp_str_puts(&rc, "# kpm setup\n");
            kp_str_puts(&rc, ". ");
            setup_shell_quote(&rc, options->env_path);
            kp_str_putc(&rc, '\n');
        }
        rc_dir = kp_dirname_owned(options->shell_rc);
        if (kp_mkdir_p(rc_dir) != 0)
            kp_die("cannot create shell profile directory '%s': %s", rc_dir,
                   strerror(errno));
        if (kp_write_file_atomic(options->shell_rc, rc.data, rc.len) != 0)
            kp_die("cannot write %s: %s", options->shell_rc, strerror(errno));
        free(rc_dir);
        free(data);
        kp_str_free(&rc);
        printf("kpm: updated %s to source %s\n", options->shell_rc,
               options->env_path);
    }
    printf("kpm: wrote environment file %s\n", options->env_path);
    free(exe);
    free(exe_dir);
    kp_str_free(&content);
}

static int setup_usage_error(const char *message)
{
    if (message != NULL)
        fprintf(stderr, "kpm: %s\n", message);
    fprintf(stderr,
            "usage: kpm setup [--cache DIR] [--toolchains LIST]\n"
            "                 [--toolchain-source DIR] [--qemu apt|skip]\n"
            "                 [--write-env|--no-write-env] [--shell-rc FILE] [--yes]\n");
    return 2;
}

static void setup_print_help(void)
{
    printf("Usage: kpm setup [options]\n"
           "\n"
           "Configure the kpm cache, install the host musl toolchain, install QEMU\n"
           "if needed, and add kpm/toolchain paths to the shell environment.\n"
           "\n"
           "Interactive mode asks only for the toolchains to install, whether to\n"
           "install missing QEMU packages, and whether to update the shell profile.\n"
           "\n"
           "Options:\n"
           "  --cache DIR              Cache directory (default: ~/.cache/kpm)\n"
           "  --toolchains LIST        host, all, none, or comma-separated\n"
           "                           x86_64,aarch64,riscv64 (default: host)\n"
           "  --toolchain-source DIR   Use local <triplet>-linux-musl-cross.tgz files\n"
           "  --qemu apt|skip          Install missing QEMU packages with apt-get, or skip\n"
           "  --write-env              Write env.sh and add its source line to the shell profile\n"
           "  --no-write-env           Do not write/modify shell environment files\n"
           "  --shell-rc FILE          Override the auto-detected shell startup file\n"
           "  --yes                    Accept defaults without prompting\n");
}

int kp_cmd_setup(int argc, char **argv)
{
    SetupOptions options;
    SetupConfig config;
    bool toolchains_cli = false;
    char *cli_cache = NULL;
    char *cli_source = NULL;
    char *cli_shell_rc = NULL;
    char *cache_default = NULL;
    char *toolchain_dir = NULL;
    bool qemu_ok = true;
    int rc = 0;

    memset(&options, 0, sizeof(options));
    options.qemu_mode = -1;
    options.write_env = -1;
    kp_strvec_init(&options.toolchains);
    for (int i = 0; i < argc; i++) {
        const char *arg = argv[i];

        if (strcmp(arg, "--help") == 0) {
            setup_print_help();
            kp_strvec_free(&options.toolchains);
            return 0;
        } else if (strcmp(arg, "--cache") == 0) {
            if (i + 1 >= argc)
                return setup_usage_error("--cache requires a directory");
            cli_cache = argv[++i];
        } else if (strncmp(arg, "--cache=", 8U) == 0) {
            cli_cache = (char *)(arg + 8);
        } else if (strcmp(arg, "--toolchains") == 0) {
            if (i + 1 >= argc)
                return setup_usage_error("--toolchains requires a list");
            setup_parse_toolchains(&options, argv[++i]);
            toolchains_cli = true;
        } else if (strncmp(arg, "--toolchains=", 13U) == 0) {
            setup_parse_toolchains(&options, arg + 13);
            toolchains_cli = true;
        } else if (strcmp(arg, "--toolchain-source") == 0) {
            if (i + 1 >= argc)
                return setup_usage_error("--toolchain-source requires a directory");
            cli_source = argv[++i];
        } else if (strncmp(arg, "--toolchain-source=", 19U) == 0) {
            cli_source = (char *)(arg + 19);
        } else if (strcmp(arg, "--qemu") == 0) {
            if (i + 1 >= argc)
                return setup_usage_error("--qemu requires apt or skip");
            if (strcmp(argv[++i], "apt") == 0)
                options.qemu_mode = 1;
            else if (strcmp(argv[i], "skip") == 0)
                options.qemu_mode = 0;
            else
                return setup_usage_error("--qemu must be apt or skip");
        } else if (strncmp(arg, "--qemu=", 7U) == 0) {
            if (strcmp(arg + 7, "apt") == 0)
                options.qemu_mode = 1;
            else if (strcmp(arg + 7, "skip") == 0)
                options.qemu_mode = 0;
            else
                return setup_usage_error("--qemu must be apt or skip");
        } else if (strcmp(arg, "--write-env") == 0) {
            options.write_env = 1;
        } else if (strcmp(arg, "--no-write-env") == 0) {
            options.write_env = 0;
        } else if (strcmp(arg, "--shell-rc") == 0) {
            if (i + 1 >= argc)
                return setup_usage_error("--shell-rc requires a file");
            cli_shell_rc = argv[++i];
        } else if (strncmp(arg, "--shell-rc=", 11U) == 0) {
            cli_shell_rc = (char *)(arg + 11);
        } else if (strcmp(arg, "--yes") == 0 || strcmp(arg, "-y") == 0) {
            options.yes = true;
        } else {
            return setup_usage_error("unknown setup option");
        }
    }
    options.home = setup_home_dir();
    options.config_dir = setup_config_dir(options.home);
    options.config_path = kp_path_join(options.config_dir, "config.toml");
    options.env_path = kp_path_join(options.config_dir, "env.sh");
    options.toolchain_source = cli_source != NULL ? kp_strdup(cli_source) : NULL;
    if (options.toolchain_source == NULL) {
        const char *env = getenv("KPM_TOOLCHAIN_SOURCE");
        if (env != NULL && env[0] != '\0')
            options.toolchain_source = kp_strdup(env);
    }
    if (cli_shell_rc != NULL)
        options.shell_rc = setup_expand_path(&options, cli_shell_rc);
    options.default_shell_rc = setup_default_shell_rc(options.home);
    options.interactive = !options.yes && isatty(STDIN_FILENO) &&
                          isatty(STDOUT_FILENO);
    setup_read_config(options.config_path, &config);
    cache_default = setup_default_cache(options.home, &config);
    if (cli_cache != NULL)
        options.cache_dir = setup_abs_dir(&options, cli_cache, "cache directory");
    else
        options.cache_dir = setup_abs_dir(&options, cache_default,
                                          "cache directory");
    free(cache_default);
    if (!toolchains_cli) {
        const SetupArch *host_arch = setup_host_arch();
        KpStrVec defaults;
        char *default_spec;
        char *answer;

        kp_strvec_init(&defaults);
        if (config.toolchains_present) {
            for (size_t i = 0U; i < config.toolchains.len; i++)
                kp_strvec_push(&defaults, config.toolchains.items[i]);
        } else {
            const SetupArch *default_arch = setup_default_arch();

            kp_strvec_push(&defaults, default_arch->name);
        }
        default_spec = setup_join_toolchains(&defaults);
        if (options.interactive) {
            char prompt[256];

            if (host_arch != NULL)
                snprintf(prompt, sizeof(prompt),
                         "Musl toolchains (host: %s; all, none, or comma-separated)",
                         host_arch->name);
            else
                snprintf(prompt, sizeof(prompt),
                         "Musl toolchains (all, none, or comma-separated)");
            answer = setup_prompt_text(prompt, default_spec);
            setup_parse_toolchains(&options, answer);
            free(answer);
        } else {
            setup_parse_toolchains(&options, default_spec);
        }
        free(default_spec);
        kp_strvec_free(&defaults);
    }
    if (options.toolchain_source != NULL) {
        char *expanded = setup_expand_path(&options, options.toolchain_source);
        free(options.toolchain_source);
        options.toolchain_source = expanded;
    }
    toolchain_dir = kp_path_join(options.cache_dir, "toolchains");
    options.toolchain_dir = toolchain_dir;
    if (options.write_env < 0 && config.write_env >= 0)
        options.write_env = config.write_env;
    if (options.write_env < 0) {
        if (options.interactive)
            options.write_env = setup_prompt_yes_no(
                "Add kpm and toolchain paths to PATH via a shell profile?", true)
                                ? 1 : 0;
        else if (options.yes)
            options.write_env = 1;
        else
            options.write_env = 0;
    }
    if (options.write_env == 1) {
        if (options.shell_rc == NULL && config.shell_rc != NULL)
            options.shell_rc = setup_expand_path(&options, config.shell_rc);
        if (options.shell_rc == NULL)
            options.shell_rc = kp_strdup(options.default_shell_rc);
    }
    /* 先把交互选择全部问完，再进入依赖安装和工具链下载。 */
    qemu_ok = setup_ensure_qemu(&options);
    if (kp_mkdir_p(options.cache_dir) != 0)
        kp_die("cannot create cache directory '%s': %s", options.cache_dir,
               strerror(errno));
    for (size_t i = 0U; i < options.toolchains.len; i++) {
        const SetupArch *arch = setup_find_arch(options.toolchains.items[i]);

        if (arch != NULL)
            setup_install_toolchain(&options, arch);
    }
    if (options.write_env == 1)
        setup_write_env(&options);
    setup_write_config(&options);
    {
        bool host_tools_ok = setup_report_missing_host_tools();
        char *toolchain_list = setup_join_toolchains(&options.toolchains);
        const SetupArch *host_arch = setup_host_arch();

        if (qemu_ok && host_tools_ok)
            printf("kpm: setup complete\n");
        else
            printf("kpm: setup complete with warnings\n");
        if (host_arch != NULL)
            printf("kpm: host architecture: %s\n", host_arch->name);
        printf("kpm: cache: %s\n", options.cache_dir);
        printf("kpm: toolchains: %s\n",
               toolchain_list[0] != '\0' ? toolchain_list : "none");
        free(toolchain_list);
    }
    if (options.write_env == 1 && options.env_path != NULL)
        printf("kpm: source %s in the current shell or start a new shell\n",
               options.env_path);
    printf("kpm: next: kpm init my-kernel\n");
    if (!qemu_ok)
        rc = 1;
    setup_config_free(&config);
    kp_strvec_free(&options.toolchains);
    free(options.home);
    free(options.config_dir);
    free(options.config_path);
    free(options.env_path);
    free(options.cache_dir);
    free(options.toolchain_dir);
    free(options.toolchain_source);
    free(options.shell_rc);
    free(options.default_shell_rc);
    return rc;
}

bool kp_setup_is_configured(void)
{
    char *home = setup_home_dir();
    char *config_dir = setup_config_dir(home);
    char *config_path = kp_path_join(config_dir, "config.toml");
    bool configured = kp_path_exists(config_path);

    free(config_path);
    free(config_dir);
    free(home);
    return configured;
}
