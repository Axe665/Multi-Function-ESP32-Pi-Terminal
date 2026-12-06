// 红外护栏（module_id 81）主机插件。
//
// 数据面：模块自建 HTTPS 8443（business_adapter=xiaotian_https_v2）。插件不直接
// 联网——worker 沙箱没有网络——而是通过宿主的 network_request 代发（宿主按
// 「模块自有设备」白名单放行该地址，见 AppNetworkBroker::allowDeviceHost）。
//
// 上行：emit_event(ctx, "status", {…}) 让宿主把本轮状态交给页面（sessionModel），
// 同时按 data_schema 走观测入库；下行：pi_module_action("enable"/"disable"/"sync")。
//
// 连接四要素（host/port/pin_sha256/token）由宿主在 attach 的 transport_json 里下发，
// 来源是配对文件；插件自己不留存这些凭据，也不写任何日志。

#include "modules/api/pi_module_api.h"

#include "manifest_embedded.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr char kSchema[] = "xiaotian.node.v2";
constexpr int kPollMs = 1000;

// 极简 JSON 取值：只认本协议用到的扁平结构，不引入第三方解析器。
// 值类型只区分字符串/数字/布尔，取不到就返回空。
std::string jsonString(const std::string &json, const char *key)
{
    const std::string pattern = std::string("\"") + key + "\":\"";
    const size_t start = json.find(pattern);
    if (start == std::string::npos) return {};
    const size_t begin = start + pattern.size();
    const size_t end = json.find('"', begin);
    return end == std::string::npos ? std::string() : json.substr(begin, end - begin);
}

bool jsonBool(const std::string &json, const char *key, bool fallback = false)
{
    const std::string pattern = std::string("\"") + key + "\":";
    const size_t start = json.find(pattern);
    if (start == std::string::npos) return fallback;
    const size_t begin = start + pattern.size();
    if (json.compare(begin, 4, "true") == 0) return true;
    if (json.compare(begin, 5, "false") == 0) return false;
    return fallback;
}

double jsonNumber(const std::string &json, const char *key, double fallback = 0)
{
    const std::string pattern = std::string("\"") + key + "\":";
    const size_t start = json.find(pattern);
    if (start == std::string::npos) return fallback;
    const size_t begin = start + pattern.size();
    try {
        return std::stod(json.substr(begin, 24));
    } catch (...) {
        return fallback;
    }
}

// 从嵌套对象里取 pogo.wired / pogo.rx_frames：直接在原串里找第一次出现，
// 因为 status 只有这一个嵌套对象，不存在歧义。
bool pogoWired(const std::string &json)
{
    const size_t pogo = json.find("\"pogo\":{");
    if (pogo == std::string::npos) return false;
    return jsonBool(json.substr(pogo), "wired", false);
}

}  // namespace

struct pi_module_handle {
    const pi_host_services_t *services = nullptr;
    std::string transportJson;

    // 不放后台线程：network_request 是宿主的同步 IPC（内部有 QSocketNotifier），
    // 只能在 worker 主线程的事件循环里调用。自建线程去调会得到
    // "Socket notifiers cannot be enabled or disabled from another thread"，
    // 请求根本发不出去。轮询节奏改由宿主用 action("sync") 驱动。
    bool attached = false;

    // 设备四要素（只在内存里，不落盘）；标准 LAN 会话下 host 为空。
    std::string host, pin, token, instance;
    int port = 0;
    uint8_t transport = 2;
    // 标准数据面是宿主推送（pi_module_on_data），这里缓存最近一帧 status，
    // action 需要它的 boot_id/revision 做乐观并发校验。
    std::string lastStatus;

    std::atomic<bool> enableRequested{false};
    std::atomic<bool> disableRequested{false};
    std::atomic<bool> syncRequested{false};
};

