#ifndef KPM_SETUP_H
#define KPM_SETUP_H

#include <stdbool.h>

bool kp_setup_is_configured(void);
int kp_cmd_setup(int argc, char **argv);

#endif /* KPM_SETUP_H */
