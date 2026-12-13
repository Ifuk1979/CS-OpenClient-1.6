# CS-OpenClient-1.6 中文版（cn 分支）

基于 V3tR1l1oN/CS-OpenClient-1.6 v1.6.1 源码的最小改动中文版，GPL-3.0。

## 改动

1. 服务器浏览器 master 改造（`steam_backend/src/offline_matchmaking.cpp`）：新增 Valve 官方
   `hl2master.steampowered.com:27011` 以亚洲区 `0x04` 查询（中国社区服向 Valve 登记）、
   新增 `ms.varq.net:27010` 全球查询，保留原三个社区 master；多个 master 全部查询、
   合并去重，不再问到 20 个就停；`steam_backend.log` 记录每个 master 返回数。
   第三版修复查询包：去掉上游多余的 `FF FF FF FF` 前缀（Valve 严格校验首字节，
   带前缀的请求被直接丢弃，社区 master 宽容才没暴露）；Valve 路 filter 改
   `\appid\10\gamedir\cstrike`、超时 3 秒、失败重试一次、亚洲区返回 0 时自动全球区再问；
   回包源校验放宽为只验端口（hl2master 多 IP 负载均衡）；日志 `mm: master` 行带
   `err=` 失败原因（dns/timeout/bad_reply）和收到字节数。
   第四版：Valve 已下线旧 master（hl2master 域名不再解析，第三版日志 `err=dns` 实锤），
   改走 Steam Web API `IGameServersService/GetServerList`（filter `\appid\10`，与
   cs16browser 同源，中国服在此名单内）；需用户把自己的 Steam Web API key 填入
   `cs16_profile.ini` 的 `steam_api_key=`（不内置任何 key，日志不记录 key）；
   无 key 或请求失败自动跳过，社区 master 列表不受影响。hl2master 条目移除；
   A2S 验活时限 10 秒 → 20 秒，日志新增 `mm: webapi` 与 `mm: list` 行。
   「服务器」页 bot 控件布局文件 `CreateMultiplayerGameServerPage.res`（难度四档/
   人数/勾选原被设为不可见）与 Bot 页布局一并随覆盖包分发。
2. 单机 bot 菜单放行（`GameUI/CreateMultiplayerGameDialog.cpp`）：「开始新游戏」里可直接
   勾选机器人、设人数和 Bot 选项（ZBot 本体原已在 mp.dll，上游只给 CZ 显示入口）。
   「CPU玩家选项」页布局文件上游缺失，第三版自写
   `CreateMultiplayerGameBotPage.res` 随覆盖包分发到 `cstrike/resource/`
   （仓库内存 `cn-assets/`）。
3. 服务器列表改纯延迟排序（`GameUI/ServerBrowserDialog.cpp`），去掉俄/独联体服优先。
4. 默认语言 `language=schinese`（`game/cs16_profile.ini`）。
5. 三份简体中文语言文件随包分发：`cstrike_schinese.txt`、`valve_schinese.txt`、`gameui_schinese.txt`。
   仓库内以 UTF-8 存放在 `cn-assets/`（推送通道只支持 UTF-8），构建时由 workflow 转回
   UTF-16LE+BOM 并放到 `cstrike/resource/`、`valve/resource/` 对应位置；转换已验证与原文件逐字节一致。
6. GameUI 程序内写死的 161 条英文 UI 文本译为中文（`GameUI/GameUI_Interface.cpp` 英文列，
   `\uXXXX` 转义）。注意：切回英文语言时这部分仍显示中文。
7. 工具集 v145 → v143（GitHub 云端构建机为 VS2022）。
8. 第四版修人物模型高频抖动/拖影（`engine/cl_extrap.cpp`、`engine/cl_main.cpp`、
   `cstrike/cl_dll/StudioModelRenderer.cpp`）：历史插值重复时间戳采样改为原地覆盖
   （原会整帧跳到最新位置）、外推上限恢复原版 1.2（原钳 1.0 致冻结-跳变）、
   自适应插值缓冲保留至少半个快照间隔余量、骨骼插值除数改实际快照间隔
   （原写死 0.1 秒）。
9. 第五版：抖动根因修复 + 刷服提速。抖动：快照时序统计原把本地局（loopback）
   排除在外，机器人局插值延迟只有约 10ms、快照间隔 33ms，渲染目标每周期越过
   最新样本被冻住再跳变；现本地局也统计间隔，连接/换图重置统计，间隔未测得时
   延迟保底 33ms，骨骼混合 dadt 钳制 1.0，步态朝向低通。刷服：Web API 名单
   先行 A2S 验活（按亚洲区/人数排序优先）、社区 master 四路并行后补，验活
   线程 64→128、单服超时收紧，日志新增 `mm: stage` 分段耗时行与 webapi 的
   `asia=` 计数。第四版实测全程约 36 秒，第五版目标几秒出可用列表。

## 安装（覆盖包）

构建产物是覆盖包 zip，不是完整安装包：

1. 先备份现有安装目录里将被覆盖的 exe/DLL 和 `cs16_profile.ini`。
2. 把 zip 解压覆盖到现有安装目录（保留地图/模型资源、配置、收藏夹不动）。
3. 第四版起刷中国服需填 key：打开安装目录 `cs16_profile.ini`，把自己的 Steam Web API
   key 填到 `steam_api_key=` 后面（如 `steam_api_key=0123456789ABCDEF0123456789ABCDEF`），
   保存。注意覆盖新版会重置此文件，填好的 key 先备份。无 key 时只刷社区 master。
4. 启动游戏，应默认中文；「开始新游戏」服务器页可勾机器人、设人数和难度四档；
   服务器浏览器刷新应能刷出本地服并按延迟排序；`steam_backend.log` 里
   `mm: webapi found=` 应大于 0。

回滚：把备份文件拷回即可。

## 限制

- 协议仍为 48：刷出中国服不等于都能进，纯协议 49 的服务器仍进不去；
  多协议（Reunion 类接受 48）或纯 48 的服务器可以进。
- 资产（地图/模型等 Valve 资源）不在覆盖包内，继续用现有安装目录的。

## 出处与许可证

上游：https://github.com/V3tR1l1oN/CS-OpenClient-1.6 （GPL-3.0）。
本分支改动同样以 GPL-3.0 提供；公开发布时需附源码。
