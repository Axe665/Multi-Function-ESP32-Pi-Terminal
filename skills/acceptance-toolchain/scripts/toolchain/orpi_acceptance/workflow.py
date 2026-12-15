"""Declarative workflow metadata for the acceptance toolchain.

The handlers live in checks.py; this module is intentionally import-light so
``plan`` can be generated offline.
"""
from __future__ import annotations

from .models import CheckSpec

SUITE_ORDER = [
    "preflight",
    "end",
    "local_advice",
    "cloud_advice",
    "edge",
    "cloud",
    "night",
    "demo",
]

SUITE_TITLES = {
    "preflight": "预检",
    "end": "端侧服务与模块",
    "local_advice": "端侧本地小模型与本地建议",
    "cloud_advice": "云端千问建议",
    "edge": "边聚合与趋势",
    "cloud": "云端数据、AI 报告与 GPU",
    "night": "多用户锁屏夜间",
    "demo": "无头演示机",
}

# Known conditions are not "passes". They stay as KNOWN_GAP and make the
# overall status PASS_WITH_KNOWN_GAPS (exit code 2). Remove an id from
# [known_gaps].allow to make the corresponding check a hard failure.
KNOWN_GAPS = {
    "xiaotian_page_auto_sample": {
        "title": "护栏页面不自动写样本",
        "description": "护栏 81 当前安装页面包未自动写样本；本轮建议验证改用页面真实读数经 IPC 注入。",
    },
    "xiaotian_cloud_source_label": {
        "title": "护栏模块页云端来源文字不更新",
        "description": "护栏模块页的云端建议来源文字可能仍显示本地；云端来源以助手页和 source=api 日志为准。",
    },
    "local_text_full_on_wait": {
        "title": "本地文案全开时页面等待过长",
        "description": "文案模型与 shared_student 全开时，页面等待可能超过 135 s；纯本地建议可在文案模型关闭条件下验证。",
    },
    "edge_short_metric_names": {
        "title": "边趋势短指标名无序列",
        "description": "边设备详情下拉里的历史短指标名没有序列，需使用完整指标名查询趋势。",
    },
    "edge_kmin_history": {
        "title": "边库历史 k=1 行影响 k_min 显示",
        "description": "历史 k=1 数据行使接口/页面 k_min 显示为 1；12-15 新批次均为 k=5。",
    },
    "demo_no_cloud_or_model": {
        "title": "演示机无本地模型/云端建议能力",
        "description": "两台无头演示机没有本地模型/文案与云端建议能力；只验证数据链与本地规则。",
    },
    "cloud_stale_test_rock64": {
        "title": "云端残留 test-rock64",
        "description": "云端 devices 表包含已解绑的历史 test-rock64，设备总数会包含该项。",
    },
    "cloud_gpu_vendor_probe": {
        "title": "云端 GPU 探测字段不可靠",
        "description": "云端 health 的 gpu 字段存在探测盲区；GPU 实际使用以 Mission Center/ROCm 日志为准。",
    },
    "pi_no_rtc_ntp": {
        "title": "Pi 无 RTC/NTP",
        "description": "Pi 无 RTC、NTP 未同步，时间依赖人工校正；验收记录以实际时间戳为准。",
    },
    "cloud_ai_report_demo_battery_anomaly": {
        "title": "AI 报告电池指标受演示假数据影响",
        "description": "AI 报告中的电池电压均值可能受演示机假数据影响，报告可能将该项标为异常。",
    },
}


