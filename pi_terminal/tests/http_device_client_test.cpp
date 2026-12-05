// 模块自有设备 HTTPS 客户端（src/net/HttpDeviceClient.*）的信任模型回归。
//
// 设计约束（见 src/net/HttpDeviceClient.h 的类注释）：
//   1. VerifyNone 完成 TLS 握手（模块是自签证书，CA 链必然验不过）；
//   2. **握手成功、业务数据发出之前**比对对端证书 SHA-256(DER) 与钉扎指纹，
//      不一致立刻断开，请求体一个字节都不出去；
//   3. 空指纹等于不校验 → 必须失败关闭（PIN_REQUIRED），绝不能"连上再说"。
//
// 覆盖边界（本文件不做什么，已逐条说明）：
//   - 不起任何真实/本地 TLS 服务。需要"有对端"才能触发的分支
//     （onEncrypted 里的 PIN_MISMATCH / CN_MISMATCH）仍然测不到：
//     HttpDeviceClient 没有 socket 注入缝（socket_ 是成员对象）。
//   - 但纯逻辑已经抽出来了，不再只能"锁约定"：
//       * 指纹/CN 判定 → src/net/DevicePinPolicy.h（pinMatches / commonNameMatches）；
//       * HTTP 响应解析 → src/net/HttpResponseParser.h（状态行/头/Content-Length/
//         chunked/EOF 收尾/超限/畸形状态行）。
//     本文件对这两个头文件做纯函数级覆盖，不依赖 socket。
//   - 超时仍由 client 的 QTimer 负责，不在解析器里，也就不在这里测。
#include "net/DevicePinPolicy.h"
#include "net/HttpDeviceClient.h"
#include "net/HttpResponseParser.h"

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

