#ifndef GOLD_RECEIPT_H
#define GOLD_RECEIPT_H
#include "install/bundle.h"

struct install_request {
    char directory[PATH_MAX];
    bool migration;
    struct installation_mode mode;
};

extern int receipt_present(const struct device *device);
extern int begin_install(const struct install_request *request);
extern int publish_receipt(const struct bundle *bundle,
                           const struct installation_mode *mode);
extern int read_install_mode(const struct device *device,
                             struct installation_mode *mode);
extern int read_install_request(const struct device *device,
                                struct install_request *request);
#endif
