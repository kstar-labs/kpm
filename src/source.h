#ifndef KPM_SOURCE_H
#define KPM_SOURCE_H

#include "model.h"

typedef struct {
    char *path;
    char *commit;
    bool dirty;
} KpResolvedSource;

void kp_source_acquire(const KpWorkspace *workspace,
                       const KpPackageSource *source,
                       bool update, bool allow_dirty,
                       KpResolvedSource *resolved);
void kp_source_verify_locked(const KpWorkspace *workspace,
                             const KpPackageSource *source,
                             const char *commit, bool locked_dirty,
                             KpResolvedSource *resolved);
void kp_source_free(KpResolvedSource *resolved);

#endif /* KPM_SOURCE_H */
