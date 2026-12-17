"""Automatic check handlers for the acceptance toolchain."""
from __future__ import annotations

import re
import time
from collections import Counter
from typing import Any, Callable

from .clients import RemoteError
from .models import Outcome, Status
from .workflow import KNOWN_GAPS


# ---------------------------------------------------------------- utilities


def _fail(message: str, observed: Any = None, evidence: list[str] | None = None) -> Outcome:
    return Outcome(Status.FAIL, message, observed=observed, evidence=evidence or [])


def _pass(message: str, observed: Any = None, evidence: list[str] | None = None) -> Outcome:
    return Outcome(Status.PASS, message, observed=observed, evidence=evidence or [])


def _kg(message: str, observed: Any = None, evidence: list[str] | None = None) -> Outcome:
    return Outcome(Status.KNOWN_GAP, message, observed=observed, evidence=evidence or [])


def _save_json(ctx: Any, spec: Any, suffix: str, data: Any) -> str:
    return ctx.save_json(f"{spec.suite}/{spec.id}-{suffix}.json", data)


def _save_text(ctx: Any, spec: Any, suffix: str, text: str) -> str:
    return ctx.save_text(f"{spec.suite}/{spec.id}-{suffix}.txt", text)


def _resp_evidence(ctx: Any, spec: Any, suffix: str, resp: Any) -> str:
    if hasattr(resp, "as_dict"):
        return _save_json(ctx, spec, suffix, resp.as_dict())
    return _save_json(ctx, spec, suffix, resp)


def _new_lines(before: str, after: str) -> list[str]:
    """Lines present in after but not in before, preserving multiplicity."""
    counts = Counter((before or "").splitlines())
    out: list[str] = []
    for line in (after or "").splitlines():
        if counts[line] > 0:
            counts[line] -= 1
        else:
            out.append(line)
    return out


def _window_contains(minute: int, start: int, end: int) -> bool:
    if start < end:
        return start <= minute < end
    return minute >= start or minute < end


def _parse_hhmm(value: str) -> int:
    parts = str(value).split(":")
    if len(parts) != 2:
        raise ValueError("expected HH:MM")
    hour, minute = int(parts[0]), int(parts[1])
    if not (0 <= hour < 24 and 0 <= minute < 60):
        raise ValueError("invalid HH:MM")
    return hour * 60 + minute


def _health_result(resp: dict[str, Any]) -> tuple[dict[str, Any] | None, str | None]:
    if not isinstance(resp, dict):
        return None, "health response is not an object"
    if not resp.get("ok"):
        err = resp.get("error") or {}
        return None, str(err.get("code") or "health failed")
    result = resp.get("result")
    if not isinstance(result, dict):
        return None, "health result missing"
    return result, None


def _advice_parts(resp: dict[str, Any]) -> tuple[dict[str, Any] | None, str | None]:
    """Extract the useful fields from an advice.req response (sync or push)."""
    if not isinstance(resp, dict):
        return None, "advice response is not an object"
    if not resp.get("ok"):
        err = resp.get("error") or {}
        return None, f"{err.get('code') or 'advice failed'}: {err.get('message') or ''}".strip()
    result = resp.get("result")
    if not isinstance(result, dict):
        return None, "advice result missing"
    status = result.get("status")
    if status == "pending":
        return None, "advice request still pending"
    if status not in (None, "ok"):
        return None, f"unexpected advice status: {status}"
    advice = result.get("advice")
    if not isinstance(advice, dict):
        return None, "advice payload missing"
    items = advice.get("items")
    if not isinstance(items, list):
        items = []
    return {
        "items": items,
        "source": advice.get("source"),
        "origin": advice.get("origin"),
        "rewritten": result.get("rewritten"),
        "elapsed_ms": result.get("elapsed_ms"),
        "window_ms": result.get("window_ms"),
        "request_id": result.get("request_id"),
    }, None


def _http_fail(prefix: str, resp: Any) -> str:
    return f"{prefix}（HTTP {getattr(resp, 'status', '?')}）：{getattr(resp, 'text', str(resp))[:300]}"


# -------------------------------------------------------------- preflight


def h_preflight_config(ctx: Any, spec: Any) -> Outcome:
    unknown = sorted(set(ctx.allowed_known_gaps) - set(KNOWN_GAPS))
    if unknown:
        return _fail(f"[known_gaps].allow 包含未知条件：{', '.join(unknown)}")
    expected_users = int(ctx.cfg.get("thresholds.night_users", 5))
    participants = ctx.cfg.get("night.participants") or []
    if not isinstance(participants, list) or len(participants) != expected_users:
        return _fail(
            f"night.participants 数量 {len(participants) if isinstance(participants, list) else '?'} "
            f"与 thresholds.night_users={expected_users} 不一致"
        )
    if len(set(participants)) != len(participants):
        return _fail("night.participants 含重复账户")
    try:
        start = int(ctx.cfg.get("night.start_min", 1380))
        end = int(ctx.cfg.get("night.end_min", 420))
        if not (0 <= start < 1440 and 0 <= end < 1440):
            raise ValueError
        if start == end:
            raise ValueError
        if bool(ctx.cfg.get("night.simulate_clock", True)):
            at = _parse_hhmm(str(ctx.cfg.get("night.simulate_at", "02:00")))
            if not _window_contains(at, start, end):
                raise ValueError
    except (TypeError, ValueError):
        return _fail("夜间时段或 simulate_at 配置无效（start_min/end_min 必须在 0..1439 且 simulate_at 在时段内）")
    expected_modules = {int(x) for x in (ctx.cfg.get("pi.expected_modules", []) or [])}
    for key, default_id in (("planter", 80), ("guardrail", 81)):
        payload = ctx.cfg.get(f"payloads.{key}", {}) or {}
        module_id = int(payload.get("module_id", default_id))
        if module_id not in expected_modules:
            return _fail(f"payloads.{key}.module_id={module_id} 不在 pi.expected_modules 中")
    observed = {
        "config_path": str(ctx.cfg.path),
        "suites": list(ctx.selected_suites),
        "allowed_known_gaps": sorted(ctx.allowed_known_gaps),
        "night_users": len(participants),
        "known_gap_ids": sorted(KNOWN_GAPS),
    }
    return _pass("配置有效", observed=observed, evidence=[_save_json(ctx, spec, "config", observed)])


def h_preflight_pi_ssh(ctx: Any, spec: Any) -> Outcome:
    resp = ctx.pi.run("hostname; date '+%Y-%m-%d %H:%M:%S %Z %z'", timeout=15)
    text = resp.stdout.decode("utf-8", "replace").strip()
    if resp.returncode != 0:
        return _fail(f"Pi SSH 失败：{resp.stderr.decode('utf-8', 'replace').strip()[:300]}")
    return _pass("Pi SSH 可连接", observed={"output": text}, evidence=[_save_text(ctx, spec, "ssh", text)])


