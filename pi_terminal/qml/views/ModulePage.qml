import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 模块页（section 5）。从 Main.qml 抽出，便于按会话独立实例化。
// 页面依赖的 Main 状态（activeActions / activeSession）通过 host 注入；
// modulePageHost / connectionManager / Theme / I18n 都是根上下文属性，直接可用。
Flickable {
    id:root
    objectName:"functionPage"
    property var host: null
    // Main 需要拿回真正的模块页面容器（modulePageHost.setContainer）。
    readonly property Item moduleHostItem: moduleLoader
    // 访问门控错误（ModulePageHost 在未审批/无主/已撤销时拒绝加载插件页）：
    // 错误码来自后端 ModuleUseGate，页面只把它翻译成人话，不自行判断权限。
    readonly property bool isAccessError: {
        const code = modulePageHost.lastError || ""
        return code.indexOf("SESSION_") === 0 || code.indexOf("MODULE_ACCESS_") === 0
    }
    function accessErrorText(code) {
        switch (code) {
        case "SESSION_REQUIRED": return I18n.t("请先登录后再打开模块")
        case "SESSION_LOCKED": return I18n.t("已锁屏，解锁后才能打开模块")
        case "SESSION_PIN_CHANGE_REQUIRED": return I18n.t("请先修改 PIN")
        case "MODULE_ACCESS_GUEST": return I18n.t("访客模式不能使用模块数据")
        case "MODULE_ACCESS_NOT_APPROVED": return I18n.t("该模块尚未获得使用批准，请向设备所有者申请")
        case "MODULE_ACCESS_PENDING": return I18n.t("等待设备所有者审批，审批通过后才能打开模块页面")
        case "MODULE_ACCESS_UNBOUND": return I18n.t("该模块实例尚未绑定到任何账户，请先完成绑定")
        case "MODULE_ACCESS_OWNER_UNAVAILABLE": return I18n.t("设备所有者不可用，请联系管理员")
        case "MODULE_ACCESS_REVOKED": return I18n.t("该模块的使用授权已被撤销，需要重新申请")
        default: return I18n.t("暂时无法打开模块")
        }
    }
    clip:true;contentWidth:width;contentHeight:functionColumn.implicitHeight
    boundsBehavior:Flickable.StopAtBounds;flickableDirection:Flickable.VerticalFlick
    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
    ColumnLayout {
        id:functionColumn;width:root.width;spacing:Theme.gap
        Flow {
            id:moduleActions;Layout.fillWidth:true;spacing:Theme.gap
            visible:modulePageHost.hasPage && (host ? host.activeActions.some(function(action){return ["open","start","stop","request_disconnect","drop_link","stale_data"].indexOf(action)<0}) : false)
            Repeater {model:host ? host.activeActions.filter(function(action){return ["start","stop","request_disconnect","drop_link","stale_data"].indexOf(action)<0}) : [];IconButton {
                required property string modelData
                // 模块声明的动作走 GUI 白名单入口（§8.4）：
                // 未知动作仍显示原名，但参数范围由模块侧再校验。
                // 动作名 → 图标/文案。表里没有的会退回 "extension" 立方体
                // 加英文原名（能点，但观感很差），所以新增动作时记得补。
                iconName:({frame:"photo_camera",reset:"refresh",increment:"add",
                           decrement:"remove",arm:"check",disarm:"link_off",
                           mute:"volume_off",unmute:"volume_up",
                           enable:"play_arrow",disable:"stop",
                           sync:"sync"})[modelData] || "extension"
                label:({frame:I18n.t("采集单帧"),reset:I18n.t("复位"),
                        increment:I18n.t("加一"),decrement:I18n.t("减一"),
                        arm:I18n.t("布防"),disarm:I18n.t("撤防"),
                        mute:I18n.t("静音"),unmute:I18n.t("取消静音"),
                        enable:I18n.t("启用监测"),disable:I18n.t("停用监测"),
                        sync:I18n.t("立即同步")})[modelData] || modelData
                visible:modelData!=="open";onClicked:connectionManager.action(host.activeSession,modelData)
            }}
        }
        // §0.7：模块页由 modulePageHost 在独立 QQmlEngine 里创建，
        // 根对象以子项形式挂进这个容器，宿主对象不在它的 context 里。
        Item {
            id:moduleLoader;objectName:"moduleFunctionLoader"
            Layout.fillWidth:true
            // 高度只用页面自己声明的自然高度：原来用 childrenRect.height 是
            // 循环依赖（容器高度 ← 页面 childrenRect ← 容器 setHeight 给的高度），
            // 实测会塌到 ~280，页面下半截（历史/建议）直接看不见。
            // 页面没声明时给 400 兜底，外层 Flickable 负责滚动。
            Layout.preferredHeight: modulePageHost.pageHeight > 0
                                    ? modulePageHost.pageHeight
                                    : Math.max(400, modulePageError.implicitHeight + Theme.gap * 2)
            Component.onCompleted:modulePageHost.setContainer(moduleLoader)
            Connections {
                target:modulePageHost
                function onPageChanged() {
                    if (modulePageHost.page)
                        modulePageHost.setContainer(moduleLoader)
                }
            }
            // 模块页面加载失败时不能只留白：给出可读错误与出口。
            Column {
                id:modulePageError
                anchors.centerIn: parent
                width: Math.min(parent.width - Theme.margin * 2, 560 * Theme.scaleFactor)
                spacing: Theme.gap / 2
                visible: !modulePageHost.hasPage && modulePageHost.lastError.length > 0
                CarText {
                    width: parent.width
                    text: root.isAccessError ? I18n.t("暂时无法打开模块") : I18n.t("模块页面加载失败")
                    color: Theme.warning
                    fontPixelSize: Theme.fontLabel
                    horizontalAlignment: Text.AlignHCenter
                }
                CarText {
                    width: parent.width
                    text: root.isAccessError ? root.accessErrorText(modulePageHost.lastError)
                                             : modulePageHost.lastError
                    color: Theme.outline
                    fontPixelSize: Theme.fontCaption
                    wrapMode: Text.WrapAnywhere
                    maximumLineCount: 6
                    elide: Text.ElideRight
                    horizontalAlignment: Text.AlignHCenter
                }
            }
        }
    }
}
