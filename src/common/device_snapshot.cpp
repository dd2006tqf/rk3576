#include "common/device_snapshot.hpp"

namespace iv {
bool DeviceSnapshot::samePiece(const DeviceSnapshot& current) const {
    return !industrial || (session == current.session && current.linked && current.inPlace &&
           current.luxOk && arrival == current.arrival &&
           details.at("light").at("epoch") == current.details.at("light").at("epoch"));
}

Json DeviceSnapshot::json() const {
    Json j=details;
    j.update({{"profile",industrial?"industrial":"vision"},{"mono_ms",mono},
        {"io_session",session.empty()?Json(nullptr):Json(session)},{"linked",linked},
        {"ro_valid",roValid},{"in_place",inPlace},{"pressed",pressed},{"arrival",arrival},
        {"ack",ack},{"arrival_ms",arrivalMs > 0 ? Json(arrivalMs) : Json(nullptr)},{"green_verified",greenVerified},
        {"lux",lux?Json(*lux):Json(nullptr)},{"lux_status",luxStatus},{"lux_fresh",luxFresh},
        {"lux_ok",luxOk}});
    return j;
}
} // namespace iv