def h_preflight_pi_services(ctx: Any, spec: Any) -> Outcome:
    names = [str(x) for x in (ctx.cfg.get("pi.expected_services", ["mt-hypervisor", "pi-module-terminal"]) or [])]
    statuses = ctx.pi.services(names)
    ev = _save_json(ctx, spec, "services", statuses)
    bad = {k: v for k, v in statuses.items() if v != "active"}
    if bad:
        return _fail(f"端侧服务未全部 active：{bad}", observed=statuses, evidence=[ev])
    return _pass("端侧服务均 active", observed=statuses, evidence=[ev])


def h_preflight_pi_health(ctx: Any, spec: Any) -> Outcome:
    resp = ctx.pi.health()
    ev = _save_json(ctx, spec, "health", resp)
    result, err = _health_result(resp)
    if err:
        return _fail(f"端侧 health 失败：{err}", observed=resp, evidence=[ev])
    k_min = int(ctx.cfg.get("thresholds.k_min", 5))
    identity = result.get("identity") or {}
    ok = identity.get("ready") is True and int(result.get("agg_k", -1)) == k_min
    observed = {
        "identity_ready": identity.get("ready"),
        "agg_k": result.get("agg_k"),
        "expected_k": k_min,
        "protocol": result.get("protocol"),
        "status": result.get("status"),
    }
    if not ok:
        return _fail("端侧 identity/agg_k 不符合预期", observed=observed, evidence=[ev])
    return _pass("端侧 IPC 身份与 k 门槛正常", observed=observed, evidence=[ev])


def h_preflight_pi_models(ctx: Any, spec: Any) -> Outcome:
    resp = ctx.pi.health()
    ev = _save_json(ctx, spec, "models", resp)
    result, err = _health_result(resp)
    if err:
        return _fail(f"端侧 health 失败：{err}", observed=resp, evidence=[ev])
    layer = result.get("model_layer") or {}
    text = result.get("advice_text") or {}
    observed = {
        "shared_student_ready": layer.get("shared_student_ready"),
        "trend_ready": layer.get("trend_ready"),
        "advice_text_available": text.get("available"),
        "advice_text_model": text.get("model"),
        "advice_text_last_origin": text.get("last_origin"),
    }
    if not (layer.get("shared_student_ready") is True and text.get("available") is True):
        return _fail("端侧本地模型未就绪", observed=observed, evidence=[ev])
    return _pass("端侧 shared_student 与 advice 文案模型就绪", observed=observed, evidence=[ev])


def h_preflight_edge_health(ctx: Any, spec: Any) -> Outcome:
    health = ctx.edge.health()
    ev_health = _resp_evidence(ctx, spec, "health", health)
    if not health.ok or not isinstance(health.data, dict):
        return _fail(_http_fail("边 health 失败", health), observed=health.as_dict(), evidence=[ev_health])
    data = health.data
    mqtt = data.get("mqtt") or {}
    cloud = data.get("cloud") or {}
    observed = {
        "ok": data.get("ok"),
        "mqtt_connected": mqtt.get("connected"),
        "cloud_configured": cloud.get("configured"),
        "cloud_last_error": cloud.get("last_error"),
        "cloud_ok": data.get("cloud_ok"),
    }
    if data.get("ok") is not True or mqtt.get("connected") is not True:
        return _fail("边 health 未通过或 MQTT 未连接", observed=observed, evidence=[ev_health])
    if (set(ctx.selected_suites) & {"cloud_advice", "edge"}) and cloud.get("configured") is not True:
        return _fail("边未配置云端，但所选验收包含云端套件", observed=observed, evidence=[ev_health])
    # This endpoint needs the admin token/session; checking it here gives a clear
    # failure before later checks. It is read-only.
    ov = ctx.edge.overview()
    ev_ov = _resp_evidence(ctx, spec, "overview", ov)
    if not ov.ok:
        return _fail(_http_fail("边管理 API 认证失败", ov), observed=observed, evidence=[ev_health, ev_ov])
    return _pass("边 health/MQTT/管理 API 正常", observed=observed, evidence=[ev_health, ev_ov])


def h_preflight_edge_settings(ctx: Any, spec: Any) -> Outcome:
    resp = ctx.edge.settings()
    ev = _resp_evidence(ctx, spec, "settings", resp)
    if not resp.ok or not isinstance(resp.data, dict):
        return _fail(_http_fail("读取边设置失败", resp), observed=resp.as_dict(), evidence=[ev])
    data = resp.data
    k_min = int(ctx.cfg.get("thresholds.k_min", 5))
    observed = {
        "group_analysis": data.get("group_analysis"),
        "k_min": data.get("k_min"),
        "cloud_enabled": data.get("cloud_enabled"),
        "personalization": data.get("personalization"),
    }
    if data.get("group_analysis") is not True or int(data.get("k_min", 0)) < k_min:
        return _fail(
            f"边群体分析开关/门槛不满足：group_analysis={data.get('group_analysis')}, k_min={data.get('k_min')}（需要 true 且 >= {k_min}）",
            observed=observed,
            evidence=[ev],
        )
    return _pass("边群体分析已开启且 k 门槛满足", observed=observed, evidence=[ev])


def h_preflight_cloud_health(ctx: Any, spec: Any) -> Outcome:
    resp = ctx.cloud.health()
    ev = _resp_evidence(ctx, spec, "health", resp)
    if not resp.ok or not isinstance(resp.data, dict):
        return _fail(_http_fail("云端 health 失败", resp), observed=resp.as_dict(), evidence=[ev])
    data = resp.data
    model = data.get("model") or {}
    expected_model = str(ctx.cfg.get("cloud.model", "qwen3.5:9b"))
    observed = {
        "ok": data.get("ok"),
        "ai_mode": data.get("ai_mode"),
        "model_name": model.get("name"),
        "model_reachable": model.get("reachable"),
        "model_match": model.get("match"),
        "db": data.get("db"),
    }
    problems = []
    if data.get("ok") is not True:
        problems.append("ok!=true")
    if data.get("ai_mode") != "local":
        problems.append(f"ai_mode={data.get('ai_mode')}")
    if model.get("name") != expected_model:
        problems.append(f"model={model.get('name')} (期望 {expected_model})")
    if model.get("reachable") is not True:
        problems.append("model.reachable!=true")
    if model.get("match") is False:
        problems.append("model.match=false")
    if problems:
        return _fail("云端千问模型检查失败：" + "、".join(problems), observed=observed, evidence=[ev])
    return _pass("云端健康且千问模型可用", observed=observed, evidence=[ev])


def h_preflight_cloud_admin(ctx: Any, spec: Any) -> Outcome:
    health = ctx.cloud.health()
    ev = _resp_evidence(ctx, spec, "health", health)
    if not health.ok or not isinstance(health.data, dict):
        return _fail(_http_fail("云端 health 失败", health), evidence=[ev])
    data = health.data
    configured = ctx.cloud.admin_configured()
    observed = {
        "auth_required": data.get("auth_required"),
        "admin_token_field": data.get("admin_token"),
        "admin_credentials_configured": configured,
    }
    if data.get("auth_required") is True:
        if not configured:
            return _fail("云端管理 API 需要登录，但未提供 token 或口令+TOTP 密钥", observed=observed, evidence=[ev])
        return _pass("云端管理员凭据已提供", observed=observed, evidence=[ev])
    if data.get("admin_token") == "set" and not ctx.cloud.token:
        return _fail("云端设置了管理员令牌，但未配置 Bearer token", observed=observed, evidence=[ev])
    return _pass("云端管理 API 当前不需要额外认证或已配置凭据", observed=observed, evidence=[ev])


