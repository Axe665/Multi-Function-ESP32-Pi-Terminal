// 红外护栏（module_id 81）主机插件。
//
// 数据面：标准 LAN 业务通道。模块固件通过 pi_module_on_data 推送 status，
// 命令经 send_data 下发；插件不直接联网，也不读取配对文件。
//
// 上行：emit_event(ctx, "status", {…}) 让宿主把本轮状态交给页面（sessionModel），
// 同时按 data_schema 走观测入库；下行：pi_module_action("enable"/"disable"/"sync")。

#include "modules/api/pi_module_api.h"

#include "manifest_embedded.h"

#include <cmath>
#include <cstring>
#include <string>

namespace {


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

}  // namespace

struct pi_module_handle {
    const pi_host_services_t *services = nullptr;
    bool attached = false;
    std::string pin, instance;
    uint8_t transport = 2;
    // 标准数据面是宿主推送（pi_module_on_data），这里缓存最近一帧 status，
    // action 需要它的 boot_id/revision 做乐观并发校验。
    std::string lastStatus;
};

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
    if (!jsonString(transport_json, "device_host").empty()) {
        if (module->services && module->services->log)
            module->services->log(2, "xiaotian: 设备直连已移除，只支持标准 LAN 会话");
        return -1;
    }
    module->pin = jsonString(transport_json, "pin_sha256");
    module->instance = jsonString(transport_json, "module_instance");
    if (module->pin.empty()) {
        if (module->services && module->services->log)
            module->services->log(2, "xiaotian: 缺少标准 LAN 会话所需的 pin_sha256");
        return -1;
    }
    module->attached = true;
    if (module->services && module->services->log) {
        const std::string note = std::string("xiaotian: attach standard-lan pin=")
            + module->pin.substr(0, 8)
            + " instance=" + module->instance;
        module->services->log(3, note.c_str());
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
    if (!module->services || !module->services->send_data) return -1;
    const std::string name(action);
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

}  // extern "C"
