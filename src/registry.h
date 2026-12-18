#ifndef KPM_REGISTRY_H
#define KPM_REGISTRY_H

#include "model.h"

int kp_cmd_list(const KpWorkspace *workspace);
int kp_cmd_explain(const KpWorkspace *workspace, const char *name);

#endif /* KPM_REGISTRY_H */
