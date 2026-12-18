#ifndef KPM_COMMANDS_H
#define KPM_COMMANDS_H

#include "model.h"

int kp_cmd_build(const KpWorkspace *workspace, const char *target_name);
int kp_cmd_run(const KpWorkspace *workspace, const char *target_name);
int kp_cmd_test_matrix(const KpWorkspace *workspace);
int kp_cmd_tree(const KpWorkspace *workspace);
int kp_cmd_doctor(const KpWorkspace *workspace);
int kp_cmd_init(const char *destination);

#endif /* KPM_COMMANDS_H */
