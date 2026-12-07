import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: root
    required property var editor
    required property var formatter
    property bool rich: false
    property bool searching: false
    property string feedback: ""
    property bool allowRichSave: false
    signal keyboardRequested()
    signal saveRequested()
    signal saveRichRequested()
    // 导出到可移动存储（便签用）。带 allowUsbExport 而不是复用 allowRichSave：
    // 「能另存 HTML」和「能带走一份」是两件事，将来别的编辑器只想要其中一边。
    signal usbExportRequested()
    property bool allowUsbExport: false
    spacing: 4
    function apply(action, value) {
        formatter.format(editor.textDocument, editor.selectionStart, editor.selectionEnd, action, value || 0)
        editor.forceActiveFocus()
    }
    function findNext() {
        const pos = formatter.find(editor.textDocument, query.text, editor.selectionEnd)
        if (pos >= 0) { editor.select(pos, pos + query.text.length); feedback = "" }
        else feedback = I18n.t("未找到")
    }
    // 窄宽（建议助手展开后应用只剩右半屏，约 458～464 宽）时，第一行 8 个控件放不下，
    // 右边的「另存 HTML / 查找」会被 appShell 裁到可视区外，看着像"点了没反应"。
    // 这里收进「更多」菜单；>=520 逻辑像素时排布与原来逐像素一致。
    //
    // 判定必须用**父级可用宽度**，不能用 root.width：RowLayout 的最小宽度会把
    // root.width 撑到 611（实测），于是"因为宽，所以不收"，越收不下越不收。
    readonly property real availableWidth: root.parent && root.parent.width > 0 ? root.parent.width : root.width
    // 阈值故意不乘 Theme.scaleFactor：目标屏 1024 下避让宽只有 458～464，而
    // scaleFactor 会随屏幕变小而变小，乘上去反而判成"宽屏"。
    readonly property bool compactToolbar: root.width > 0 && availableWidth < 520
    Menu {
        id: moreMenu
        MenuItem {
            text: I18n.t("剪切")
            enabled: root.editor.selectedText.length > 0
            onTriggered: root.editor.cut()
        }
        MenuItem {
            text: I18n.t("复制")
            enabled: root.editor.selectedText.length > 0
            onTriggered: root.editor.copy()
        }
        MenuItem {
            text: I18n.t("粘贴")
            enabled: root.editor.canPaste
            onTriggered: root.editor.paste()
        }
        MenuSeparator { visible: root.allowRichSave }
        MenuItem {
            text: I18n.t("另存 HTML")
            visible: root.allowRichSave
            onTriggered: root.saveRichRequested()
        }
        MenuItem {
            text: I18n.t("导出到 U 盘")
            visible: root.allowUsbExport
            onTriggered: root.usbExportRequested()
        }
    }
    RowLayout {
        Layout.fillWidth: true; spacing: 4
        IconButton {iconName:"save";label:I18n.t("保存文件");onClicked:root.saveRequested()}
        IconButton {iconName:"undo";label:I18n.t("撤销");enabled:root.editor.canUndo;onClicked:root.editor.undo()}
        IconButton {iconName:"redo";label:I18n.t("重做");enabled:root.editor.canRedo;onClicked:root.editor.redo()}
        Rectangle { Layout.preferredWidth:1; Layout.preferredHeight:24; color:Theme.outlineVariant; Layout.leftMargin:2; Layout.rightMargin:2 }
        // 剪切/复制/粘贴保留文字（图标集里没有这三个字形），改成 M3 文本按钮：
        // flat 去掉原来的灰色实心胶囊，和画图页的图标按钮是同一套观感。
        Button {visible:!root.compactToolbar;flat:true;text:I18n.t("剪切");implicitHeight:48;enabled:root.editor.selectedText.length>0;onClicked:root.editor.cut()}
        Button {visible:!root.compactToolbar;flat:true;text:I18n.t("复制");implicitHeight:48;enabled:root.editor.selectedText.length>0;onClicked:root.editor.copy()}
        Button {visible:!root.compactToolbar;flat:true;text:I18n.t("粘贴");implicitHeight:48;enabled:root.editor.canPaste;onClicked:root.editor.paste()}
        Rectangle { Layout.preferredWidth:1; Layout.preferredHeight:24; color:Theme.outlineVariant; Layout.leftMargin:2; Layout.rightMargin:2 }
        Item {Layout.fillWidth:true}
        IconButton {visible:!root.compactToolbar&&root.allowUsbExport;iconName:"storage"
            label:I18n.t("导出到 U 盘");onClicked:root.usbExportRequested()}
        Button {visible:!root.compactToolbar&&root.allowRichSave;flat:true;text:I18n.t("另存 HTML");implicitHeight:48;onClicked:root.saveRichRequested()}
        IconButton {iconName:"search";label:I18n.t("查找与替换");onClicked:root.searching=!root.searching}
        IconButton {visible:root.compactToolbar;iconName:"more_vert";label:I18n.t("更多编辑操作");onClicked:moreMenu.open()}
    }
    Flickable {
        Layout.fillWidth:true;Layout.preferredHeight:52;clip:true
        contentWidth:formats.implicitWidth;contentHeight:height
        flickableDirection:Flickable.HorizontalFlick;boundsBehavior:Flickable.StopAtBounds
        RowLayout {id:formats;spacing:4
            ComboBox {model:["Sans","Mono"];implicitWidth:110;implicitHeight:48;enabled:root.rich;Accessible.name:I18n.t("字体");onActivated:root.apply("family",currentIndex)}
            ComboBox {model:[12,14,16,18,24,32];currentIndex:2;implicitWidth:80;implicitHeight:48;Accessible.name:I18n.t("字号");enabled:root.rich;onActivated:root.apply("size",Number(currentText))}
            Rectangle {Layout.preferredWidth:1;Layout.preferredHeight:24;color:Theme.outlineVariant;Layout.leftMargin:2;Layout.rightMargin:2}
            Repeater {model:[{text:"B",name:"粗体",action:"bold"},{text:"I",name:"斜体",action:"italic"},{text:"U",name:"下划线",action:"underline"}]
                Button {required property var modelData; text:modelData.text;implicitWidth:48;implicitHeight:48;enabled:root.rich;font.bold:modelData.action==="bold";font.italic:modelData.action==="italic";font.underline:modelData.action==="underline";Accessible.name:I18n.t(modelData.name);onClicked:root.apply(modelData.action)}
            }
            Rectangle {Layout.preferredWidth:1;Layout.preferredHeight:24;color:Theme.outlineVariant;Layout.leftMargin:2;Layout.rightMargin:2}
            ComboBox {model:[I18n.t("左对齐"),I18n.t("居中"),I18n.t("右对齐")];implicitWidth:120;implicitHeight:48;enabled:root.rich;Accessible.name:I18n.t("段落对齐");onActivated:root.apply("align",[1,4,2][currentIndex])}
            IconButton {iconName:"view_list";label:I18n.t("项目符号");enabled:root.rich;onClicked:root.apply("list")}
            ComboBox {model:[I18n.t("墨色"),I18n.t("红色")];implicitWidth:100;implicitHeight:48;enabled:root.rich;Accessible.name:I18n.t("文字颜色");onActivated:root.apply("color",currentIndex)}
        }
    }
    RowLayout {
        visible:root.searching;Layout.fillWidth:true
        TextField {id:query;Layout.fillWidth:true;placeholderText:I18n.t("查找");Accessible.name:placeholderText;onAccepted:root.findNext()
            TapHandler { onTapped: root.keyboardRequested() }
            placeholderTextColor:"transparent"
            Text { anchors.left:parent.left; anchors.leftMargin:parent.leftPadding; anchors.right:parent.right; anchors.rightMargin:parent.rightPadding
                   anchors.verticalCenter:parent.verticalCenter; text:parent.length===0?parent.placeholderText:""
                   color:Theme.outline; font:parent.font; elide:Text.ElideRight; z:1 }
        }
        TextField {id:replacement;Layout.fillWidth:true;placeholderText:I18n.t("替换为");Accessible.name:placeholderText
            TapHandler { onTapped: root.keyboardRequested() }
            placeholderTextColor:"transparent"
            Text { anchors.left:parent.left; anchors.leftMargin:parent.leftPadding; anchors.right:parent.right; anchors.rightMargin:parent.rightPadding
                   anchors.verticalCenter:parent.verticalCenter; text:parent.length===0?parent.placeholderText:""
                   color:Theme.outline; font:parent.font; elide:Text.ElideRight; z:1 }
        }
        Button {text:I18n.t("查找");implicitHeight:48;onClicked:root.findNext()}
        Button {text:I18n.t("替换");implicitHeight:48;enabled:query.text.length>0;onClicked:{if(root.editor.selectedText===query.text){const start=root.editor.selectionStart;root.editor.remove(start,root.editor.selectionEnd);root.editor.insert(start,replacement.text)}root.findNext()}}
        CarText {text:root.feedback;visible:text!==""}
    }
}