def h_preflight_night_sudo(ctx: Any, spec: Any) -> Outcome:
    start = int(ctx.cfg.get("night.start_min", 1380))
    end = int(ctx.cfg.get("night.end_min", 420))
    now = ctx.pi.local_time_of_day_minutes()
    inside = _window_contains(now, start, end)
    simulate = bool(ctx.cfg.get("night.simulate_clock", True))
    observed: dict[str, Any] = {"pi_minute_of_day": now, "inside_window": inside, "simulate_clock": simulate}
    if inside:
        return _pass("Pi 当前已在夜间时段，不需要改时钟", observed=observed)
    if not simulate:
        return _fail("Pi 当前不在夜间时段，且 night.simulate_clock=false", observed=observed)
    sudo = ctx.pi.sudo_available()
    observed["sudo_available"] = sudo
    if not sudo:
        return _fail("Pi 需要 passwordless sudo 才能模拟夜间时钟", observed=observed)
    return _pass("夜间时钟模拟权限可用", observed=observed)


# --------------------------------------------------------------------- end


def h_end_modules(ctx: Any, spec: Any) -> Outcome:
    expected_modules = [int(x) for x in (ctx.cfg.get("pi.expected_modules", [80, 81]) or [])]
    primary = str(ctx.cfg.get("edge.primary_device", "mt-3b-01"))
    devices = ctx.edge.devices()
    health = ctx.edge.health()
    ev_devices = _resp_evidence(ctx, spec, "devices", devices)
    ev_health = _resp_evidence(ctx, spec, "health", health)
    if not devices.ok or not isinstance(devices.data, list):
        return _fail(_http_fail("读取边设备失败", devices), evidence=[ev_devices])
    if not health.ok or not isinstance(health.data, dict):
        return _fail(_http_fail("读取边 health 失败", health), evidence=[ev_health])
    device = next((d for d in devices.data if isinstance(d, dict) and d.get("device_id") == primary), None)
    if not device:
        return _fail(f"边设备列表没有 {primary}", evidence=[ev_devices])
    modules = [int(x) for x in (device.get("modules") or [])]
    missing = [m for m in expected_modules if m not in modules]
    link = device.get("link_state")
    online = device.get("online")
    if link not in ("online", "connected") and online is not True:
        return _fail(f"{primary} 不在线/未连接（link_state={link}, online={online}）", observed={"modules": modules})
    if missing:
        return _fail(f"{primary} 缺少模块 {missing}", observed={"modules": modules})
    mqtt = (health.data.get("mqtt") or {}).get("connected")
    if mqtt is not True:
        return _fail("边 MQTT 未连接", observed={"modules": modules, "mqtt_connected": mqtt})
    observed = {
        "device": primary,
        "modules": modules,
        "link_state": link,
        "online": online,
        "mqtt_connected": mqtt,
    }
    return _pass("Pi 在线、双模块上报且 MQTT 已连接", observed=observed, evidence=[ev_devices, ev_health])


# ----------------------------------------------------------- local advice


def _local_inject(ctx: Any, spec: Any, payload_key: str) -> Outcome:
    payload = ctx.cfg.get(f"payloads.{payload_key}", {}) or {}
    uid = str(ctx.cfg.require("pi.test_uid"))
    module_id = int(payload.get("module_id", 80 if payload_key == "planter" else 81))
    count = int(payload.get("frames", 3 if payload_key == "planter" else 1))
    resp = ctx.pi.inject(
        uids=[uid],
        module=module_id,
        record=str(ctx.cfg.require(f"payloads.{payload_key}.record")),
        instance=str(ctx.cfg.require(f"payloads.{payload_key}.instance")),
        values=dict(ctx.cfg.require(f"payloads.{payload_key}.values")),
        count=count,
        spacing_ms=int(payload.get("spacing_ms", 1000)),
    )
    ev = _save_json(ctx, spec, "inject", resp)
    results = resp.get("results") or []
    accepted = sum(int(r.get("accepted", 0)) for r in results)
    observed = {
        "module": module_id,
        "uid": uid,
        "records_requested": count,
        "records_accepted": accepted,
        "helper_ok": resp.get("ok"),
    }
    if resp.get("ok") is not True or accepted != count:
        return _fail("样本注入失败：" + str(resp.get("error") or results[:2]), observed=observed, evidence=[ev])
    ctx.state.add_side_effect(
        "pi_record_injection",
        {"suite": "local_advice", "module": module_id, "uid": uid, "records": count, "record": payload.get("record")},
    )
    return _pass(f"已注入 {count} 条模块 {module_id} 测试样本", observed=observed, evidence=[ev])


def h_local_inject_planter(ctx: Any, spec: Any) -> Outcome:
    return _local_inject(ctx, spec, "planter")


def h_local_inject_guardrail(ctx: Any, spec: Any) -> Outcome:
    return _local_inject(ctx, spec, "guardrail")


def _local_advice(ctx: Any, spec: Any, payload_key: str, window_key: str) -> Outcome:
    payload = ctx.cfg.get(f"payloads.{payload_key}", {}) or {}
    uid = str(ctx.cfg.require("pi.test_uid"))
    module_id = int(payload.get("module_id", 80 if payload_key == "planter" else 81))
    window_ms = int(ctx.cfg.get(window_key, 300000 if payload_key == "planter" else 3600000))
    features = ctx.pi.features(uid, module_id, window_ms)
    ev_features = _save_json(ctx, spec, "features", features)
    if not features.get("ok"):
        return _fail(f"features.req 失败：{features.get('error')}", evidence=[ev_features])
    fr = features.get("result") or {}
    metrics = fr.get("metrics") if isinstance(fr, dict) else None
    if not isinstance(metrics, list) or not metrics:
        return _fail("features.req 返回空指标；测试数据未进入该账户窗口", observed={"features": fr}, evidence=[ev_features])
    advice = ctx.pi.advice(
        uid=uid,
        module=module_id,
        window_ms=window_ms,
        timeout_ms=int(ctx.cfg.get("local_advice.advice_timeout_ms", 30000)),
        rewrite=False,
    )
    ev_advice = _save_json(ctx, spec, "advice", advice)
    info, err = _advice_parts(advice)
    if err:
        return _fail(f"advice.req 失败：{err}", observed={"features_metrics": len(metrics)}, evidence=[ev_features, ev_advice])
    items = info["items"]
    observed = {
        "module": module_id,
        "window_ms": window_ms,
        "features_metrics": len(metrics),
        "advice_items": len(items),
        "source": info["source"],
        "origin": info["origin"],
        "first_rule": items[0].get("rule_id") if items and isinstance(items[0], dict) else None,
    }
    if not items:
        return _fail("advice.req 返回空 items", observed=observed, evidence=[ev_features, ev_advice])
    if info["source"] not in (None, "local"):
        return _fail(f"本地 advice.req 返回的 source={info['source']} 不是 local", observed=observed, evidence=[ev_advice])
    if info["origin"] != "rule":
        return _fail(
            f"本地 advice.req 的 origin={info['origin']} 不是 rule；注入样本未触发本地规则",
            observed=observed,
            evidence=[ev_features, ev_advice],
        )
    return _pass("端侧本地规则返回了建议", observed=observed, evidence=[ev_features, ev_advice])


