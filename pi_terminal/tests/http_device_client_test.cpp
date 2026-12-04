// 模块自有设备 HTTPS 客户端（src/net/HttpDeviceClient.*）的信任模型回归。
//
// 设计约束（src/net/HttpDeviceClient.h:13-23）：
//   1. VerifyNone 完成 TLS 握手（模块是自签证书，CA 链必然验不过）；
//   2. **握手成功、业务数据发出之前**比对对端证书 SHA-256(DER) 与钉扎指纹，
//      不一致立刻断开，请求体一个字节都不出去；
//   3. 空指纹等于不校验 → 必须失败关闭（PIN_REQUIRED），绝不能"连上再说"。
//
// 覆盖边界（本文件不做什么，已逐条说明）：
//   - 不起任何真实/本地 TLS 服务。凡需要"有对端"的分支
//     （PIN_MISMATCH / CN_MISMATCH / HTTP 解析 / 超时）都测不到；
//     HttpDeviceClient 也没有 socket 注入缝（socket_ 是成员对象），无法用假对端替换。
//   - 目标代码的 fingerprintOf()/commonNameOf() 在 .cpp 的匿名命名空间里
//     （src/net/HttpDeviceClient.cpp:7-41），测试不可见。因此"指纹约定本身"
//     用两张自签证书在纯函数层锁死（pinIsSha256OfDerAndMismatchIsDetectable），
//     并在注释里标明这是约定锁而不是对内层函数的直接覆盖。
#include "net/HttpDeviceClient.h"

#include <QtTest>

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QSslCertificate>

namespace {

// 两张纯测试用自签证书（只有公钥证书，无私钥）：
//   A: CN=orpi-device-a / O=orpi-audit
//   B: CN=orpi-device-b / O=orpi-audit
// 生成方式：openssl req -new -x509 -key a.key -days 3650 -subj "/CN=orpi-device-a/O=orpi-audit"
const char kCertificateA[] = R"pem(-----BEGIN CERTIFICATE-----
MIIBjTCCATSgAwIBAgIUS2MOSxF33oAifpgUAChXb4noBRAwCgYIKoZIzj0EAwIw
LTEWMBQGA1UEAwwNb3JwaS1kZXZpY2UtYTETMBEGA1UECgwKb3JwaS1hdWRpdDAe
Fw0yNjEyMDQwNTI5MzZaFw0zNjEyMDEwNTI5MzZaMC0xFjAUBgNVBAMMDW9ycGkt
ZGV2aWNlLWExEzARBgNVBAoMCm9ycGktYXVkaXQwWTATBgcqhkjOPQIBBggqhkjO
PQMBBwNCAARz0UME5P2pXvLdrPY2j7iADV39AnXxhQiePNMkIU2JIU8936kafYk1
DEeU0cVE+FGifAJag/fBfA/0CyCTnQmfozIwMDAdBgNVHQ4EFgQUBnZagIB/nZta
PffBxIhWHNCHaicwDwYDVR0TAQH/BAUwAwEB/zAKBggqhkjOPQQDAgNHADBEAiAR
opyJdkU4+HJn372gRNdAUXWBuv06Kzvz4/jfuw0hPwIge5k+LmCs0rpRyuCFEhG6
qudJ8IjcSut5O1GdTDpC9nE=
-----END CERTIFICATE-----
)pem";

