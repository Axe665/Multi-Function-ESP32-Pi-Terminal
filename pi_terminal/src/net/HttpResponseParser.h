#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QString>
#include <QtGlobal>

// 纯 HTTP/1.x 响应解析器（只依赖 QtCore，不 include 任何 QtNetwork 头）。
//
// 为什么有它：改造前这段逻辑内联在 HttpDeviceClient::onReadyRead() 的 socket
// 回调里（找 "\r\n\r\n"、拆状态行/头、按 Content-Length 截 body、EOF 收尾），
// 没有 socket 注入缝，导致「分片到达」「chunked」「超限」「畸形状态行」全部
// 无法单测。抽出来以后这些路径都是纯函数级测试。
//
// 用法（HttpDeviceClient 就是这么用的）：
//     HttpResponseParser parser;
//     parser.feed(chunk);                     // socket readyRead 的每个分片，可调多次
//     if (parser.stopped()) { ... }           // true = complete / 出错 / 超限，别再喂
//     parser.finish();                        // EOF / 对端关闭时调用，收尾
//     const HttpResponse &r = parser.response();
//
// 超时不在本类里：仍然是 HttpDeviceClient 的 QTimer 负责，解析器不管时钟。
struct HttpResponse {
    int status = 0;
    // 头名统一转小写后作为键（同名后者覆盖）。值保留原始大小写与空白裁剪结果。
    QHash<QByteArray, QByteArray> headers;
    QByteArray body;
    bool truncated = false;  // 超过 body 上限被截断（不再是完整响应）
    bool complete = false;   // 状态行、头部、body 都收齐
    QString error;           // 非空表示解析失败

    // 大小写不敏感地查一个头；不存在返回空 QByteArray（用 hasHeader 区分）。
    QByteArray header(const QByteArray &name) const { return headers.value(name.toLower()); }
    bool hasHeader(const QByteArray &name) const { return headers.contains(name.toLower()); }
};

class HttpResponseParser {
public:
    // 单次响应的 body 上限，与改造前 HttpDeviceClient.cpp 里的 kMaxBody 一致。
    static constexpr int kDefaultMaxBody = 512 * 1024;

    explicit HttpResponseParser(int maxBody = kDefaultMaxBody)
        : maxBody_(maxBody > 0 ? maxBody : kDefaultMaxBody)
    {
    }

    // 喂一个分片，可调多次。返回 true 表示"可以停止喂了"（成功/失败/超限）。
    bool feed(const QByteArray &chunk)
    {
        if (stopped_) return true;
        if (chunk.isEmpty()) return false;
        buffer_ += chunk;
        pump();
        return stopped_;
    }

    // 结束信号：EOF / 连接关闭时调用。
    //   - EOF 结尾（无 Content-Length、非 chunked）：把已收内容当完整 body；
    //   - 定长体没收到声明长度：error = "HTTP: truncated body"（保留已收 body）；
    //   - chunked 没收尾（缺 0\r\n\r\n）：error = "HTTP: truncated body"；
    //   - 连头部都没收全：error = "HTTP: malformed response"。
    // 幂等：已经 complete / 出错 / 截断时什么都不做。
    void finish()
    {
        if (stopped_) return;
        switch (state_) {
        case State::Headers:
            fail(QStringLiteral("HTTP: malformed response"));
            break;
        case State::ContentLengthBody:
            if (response_.body.size() >= contentLength_) {
                response_.complete = true;
                stopped_ = true;
            } else {
                fail(QStringLiteral("HTTP: truncated body"));
            }
            break;
        case State::EofBody:
            response_.complete = true;
            stopped_ = true;
            break;
        case State::ChunkSize:
        case State::ChunkData:
        case State::ChunkDataCrlf:
        case State::ChunkTrailer:
            fail(QStringLiteral("HTTP: truncated body"));
            break;
        case State::Done:
            break;
        }
    }

    const HttpResponse &response() const { return response_; }
    bool headersComplete() const { return headersComplete_; }
    bool stopped() const { return stopped_; }
    // 头部里有任意一行 Transfer-Encoding 含 "chunked" 即为 true
    // （与改造前逐行扫描的判定一致）。
    bool isChunked() const { return chunked_; }

private:
    enum class State {
        Headers,            // 等 "\r\n\r\n"
        ContentLengthBody,  // 定长体：收够 contentLength_ 字节
        EofBody,            // 无长度：收到 EOF 为止
        ChunkSize,          // 分块：读 "<hex>[;ext]\r\n"
        ChunkData,          // 分块：读 chunkRemaining_ 字节数据
        ChunkDataCrlf,      // 分块：吃掉数据后的 "\r\n"
        ChunkTrailer,       // 分块：0 号块之后读 trailer，直到空行
        Done,
    };

