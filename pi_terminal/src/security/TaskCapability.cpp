#include "security/TaskCapability.h"

namespace security {


TaskCapability::TaskCapability(Kind kind, QString originUserId, QString taskId,
                               QString deviceId, qint64 generation)
    : kind_(kind)
    , originUserId_(std::move(originUserId))
    , taskId_(std::move(taskId))
    , deviceId_(std::move(deviceId))
    , generation_(generation)
{
    // 空字段令牌视为无效：三个身份字段缺一不可（见头文件）。生产路径不会构造出
    // 这种令牌 —— SessionManager::startTask() 已经拒绝空 activeUserId/deviceId，
    // taskId 又由它随机生成 —— 所以这是契约层的失败关闭，不改变现网行为。
    valid_ = !originUserId_.isEmpty() && !taskId_.isEmpty() && !deviceId_.isEmpty();
}

}  // namespace security