const char kCertificateB[] = R"pem(-----BEGIN CERTIFICATE-----
MIIBjTCCATSgAwIBAgIUP2hvV8Rrrg9uqOvZeIMponscZT4wCgYIKoZIzj0EAwIw
LTEWMBQGA1UEAwwNb3JwaS1kZXZpY2UtYjETMBEGA1UECgwKb3JwaS1hdWRpdDAe
Fw0yNjEyMDQwNTI5MzZaFw0zNjEyMDEwNTI5MzZaMC0xFjAUBgNVBAMMDW9ycGkt
ZGV2aWNlLWIxEzARBgNVBAoMCm9ycGktYXVkaXQwWTATBgcqhkjOPQIBBggqhkjO
PQMBBwNCAARVncMwqTxxGzTcCjTTzUCLs3m/CS+7GJC0RYM6bPrdOqeCBEqhZYO2
BVS3Fa6DWIi8uGtEg8NE9cxDu2D4fH6OozIwMDAdBgNVHQ4EFgQUqek0GZkGSX3M
BbYS1vHANB8txBkwDwYDVR0TAQH/BAUwAwEB/zAKBggqhkjOPQQDAgNHADBEAiBM
+rXbnFLbkesm1+wy5+W/gRAifHSo4ZrdIGgTw9ohiwIgSo0MOdw+nWuw8VtVjpgH
Rr3WcyFsg8TJW0hO/ORKxog=
-----END CERTIFICATE-----
)pem";

// 生产实现（src/net/HttpDeviceClient.cpp:11-16，同 HotspotLanTransport.cpp:64-66）：
// 钉扎指纹 = SHA-256(证书 DER)，32 字节；空证书得到空 QByteArray。
QByteArray pinOf(const QSslCertificate &certificate)
{
    return certificate.isNull() ? QByteArray()
                                : QCryptographicHash::hash(certificate.toDer(),
                                                           QCryptographicHash::Sha256);
}

// src/net/HttpDeviceClient.cpp:19-23：证书 CN 取 subjectInfo(CommonName) 首项并 trim。
QString commonNameOf(const QSslCertificate &certificate)
{
    const QStringList names = certificate.subjectInfo(QSslCertificate::CommonName);
    return names.isEmpty() ? QString() : names.first().trimmed();
}

QList<QSslCertificate> certificatesFrom(const char *pem)
{
    return QSslCertificate::fromData(QByteArray(pem), QSsl::Pem);
}

}  // namespace

class HttpDeviceClientTest final : public QObject
{
    Q_OBJECT

private slots:
    // 没有配 pin（空/长度不对）时必须失败关闭：handler 同步收到 PIN_REQUIRED，
    // 不建连接、不留 job。这条对应"配置里没有信任根 → 拒绝连接"。
    void missingPinIsFailClosed()
    {
        HttpDeviceClient client;
        int calls = 0;
        HttpDeviceClient::Reply reply;
        client.post(QHostAddress::LocalHost, 8443, QByteArray(), QStringLiteral("/status"),
                    QByteArrayLiteral("{}"), {}, 2000,
                    [&](const HttpDeviceClient::Reply &result) {
                        ++calls;
                        reply = result;
                    });
        // fail-closed 分支必须同步回调：不能"先挂起再超时"。
        QCOMPARE(calls, 1);
        QVERIFY2(!reply.ok, "empty pin must not produce a successful reply");
        QCOMPARE(reply.status, 0);
        QCOMPARE(reply.error, QStringLiteral("PIN_REQUIRED"));
        QVERIFY2(!client.busy(), "empty pin must not create an in-flight job");
        QVERIFY(reply.body.isEmpty());

        // GET 与 POST 共用同一条规则（对称入口不能留后门）。
        int getCalls = 0;
        HttpDeviceClient::Reply getReply;
        client.get(QHostAddress::LocalHost, 8443, QByteArray(), QStringLiteral("/status"), {},
                   2000, [&](const HttpDeviceClient::Reply &result) {
                       ++getCalls;
                       getReply = result;
                   });
        QCOMPARE(getCalls, 1);
        QCOMPARE(getReply.error, QStringLiteral("PIN_REQUIRED"));
        QVERIFY(!client.busy());
    }