namespace {

// 发一次 RPC，返回宿主 broker 的响应 JSON：{ok,status,bodyBase64,error}。
std::string rpc(pi_module_handle_t *m, const std::string &body)
{
    if (!m->services || !m->services->network_request) return {};
    std::string request = "{\"method\":\"POST\",\"url\":\"https://" + m->host + ":"
        + std::to_string(m->port) + "/v1/rpc\",\"headers\":{\"Authorization\":\"Bearer "
        + m->token + "\",\"Content-Type\":\"application/json\"},\"bodyBase64\":\"";
    // 请求体很小（几十字节），这里直接手写 base64，省一个依赖。
    static const char *kAlphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const auto *bytes = reinterpret_cast<const unsigned char *>(body.data());
    for (size_t i = 0; i < body.size(); i += 3) {
        unsigned int chunk = bytes[i] << 16;
        if (i + 1 < body.size()) chunk |= bytes[i + 1] << 8;
        if (i + 2 < body.size()) chunk |= bytes[i + 2];
        request += kAlphabet[(chunk >> 18) & 0x3f];
        request += kAlphabet[(chunk >> 12) & 0x3f];
        request += i + 1 < body.size() ? kAlphabet[(chunk >> 6) & 0x3f] : '=';
        request += i + 2 < body.size() ? kAlphabet[chunk & 0x3f] : '=';
    }
    request += "\",\"timeoutMs\":5000}";
    const char *result = m->services->network_request(m->services->context, request.c_str());
    return result ? std::string(result) : std::string();
}

std::string base64Decode(const std::string &text)
{
    static const std::string kAlphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::vector<int> table(256, -1);
    for (int i = 0; i < 64; ++i) table[static_cast<unsigned char>(kAlphabet[i])] = i;
    std::string out;
    int value = 0, bits = -8;
    for (unsigned char c : text) {
        if (table[c] < 0) continue;
        value = (value << 6) + table[c];
        bits += 6;
        if (bits >= 0) {
            out += char((value >> bits) & 0xFF);
            bits -= 8;
        }
    }
    return out;
}

// 把 broker 响应里的 body 取出来并确认 RPC 层成功。
bool unwrap(const std::string &brokerJson, std::string *body, std::string *error)
{
    if (brokerJson.empty()) {
        if (error) *error = "宿主网络接口不可用";
        return false;
    }
    if (!jsonBool(brokerJson, "ok", false)) {
        if (error) *error = jsonString(brokerJson, "error");
        return false;
    }
    const std::string encoded = jsonString(brokerJson, "bodyBase64");
    if (encoded.empty()) {
        if (error) *error = "响应为空";
        return false;
    }
    *body = base64Decode(encoded);
    if (!jsonBool(*body, "ok", false)) {
        if (error) *error = jsonString(*body, "error");
        return false;
    }
    return true;
}

void publish(pi_module_handle_t *m, const std::string &status, const char *error)
{
    if (!m->services || !m->services->emit_event) return;
    if (error && *error) {
        const std::string payload = std::string("{\"online\":false,\"error\":\"") + error + "\"}";
        m->services->emit_event(m->services->context, "status", payload.c_str());
        return;
    }
    // 直接把设备 status 原样交给页面：字段含义由固件定义，插件不重命名，
    // 免得两侧各维护一份映射。online/offline 由宿主按是否收到帧判断。
    m->services->emit_event(m->services->context, "status", status.c_str());
}

}  // namespace

