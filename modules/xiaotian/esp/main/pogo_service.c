// Contact identity only. No sensor control, user session, or Wi-Fi ownership.
#include "pogo_service.h"
#include "module_transport_runtime.h"

xt_pogo_status_t xt_pogo_snapshot(void) {
    module_transport_link_status_t status = {0};
    module_transport_runtime_link_status(&status);
    xt_pogo_status_t out = {
        .ready = status.ready,
        .wired = status.wired,
        .rx_frames = status.rx_frames,
    };
    return out;
}
