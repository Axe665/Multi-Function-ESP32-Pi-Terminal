// 模块入口：实现 pi_module_api.h 声明的 C ABI。
//
// 宿主（ModuleManager / worker）按下列顺序调用：
//   pi_module_api_version -> pi_module_manifest_json -> pi_module_create
//   -> pi_module_on_attach -> pi_module_on_transport_connected
//   -> pi_module_on_data (可多次) -> pi_module_action (可多次)
//   -> pi_module_stop -> pi_module_detach -> pi_module_destroy
//
// 三条硬规则，违反其中任何一条宿主都会拒载或静默丢数据：
//   1. pi_module_api_version 必须返回 PI_MODULE_API_VERSION（当前 3）；
//   2. manifest.json 必须声明 platform_api=2 与合法的 data_schema；
//   3. 业务数据一律走 pi_module_sdk::publish，且记录名必须已写进 data_schema。
//      写成 schema 里没有的名字，宿主的 DataSchema 直接丢弃，不报错。
//
// 设备数据请参考 examples/ 下的完整范例；本文件只示范最小可用的骨架。
#include "pi_module_sdk.h"
#include "module_manifest.h"

#include <string>

struct pi_module_handle {
    const pi_host_services_t *host = nullptr;
    uint8_t transport = PI_TRANSPORT_BLE;
    bool attached = false;
};

extern "C" uint32_t pi_module_api_version() { return PI_MODULE_API_VERSION; }

extern "C" const char *pi_module_manifest_json() { return MODULE_MANIFEST_JSON; }

extern "C" pi_module_handle_t *pi_module_create(const pi_host_services_t *host) {
    if (!host || host->api_version != PI_MODULE_API_VERSION) return nullptr;
    auto *module = new pi_module_handle;
    module->host = host;
    return module;
}

extern "C" void pi_module_destroy(pi_module_handle_t *module) { delete module; }

// 返回 0 表示接受这次附着；非 0 会让宿主把模块标记为 attach 失败。
extern "C" int pi_module_on_attach(pi_module_handle_t *module, const char *transport_json) {
    if (!module) return -1;
    module->attached = true;
    pi_module_sdk::log(module->host, 2,
                       std::string("attached: ") + (transport_json ? transport_json : "{}"));
    return 0;
}

extern "C" void pi_module_on_transport_connected(pi_module_handle_t *module, uint8_t transport) {
    if (module) module->transport = transport;
}

// 设备侧上行的原始字节。返回 0 表示已消费。
// 真正的模块通常在这里解析帧，再用 publish 把结构化记录交给宿主。
extern "C" int pi_module_on_data(pi_module_handle_t *module, uint8_t transport,
                                 const uint8_t *payload, uint32_t payload_length) {
    if (!module || !payload) return -1;
    (void)transport;
    // 模板没有真实传感器，就把「这一帧多大」当成演示数据发上去。目的很具体：
    // 让你 init 出来的模块一装上就能看到「设备 → 模块 → 页面 → 数据库」这条
    // 链路是通的，而不是对着一个永远空着的页面猜哪一段断了。
    //
    // 关键边界：publish 只是「上行一条记录」，宿主**不会**替你落库 ——
    // 真正写进 module_records 的是模块页里的 appData.append(...)，
    // 见 qml/ModulePage.qml 的 appendSample() 与自动采样 Timer。
    // 少了那一步，页面曲线、建议链路、端→边遥测就全都永远是空的。
    const unsigned size = static_cast<unsigned>(payload_length);
    const std::string sample =
        "{\"value_a\":" + std::to_string(size % 100) +
        ",\"value_b\":" + std::to_string(size % 7) +
        ",\"value_c\":1.0,\"online\":true}";
    pi_module_sdk::publish(module->host, "sample.demo", sample);
    return 0;
}

extern "C" void pi_module_on_disconnect_request(pi_module_handle_t *module, const char *json) {
    (void)module;
    (void)json;
}

extern "C" void pi_module_on_detach(pi_module_handle_t *module) {
    if (module) module->attached = false;
}

extern "C" void pi_module_stop(pi_module_handle_t *module) {
    if (module) module->attached = false;
}

// QML 页面路径，相对本模块包根目录。worker 会把它交给宿主的 ModulePageHost。
extern "C" const char *pi_module_qml_page(pi_module_handle_t *module) {
    (void)module;
    return "qml/ModulePage.qml";
}

// UI 上的按钮回调。action 名字必须出现在 manifest.json 的 actions 数组里。
extern "C" int pi_module_action(pi_module_handle_t *module, const char *action) {
    if (!module || !action) return -1;
    const std::string name(action);
    if (name == "ping") {
        return pi_module_sdk::send_json(module, module->host, module->transport,
                                        R"({"command":"ping"})");
    }
    return -1;  // 未知 action：告诉宿主不支持
}