    // 长度不是 32 字节的 pin 一律当"没配"：0/1/16/31/33/64 都不许尝试连接。
    // 32 字节是 SHA-256 的唯一合法长度，31/33 这类"差不多"的输入最容易漏判。
    void malformedPinIsRejected()
    {
        const QList<int> lengths{0, 1, 16, 31, 33, 64};
        for (int length : lengths) {
            HttpDeviceClient client;
            int calls = 0;
            QString error;
            client.post(QHostAddress::LocalHost, 8443, QByteArray(length, 'p'),
                        QStringLiteral("/status"), QByteArrayLiteral("{}"), {}, 2000,
                        [&](const HttpDeviceClient::Reply &result) {
                            ++calls;
                            error = result.error;
                        });
            QVERIFY2(calls == 1,
                     qPrintable(QStringLiteral("pin length %1: handler not called").arg(length)));
            QVERIFY2(error == QStringLiteral("PIN_REQUIRED"),
                     qPrintable(QStringLiteral("pin length %1: error=\"%2\" (expected PIN_REQUIRED)")
                                    .arg(length).arg(error)));
            QVERIFY2(!client.busy(),
                     qPrintable(QStringLiteral("pin length %1: an in-flight job was created")
                                    .arg(length)));
        }
    }

    // 地址/端口非法同样失败关闭（且先于 pin 检查），不允许把请求发给 0.0.0.0:0。
    void invalidEndpointIsRejected()
    {
        {
            HttpDeviceClient client;
            int calls = 0;
            QString error;
            client.post(QHostAddress(), 8443, QByteArray(32, 'p'), QStringLiteral("/status"),
                        QByteArrayLiteral("{}"), {}, 2000,
                        [&](const HttpDeviceClient::Reply &result) {
                            ++calls;
                            error = result.error;
                        });
            QCOMPARE(calls, 1);
            QCOMPARE(error, QStringLiteral("NETWORK"));
        }
        {
            HttpDeviceClient client;
            int calls = 0;
            QString error;
            client.post(QHostAddress::LocalHost, 0, QByteArray(32, 'p'), QStringLiteral("/status"),
                        QByteArrayLiteral("{}"), {}, 2000,
                        [&](const HttpDeviceClient::Reply &result) {
                            ++calls;
                            error = result.error;
                        });
            QCOMPARE(calls, 1);
            QCOMPARE(error, QStringLiteral("NETWORK"));
            QVERIFY(!client.busy());
        }
    }

    // 指纹约定锁（纯函数层）：
    //   - pin 必须是 32 字节，且恰好等于 SHA-256(证书 DER)——不是 PEM 的哈希，
    //     也不是截断成 8/16 字节的短指纹；
    //   - 两张不同证书的 pin 必须不同，所以"A 的 pin + B 的证书"在
    //     src/net/HttpDeviceClient.cpp:147-152 的 actual != job_->pin 处必然判
    //     PIN_MISMATCH，并在写请求前断开。
    void pinIsSha256OfDerAndMismatchIsDetectable()
    {
        const QList<QSslCertificate> listA = certificatesFrom(kCertificateA);
        const QList<QSslCertificate> listB = certificatesFrom(kCertificateB);
        QCOMPARE(listA.size(), 1);
        QCOMPARE(listB.size(), 1);
        const QSslCertificate certA = listA.first();
        const QSslCertificate certB = listB.first();
        QVERIFY2(!certA.isNull(), "embedded certificate A does not parse");
        QVERIFY2(!certB.isNull(), "embedded certificate B does not parse");
        QCOMPARE(commonNameOf(certA), QStringLiteral("orpi-device-a"));
        QCOMPARE(commonNameOf(certB), QStringLiteral("orpi-device-b"));

        const QByteArray pinA = pinOf(certA);
        const QByteArray pinB = pinOf(certB);
        QCOMPARE(pinA.size(), 32);
        QCOMPARE(pinB.size(), 32);
        QCOMPARE(pinA, QCryptographicHash::hash(certA.toDer(), QCryptographicHash::Sha256));
        QVERIFY2(pinA != pinB,
                 "two distinct certificates produced the same pinned fingerprint");

        // "pin 匹配" = 同长度 + 逐字节相等；"不匹配"必须能被判定（而不是退化成空 pin）。
        const auto pinMatches = [](const QByteArray &pin, const QSslCertificate &certificate) {
            const QByteArray actual = pinOf(certificate);
            return actual.size() == 32 && actual == pin;
        };
        QVERIFY(pinMatches(pinA, certA));
        QVERIFY(pinMatches(pinB, certB));
        QVERIFY2(!pinMatches(pinA, certB), "pin from certificate A matched certificate B");
        QVERIFY2(!pinMatches(pinB, certA), "pin from certificate B matched certificate A");
        // CN 期望值不匹配同样要能被判定（防同网段换设备冒充）。
        QVERIFY(commonNameOf(certB) != QStringLiteral("orpi-device-a"));

        // 空证书 → 空 pin（长度 0），不能碰巧等于某个 32 字节指纹。
        QVERIFY(pinOf(QSslCertificate()).isEmpty());
        QVERIFY(!pinMatches(QByteArray(), certA));
    }

