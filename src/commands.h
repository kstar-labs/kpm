#ifndef KPM_COMMANDS_H
#define KPM_COMMANDS_H

#include "model.h"

void kp_load_verified_lock(const KpWorkspace *workspace, KpLock *lock);
const KpTarget *kp_select_target(const KpWorkspace *workspace,
                                 const char *name);
char *kp_write_linker_prelude(const KpWorkspace *workspace,
                              const KpLock *lock);

int kp_cmd_build(const KpWorkspace *workspace, const char *target_name);
int kp_cmd_clean(const KpWorkspace *workspace, const char *target_name);
int kp_cmd_run(const KpWorkspace *workspace, const char *target_name);
int kp_cmd_test_matrix(const KpWorkspace *workspace);
int kp_cmd_tree(const KpWorkspace *workspace);
int kp_cmd_doctor(const KpWorkspace *workspace);
int kp_cmd_init(const char *destination);

#endif /* KPM_COMMANDS_H */
