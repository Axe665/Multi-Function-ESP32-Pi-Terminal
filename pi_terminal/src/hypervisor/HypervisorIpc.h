#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QVector>

namespace hypervisor::ipc {

constexpr auto Schema = "orpi.hv.ipc.v1";
constexpr int kProtocolVersion = 1;
// 方案 §4.1：单帧 ≤64 KiB。
// 口径以**载荷**为准：kMaxFrameBytes 是 JSON payload 上限，线上帧还要加 4 字节
// 小端长度前缀，因此线上最大 65540 字节（见 kMaxWireFrameBytes）。
// 旧注释写「含 4 字节长度前缀」与实现矛盾（encode 判的是 payload、decode 容 +4）。
constexpr int kMaxFrameBytes = 65536;
constexpr int kMaxWireFrameBytes = kMaxFrameBytes + 4;
// 分片消息总上限，防止对端用分片拼出超大 JSON。
constexpr int kMaxMessageBytes = 1024 * 1024;
constexpr int kMaxFragments = 32;
// 每片原始数据上限；base64 后约 48 KiB，留足信封余量。
constexpr int kFragmentDataBytes = 36 * 1024;
constexpr int kMaxJsonDepth = 8;

QString newId();
bool validId(const QString &id);

QByteArray encode(const QJsonObject &message, QString *error = nullptr);
QJsonObject decode(const QByteArray &frame, QString *error = nullptr);

// 方案 §4.1：单帧放不下时拆成 frag 帧；放得下时返回单帧。
// 每片自带 schema/id，可单独通过 decode()；对端用 FragmentAssembler 重组。
QVector<QByteArray> encodeFragments(const QJsonObject &message, QString *error = nullptr);

// 把收到的帧还原成完整消息。非分片帧原样返回（done=true）。
// 分片未集齐时返回空对象且 done=false；出错时 error 非空并丢弃该组。
class FragmentAssembler {
public:
    QJsonObject feed(const QJsonObject &frame, bool *done, QString *error = nullptr);
    void clear() { pending_.clear(); }
    int pendingCount() const { return pending_.size(); }

private:
    struct Partial {
        int total = 0;
        QVector<QByteArray> parts;
        qint64 startedAtMs = 0;
    };
    QHash<QString, Partial> pending_;
};

QJsonObject request(const QString &id, const QString &method, const QJsonObject &params = {});
QJsonObject success(const QString &id, const QJsonObject &result);
QJsonObject failure(const QString &id, const QString &code, const QString &message);

QString errorCode(const QString &name);
QString errorMessage(const QString &code);

}  // namespace hypervisor::ipc