    // 32 字节 pin 通过长度门禁后会真的进入连接阶段：连一个没有监听者的本地端口，
    // 必须得到 NETWORK/TIMEOUT 这类传输层失败，而不是 PIN_REQUIRED。
    // （真正的 PIN_MISMATCH 需要 TLS 对端，本文件不起服务，见文件头边界说明。）
    void validPinReachesConnectionPhase()
    {
        const QList<QSslCertificate> list = certificatesFrom(kCertificateB);
        QCOMPARE(list.size(), 1);
        const QByteArray pin = pinOf(list.first());

        HttpDeviceClient client;
        int calls = 0;
        HttpDeviceClient::Reply reply;
        QElapsedTimer timer;
        timer.start();
        // 127.0.0.1:1 上没有监听者：连接会被拒绝。用固定超时兜底，避免用例挂死。
        client.post(QHostAddress::LocalHost, 1, pin, QStringLiteral("/status"),
                    QByteArrayLiteral("{}"), {}, 3000,
                    [&](const HttpDeviceClient::Reply &result) {
                        ++calls;
                        reply = result;
                    });
        QTRY_VERIFY_WITH_TIMEOUT(calls == 1, 5000);
        QVERIFY2(!reply.ok, qPrintable(QStringLiteral("unexpected success: status=%1")
                                           .arg(reply.status)));
        QVERIFY2(reply.error.startsWith(QStringLiteral("NETWORK"))
                     || reply.error == QStringLiteral("TIMEOUT"),
                 qPrintable(QStringLiteral("expected NETWORK/TIMEOUT, got \"%1\"").arg(reply.error)));
        QVERIFY2(reply.error != QStringLiteral("PIN_REQUIRED"),
                 "a 32-byte pin was rejected by the length gate");
        QVERIFY2(!client.busy(), "job was not released after the failure");
        // 失败路径不得产生"假成功"的响应体。
        QVERIFY(reply.body.isEmpty());
        QVERIFY(timer.elapsed() < 5000);
    }

    // 析构时未完成的请求被丢弃：不得隔空回调（悬挂 handler），不得 crash。
    void destructorDropsInFlightRequest()
    {
        int calls = 0;
        int callsAtDestruction = -1;
        {
            HttpDeviceClient client;
            // 192.0.2.1 是 TEST-NET-1 保留地址：不可路由，连接会一直挂着直到
            // 本地网络栈报错或超时，正好用来制造"请求仍在途"的状态。
            client.post(QHostAddress(QStringLiteral("192.0.2.1")), 8443,
                        QByteArray(32, 'p'), QStringLiteral("/status"),
                        QByteArrayLiteral("{}"), {}, 30000,
                        [&](const HttpDeviceClient::Reply &) { ++calls; });
            QTest::qWait(50);
            callsAtDestruction = calls;
        }
        // 析构后不应再有任何回调；用事件循环再推一轮确认没有排队中的信号打到
        // 已销毁对象上（真挂了会是 use-after-free，由崩溃/ASan 暴露）。
        QTest::qWait(200);
        QVERIFY2(callsAtDestruction >= 0, "handler state not observed");
        QCOMPARE(calls, callsAtDestruction);
        qInfo() << "in-flight calls before destruction:" << callsAtDestruction;
    }
};

QTEST_GUILESS_MAIN(HttpDeviceClientTest)
#include "http_device_client_test.moc"
