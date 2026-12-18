#define _POSIX_C_SOURCE 200809L

#include "source.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *trimmed(char *text)
{
    return kp_trim_owned(text);
}

static void describe_git_failure(const char *what)
{
    kp_die("git %s failed", what);
}

static char *git_head(const char *repo)
{
    char *argv[] = {"git", "-C", (char *)repo, "rev-parse", "HEAD", NULL};
    char *output = NULL;
    int rc = kp_run(NULL, argv, NULL, 0U, &output);

    if (rc != 0 || output == NULL) {
        free(output);
        describe_git_failure("rev-parse HEAD");
    }
    return trimmed(output);
}

static bool git_is_work_tree(const char *repo)
{
    char *argv[] = {"git", "-C", (char *)repo, "rev-parse",
                    "--is-inside-work-tree", NULL};
    char *output = NULL;
    int rc = kp_run(NULL, argv, NULL, 0U, &output);
    bool result = false;

    if (rc == 0 && output != NULL) {
        char *text = trimmed(output);

        result = strcmp(text, "true") == 0;
    }
    free(output);
    return result;
}

static bool git_has_changes(const char *repo)
{
    char *argv[] = {"git", "-C", (char *)repo, "status", "--porcelain",
                    "--untracked-files=all", NULL};
    char *output = NULL;
    int rc = kp_run(NULL, argv, NULL, 0U, &output);
    bool dirty = false;

    if (rc != 0 || output == NULL) {
        free(output);
        describe_git_failure("status");
    }
    for (const char *p = output; *p != '\0'; p++) {
        if (*p != '\n' && *p != '\r' && *p != ' ' && *p != '\t') {
            dirty = true;
            break;
        }
    }
    free(output);
    return dirty;
}

static char *source_cache_dir(const KpWorkspace *workspace,
                              const KpPackageSource *source)
{
    char *base = kp_path_join(workspace->root, KPM_WORK_DIR);
    char *sources = kp_path_join(base, "sources");
    char *result = kp_path_join(sources, source->name);

    free(base);
    free(sources);
    return result;
}

static bool git_origin_matches(const char *repo, const char *url)
{
    char *argv[] = {"git", "-C", (char *)repo, "config", "--get",
                    "remote.origin.url", NULL};
    char *output = NULL;
    int rc = kp_run(NULL, argv, NULL, 0U, &output);
    bool matches = false;

    if (rc == 0 && output != NULL) {
        char *text = trimmed(output);

        matches = strcmp(text, url) == 0;
    }
    free(output);
    return matches;
}

static void git_checkout_ref(const char *repo, const char *ref)
{
    char *argv[] = {"git", "-C", (char *)repo, "checkout", "--quiet",
                    "--detach", (char *)ref, NULL};

    if (kp_run(NULL, argv, NULL, 0U, NULL) != 0)
        kp_die("cannot checkout git ref '%s' in %s", ref, repo);
}

static void git_clone(const char *url, const char *repo, const char *ref)
{
    char *argv[] = {"git", "clone", "--quiet", (char *)url, (char *)repo, NULL};
    char *parent = kp_dirname_owned(repo);

    if (kp_mkdir_p(parent) != 0)
        kp_die("cannot create %s: %s", parent, strerror(errno));
    free(parent);
    if (kp_run(NULL, argv, NULL, 0U, NULL) != 0)
        kp_die("cannot clone %s", url);
    if (ref != NULL)
        git_checkout_ref(repo, ref);
}

static void git_checkout_commit(const char *repo, const char *commit)
{
    char *argv[] = {"git", "-C", (char *)repo, "checkout", "--quiet",
                    "--detach", "--force", (char *)commit, NULL};

    if (kp_run(NULL, argv, NULL, 0U, NULL) == 0)
        return;
    {
        char *fetch[] = {"git", "-C", (char *)repo, "fetch", "--quiet",
                         "origin", NULL};

        if (kp_run(NULL, fetch, NULL, 0U, NULL) != 0)
            kp_die("cannot fetch source for %s", repo);
    }
    if (kp_run(NULL, argv, NULL, 0U, NULL) != 0)
        kp_die("cannot checkout commit %s in %s", commit, repo);
}

