import QtQuick
import QtQuick.Window
import QtQuick.Controls

Image {
    id:icon
    property string name: "apps"
    property bool light: true
    // 任意单色着色。transparent 时退回黑白二值（light 控制）。
    property color tint: "transparent"
    readonly property var available: ["build","home","logout","refresh","apps","language","folder","settings","extension","description","image","tv","text_snippet","code","archive","close","arrow_back","arrow_forward","chevron_left","chevron_right","notifications","wifi","wifi_off","lan","bluetooth","bluetooth_disabled","battery_full","battery_unknown","battery_0_bar","battery_1_bar","battery_2_bar","battery_3_bar","battery_4_bar","battery_5_bar","battery_6_bar","battery_charging_full","power","tune","volume_up","volume_off","memory","storage","check","fullscreen","close_fullscreen","minimize","search","view_list","undo","redo","brush","clear","save","backspace","bookmark","zoom_in","zoom_out","crop_square","play_arrow","pause","stop","add","remove","link_off","history","photo_camera","keyboard","gamepad","keyboard_tv","schedule","alarm","hourglass_empty","av_timer","public","wb_sunny","nights_stay","wb_cloudy","cloud","grain","thunderstorm","ac_unit","dehaze","air","water_drop","thermostat","umbrella","verified_user","shield","accessibility_new","person_add","lock","info","warning","tag","developer_board","devices","lightbulb","send","restart_alt","delete_forever","cloud_sync","arrow_upward","arrow_downward","network_wifi_1_bar","network_wifi_2_bar","network_wifi_3_bar","signal_wifi_4_bar","keyboard_avoid_on","keyboard_avoid_off","playlist_play","videocam_off","auto_awesome","format_size","palette","notifications_active","wifi_tethering","block","cookie","monitor_heart","pets","manage_accounts","psychology","policy","dns","vpn_key","fact_check","display_settings","s_wifi","s_display_settings","s_schedule","s_cloud","s_language","s_manage_accounts","s_psychology","s_shield","s_code","s_info","s_check","s_check_circle","s_chevron_right","s_close","s_cookie","s_filter","s_share","s_tab","s_lock","s_volume_off","s_moon","s_refresh","s_search","s_settings","s_sync","s_warning","s_wifi_tethering","s_chevron_left","s_signal_high","s_signal_zero","s_wifi_high","s_wifi_low","s_wifi_off","s_battery_low","s_bell","s_copy","s_folder","s_headphones","s_image","s_play","s_save","s_scroll_text","s_send","s_terminal","s_type","s_volume","s_database","s_download","s_trash","s_cpu","s_storage","s_lan","s_palette","s_layout","s_link","s_pencil","s_sparkles","s_activity","s_history","s_sunrise","s_timer","s_user_plus","s_unlink","s_tv","s_extension","s_eye","s_eye_off","s_add","s_remove","s_bluetooth","s_bluetooth_off"]
    readonly property color contrastInk: {
        const window=ApplicationWindow.window
        return window && typeof window.textBackground==="function" ? Theme.textOn(window.textBackground(icon)) : (light?"#ffffff":"#000000")
    }
    readonly property bool known: available.indexOf(name)>=0 || ["skip_previous","skip_next","check_circle","pending","download","print","sync","visibility_off","more_horiz","more_vert","delete"].indexOf(name)>=0
    readonly property string resolved: known ? name : "extension"
    // systemTools 是宿主注入的 context property：单元测试只注入少量桩，
    // 没有它时直接引用会在日志里刷 ReferenceError。缺省给空图（图标不显示，
    // 但不影响布局与交互），与项目其它 QML 的 typeof 守卫写法一致。
    source: (typeof systemTools === "undefined" || !systemTools)
            ? ""
            : (tint.a > 0
               ? systemTools.tintedIcon(resolved, tint)
               : systemTools.monochromeIcon(resolved, contrastInk.r>0.5))
    sourceSize.width: Math.ceil(width * Screen.devicePixelRatio)
    sourceSize.height: Math.ceil(height * Screen.devicePixelRatio)
    fillMode: Image.PreserveAspectFit
    smooth:true;antialiasing:true
    Accessible.ignored:true
}
