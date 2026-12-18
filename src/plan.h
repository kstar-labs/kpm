#ifndef KPM_PLAN_H
#define KPM_PLAN_H

#include "model.h"

bool kp_target_has_plan_graph(const KpTarget *target);

/* Print the compile/link plan for a target without executing it. */
int kp_cmd_plan(const KpWorkspace *workspace, const char *target_name);

/* Execute the plan graph. The caller must provide a verified lock. */
int kp_plan_build_target(const KpWorkspace *workspace, const KpLock *lock,
                         const KpTarget *target);

/* Remove the target-scoped objects, archives, links and executors' outputs. */
size_t kp_plan_clean_target(const KpWorkspace *workspace,
                            const KpTarget *target);

#endif /* KPM_PLAN_H */