    // 头部缓冲的硬上限：正常头几百字节，这里只是防恶意对端把内存喂爆。
    // 取 max(调用方上限, 64 KiB)，保证测试用小 maxBody 时头部不会被误判截断；
    // 默认 512 KiB 时恰好等于改造前"当前未消费缓冲 > kMaxBody 即失败"的量级。
    static constexpr int kMaxHeaderBytes = 64 * 1024;
    int headerLimit() const { return maxBody_ > kMaxHeaderBytes ? maxBody_ : kMaxHeaderBytes; }

    void pump()
    {
        while (!stopped_) {
            switch (state_) {
            case State::Headers:
                // 头解析完可能已经有 body 字节在 buffer_ 里，继续往下走。
                if (!pumpHeaders()) return;
                continue;
            case State::ContentLengthBody:
                // true = 已收齐（state_ 变 Done），false = 等更多分片。
                if (!pumpContentLengthBody()) return;
                continue;
            case State::EofBody:
                pumpEofBody();
                return;  // 吃光 buffer_ 后等 finish()（EOF）收尾
            case State::ChunkSize:
                if (!pumpChunkSize()) return;
                continue;  // 同一个分片里可能已经带着 chunk 数据
            case State::ChunkData:
                if (!pumpChunkData()) return;
                continue;
            case State::ChunkDataCrlf:
                if (!pumpChunkDataCrlf()) return;
                continue;
            case State::ChunkTrailer:
                if (!pumpChunkTrailer()) return;
                continue;
            case State::Done:
                return;
            }
        }
    }

    // 返回 true 表示头部已解析完、可以继续处理 body。
    bool pumpHeaders()
    {
        const int split = buffer_.indexOf("\r\n\r\n");
        if (split < 0) {
            // 连响应头都超过上限：整体判超限（改造前是"当前缓冲 > kMaxBody"就失败）。
            if (buffer_.size() > headerLimit()) markTruncated();
            return false;
        }
        const QByteArray head = buffer_.left(split);
        buffer_.remove(0, split + 4);
        headersComplete_ = true;
        return parseHead(head);
    }

    bool parseHead(const QByteArray &head)
    {
        const QList<QByteArray> lines = head.split('\n');
        if (lines.isEmpty()) {  // 与改造前一致的防御分支（split 后实际不会为空）
            fail(QStringLiteral("HTTP: malformed response"));
            return false;
        }

        // 状态行：严格到"HTTP/ 前缀 + 三位数字状态码"。
        // 改造前是宽松的 split(' ')[1].toInt()，畸形行会落到 status=0 并被
        // 非 2xx 分支拒绝成 "HTTP: 0"；这里同样把 status 留成 0，只是额外给出
        // 解析器层可断言的 error。
        const QList<QByteArray> statusLine = lines.first().trimmed().split(' ');
        bool statusOk = false;
        int status = 0;
        if (statusLine.size() >= 2) status = statusLine.at(1).toInt(&statusOk);
        if (statusLine.size() < 2 || !statusLine.first().startsWith("HTTP/") || !statusOk
            || status < 100 || status > 999) {
            response_.status = 0;
            fail(QStringLiteral("HTTP: malformed response"));
            return false;
        }
        response_.status = status;

        // 头行：名字小写化、值裁剪首尾空白；冒号位置 <= 0 的行忽略（与改造前一致）。
        for (int i = 1; i < lines.size(); ++i) {
            const QByteArray line = lines.at(i).trimmed();
            const int colon = line.indexOf(':');
            if (colon <= 0) continue;
            const QByteArray name = line.left(colon).trimmed().toLower();
            const QByteArray value = line.mid(colon + 1).trimmed();
            response_.headers.insert(name, value);
            if (name == "transfer-encoding" && value.toLower().contains("chunked"))
                chunked_ = true;
        }

        if (chunked_) {
            state_ = State::ChunkSize;
            return true;
        }
        if (response_.headers.contains("content-length")) {
            // 与改造前一致：toLongLong 解析失败得到 0（于是"立即收齐"），
            // 负数当作"没有长度"，退化成 EOF 结尾。
            contentLength_ = response_.headers.value("content-length").toLongLong();
            state_ = contentLength_ >= 0 ? State::ContentLengthBody : State::EofBody;
        } else {
            contentLength_ = -1;
            state_ = State::EofBody;
        }
        return true;
    }

