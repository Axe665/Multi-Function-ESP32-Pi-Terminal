#include "TerminalOptions.h"

#include <QCommandLineParser>

namespace TerminalOptions {

void configure(QCommandLineParser &parser) {
    parser.addHelpOption();
    parser.addOptions({{{"c", "config"}, "Product configuration JSON", "path"},
                       {"demo", "Attach simulator module 80"},
                       // 只给人工/自动化测试用：跳过登入门禁，不需要 PIN。
                       // 与 --ui-test 的区别是它不跑自动点按脚本，人可以正常操作。
                       {"no-login", "Test-only: skip the login gate without a PIN (no automation)"},
                       {"quit-after", "Quit after milliseconds", "ms"},
                       {"screenshot", "Save a window screenshot before quitting", "path"},
                       {"metrics", "Write frame-delivery and process-memory metrics on exit", "path"},
                       {"render-benchmark", "Continuously animate the actual home carousel for rendering measurements"},
                       {"notification-test", "Show a diagnostic notification and test Chinese speech"},
                       {"quick-panel-test", "Open Android-style quick settings panel for screenshot verification"},
                       {"paint-test", "Open the drawing app and report canvas geometry/state"},
                        {"app-drawer-test", "Open the application drawer and report its responsive geometry"},
                        {"keyboard-test", "Open the floating keyboard and verify local Chinese candidates"},
                        {"window-animation-test", "Audit app-card paging and window size animations"},
                       {"notification-layout-test", "Show example app-icon notification cards in the quick panel"},
                       {"notification-banner-test", "Show one app-style notification banner for screenshot verification"},
                       {"window-size", "Initial logical window size, e.g. 800x480", "size"},
                       {"preview-page", "Open a built-in page for target-screen layout testing", "page"},
                       // 直接落到「设置」的某个分类（用于 WiFi 配网这类二级页的截图/审计）。
                       {"preview-settings", "Open a settings category (only with --preview-page 4)", "index"},
                       // 页面内的二级面板（建议历史/建议设置/联网权限…），仅供截图与审计。
                       {"preview-panel", "Open a named in-page panel after --preview-page", "name"},
                       // 截图夹具：往当前用户库写两条模块记录并伪造「已连接模块」卡片，
                       // 用来核对胶囊渲染（本机没有模块硬件可 attach）。不要用于生产。
                       {"preview-summary", "Test-only: seed module summary badges for screenshots"},
                       // 调试：往窗口里注入一次鼠标点击（逻辑坐标 x,y）。
                       // xdotool 的 XTest 事件在 XWayland 下进不了 QQuickWindow。
                       {"debug-click", "Debug: simulate one mouse click at logical x,y", "pos"},
                       // 延时切页：--preview-page 在 700ms 就切，冷启动时根对象可能还没就绪。
                       {"debug-page", "Debug: switch to page N after startup settles", "n"},
                       {"debug-open-pin", "Debug: open the number password pad"},
                       {"debug-usb", "Debug: open the USB insert dialog"},
                       // 开发者选项「测试模式」的发现清单（与面板同一套逻辑），用于核对同步。
                       {"list-tests", "Print the developer test-mode test list and exit"},
                       {"open-module", "Open this ready module session in the foreground", "instance"},
                       {"invoke-action", "Invoke an available action after opening the module", "action"},
                       {"ui-audit", "Run responsive layout and injected touch tests", "directory"},
                       {"ui-test", "Exercise dynamic page/actions/disconnect automatically"},
                       // 首次管理员初始化：本地受控、无默认 PIN。注册表非空时拒绝。
                       // 桥板身份注册（调试）：注册公钥后退出，用于 PBR secure 握手联调。
                       {"pair-bridge", "Register a bridge identity public key and exit (bridgeId:pubkeyHex)", "spec"},
                       {"init-admin", "Create the first administrator (local initialisation only); "
                                      "asks for PIN on stdin unless --init-pin-stdin is given", "display-name"},
                       {"init-pin-stdin", "Read the initial administrator PIN from stdin instead of a TTY prompt"},
                       // 首次开机向导（OOBE）：注册表为空时默认进入。仅调试/自动化绕过，
                       // 绕过时 qInfo 留痕；生产环境不要设置。
                       {"skip-onboarding", "Test-only: bypass the first-run setup wizard"},
                       // 注册表为空时默认会清掉上一次跑留下的鉴权与用户数据残留；
                       // 需要保留现场（排查用）时加这个开关。
                       {"keep-stale-data", "Keep leftover profile data even when no user exists"}});
}

} // namespace TerminalOptions
