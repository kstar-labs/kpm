#ifndef KPM_HOST_CONTRACT_H
#define KPM_HOST_CONTRACT_H

#include "model.h"

/*
 * Generate the package's host ops table/registration source from its
 * machine-readable host contract. The output path must already be listed in
 * pkg->build_sources so the normal artifact and build-source pipeline locks and
 * compiles it.
 */
void kp_host_contract_generate(const KpPackageSpec *pkg,
                               const char *source_root);

#endif /* KPM_HOST_CONTRACT_H */