    // 返回 true = 已经收齐（state_ 推进到 Done）；false = 需要更多分片。
    bool pumpContentLengthBody()
    {
        if (response_.body.size() >= contentLength_) {
            response_.complete = true;
            stopped_ = true;
            state_ = State::Done;
            return true;
        }
        const qint64 remaining = contentLength_ - response_.body.size();
        const int take = int(qMin<qint64>(remaining, buffer_.size()));
        if (take <= 0) return false;  // 等更多分片
        if (!appendToBody(buffer_.left(take))) return false;
        buffer_.remove(0, take);
        if (response_.body.size() >= contentLength_) {
            response_.complete = true;
            stopped_ = true;
            state_ = State::Done;
            return true;
        }
        return false;
    }

    void pumpEofBody()
    {
        // 无 Content-Length：有多少收多少，等 finish()（EOF）才判完整。
        if (buffer_.isEmpty()) return;
        if (!appendToBody(buffer_)) return;
        buffer_.clear();
    }

    bool pumpChunkSize()
    {
        const int eol = buffer_.indexOf("\r\n");
        if (eol < 0) {
            if (buffer_.size() > headerLimit()) markTruncated();
            return false;
        }
        QByteArray line = buffer_.left(eol);
        buffer_.remove(0, eol + 2);
        const int semicolon = line.indexOf(';');  // 忽略 "4;ext=1" 这类扩展
        if (semicolon >= 0) line = line.left(semicolon);
        line = line.trimmed();  // 与改造前的头部值一样容忍首尾空白

        bool ok = false;
        const qint64 size = line.toLongLong(&ok, 16);
        if (!ok || size < 0) {
            fail(QStringLiteral("HTTP: malformed chunked body"));
            return false;
        }
        if (size == 0) {
            state_ = State::ChunkTrailer;
            return true;
        }
        chunkRemaining_ = size;
        state_ = State::ChunkData;
        return true;
    }

    // 返回 true = 当前 chunk 已读满、状态推进到 ChunkDataCrlf；false = 等更多分片。
    bool pumpChunkData()
    {
        const int take = int(qMin<qint64>(chunkRemaining_, buffer_.size()));
        if (take > 0) {
            if (!appendToBody(buffer_.left(take))) return false;
            buffer_.remove(0, take);
            chunkRemaining_ -= take;
        }
        if (chunkRemaining_ > 0) return false;
        state_ = State::ChunkDataCrlf;
        return true;
    }

    bool pumpChunkDataCrlf()
    {
        if (buffer_.isEmpty()) return false;
        if (buffer_.startsWith("\r\n")) {
            buffer_.remove(0, 2);
        } else if (buffer_.startsWith('\n')) {
            buffer_.remove(0, 1);  // 容忍裸 LF 收尾，避免把正常内容判成畸形
        } else if (buffer_ == "\r") {
            return false;  // 分片正好切在 CRLF 中间：等下一个字节
        } else {
            fail(QStringLiteral("HTTP: malformed chunked body"));
            return false;
        }
        state_ = State::ChunkSize;
        return true;
    }

    bool pumpChunkTrailer()
    {
        const int eol = buffer_.indexOf("\r\n");
        if (eol < 0) {
            if (buffer_.size() > headerLimit()) markTruncated();
            return false;
        }
        const QByteArray line = buffer_.left(eol);
        buffer_.remove(0, eol + 2);
        if (line.isEmpty()) {
            // 0 号块之后的空行 = 分块体结束。
            response_.complete = true;
            stopped_ = true;
            state_ = State::Done;
        }
        // 非空 trailer 行忽略（改造前不支持 chunked，没有可对齐的语义）。
        return !stopped_;
    }

    // 追加 body；超上限时只保留到上限并标记 truncated（返回 false 表示调用方要停）。
    bool appendToBody(const QByteArray &data)
    {
        if (response_.body.size() + data.size() > maxBody_) {
            const qsizetype room = maxBody_ - response_.body.size();
            if (room > 0) response_.body += data.left(room);
            markTruncated();
            return false;
        }
        response_.body += data;
        return true;
    }

    void markTruncated()
    {
        response_.truncated = true;
        stopped_ = true;
        state_ = State::Done;
    }

    void fail(const QString &message)
    {
        response_.error = message;
        stopped_ = true;
        state_ = State::Done;
    }

    State state_ = State::Headers;
    HttpResponse response_;
    QByteArray buffer_;  // 还没消费的字节（分片边界就在这里被抹平）
    int maxBody_ = kDefaultMaxBody;
    qint64 contentLength_ = -1;
    qint64 chunkRemaining_ = 0;
    bool headersComplete_ = false;
    bool chunked_ = false;
    bool stopped_ = false;
};