// 指纹/CN 的约定直接由生产实现（src/net/DevicePinPolicy.h）回答：
// 这里不再复制一份 pinOf()/commonNameOf()，否则测试只能锁"测试自己的实现"，
// 对生产代码的回归价值接近零。下面所有断言都打到真正的那份代码上。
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

    // 指纹约定锁（纯函数层，直接打生产实现 DevicePinPolicy）：
    //   - pin 必须是 32 字节，且恰好等于 SHA-256(证书 DER)——不是 PEM 的哈希，
    //     也不是截断成 8/16 字节的短指纹；
    //   - 两张不同证书的 pin 必须不同，所以"A 的 pin + B 的证书"在
    //     HttpDeviceClient::onEncrypted 的 pinMatches 处必然判 PIN_MISMATCH，
    //     并在写请求前断开。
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
        QCOMPARE(DevicePinPolicy::commonNameOf(certA), QStringLiteral("orpi-device-a"));
        QCOMPARE(DevicePinPolicy::commonNameOf(certB), QStringLiteral("orpi-device-b"));

        const QByteArray pinA = DevicePinPolicy::fingerprintOf(certA);
        const QByteArray pinB = DevicePinPolicy::fingerprintOf(certB);
        QCOMPARE(pinA.size(), 32);
        QCOMPARE(pinB.size(), 32);
        // 用 QCryptographicHash 独立算一遍：锁的是"SHA-256(DER)"这个约定，
        // 而不是"生产函数返回了它自己"。
        QCOMPARE(pinA, QCryptographicHash::hash(certA.toDer(), QCryptographicHash::Sha256));
        QVERIFY2(pinA != pinB,
                 "two distinct certificates produced the same pinned fingerprint");

        // "pin 匹配" = 同长度 + 逐字节相等；"不匹配"必须能被判定（而不是退化成空 pin）。
        QVERIFY(DevicePinPolicy::pinMatches(certA, pinA));
        QVERIFY(DevicePinPolicy::pinMatches(certB, pinB));
        QVERIFY2(!DevicePinPolicy::pinMatches(certB, pinA),
                 "pin from certificate A matched certificate B");
        QVERIFY2(!DevicePinPolicy::pinMatches(certA, pinB),
                 "pin from certificate B matched certificate A");
        // CN 期望值不匹配同样要能被判定（防同网段换设备冒充）。
        QVERIFY(!DevicePinPolicy::commonNameMatches(certB, QStringLiteral("orpi-device-a")));

        // 空证书 → 空 pin（长度 0），不能碰巧等于某个 32 字节指纹。
        QVERIFY(DevicePinPolicy::fingerprintOf(QSslCertificate()).isEmpty());
        QVERIFY(!DevicePinPolicy::pinMatches(certA, QByteArray()));
    }

    // 言外之意：两张证书互为"陌生证书"。A 的 pin 撞 B 的证书必须 false，
    // 且短前缀（8/16/31 字节）也必须 false——长度门禁不能被绕过。
    void pinMatchesRejectsForeignCertificate()
    {
        const QList<QSslCertificate> listA = certificatesFrom(kCertificateA);
        const QList<QSslCertificate> listB = certificatesFrom(kCertificateB);
        QCOMPARE(listA.size(), 1);
        QCOMPARE(listB.size(), 1);
        const QSslCertificate certA = listA.first();
        const QSslCertificate certB = listB.first();
        const QByteArray pinA = DevicePinPolicy::fingerprintOf(certA);
        const QByteArray pinB = DevicePinPolicy::fingerprintOf(certB);

        QVERIFY(DevicePinPolicy::pinMatches(certA, pinA));
        QVERIFY2(!DevicePinPolicy::pinMatches(certA, pinB),
                 "certificate A accepted the pin of certificate B");
        // 任务原话的场景：A 的 pin + B 的证书 → false（两个方向都查）。
        QVERIFY2(!DevicePinPolicy::pinMatches(certB, pinA),
                 "certificate B accepted the pin of certificate A");

        // 32 字节定长：任何截短的 pin 都不能通过，即便前缀完全一致。
        QVERIFY(!DevicePinPolicy::pinMatches(certA, pinA.left(31)));
        QVERIFY(!DevicePinPolicy::pinMatches(certA, pinA.left(16)));
        QVERIFY(!DevicePinPolicy::pinMatches(certA, pinA.left(8)));
        // 空 pin / 空证书同样失败关闭。
        QVERIFY(!DevicePinPolicy::pinMatches(certA, QByteArray()));
        QVERIFY(!DevicePinPolicy::pinMatches(QSslCertificate(), pinA));
        // 随手一个 32 字节垃圾也不能通过。
        QVERIFY(!DevicePinPolicy::pinMatches(certA, QByteArray(32, '\x42')));
    }

    // CN 判定：B 的期望值不能接受 A 的证书；空期望值不是"谁都能过"
    // （不校验的语义在 client 的 !expectedCn_.isEmpty() 里，不在这个函数里）。
    void commonNameMatchesRejectsWrongCn()
    {
        const QList<QSslCertificate> listA = certificatesFrom(kCertificateA);
        const QList<QSslCertificate> listB = certificatesFrom(kCertificateB);
        QCOMPARE(listA.size(), 1);
        QCOMPARE(listB.size(), 1);
        const QSslCertificate certA = listA.first();
        const QSslCertificate certB = listB.first();

        QVERIFY(DevicePinPolicy::commonNameMatches(certA, QStringLiteral("orpi-device-a")));
        QVERIFY(DevicePinPolicy::commonNameMatches(certB, QStringLiteral("orpi-device-b")));
        QVERIFY2(!DevicePinPolicy::commonNameMatches(certA, QStringLiteral("orpi-device-b")),
                 "certificate A accepted the CN of certificate B");
        QVERIFY2(!DevicePinPolicy::commonNameMatches(certB, QStringLiteral("orpi-device-a")),
                 "certificate B accepted the CN of certificate A");
        // 大小写与前缀不参与"相等"：CN 是精确匹配，不是 contains/startsWith。
        QVERIFY(!DevicePinPolicy::commonNameMatches(certA, QStringLiteral("ORPI-DEVICE-A")));
        QVERIFY(!DevicePinPolicy::commonNameMatches(certA, QStringLiteral("orpi-device")));
        QVERIFY(!DevicePinPolicy::commonNameMatches(certA, QStringLiteral("orpi-device-a/x")));
        // 空期望值与空证书：函数层返回是否相等；client 必须先判空才调（见实现注释）。
        QVERIFY(!DevicePinPolicy::commonNameMatches(certA, QString()));
        QVERIFY(!DevicePinPolicy::commonNameMatches(QSslCertificate(), QStringLiteral("orpi-device-a")));
    }

    // ---------------------------------------------------------------------
    // 以下 6 个用例覆盖 src/net/HttpResponseParser.h（改造前内联在
    // HttpDeviceClient::onReadyRead 的 socket 回调里，完全测不到）。
    // 全部纯函数级：不建 socket、不碰 TLS。
    // ---------------------------------------------------------------------

    // Content-Length 响应，分两片喂：先只有头，再补 body。
    // 断言 status / header（大小写不敏感查询）/ body，以及"头收全 ≠ 响应收全"。
    void parsesContentLengthResponse()
    {
        const QByteArray body = QByteArrayLiteral("{\"ok\":true}");
        QByteArray head = "HTTP/1.1 200 OK\r\n";
        head += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
        head += "Content-Type: application/json\r\n\r\n";

        HttpResponseParser parser;
        // 第一片：只有头部。必须认出状态码与头，但还不能算完整。
        QVERIFY2(!parser.feed(head), "header-only chunk must not stop the parser");
        QVERIFY(parser.headersComplete());
        QCOMPARE(parser.response().status, 200);
        QCOMPARE(parser.response().header("content-length"), QByteArray::number(body.size()));
        QCOMPARE(parser.response().header("content-type"), QByteArrayLiteral("application/json"));
        QVERIFY(!parser.response().complete);
        QVERIFY(parser.response().body.isEmpty());
        QVERIFY(parser.response().error.isEmpty());
        QVERIFY(!parser.response().truncated);

        // 第二片：body 到齐 → 停止，body 恰好等于 Content-Length 声明的字节。
        QVERIFY2(parser.feed(body), "body finishing the response must stop the parser");
        QVERIFY(parser.response().complete);
        QCOMPARE(parser.response().body, body);
        QCOMPARE(parser.response().status, 200);
        QVERIFY(parser.response().error.isEmpty());
        QVERIFY(!parser.response().truncated);

        // 收齐后再喂（真实 socket 尾部可能还有字节）不得改变结果。
        QVERIFY(parser.feed("extra bytes after content-length"));
        QCOMPARE(parser.response().body, body);
    }

    // chunked 响应：多个 chunk + `0\r\n\r\n` 结尾，分片切在 chunk 数据中间。
    void parsesChunkedResponse()
    {
        QByteArray head = "HTTP/1.1 200 OK\r\n";
        head += "Transfer-Encoding: chunked\r\n";
        head += "Content-Type: text/plain\r\n\r\n";

        HttpResponseParser parser;
        QVERIFY2(!parser.feed(head), "chunked header alone must not complete the response");
        QVERIFY(parser.headersComplete());
        QVERIFY(parser.isChunked());
        QCOMPARE(parser.response().status, 200);

        // 切分点故意选在 chunk 数据行中间与两个 chunk 之间。
        QVERIFY(!parser.feed("5\r\nhel"));
        QVERIFY(!parser.feed("lo\r\n6\r\n wor"));
        QVERIFY(!parser.response().complete);
        QVERIFY(parser.response().error.isEmpty());

        QVERIFY2(parser.feed("ld\r\n0\r\n\r\n"), "0-chunk terminator must finish the body");
        QVERIFY(parser.response().complete);
        QCOMPARE(parser.response().body, QByteArrayLiteral("hello world"));
        QCOMPARE(parser.response().status, 200);
        QVERIFY(parser.response().error.isEmpty());
        QVERIFY(!parser.response().truncated);
    }

    // 既没有 Content-Length 也不 chunked 的响应：靠 EOF（finish()）判完整。
    void eofWithoutLengthCompletesBody()
    {
        HttpResponseParser parser;
        QVERIFY(!parser.feed("HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n"));
        QVERIFY(parser.headersComplete());
        QVERIFY(!parser.response().complete);

        // 没有声明长度：分片内容直接进 body，但收齐与否只能等 EOF。
        QVERIFY(!parser.feed("{\"partial\":"));
        QVERIFY(!parser.feed("true}"));
        QVERIFY(!parser.response().complete);
        QVERIFY(parser.response().error.isEmpty());

        parser.finish();
        QVERIFY(parser.response().complete);
        QCOMPARE(parser.response().body, QByteArrayLiteral("{\"partial\":true}"));
        QCOMPARE(parser.response().status, 200);
        QVERIFY(parser.response().error.isEmpty());
    }

    // 非法状态行 → error 非空、status 留 0（client 据此仍然产出改造前的
    // "HTTP: 0"，对外错误码不变）。
    void rejectsMalformedStatusLine()
    {
        {
            HttpResponseParser parser;
            QVERIFY(parser.feed("NOT-HTTP 200 OK\r\nContent-Length: 0\r\n\r\n"));
            QVERIFY2(!parser.response().error.isEmpty(),
                     "a status line without the HTTP/ prefix must be rejected");
            QCOMPARE(parser.response().status, 0);
            QVERIFY(!parser.response().complete);
        }
        {
            // 有 HTTP/ 前缀但状态码不是数字。
            HttpResponseParser parser;
            QVERIFY(parser.feed("HTTP/1.1 abc OK\r\nContent-Length: 0\r\n\r\n"));
            QVERIFY2(!parser.response().error.isEmpty(),
                     "a non-numeric status code must be rejected");
            QCOMPARE(parser.response().status, 0);
        }
        {
            // 空状态行（响应直接从 "\r\n\r\n" 开始）。
            HttpResponseParser parser;
            QVERIFY(parser.feed("\r\n\r\n"));
            QVERIFY(!parser.response().error.isEmpty());
            QCOMPARE(parser.response().status, 0);
        }
    }

    // 超过单次最大 body → truncated=true，body 长度恰好等于上限（不是清空、不是溢出）。
    void truncatesOversizedBody()
    {
        const int kLimit = 16;
        HttpResponseParser parser(kLimit);

        QByteArray head = "HTTP/1.1 200 OK\r\n";
        head += "Content-Length: 1024\r\n\r\n";
        // 头部本身远小于上限：不能在头阶段被误判截断（头有独立的宽上限）。
        QVERIFY(!parser.feed(head));
        QVERIFY(parser.headersComplete());
        QVERIFY(!parser.response().truncated);

        QVERIFY2(parser.feed(QByteArray(1024, 'x')), "oversized body must stop the parser");
        QVERIFY(parser.response().truncated);
        QVERIFY2(!parser.response().complete, "a truncated body is not a complete response");
        QVERIFY(parser.response().error.isEmpty());
        QCOMPARE(parser.response().body.size(), kLimit);
        QCOMPARE(parser.response().body, QByteArray(kLimit, 'x'));
    }

    // 头名大小写不敏感：存储键统一小写，任意大小写查询都能命中；值只裁首尾空白。
    void headerNamesAreCaseInsensitive()
    {
        HttpResponseParser parser;
        QVERIFY(!parser.feed("HTTP/1.1 200 OK\r\n"
                             "Content-Type: application/json\r\n"
                             "X-CuStOm-HeAdEr:  spaced value  \r\n"
                             "Content-Length: 2\r\n\r\n"));
        const HttpResponse &response = parser.response();

        QCOMPARE(response.header("content-type"), QByteArrayLiteral("application/json"));
        QCOMPARE(response.header("CONTENT-TYPE"), QByteArrayLiteral("application/json"));
        QCOMPARE(response.header("Content-Type"), QByteArrayLiteral("application/json"));
        QCOMPARE(response.header("x-custom-header"), QByteArrayLiteral("spaced value"));
        QCOMPARE(response.header("X-CUSTOM-HEADER"), QByteArrayLiteral("spaced value"));
        QVERIFY(response.hasHeader("CONTENT-LENGTH"));
        QVERIFY(!response.hasHeader("x-missing"));
        // 存储键是小写（顺带锁住"同名后者覆盖"的容器契约）。
        QVERIFY(response.headers.contains("content-type"));
        QVERIFY(!response.headers.contains("Content-Type"));
    }

    // 32 字节 pin 通过长度门禁后会真的进入连接阶段：连一个没有监听者的本地端口，
    // 必须得到 NETWORK/TIMEOUT 这类传输层失败，而不是 PIN_REQUIRED。
    // （真正的 PIN_MISMATCH 需要 TLS 对端，本文件不起服务，见文件头边界说明。）
    void validPinReachesConnectionPhase()
    {
        const QList<QSslCertificate> list = certificatesFrom(kCertificateB);
        QCOMPARE(list.size(), 1);
        const QByteArray pin = DevicePinPolicy::fingerprintOf(list.first());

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