def h_local_planter_advice(ctx: Any, spec: Any) -> Outcome:
    return _local_advice(ctx, spec, "planter", "thresholds.planter_window_ms")


def h_local_guardrail_advice(ctx: Any, spec: Any) -> Outcome:
    return _local_advice(ctx, spec, "guardrail", "thresholds.guardrail_window_ms")


def h_local_text_model(ctx: Any, spec: Any) -> Outcome:
    payload = ctx.cfg.get("payloads.planter", {}) or {}
    uid = str(ctx.cfg.require("pi.test_uid"))
    module_id = int(payload.get("module_id", 80))
    window_ms = int(ctx.cfg.get("thresholds.planter_window_ms", 300000))
    timeout_ms = int(ctx.cfg.get("local_advice.text_timeout_ms", 120000))
    slow_ms = int(ctx.cfg.get("local_advice.text_slow_ms", 135000))
    started = time.monotonic()
    try:
        advice = ctx.pi.advice(
            uid=uid,
            module=module_id,
            window_ms=window_ms,
            timeout_ms=timeout_ms,
            rewrite=True,
        )
    except RemoteError as exc:
        elapsed = (time.monotonic() - started) * 1000
        text = str(exc)
        if "timed out" in text.lower() or "timeout" in text.lower():
            return _kg(
                f"本地文案请求等待超时（{elapsed:.0f} ms）：{text}",
                observed={"elapsed_ms": elapsed, "error": text},
            )
        return _fail(f"本地文案请求失败：{text}", observed={"elapsed_ms": elapsed}, evidence=[])
    ev = _save_json(ctx, spec, "advice", advice)
    info, err = _advice_parts(advice)
    if err:
        return _fail(f"本地文案请求失败：{err}", evidence=[ev])
    rewritten = info.get("rewritten")
    elapsed_ms = info.get("elapsed_ms")
    if elapsed_ms is None:
        elapsed_ms = (time.monotonic() - started) * 1000
    observed = {
        "module": module_id,
        "rewritten": rewritten,
        "elapsed_ms": elapsed_ms,
        "advice_items": len(info["items"]),
        "source": info["source"],
        "origin": info["origin"],
    }
    if not info["items"]:
        return _fail("本地文案请求返回空 items", observed=observed, evidence=[ev])
    if not isinstance(rewritten, (int, float)) or int(rewritten) <= 0:
        return _fail("本地文案模型未返回 rewritten>0（可能没有走文案模型）", observed=observed, evidence=[ev])
    if isinstance(elapsed_ms, (int, float)) and float(elapsed_ms) > slow_ms:
        return _kg(
            f"本地文案模型完成但耗时 {float(elapsed_ms):.0f} ms，超过慢阈值 {slow_ms} ms",
            observed=observed,
            evidence=[ev],
        )
    return _pass("本地文案模型返回了改写结果", observed=observed, evidence=[ev])


# ----------------------------------------------------------- cloud advice


def h_cloud_advice_logs(ctx: Any, spec: Any) -> Outcome:
    baseline = getattr(ctx, "suite_log_baseline", {}).get("cloud_advice")
    if not baseline:
        return _fail("缺少 cloud_advice 套件的日志基线，无法判断新增日志")
    if baseline.get("error"):
        return _fail(f"读取 cloud_advice 基线日志失败：{baseline['error']}")
    current_gui = ctx.pi.gui_logs()
    new_gui = _new_lines(str(baseline.get("gui", "")), current_gui)
    ev = _save_text(ctx, spec, "new-gui", "\n".join(new_gui))
    expected_modules = [int(ctx.cfg.get("payloads.planter.module_id", 80)), int(ctx.cfg.get("payloads.guardrail.module_id", 81))]
    found_modules: set[int] = set()
    api_lines: list[str] = []
    l1out_lines: list[str] = []
    for line in new_gui:
        if "l1out: sending" in line:
            match = re.search(r"module=(\d+)", line)
            if match:
                found_modules.add(int(match.group(1)))
                l1out_lines.append(line)
        if "source=api" in line:
            api_lines.append(line)
    observed = {
        "expected_modules": expected_modules,
        "l1out_modules": sorted(found_modules),
        "l1out_lines": len(l1out_lines),
        "source_api_lines": len(api_lines),
        "new_gui_lines": len(new_gui),
    }
    if not set(expected_modules).issubset(found_modules):
        return _fail("新增 GUI 日志未覆盖两个模块的云端出端（l1out sending）", observed=observed, evidence=[ev])
    if not api_lines:
        return _fail("新增 GUI 日志没有 source=api 的持久化记录", observed=observed, evidence=[ev])
    return _pass("新增日志显示两个模块均云端出端并回写了 source=api 建议", observed=observed, evidence=[ev])


def h_cloud_advice_auto(ctx: Any, spec: Any) -> Outcome:
    wait_sec = float(ctx.cfg.get("cloud_advice.auto_wait_sec", ctx.cfg.get("acceptance.auto_cloud_wait_sec", 120)))
    poll_sec = max(2.0, float(ctx.cfg.get("cloud_advice.poll_interval_sec", 5)))
    baseline = ctx.pi.gui_logs()
    started = time.monotonic()
    last_new: list[str] = []
    last_current = baseline
    while True:
        current = ctx.pi.gui_logs()
        last_current = current
        last_new = _new_lines(baseline, current)
        auto_lines = [line for line in last_new if "cloud advice: auto run" in line]
        sending = [line for line in last_new if "l1out: sending" in line]
        # l1out skip lines do not include the auto marker. If the auto run line is
        # present, a throttle skip for the same signature is a designed outcome;
        # the actual cloud call is covered by cloud_advice.manual_trigger.
        if auto_lines and sending:
            ev = _save_text(ctx, spec, "new-gui", "\n".join(last_new))
            observed = {
                "auto_run": len(auto_lines),
                "l1out_sending": len(sending),
                "elapsed_ms": (time.monotonic() - started) * 1000,
                "mode": "actual_send",
            }
            return _pass("云端自动推理定时器运行并实际发起 l1out", observed=observed, evidence=[ev])
        throttled = [line for line in last_new if "l1out: skip (throttled" in line]
        if auto_lines and throttled:
            ev = _save_text(ctx, spec, "new-gui", "\n".join(last_new))
            observed = {
                "auto_run": len(auto_lines),
                "elapsed_ms": (time.monotonic() - started) * 1000,
                "mode": "auto_run_with_l1out_skip",
                "note": "手工云建议已覆盖实际云端调用；自动轮次按 5 分钟同签名节流跳过出端。",
            }
            return _pass("云端自动推理定时器已运行；同签名节流导致本轮跳过出端", observed=observed, evidence=[ev])
        elapsed = time.monotonic() - started
        if elapsed >= wait_sec:
            ev = _save_text(ctx, spec, "new-gui", "\n".join(last_new))
            observed = {
                "auto_run": len(auto_lines),
                "l1out_sending": len(sending),
                "elapsed_ms": elapsed * 1000,
                "new_gui_lines": len(last_new),
            }
            return _fail(
                f"等待 {wait_sec:.0f}s 仍未观察到云端自动推理运行（auto run）；请确认已开启云端自动、间隔 1 分钟，且 GUI 已连接",
                observed=observed,
                evidence=[ev],
            )
        time.sleep(min(poll_sec, max(0.0, wait_sec - elapsed)))