CHECKS: list[CheckSpec] = [
    # ------------------------------------------------------------ preflight
    CheckSpec(
        id="preflight.config",
        suite="preflight",
        title="配置与必要环境变量",
        description="配置文件可解析，必要字段存在，执行所需的环境变量名已配置（不检查实际秘密是否正确）。",
    ),
    CheckSpec(
        id="preflight.pi_ssh",
        suite="preflight",
        title="Pi SSH 可连接",
        description="使用配置的 SSH 目标执行一个只读命令。",
        when_suites=("end", "local_advice", "cloud_advice", "edge", "night"),
    ),
    CheckSpec(
        id="preflight.pi_services",
        suite="preflight",
        title="端侧两个服务 active",
        description="mt-hypervisor 与 pi-module-terminal 均为 active。",
        when_suites=("end", "local_advice", "cloud_advice", "edge", "night"),
    ),
    CheckSpec(
        id="preflight.pi_health",
        suite="preflight",
        title="端侧 IPC 健康与 k 门槛",
        description="读取 hypervisor health：identity.ready=true、agg_k=配置的 k_min。",
        when_suites=("end", "local_advice", "cloud_advice", "edge", "night"),
    ),
    CheckSpec(
        id="preflight.pi_models",
        suite="preflight",
        title="端侧本地模型就绪",
        description="shared_student_ready=true、advice_text.available=true。",
        when_suites=("local_advice", "cloud_advice", "night"),
    ),
    CheckSpec(
        id="preflight.edge_health",
        suite="preflight",
        title="边 API 健康、MQTT 与云端配置",
        description="边 /api/v1/health 返回 ok，MQTT connected，cloud.configured（涉及云端时还要检查 auth/token 可读）。",
        when_suites=("end", "cloud_advice", "edge", "demo"),
    ),
    CheckSpec(
        id="preflight.edge_settings",
        suite="preflight",
        title="边群体分析开关与 k 门槛",
        description="边 /api/v1/settings 中 group_analysis=true 且 k_min 不小于配置门槛（k=5 聚合的必要条件）。",
        when_suites=("edge", "demo"),
    ),
    CheckSpec(
        id="preflight.cloud_health",
        suite="preflight",
        title="云端健康与千问模型",
        description="云 /api/v1/health 返回 ok、ai_mode=local、模型名称为配置值且 reachable。",
        when_suites=("cloud_advice", "cloud"),
    ),
    CheckSpec(
        id="preflight.cloud_admin",
        suite="preflight",
        title="云端管理员认证可用",
        description="云端管理 API 需要认证时，配置的 Bearer token 或口令+TOTP 密钥存在。",
        when_suites=("cloud",),
    ),
    CheckSpec(
        id="preflight.night_sudo",
        suite="preflight",
        title="夜间时钟模拟权限",
        description="若当前 Pi 时间不在夜间时段，需要 passwordless sudo 来设置模拟时间并在结束时恢复。",
        when_suites=("night",),
    ),
    # ---------------------------------------------------------------- end
    CheckSpec(
        id="end.modules",
        suite="end",
        title="Pi 在线、双模块上报、MQTT 链路",
        description="边 devices 包含 mt-3b-01 且 modules 含 80/81；设备 link_state 为 online/connected；边 health 的 mqtt.connected=true。",
    ),
    CheckSpec(
        id="end.module_ui",
        suite="end",
        title="双模块页面与真实读数",
        description="在 Pi 桌面打开盆栽和护栏模块页，确认读数和连接状态。",
        kind="manual",
        manual_instructions=(
            "在 Pi 桌面以管理员账户登录，打开“智能盆栽”和“红外护栏”模块页，确认两个页面都显示实时读数/连接状态。"
            " 截图保存到本检查的证据目录（建议文件名：planter.png、guardrail.png）。确认完成后选择通过。"
        ),
    ),
    CheckSpec(
        id="end.planter_page_write",
        suite="end",
        title="盆栽模块页自动写样本",
        description="盆栽模块页可见时，daemon 持续收到 module 80 的 record。",
        kind="manual",
        manual_instructions=(
            "保持盆栽模块页在前台可见至少 70 秒；在 daemon 日志或用户历史中确认出现新的 module 80 sample.environment 记录。"
            " 同时确认页面数据随时间变化。截图/日志放入证据目录。若 70 秒内没有任何新记录，选择失败。"
        ),
    ),
    CheckSpec(
        id="end.guardrail_page_write",
        suite="end",
        title="护栏模块页自动写样本",
        description="护栏模块页可见时是否自动写样本；当前安装包不写入属于已知条件。",
        kind="manual",
        known_gap_id="xiaotian_page_auto_sample",
        manual_instructions=(
            "保持护栏模块页在前台可见至少 70 秒，检查 daemon 日志/用户历史是否出现新的 module 81 sample.ir_fence 记录。"
            " 若页面未自动写入，并且允许条件“护栏页面不自动写样本”已启用，本项应选择 known-gap；"
            " 不要把稍后由 IPC 注入的样本当作页面自动写入。若确认页面已自动写入，则选择通过。"
        ),
    ),
    # -------------------------------------------------------- local advice
    CheckSpec(
        id="local.inject_planter",
        suite="local_advice",
        title="注入盆栽样本（本地规则）",
        description="通过 IPC 向配置的测试账户注入 3 帧盆栽样本，满足 5 分钟规则门槛。",
        mutates=True,
    ),
    CheckSpec(
        id="local.planter_advice",
        suite="local_advice",
        title="盆栽本地规则/本地模型建议",
        description="features.req + advice.req（rewrite=false）返回非空本地建议。",
    ),
    CheckSpec(
        id="local.inject_guardrail",
        suite="local_advice",
        title="注入护栏样本（本地规则）",
        description="通过 IPC 注入护栏样本 changes>=3。",
        mutates=True,
    ),
    CheckSpec(
        id="local.guardrail_advice",
        suite="local_advice",
        title="护栏本地规则建议（1 h 窗口）",
        description="features.req + advice.req（rewrite=false，window=1 h）返回非空本地建议。",
    ),
    CheckSpec(
        id="local.text_model",
        suite="local_advice",
        title="本地文案模型改写",
        description="advice.req（rewrite=true）等待异步推送；检查返回 advice 且 rewritten>0；超过慢阈值时按 known-gap 记录。",
        known_gap_id="local_text_full_on_wait",
    ),
    CheckSpec(
        id="local.ui_source",
        suite="local_advice",
        title="本地建议来源标签",
        description="在模块页/助手页确认本地建议显示端侧规则/本地模型，无云端模型标记。",
        kind="manual",
        manual_instructions=(
            "先在 GUI 设置里关闭“云端自动”（若开启），避免自动云端建议混入；再查看盆栽/护栏模块页及助手页的本地建议，"
            "确认来源文字为“端侧规则/本地模型”，不出现“云端模型”。保存一张能看清来源标签的截图，然后选择通过。"
        ),
    ),
    # -------------------------------------------------------- cloud advice
    CheckSpec(
        id="cloud_advice.manual_trigger",
        suite="cloud_advice",
        title="手动触发云端千问建议",
        description="在 GUI 中为盆栽和护栏分别触发生成建议并允许脱敏出网，等待云端结果。",
        kind="manual",
        manual_instructions=(
            "确认 Pi GUI 已登录管理员；依次打开盆栽、护栏模块页，点“生成建议”，在隐私确认弹窗选择允许本次出网。"
            " 确认助手页出现云端建议（来源“云端模型”）。截屏放入证据目录（建议：planter-cloud.png、guardrail-cloud.png）。"
            " 本步只做手动触发和等待，不在命令行触发。确认结果已出现后继续。"
        ),
    ),
    CheckSpec(
        id="cloud_advice.logs",
        suite="cloud_advice",
        title="云端建议日志证据",
        description="与本 suite 开始时相比，新增 l1out sending 同时含 module=80 和 module=81，并出现 source=api 的持久化日志。",
    ),
    CheckSpec(
        id="cloud_advice.auto_setup",
        suite="cloud_advice",
        title="开启云端自动推理设置",
        description="在 GUI 设置中确认云端自动开启，间隔为 1 分钟。",
        kind="manual",
        manual_instructions=(
            "打开 Pi GUI 设置→智能建议→云端，确认“云端自动”已开启，同步间隔为 1 分钟。"
            " 若此前为了本地测试关闭了它，现在开启；等待至少 1 分钟待自动定时器生效。然后在下方确认。"
        ),
    ),
    CheckSpec(
        id="cloud_advice.auto",
        suite="cloud_advice",
        title="云端自动推理运行",
        description="等待 auto_cloud_wait_sec；新增日志出现云端 auto run，并出现 l1out sending（或同签名 5 分钟节流跳过，手工云建议已覆盖实际调用）。",
    ),
    CheckSpec(
        id="cloud_advice.assistant_source_ui",
        suite="cloud_advice",
        title="助手页云端来源标签",
        description="助手页明确显示“云端模型”。",
        kind="manual",
        manual_instructions=(
            "在助手页查看云端建议卡片，确认来源/标签显示“云端模型”，截图放入证据目录。"
        ),
    ),
    CheckSpec(
        id="cloud_advice.guardrail_source_ui",
        suite="cloud_advice",
        title="护栏模块页云端来源文字",
        description="护栏模块页的云端来源文字；当前旧包不更新属于已知条件。",
        kind="manual",
        known_gap_id="xiaotian_cloud_source_label",
        manual_instructions=(
            "查看护栏模块页在云端建议返回后的来源文字。若仍显示“端侧规则/本地模型”且允许条件"
            "“护栏模块页云端来源文字不更新”启用，选择 known-gap；若已显示云端来源，选择通过。"
        ),
    ),
    # ---------------------------------------------------------------- edge
    CheckSpec(
        id="edge.devices",
        suite="edge",
        title="边设备清单与在线状态",
        description="配置的 expected_devices 均在边设备 API 中；link_state 为 online/connected。",
    ),
    CheckSpec(
        id="edge.fresh_k5",
        suite="edge",
        title="端→边新批次 k=5",
        description="向 5 个测试账户各注入 1 帧盆栽样本并触发 report.now，等待边出现新的 k>=5 批次。",
        mutates=True,
    ),
    CheckSpec(
        id="edge.batches",
        suite="edge",
        title="每台设备最近批次 k=5",
        description="对每个 expected device，/api/v1/batches 最新一条的 k_min >= k_min。",
    ),
    CheckSpec(
        id="edge.trend_full",
        suite="edge",
        title="完整指标名趋势可查询",
        description="使用完整指标名查询设备 24 h 趋势，points 非空。",
    ),
    CheckSpec(
        id="edge.trend_short",
        suite="edge",
        title="历史短指标名趋势",
        description="查询短指标名；404/空序列属于当前已知条件，返回点则通过。",
        known_gap_id="edge_short_metric_names",
    ),
    CheckSpec(
        id="edge.kmin_history",
        suite="edge",
        title="边 overview 的 k_min 历史值",
        description="若 overview k_min 小于配置门槛且历史残留已知，按 known-gap 记录。",
        known_gap_id="edge_kmin_history",
    ),
    CheckSpec(
        id="edge.cloud_push",
        suite="edge",
        title="边→云推送",
        description="调用 POST /api/v1/report/cloud，检查 accepted/rows；数据副作用记录。",
        mutates=True,
    ),
    # --------------------------------------------------------------- cloud
    CheckSpec(
        id="cloud.overview",
        suite="cloud",
        title="云端总览数据",
        description="管理 API 返回 edges/devices/7 天数据；检查配置的最小设备数、边数和 rows_7d>0。",
    ),
    CheckSpec(
        id="cloud.ai_report",
        suite="cloud",
        title="云端千问 AI 报告生成",
        description="POST /api/v1/ai/reports 生成新的 fleet 报告，检查 id/status=ok/model=qwen3.5:9b；API 返回排队时轮询新报告。",
        mutates=True,
    ),
    CheckSpec(
        id="cloud.stale_device",
        suite="cloud",
        title="云端历史设备残留",
        description="devices 中若存在配置的 stale_devices，按 known-gap 记录。",
        known_gap_id="cloud_stale_test_rock64",
    ),
    CheckSpec(
        id="cloud.gpu_manual",
        suite="cloud",
        title="云端 GPU 使用证据",
        description="人工检查 Mission Center/云桌面：GPU 使用率、显存与报告生成重叠。",
        kind="manual",
        manual_instructions=(
            "在云节点桌面打开 Mission Center 的 GPU 页，重跑或查看 AI 报告生成期间的 GPU 使用率曲线/显存；"
            " 保存截图与时间证据。注意 cloud health 的 gpu 探测字段不可靠，以桌面/ROCm 证据为准。"
        ),
    ),
    # --------------------------------------------------------------- night
    CheckSpec(
        id="night.gui_setup",
        suite="night",
        title="夜间测试前 GUI 设置",
        description="确认夜间时段、5 位用户、云端自动关闭、自动锁屏 1 分钟等人工设置。",
        kind="manual",
        manual_instructions=(
            "在 Pi GUI 中：设置→智能建议→模型，确认夜间自动检查开启，时段 23:00–07:00，"
            "参与用户为配置的 5 个账户；如果云端自动开启，请先关闭（night 验证走本地）。"
            " 设置自动锁屏为 1 分钟。记录原值以便验收后恢复。确认后继续。"
        ),
    ),
    CheckSpec(
        id="night.clock",
        suite="night",
        title="进入夜间时段",
        description="若 Pi 当前不在配置的夜间时段，备份原时间并模拟到 night.simulate_at；结束/中断时恢复。",
        mutates=True,
    ),
    CheckSpec(
        id="night.configure",
        suite="night",
        title="下发夜间用户并重置节流",
        description="通过 IPC 下发 23:00–07:00 与配置的 5 个用户，重置 30 min 夜间节流；值与 GUI 前置条件一致。",
        mutates=True,
    ),
    CheckSpec(
        id="night.lock_ui",
        suite="night",
        title="真锁屏",
        description="等待自动锁屏生效并确认已锁定。",
        kind="manual",
        manual_instructions=(
            "保持 Pi GUI 无操作，等待自动锁屏（1 分钟）生效；确认画面是 PIN 键盘/已锁定。"
            " 截图保存后，不要解锁，继续下一步。"
        ),
    ),
    CheckSpec(
        id="night.broadcast",
        suite="night",
        title="5 用户双模块夜间广播",
        description="注入 5 个账户的盆栽与护栏样本，等待夜间 tick；新增 daemon 广播日志应覆盖 5 个用户和 module 80/81。",
        mutates=True,
    ),
    CheckSpec(
        id="night.unlock_ui",
        suite="night",
        title="解锁、通知与恢复",
        description="解锁确认夜间通知，恢复自动锁屏/云端自动等人工设置。",
        kind="manual",
        manual_instructions=(
            "解锁 Pi，确认通知面板出现夜间提醒。保存截图。"
            " 随后手动恢复测试前的自动锁屏（通常 30 分钟）、文案模型/云端自动等设置；"
            " 夜间用户配置按原计划保留或恢复。"
        ),
    ),
    # ---------------------------------------------------------------- demo
    CheckSpec(
        id="demo.devices",
        suite="demo",
        title="两台演示机在边设备清单中",
        description="配置的 demo_devices 在边 devices API 中。",
    ),
    CheckSpec(
        id="demo.data",
        suite="demo",
        title="两台演示机数据流与 k=5 批次",
        description="对两台 demo device，最近批次存在且 k_min >= k_min。",
    ),
    CheckSpec(
        id="demo.capability",
        suite="demo",
        title="演示机建议能力",
        description="人工确认 rock64 本地规则、pine64 未命中、无本地模型/云端建议；后三项属于已知条件。",
        kind="manual",
        known_gap_id="demo_no_cloud_or_model",
        manual_instructions=(
            "按报告/运行手册核对演示机能力：rock64-01 本地规则建议可用，pine64-01 当前 changes<3 未命中；"
            "两台均无本地小模型/文案与云端建议。可用现有 demo IPC 工具或边数据页取证。"
            " 如果只有“演示机无模型/云端建议”这一受限条件，选择 known-gap；若 rock64 规则也失败，选择失败。"
        ),
    ),
]


SPEC_BY_ID = {check.id: check for check in CHECKS}
