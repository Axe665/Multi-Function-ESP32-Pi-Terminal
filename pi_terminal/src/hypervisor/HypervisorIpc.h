#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>

namespace hypervisor::ipc {

constexpr auto Schema = "orpi.hv.ipc.v1";
constexpr int kProtocolVersion = 1;
constexpr int kMaxFrameBytes = 65536;
constexpr int kMaxJsonDepth = 8;

QString newId();
bool validId(const QString &id);

QByteArray encode(const QJsonObject &message, QString *error = nullptr);
QJsonObject decode(const QByteArray &frame, QString *error = nullptr);

QJsonObject request(const QString &id, const QString &method, const QJsonObject &params = {});
QJsonObject success(const QString &id, const QJsonObject &result);
QJsonObject failure(const QString &id, const QString &code, const QString &message);

QString errorCode(const QString &name);
QString errorMessage(const QString &code);

}  // namespace hypervisor::ipc