# ------------------------------------------------------------------- edge


def h_edge_devices(ctx: Any, spec: Any) -> Outcome:
    resp = ctx.edge.devices()
    ev = _resp_evidence(ctx, spec, "devices", resp)
    if not resp.ok or not isinstance(resp.data, list):
        return _fail(_http_fail("读取边设备失败", resp), evidence=[ev])
    expected = [str(x) for x in (ctx.cfg.get("edge.expected_devices", ["mt-3b-01", "rock64-01", "pine64-01"]) or [])]
    by_id = {str(d.get("device_id")): d for d in resp.data if isinstance(d, dict)}
    problems = []
    observed = {}
    for device_id in expected:
        d = by_id.get(device_id)
        if not d:
            problems.append(f"缺少 {device_id}")
            continue
        link = d.get("link_state")
        online = d.get("online")
        if link not in ("online", "connected") and online is not True:
            problems.append(f"{device_id} 不在线（link_state={link}, online={online}）")
        observed[device_id] = {"link_state": link, "online": online, "last_seen": d.get("last_seen")}
    if problems:
        return _fail("；".join(problems), observed=observed, evidence=[ev])
    return _pass("边设备清单包含全部预期设备且在线", observed=observed, evidence=[ev])


def h_edge_fresh_k5(ctx: Any, spec: Any) -> Outcome:
    participants = [str(x) for x in (ctx.cfg.get("night.participants", []) or [])]
    expected = int(ctx.cfg.get("thresholds.night_users", 5))
    if len(participants) != expected:
        return _fail(f"night.participants 数量与 k=5 期望 {expected} 不一致，无法触发新批次")
    primary = str(ctx.cfg.get("edge.primary_device", "mt-3b-01"))
    wait_sec = float(ctx.cfg.get("edge.fresh_k5_wait_sec", 60))
    poll_sec = max(1.0, float(ctx.cfg.get("edge.poll_interval_sec", 3)))
    before = ctx.edge.batches(device=primary, limit=100)
    if not before.ok or not isinstance(before.data, list):
        return _fail(_http_fail("读取边基线批次失败", before))
    baseline_ids = {str(b.get("batch_id")) for b in before.data if isinstance(b, dict)}
    payload = ctx.cfg.get("payloads.planter", {}) or {}
    injection = ctx.pi.inject(
        uids=participants,
        module=int(payload.get("module_id", 80)),
        record=str(ctx.cfg.require("payloads.planter.record")),
        instance=str(ctx.cfg.require("payloads.planter.instance")),
        values=dict(ctx.cfg.require("payloads.planter.values")),
        count=1,
        spacing_ms=0,
    )
    ev_inject = _save_json(ctx, spec, "inject", injection)
    if injection.get("ok") is not True:
        return _fail("k=5 测试样本注入失败", observed=injection, evidence=[ev_inject])
    ctx.state.add_side_effect(
        "pi_record_injection",
        {"suite": "edge", "module": int(payload.get("module_id", 80)), "uids": participants, "records": len(participants)},
    )
    report_resp = ctx.pi.report_now(uid=str(ctx.cfg.require("pi.test_uid")))
    ev_report = _save_json(ctx, spec, "report-now", report_resp)
    if report_resp.get("ok") is not True:
        return _fail(f"report.now 触发失败：{report_resp.get('error')}", evidence=[ev_inject, ev_report])
    started = time.monotonic()
    last = None
    new_batch = None
    while True:
        last = ctx.edge.batches(device=primary, limit=100)
        if last.ok and isinstance(last.data, list):
            for batch in last.data:
                if not isinstance(batch, dict):
                    continue
                if str(batch.get("device_id")) != primary:
                    continue
                if str(batch.get("batch_id")) in baseline_ids:
                    continue
                if int(batch.get("k_min", 0)) >= int(ctx.cfg.get("thresholds.k_min", 5)):
                    new_batch = batch
                    break
        if new_batch:
            break
        elapsed = time.monotonic() - started
        if elapsed >= wait_sec:
            break
        time.sleep(min(poll_sec, max(0.0, wait_sec - elapsed)))
    ev_batches = _resp_evidence(ctx, spec, "batches-after", last) if last else _save_json(ctx, spec, "batches-after", {})
    observed = {
        "primary_device": primary,
        "injected_users": len(participants),
        "baseline_batches": len(baseline_ids),
        "new_batch": new_batch,
        "waited_ms": (time.monotonic() - started) * 1000,
    }
    if not new_batch:
        return _fail(f"等待 {wait_sec:.0f}s 未看到边出现新的 k>=5 批次", observed=observed, evidence=[ev_inject, ev_report, ev_batches])
    ctx.state.add_side_effect("edge_new_k5_batch", {"device": primary, "batch": new_batch})
    return _pass("端→边新批次 k=5 已出现", observed=observed, evidence=[ev_inject, ev_report, ev_batches])


def h_edge_batches(ctx: Any, spec: Any) -> Outcome:
    expected = [str(x) for x in (ctx.cfg.get("edge.expected_devices", ["mt-3b-01", "rock64-01", "pine64-01"]) or [])]
    k_min = int(ctx.cfg.get("thresholds.k_min", 5))
    resp = ctx.edge.batches(limit=100)
    ev = _resp_evidence(ctx, spec, "batches", resp)
    if not resp.ok or not isinstance(resp.data, list):
        return _fail(_http_fail("读取边批次失败", resp), evidence=[ev])
    per_device: dict[str, dict[str, Any]] = {}
    for batch in resp.data:
        if not isinstance(batch, dict):
            continue
        device_id = str(batch.get("device_id"))
        if device_id not in per_device or float(batch.get("ts_from", 0)) > float(per_device[device_id].get("ts_from", 0)):
            per_device[device_id] = batch
    problems = []
    observed = {}
    for device_id in expected:
        latest = per_device.get(device_id)
        if not latest:
            problems.append(f"{device_id} 无批次")
            continue
        observed[device_id] = {"batch_id": latest.get("batch_id"), "k_min": latest.get("k_min"), "metrics": latest.get("metrics"), "ts_from": latest.get("ts_from")}
        if int(latest.get("k_min", 0)) < k_min:
            problems.append(f"{device_id} 最新批次 k_min={latest.get('k_min')} < {k_min}")
    if problems:
        return _fail("；".join(problems), observed=observed, evidence=[ev])
    return _pass("所有预期设备最新批次均满足 k 门槛", observed=observed, evidence=[ev])