extern "C" {

uint32_t pi_module_api_version(void) { return PI_MODULE_API_VERSION; }

const char *pi_module_manifest_json(void)
{
    // 由 CMake 把 manifest.json 原样嵌进来，保证与 manifest 文件逐字节一致
    // （ModuleManager 会比较两者解析出的对象是否相同）。
    return XIAOTIAN_MANIFEST_JSON;
}

pi_module_handle_t *pi_module_create(const pi_host_services_t *host)
{
    if (!host || host->api_version != PI_MODULE_API_VERSION) return nullptr;
    auto *module = new pi_module_handle_t;
    module->services = host;
    return module;
}

void pi_module_destroy(pi_module_handle_t *module) { delete module; }

int pi_module_on_attach(pi_module_handle_t *module, const char *transport_json)
{
    if (!module || !transport_json) return -1;
    module->transportJson = transport_json;
    // 宿主把配对文件里的四要素合并进 transport_json（见 ConnectionManager）。
    module->host = jsonString(module->transportJson, "device_host");
    module->port = int(jsonNumber(module->transportJson, "device_port", 8443));
    module->pin = jsonString(module->transportJson, "pin_sha256");
    module->token = jsonString(module->transportJson, "token");
    module->instance = jsonString(module->transportJson, "module_instance");
    // 两种形态：
    //   · 设备直连（过渡期）：有 device_host，数据走 network_request 拉 HTTPS；
    //   · 标准 LAN：只有 pin_sha256 + token，数据由宿主推 pi_module_on_data，
    //     命令走 send_data。后者不再要求 host/port。
    const bool standardLane = module->host.empty() && !module->pin.empty();
    if (!standardLane &&
        (module->host.empty() || module->pin.empty() || module->token.empty() || module->port <= 0)) {
        if (module->services && module->services->log)
            module->services->log(2, "xiaotian: 缺少设备连接参数（host/port/pin_sha256/token）");
        return -1;
    }
    module->attached = true;
    if (module->services && module->services->log) {
        const std::string note = std::string("xiaotian: attach ")
            + (standardLane ? "standard-lan" : "device-direct")
            + (module->host.empty() ? "" : " host=" + module->host + ":" + std::to_string(module->port))
            + " pin=" + module->pin.substr(0, 8)
            + " token=" + std::to_string(module->token.size()) + "B";
        module->services->log(3, note.c_str());
    }
    if (!standardLane) {
        // 直连：先同步拉一次，页面打开时就有数据；之后由宿主的轮询驱动 sync。
        pi_module_action(module, "sync");
    }
    return 0;
}

void pi_module_on_transport_connected(pi_module_handle_t *module, uint8_t transport)
{
    if (module) module->transport = transport;
}

int pi_module_on_data(pi_module_handle_t *module, uint8_t, const uint8_t *payload, uint32_t length)
{
    if (!module || !payload || !length) return -1;
    module->lastStatus.assign(reinterpret_cast<const char *>(payload), length);
    if (module->services && module->services->emit_event)
        module->services->emit_event(module->services->context, "status",
                                     module->lastStatus.c_str());
    return 0;
}

void pi_module_on_disconnect_request(pi_module_handle_t *, const char *) {}

void pi_module_on_detach(pi_module_handle_t *module)
{
    if (module) module->attached = false;
}

void pi_module_stop(pi_module_handle_t *module) { pi_module_on_detach(module); }

const char *pi_module_qml_page(pi_module_handle_t *) { return nullptr; }

int pi_module_action(pi_module_handle_t *module, const char *action)
{
    if (!module || !action || !module->attached) return -1;
    const std::string name(action);

    // 标准 LAN：命令走业务通道 send_data；格式与 HTTPS RPC 的 body 一致，
    // 固件的 data_lan 回调会把它原样交给 rpc()。
    if (module->host.empty()) {
        if (!module->services || !module->services->send_data) return -1;
        std::string body;
        if (name == "enable" || name == "disable") {
            // 还没有收到过 status：先要一帧，下一次点击才能带上 boot_id。
            if (module->lastStatus.empty()) {
                const std::string request = "{\"op\":\"status\"}";
                return module->services->send_data(module->services->context, module->transport,
                                                   reinterpret_cast<const uint8_t *>(request.data()),
                                                   uint32_t(request.size())) == 0 ? 0 : -1;
            }
            const std::string boot = jsonString(module->lastStatus, "boot_id");
            const long revision = std::lround(jsonNumber(module->lastStatus, "revision", 0));
            body = std::string("{\"op\":\"") + (name == "enable" ? "enable" : "disable")
                + "\",\"boot_id\":\"" + boot + "\",\"if_revision\":" + std::to_string(revision) + "}";
        } else if (name == "sync") {
            body = "{\"op\":\"status\"}";
        } else {
            return -1;
        }
        const int rc = module->services->send_data(module->services->context, module->transport,
                                                   reinterpret_cast<const uint8_t *>(body.data()),
                                                   uint32_t(body.size()));
        if (module->services->log)
            module->services->log(rc == 0 ? 3 : 2,
                (std::string("xiaotian: send_data ") + name + (rc == 0 ? " queued" : " failed")).c_str());
        return rc == 0 ? 0 : -1;
    }

    std::string body = "{\"op\":\"status\"}";
    if (name == "enable" || name == "disable") {
        // 先读一次状态拿 boot_id/revision：设备用乐观并发拒绝过期指令。
        std::string status;
        std::string error;
        if (!unwrap(rpc(module, "{\"op\":\"status\"}"), &status, &error)) {
            publish(module, {}, error.empty() ? "设备不可达" : error.c_str());
            return -1;
        }
        const std::string boot = jsonString(status, "boot_id");
        const long revision = std::lround(jsonNumber(status, "revision", 0));
        body = std::string("{\"op\":\"") + (name == "enable" ? "enable" : "disable")
            + "\",\"boot_id\":\"" + boot + "\",\"if_revision\":" + std::to_string(revision) + "}";
    } else if (name != "sync") {
        return -1;
    }

    std::string payload;
    std::string error;
    const bool ok = unwrap(rpc(module, body), &payload, &error);
    if (module->services && module->services->log) {
        const std::string note = std::string("xiaotian: action ") + name + (ok ? " ok" : " failed: ")
            + (ok ? std::to_string(payload.size()) + "B" : error);
        module->services->log(ok ? 3 : 2, note.c_str());
    }
    if (ok) publish(module, payload, nullptr);
    else publish(module, {}, error.empty() ? "设备不可达" : error.c_str());
    return 0;
}

}  // extern "C"
