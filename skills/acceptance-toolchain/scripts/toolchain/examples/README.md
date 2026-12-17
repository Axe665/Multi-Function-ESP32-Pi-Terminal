# 配置示例

`acceptance.example.toml` 是通用模板，`known_gaps.allow` 默认为空（严格模式）。实际部署若确认存在工具链内置的已知边界，再把对应 ID 加入 allow；不要为了得到绿色结果而添加。主机、路径、UID、CA 文件和边缘设备名都需要按现场修改。

仓库内的项目配置模板位于 `skills/acceptance-toolchain/scripts/acceptance.toml`。