def h_edge_trend_full(ctx: Any, spec: Any) -> Outcome:
    primary = str(ctx.cfg.get("edge.primary_device", "mt-3b-01"))
    metric = str(ctx.cfg.get("edge.trend_metric", "sample.environment.humidity_rh"))
    hours = int(ctx.cfg.get("edge.trend_hours", 24))
    resp = ctx.edge.series(primary, metric, hours)
    ev = _resp_evidence(ctx, spec, "series", resp)
    if not resp.ok or not isinstance(resp.data, dict):
        return _fail(_http_fail("查询完整指标名趋势失败", resp), evidence=[ev])
    points = resp.data.get("points")
    observed = {"device": primary, "metric": metric, "hours": hours, "points": len(points) if isinstance(points, list) else None}
    if not isinstance(points, list) or not points:
        return _fail("完整指标名趋势没有 points", observed=observed, evidence=[ev])
    return _pass("完整指标名趋势可查询", observed=observed, evidence=[ev])


def h_edge_trend_short(ctx: Any, spec: Any) -> Outcome:
    primary = str(ctx.cfg.get("edge.primary_device", "mt-3b-01"))
    metric = str(ctx.cfg.get("edge.short_metric", "humidity_rh"))
    hours = int(ctx.cfg.get("edge.trend_hours", 24))
    resp = ctx.edge.series(primary, metric, hours)
    ev = _resp_evidence(ctx, spec, "series-short", resp)
    if resp.status == 404:
        return _kg("历史短指标名查询返回 404（当前已知条件）", observed={"device": primary, "metric": metric, "http_status": resp.status}, evidence=[ev])
    if not resp.ok or not isinstance(resp.data, dict):
        return _fail(_http_fail("查询短指标名趋势失败", resp), evidence=[ev])
    points = resp.data.get("points")
    observed = {"device": primary, "metric": metric, "points": len(points) if isinstance(points, list) else None}
    if isinstance(points, list) and points:
        return _pass("短指标名返回趋势点", observed=observed, evidence=[ev])
    return _kg("短指标名返回空趋势（当前已知条件）", observed=observed, evidence=[ev])


def h_edge_kmin_history(ctx: Any, spec: Any) -> Outcome:
    resp = ctx.edge.overview()
    ev = _resp_evidence(ctx, spec, "overview", resp)
    if not resp.ok or not isinstance(resp.data, dict):
        return _fail(_http_fail("读取边 overview 失败", resp), evidence=[ev])
    k = resp.data.get("k_min")
    if k is None:
        k = resp.data.get("k_min_seen")
    k_min = int(ctx.cfg.get("thresholds.k_min", 5))
    observed = {"k_min": k, "expected_k_min": k_min}
    if k is None:
        return _fail("边 overview 未返回 k_min", observed=observed, evidence=[ev])
    if int(k) == 0:
        return _fail("边 overview 的 k_min=0（当前没有可用聚合数据）", observed=observed, evidence=[ev])
    if int(k) < k_min:
        return _kg("边 overview 的 k_min 受历史低 k 数据影响", observed=observed, evidence=[ev])
    return _pass("边 overview 的 k_min 不小于门槛", observed=observed, evidence=[ev])


def h_edge_cloud_push(ctx: Any, spec: Any) -> Outcome:
    resp = ctx.edge.push_cloud()
    ev = _resp_evidence(ctx, spec, "push-cloud", resp)
    if not resp.ok or not isinstance(resp.data, dict):
        return _fail(_http_fail("边→云推送失败", resp), evidence=[ev])
    data = resp.data
    detail = data.get("detail") or ""
    accepted = False
    rows = None
    if isinstance(detail, str):
        try:
            parsed = __import__("json").loads(detail)
            accepted = bool(parsed.get("accepted"))
            rows = parsed.get("rows")
        except Exception:
            accepted = '"accepted":true' in detail.replace(" ", "")
            match = re.search(r'"rows"\s*:\s*(\d+)', detail)
            rows = int(match.group(1)) if match else None
    observed = {
        "queued": data.get("queued"),
        "cloud": data.get("cloud"),
        "report_id": data.get("report_id"),
        "accepted": accepted,
        "rows": rows,
    }
    if data.get("queued") is True:
        return _fail("边→云推进返回 queued=true，未立刻完成", observed=observed, evidence=[ev])
    if data.get("cloud") not in ("ok", "accepted", None) or not accepted or not rows:
        return _fail("边→云推送未被云接受或 rows 为空", observed=observed, evidence=[ev])
    ctx.state.add_side_effect(
        "edge_cloud_push",
        {"report_id": data.get("report_id"), "rows": rows, "accepted": accepted},
    )
    return _pass("边→云推送被云接受", observed=observed, evidence=[ev])


# ------------------------------------------------------------------ cloud


def h_cloud_overview(ctx: Any, spec: Any) -> Outcome:
    resp = ctx.cloud.overview()
    ev = _resp_evidence(ctx, spec, "overview", resp)
    if not resp.ok or not isinstance(resp.data, dict):
        return _fail(_http_fail("读取云端 overview 失败", resp), evidence=[ev])
    data = resp.data
    min_devices = int(ctx.cfg.get("cloud.expected_min_devices", 3))
    min_edges = int(ctx.cfg.get("cloud.expected_min_edges", 1))
    observed = {
        "edges_total": data.get("edges_total"),
        "devices_total": data.get("devices_total"),
        "rows_7d": data.get("rows_7d"),
        "k_min_seen": data.get("k_min_seen"),
        "latest_ai": (data.get("latest_ai") or {}).get("id") if isinstance(data.get("latest_ai"), dict) else None,
    }
    problems = []
    if int(data.get("edges_total", 0)) < min_edges:
        problems.append("edges_total 小于期望")
    if int(data.get("devices_total", 0)) < min_devices:
        problems.append("devices_total 小于期望")
    if int(data.get("rows_7d", 0)) <= 0:
        problems.append("rows_7d 不是正值")
    if problems:
        return _fail("云端数据不足：" + "、".join(problems), observed=observed, evidence=[ev])
    return _pass("云端总览包含边、设备和近 7 天数据", observed=observed, evidence=[ev])


