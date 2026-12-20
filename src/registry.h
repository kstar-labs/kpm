#ifndef KPM_REGISTRY_H
#define KPM_REGISTRY_H

#include "model.h"

int kp_cmd_list(const KpWorkspace *workspace, bool all);
int kp_cmd_explain(const KpWorkspace *workspace, const char *spec, bool all);
int kp_cmd_add(const KpWorkspace *workspace, const char *name_spec,
               const char *version_option, const char *source_override,
               bool no_deps);

#endif /* KPM_REGISTRY_H */
