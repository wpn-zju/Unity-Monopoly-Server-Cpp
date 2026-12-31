# Unity-Monopoly-Server-Cpp

[Unity 客户端](https://github.com/wpn-zju/Unity-Monopoly) 配套的 C++17 服务端，包含地图、房间、回合、卡牌和机器人逻辑。

## 编译和测试

在仓库根目录运行以下命令。Windows 使用 Visual Studio 2022 的 x64 C++ 工具链。

```powershell
cmake -S DFWServer -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
Set-Location build/Release
.\DFWServer.exe
```

CMake 会把 `Map.txt` 复制到程序旁。程序从当前工作目录读取地图。`DFWServer.exe` 默认使用 UDP 58889，传入 `--local` 时只监听 127.0.0.1 的 UDP 58890，保留给旧版客户端和手动联调。

Windows 版 CMake 工程还会生成 `DFWServerLocal.exe`。单人游戏由客户端启动该程序，每局在 127.0.0.1 上申请独立的 UDP 端口。绑定成功后，程序通过标准输出发送 `DFW_READY <端口>`。客户端关闭标准输入管道时，该局服务端自动退出。跨仓库的 ENet 测试见客户端 `Tests/Smoke.cs`。

## 运行约定

- 网络线程负责 ENet、玩家与房间映射、房间状态和发包。对局线程持有回合锁，移动或等候时释放锁，消息通过房间队列回到网络线程。
- 房间最多四人。开局后锁定成员与设置。掉线后保留席位至少 60 秒。仍有在线玩家的对局继续进行，超时的玩家由 AI 托管。全员离线且等待期结束后停止对局并回收房间。
- 客户端通过连接数据提交期望的玩家编号或上次握手获得的 `SESSION`。重新连接后重发房间、设置、棋盘和待处理请求。请求及响应中的 `Q` 区分连续选择，兼容未提供该字段的旧客户端。
- `SESSION` 是内存中的短期重连标识。当前协议没有加密和正式账户认证，适合本机及可信局域网。服务端重启后无法恢复对局。

## 验证范围

`dfw_tests` 覆盖 JSON 解析、决策参数、弃牌回收、重新开局、机器人计分取舍、三组自动对局和线程回收。联调时另测两台设备之间的延迟、前后台切换、房主断网和中途退出。