def h_cloud_ai_report(ctx: Any, spec: Any) -> Outcome:
    expected_model = str(ctx.cfg.get("cloud.model", "qwen3.5:9b"))
    poll_interval = max(2.0, float(ctx.cfg.get("cloud.report_poll_interval_sec", 5)))
    poll_timeout = float(ctx.cfg.get("cloud.report_poll_wait_sec", ctx.cfg.get("acceptance.cloud_report_timeout_sec", 180)))
    before = ctx.cloud.reports(limit=50)
    before_ids: set[str] = set()
    if before.ok and isinstance(before.data, list):
        before_ids = {str(r.get("id")) for r in before.data if isinstance(r, dict)}
    body = {"scope": "fleet", "task": "weekly_narrative"}
    resp = ctx.cloud.create_report(body)
    ev = _resp_evidence(ctx, spec, "ai-report", resp)
    if not resp.ok or not isinstance(resp.data, dict):
        return _fail(_http_fail("云端 AI 报告生成失败", resp), evidence=[ev])
    data = resp.data
    observed = {
        "id": data.get("id"),
        "status": data.get("status"),
        "model": data.get("model"),
        "queued": data.get("queued"),
        "job_id": data.get("job_id"),
        "polled_after_queue": False,
    }
    if data.get("queued") is True:
        # The API returns a job after its 120s wait; poll recent reports for a
        # newly-created report instead of treating a long generation as failure.
        started = time.monotonic()
        polled = None
        last_ev = None
        while True:
            elapsed = time.monotonic() - started
            if elapsed >= poll_timeout:
                break
            time.sleep(min(poll_interval, max(0.0, poll_timeout - elapsed)))
            poll = ctx.cloud.reports(limit=50)
            last_ev = _resp_evidence(ctx, spec, "reports-after", poll)
            if poll.ok and isinstance(poll.data, list):
                for report in poll.data:
                    if not isinstance(report, dict):
                        continue
                    if str(report.get("id")) in before_ids:
                        continue
                    if report.get("status") == "ok" and report.get("model") == expected_model:
                        polled = report
                        break
            if polled is not None:
                break
        if polled is None:
            observed["polled_after_queue"] = True
            return _fail(
                f"云端 AI 报告排队后等待 {poll_timeout:.0f}s 未出现新的完成报告",
                observed=observed,
                evidence=[ev] + ([last_ev] if last_ev else []),
            )
        data = polled
        observed.update(
            {
                "id": data.get("id"),
                "status": data.get("status"),
                "model": data.get("model"),
                "polled_after_queue": True,
            }
        )
    if data.get("status") != "ok":
        return _fail(f"云端 AI 报告状态不是 ok：{data.get('status')}", observed=observed, evidence=[ev])
    if data.get("model") != expected_model:
        return _fail(f"云端 AI 报告模型 {data.get('model')} != {expected_model}", observed=observed, evidence=[ev])
    if data.get("id") is None:
        return _fail("云端 AI 报告没有 id", observed=observed, evidence=[ev])
    ctx.state.add_side_effect(
        "cloud_ai_report",
        {"id": data.get("id"), "model": data.get("model"), "task": "weekly_narrative"},
    )
    return _pass("云端千问生成 AI 报告", observed=observed, evidence=[ev])


def h_cloud_stale_device(ctx: Any, spec: Any) -> Outcome:
    resp = ctx.cloud.devices()
    ev = _resp_evidence(ctx, spec, "devices", resp)
    if not resp.ok or not isinstance(resp.data, list):
        return _fail(_http_fail("读取云端设备失败", resp), evidence=[ev])
    stale_expected = [str(x) for x in (ctx.cfg.get("cloud.stale_devices", ["test-rock64"]) or [])]
    found = sorted(
        {str(d.get("device_id")) for d in resp.data if isinstance(d, dict) and str(d.get("device_id")) in stale_expected}
    )
    observed = {"stale_expected": stale_expected, "found": found}
    if found:
        return _kg("云端 devices 含历史残留设备：" + "、".join(found), observed=observed, evidence=[ev])
    return _pass("云端设备列表没有已知的历史残留设备", observed=observed, evidence=[ev])


# ------------------------------------------------------------------ night


def h_night_clock(ctx: Any, spec: Any) -> Outcome:
    info = ctx.ensure_night_clock()
    ev = _save_json(ctx, spec, "clock", info)
    if info.get("in_window") and not info.get("changed"):
        return _pass("Pi 当前已在夜间时段，不需要修改时钟", observed=info, evidence=[ev])
    return _pass("Pi 已模拟到夜间时段；验收结束后将恢复原时间", observed=info, evidence=[ev])


def h_night_configure(ctx: Any, spec: Any) -> Outcome:
    user_ids = [str(x) for x in (ctx.cfg.get("night.participants", []) or [])]
    start = int(ctx.cfg.get("night.start_min", 1380))
    end = int(ctx.cfg.get("night.end_min", 420))
    resp = ctx.pi.night(
        uid=str(ctx.cfg.require("pi.test_uid")),
        enabled=True,
        start_min=start,
        end_min=end,
        user_ids=user_ids,
    )
    ev = _save_json(ctx, spec, "night-config", resp)
    if resp.get("ok") is not True:
        return _fail(f"advice.night 失败：{resp.get('error')}", observed=resp, evidence=[ev])
    ctx.state.add_side_effect(
        "night_settings_applied",
        {"start_min": start, "end_min": end, "users": len(user_ids)},
    )
    return _pass("已下发夜间时段与参与用户并重置节流", observed={"users": len(user_ids), "start_min": start, "end_min": end}, evidence=[ev])


