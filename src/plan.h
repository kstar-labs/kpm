#ifndef KPM_PLAN_H
#define KPM_PLAN_H

#include "model.h"

/* Print the compile/link plan for a target without executing it. */
int kp_cmd_plan(const KpWorkspace *workspace, const char *target_name);

#endif /* KPM_PLAN_H */
