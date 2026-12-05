# 血压读数 · health.pressure

> 模块：血压读数 ｜ id 83 ｜ 形态：仅主机（无 ESP 固件）

输入端由上位机提交测量值，不驱动任何 ESP 固件。宿主把每次测量写成
`measurement.blood_pressure` 记录，页面按最近若干次显示读数与趋势。

## 能力与边界

- 能力：`measurement.submit` —— 只接收外部提交的测量，不主动采样。
- 数据：`measurement.blood_pressure`（收缩压 / 舒张压 / 脉搏）。
- 动作：`request_disconnect` —— 由页面发起主动断开。

## 不做什么

- 不做设备端测量，不给出诊断结论或用药建议。
- 没有 ESP 固件，因此不参与桥板的模块身份上报；接入走主机侧提交路径。

## 构建与验收

```sh
python3 module-devkit/module_devkit.py build module-devkit/examples/blood-pressure
python3 -m unittest discover -s module-devkit/examples/blood-pressure/tests
```