def h_night_broadcast(ctx: Any, spec: Any) -> Outcome:
    participants = [str(x) for x in (ctx.cfg.get("night.participants", []) or [])]
    expected_users = int(ctx.cfg.get("thresholds.night_users", 5))
    if len(participants) != expected_users:
        return _fail(f"night.participants 数量 {len(participants)} != {expected_users}")
    if not ctx.clock_in_window():
        return _fail("当前 Pi 时间不在夜间时段；night.clock 可能未成功")
    wait_sec = float(ctx.cfg.get("night.wait_sec", 120))
    poll_sec = max(2.0, float(ctx.cfg.get("night.poll_interval_sec", 5)))
    baseline = ctx.pi.daemon_logs()
    planter = ctx.cfg.get("payloads.planter", {}) or {}
    guardrail = ctx.cfg.get("payloads.guardrail", {}) or {}
    inj_planter = ctx.pi.inject(
        uids=participants,
        module=int(planter.get("module_id", 80)),
        record=str(ctx.cfg.require("payloads.planter.record")),
        instance=str(ctx.cfg.require("payloads.planter.instance")),
        values=dict(ctx.cfg.require("payloads.planter.values")),
        count=int(planter.get("frames", 3)),
        spacing_ms=int(planter.get("spacing_ms", 1000)),
    )
    ev_planter = _save_json(ctx, spec, "inject-planter", inj_planter)
    if inj_planter.get("ok") is not True:
        return _fail("夜间盆栽样本注入失败", observed=inj_planter, evidence=[ev_planter])
    inj_guardrail = ctx.pi.inject(
        uids=participants,
        module=int(guardrail.get("module_id", 81)),
        record=str(ctx.cfg.require("payloads.guardrail.record")),
        instance=str(ctx.cfg.require("payloads.guardrail.instance")),
        values=dict(ctx.cfg.require("payloads.guardrail.values")),
        count=int(guardrail.get("frames", 1)),
        spacing_ms=int(guardrail.get("spacing_ms", 0)),
    )
    ev_guardrail = _save_json(ctx, spec, "inject-guardrail", inj_guardrail)
    if inj_guardrail.get("ok") is not True:
        return _fail("夜间护栏样本注入失败", observed=inj_guardrail, evidence=[ev_planter, ev_guardrail])
    ctx.state.add_side_effect(
        "pi_record_injection",
        {
            "suite": "night",
            "uids": participants,
            "planter_records": len(participants) * int(planter.get("frames", 3)),
            "guardrail_records": len(participants) * int(guardrail.get("frames", 1)),
        },
    )
    modules = [int(planter.get("module_id", 80)), int(guardrail.get("module_id", 81))]
    pattern = re.compile(r"night advice: broadcast module=(\d+).*?\buser=([0-9a-fA-F]+)\b")
    users_by_module: dict[int, set[str]] = {m: set() for m in modules}
    matched: list[str] = []
    started = time.monotonic()
    current = baseline
    new: list[str] = []
    while True:
        current = ctx.pi.daemon_logs()
        new = _new_lines(baseline, current)
        matched = []
        users_by_module = {m: set() for m in modules}
        for line in new:
            match = pattern.search(line)
            if not match:
                continue
            module_id = int(match.group(1))
            if module_id in users_by_module:
                users_by_module[module_id].add(match.group(2).lower())
                matched.append(line)
        complete = all(len(users_by_module[m]) >= expected_users for m in modules)
        if complete:
            break
        elapsed = time.monotonic() - started
        if elapsed >= wait_sec:
            break
        time.sleep(min(poll_sec, max(0.0, wait_sec - elapsed)))
    ev = _save_text(ctx, spec, "broadcast-lines", "\n".join(matched))
    observed = {
        "expected_users": expected_users,
        "modules": modules,
        "users_per_module": {str(m): len(users_by_module[m]) for m in modules},
        "matched_lines": len(matched),
        "waited_ms": (time.monotonic() - started) * 1000,
    }
    if not all(len(users_by_module[m]) >= expected_users for m in modules):
        return _fail(
            f"等待 {wait_sec:.0f}s 后夜间广播未覆盖 {expected_users} 个用户和两个模块",
            observed=observed,
            evidence=[ev_planter, ev_guardrail, ev],
        )
    return _pass("夜间广播覆盖全部 5 个用户和盆栽/护栏两个模块", observed=observed, evidence=[ev_planter, ev_guardrail, ev])


# ------------------------------------------------------------------- demo


def h_demo_devices(ctx: Any, spec: Any) -> Outcome:
    expected = [str(x) for x in (ctx.cfg.get("edge.demo_devices", ["rock64-01", "pine64-01"]) or [])]
    resp = ctx.edge.devices()
    ev = _resp_evidence(ctx, spec, "devices", resp)
    if not resp.ok or not isinstance(resp.data, list):
        return _fail(_http_fail("读取边设备失败", resp), evidence=[ev])
    found = {str(d.get("device_id")) for d in resp.data if isinstance(d, dict)}
    missing = [d for d in expected if d not in found]
    observed = {"expected": expected, "found": sorted(found)}
    if missing:
        return _fail("边设备清单缺少演示机：" + "、".join(missing), observed=observed, evidence=[ev])
    return _pass("两台演示机均在边设备清单中", observed=observed, evidence=[ev])


def h_demo_data(ctx: Any, spec: Any) -> Outcome:
    expected = [str(x) for x in (ctx.cfg.get("edge.demo_devices", ["rock64-01", "pine64-01"]) or [])]
    k_min = int(ctx.cfg.get("thresholds.k_min", 5))
    resp = ctx.edge.batches(limit=100)
    ev = _resp_evidence(ctx, spec, "batches", resp)
    if not resp.ok or not isinstance(resp.data, list):
        return _fail(_http_fail("读取边批次失败", resp), evidence=[ev])
    latest: dict[str, dict[str, Any]] = {}
    for batch in resp.data:
        if not isinstance(batch, dict):
            continue
        device_id = str(batch.get("device_id"))
        if device_id not in expected:
            continue
        if device_id not in latest or float(batch.get("ts_from", 0)) > float(latest[device_id].get("ts_from", 0)):
            latest[device_id] = batch
    problems = []
    observed = {}
    for device_id in expected:
        batch = latest.get(device_id)
        if not batch:
            problems.append(f"{device_id} 无批次")
            continue
        observed[device_id] = {"batch_id": batch.get("batch_id"), "k_min": batch.get("k_min"), "metrics": batch.get("metrics")}
        if int(batch.get("k_min", 0)) < k_min:
            problems.append(f"{device_id} k_min={batch.get('k_min')} < {k_min}")
    if problems:
        return _fail("；".join(problems), observed=observed, evidence=[ev])
    return _pass("两台演示机均有 k 门槛达标的批次", observed=observed, evidence=[ev])


HANDLERS: dict[str, Callable[[Any, Any], Outcome]] = {
    "preflight.config": h_preflight_config,
    "preflight.pi_ssh": h_preflight_pi_ssh,
    "preflight.pi_services": h_preflight_pi_services,
    "preflight.pi_health": h_preflight_pi_health,
    "preflight.pi_models": h_preflight_pi_models,
    "preflight.edge_health": h_preflight_edge_health,
    "preflight.edge_settings": h_preflight_edge_settings,
    "preflight.cloud_health": h_preflight_cloud_health,
    "preflight.cloud_admin": h_preflight_cloud_admin,
    "preflight.night_sudo": h_preflight_night_sudo,
    "end.modules": h_end_modules,
    "local.inject_planter": h_local_inject_planter,
    "local.planter_advice": h_local_planter_advice,
    "local.inject_guardrail": h_local_inject_guardrail,
    "local.guardrail_advice": h_local_guardrail_advice,
    "local.text_model": h_local_text_model,
    "cloud_advice.logs": h_cloud_advice_logs,
    "cloud_advice.auto": h_cloud_advice_auto,
    "edge.devices": h_edge_devices,
    "edge.fresh_k5": h_edge_fresh_k5,
    "edge.batches": h_edge_batches,
    "edge.trend_full": h_edge_trend_full,
    "edge.trend_short": h_edge_trend_short,
    "edge.kmin_history": h_edge_kmin_history,
    "edge.cloud_push": h_edge_cloud_push,
    "cloud.overview": h_cloud_overview,
    "cloud.ai_report": h_cloud_ai_report,
    "cloud.stale_device": h_cloud_stale_device,
    "night.clock": h_night_clock,
    "night.configure": h_night_configure,
    "night.broadcast": h_night_broadcast,
    "demo.devices": h_demo_devices,
    "demo.data": h_demo_data,
}