static char *local_source_path(const KpWorkspace *workspace,
                               const KpPackageSource *source)
{
    char *candidate;
    char *resolved;

    if (source->path[0] == '/')
        candidate = kp_strdup(source->path);
    else
        candidate = kp_path_join(workspace->root, source->path);
    if (!kp_path_is_dir(candidate))
        kp_die("package source '%s' is not a directory", candidate);
    resolved = kp_realpath_owned(candidate);
    if (resolved == NULL)
        kp_die("cannot resolve package source '%s': %s", candidate,
               strerror(errno));
    free(candidate);
    return resolved;
}

static char *git_source_path(const KpWorkspace *workspace,
                             const KpPackageSource *source, bool update)
{
    char *cache = source_cache_dir(workspace, source);
    bool had_cache = kp_path_exists(cache);

    if (update || !had_cache) {
        if (kp_rm_rf(cache) != 0)
            kp_die("cannot remove source cache %s: %s", cache, strerror(errno));
        printf("kpm: %s %s\n", had_cache ? "refreshing" : "cloning",
               source->name);
        git_clone(source->url, cache, source->ref);
    } else if (!git_origin_matches(cache, source->url)) {
        kp_die("source cache %s does not match '%s' (use --update to refresh)",
               cache, source->url);
    }
    return cache;
}

static void require_git_work_tree(const char *path)
{
    if (!git_is_work_tree(path))
        kp_die("package source '%s' is not a git work tree", path);
}

void kp_source_acquire(const KpWorkspace *workspace,
                       const KpPackageSource *source,
                       bool update, bool allow_dirty,
                       KpResolvedSource *resolved)
{
    memset(resolved, 0, sizeof(*resolved));
    if (source->kind == KP_SOURCE_PATH) {
        char *path = local_source_path(workspace, source);
        bool dirty;

        require_git_work_tree(path);
        dirty = git_has_changes(path);
        if (dirty && !allow_dirty)
            kp_die("package source '%s' has uncommitted changes; commit them or pass --allow-dirty",
                   path);
        resolved->path = path;
        resolved->commit = git_head(path);
        resolved->dirty = dirty;
    } else {
        char *path = git_source_path(workspace, source, update);

        resolved->path = path;
        resolved->commit = git_head(path);
        resolved->dirty = false;
    }
}

void kp_source_verify_locked(const KpWorkspace *workspace,
                             const KpPackageSource *source,
                             const char *commit, bool locked_dirty,
                             KpResolvedSource *resolved)
{
    memset(resolved, 0, sizeof(*resolved));
    if (source->kind == KP_SOURCE_PATH) {
        char *path = local_source_path(workspace, source);
        char *head;
        bool dirty;

        require_git_work_tree(path);
        head = git_head(path);
        if (strcmp(head, commit) != 0) {
            kp_die("package source '%s' is at %s, lock expects %s; run kpm sync --update",
                   path, head, commit);
        }
        dirty = git_has_changes(path);
        if (dirty && !locked_dirty)
            kp_die("package source '%s' is dirty while the lock was created clean; run kpm sync --update --allow-dirty",
                   path);
        free(head);
        resolved->path = path;
        resolved->commit = kp_strdup(commit);
        resolved->dirty = locked_dirty || dirty;
    } else {
        char *path = source_cache_dir(workspace, source);

        if (!kp_path_exists(path))
            git_clone(source->url, path, source->ref);
        else if (!git_origin_matches(path, source->url))
            kp_die("source cache %s does not match '%s'", path, source->url);
        git_checkout_commit(path, commit);
        {
            char *head = git_head(path);

            if (strcmp(head, commit) != 0)
                kp_die("source %s did not check out %s", path, commit);
            free(head);
        }
        resolved->path = path;
        resolved->commit = kp_strdup(commit);
        resolved->dirty = false;
    }
}

void kp_source_free(KpResolvedSource *resolved)
{
    free(resolved->path);
    free(resolved->commit);
    memset(resolved, 0, sizeof(*resolved));
}
