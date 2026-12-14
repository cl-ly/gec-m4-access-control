# 门禁中控服务端（doorcenter）

智能门禁系统的服务器端程序：单个轻量化 Python 进程（**仅依赖 Python 标准库，无需安装第三方包**），同时提供门禁板接入网关、Web 管理后台与 SQLite 数据存储。与既有板端通信协议完全兼容，服务端部署与升级无需改动固件代码，也无需重新烧录开发板。

## 服务组成

| 组件 / 端口 | 职责说明 |
|---|---|
| `8080`（TCP 网关） | 承接门禁板（ESP8266）的 TCP 长连接，兼容原有逐行通信协议：`PING` → `PONG`、`CARD,<UID>,OK|DENY`、`PWD,OK|DENY|LOCK`、下发 `OPEN` → 板端回传 `OK` |
| `8081`（仅本机监听） | 提供 Web 后台静态页面与 HTTP 接口，由 nginx 反向代理到 `/door/` 路径对外访问 |
| SQLite 数据库 | 持久化保存所有门禁事件与门卡记录，统一使用北京时间（`Asia/Shanghai`），附带开锁耗时与来源 IP |

## 目录结构

```text
doorcenter.py                  命令行启动入口（保持 systemd 服务与参数完全向后兼容）
server/                        服务端核心代码包（纯 Python 标准库）
  config.py                    全局常量、时区设置与统一日志格式
  storage.py                   SQLite 数据存储层（单次聚合查询当日统计）
  auth.py                      登录密码校验、会话过期清理与防暴力破解限流
  gateway.py                   线程安全设备连接池、TCP 协议解析与远程开门权限校验
  web.py                       HTTP 接口、反向代理真实 IP 识别、跨站请求拦截与静态资源服务
ui/index.html|app.css|app.js   同时适配电脑与手机的 Web 管理界面
selftest.py                    本地全流程自动化测试（模拟门禁板 + Web 接口 + 安全用例）
deploy/install.sh              服务器安装与升级脚本（支持重复安全执行）
deploy/release.sh              本地一键打包、上传与远程升级脚本
deploy/doorcenter.service      systemd 系统服务配置
deploy/nginx-doorcenter.conf   nginx 反向代理站点配置
scripts/cdp_browser.py         开发辅助：浏览器调试协议（CDP）客户端
scripts/shots.py               开发辅助：自动截取后台界面文档配图
```

## 部署与升级

```sh
# 在服务器上解压安装包后直接安装或升级
sudo sh deploy/install.sh

# 或在本地一键发布（自动打包、上传、安装并自检；附带 --open-test 会追加一次真实远程开门测试）
DOOR_HOST=<用户名>@<服务器IP> sh deploy/release.sh --open-test
```

`install.sh` 支持重复安全执行（幂等部署）：自动创建专用运行账号与目录、注册 `systemd` 开机自启、配置 nginx `/door/` 反向代理（配置检查失败自动回滚）、清理占用 8080 端口的旧版进程；再次运行时仅更新程序代码并平滑重启服务，不影响现有数据与密码。

所有运行时数据统一保存在 `/var/lib/doorcenter/`：
- `door.db`：开门事件与门卡列表数据库；
- `doorcenter-auth.json`：后台加密密码凭据文件；
- `initial-password.txt`：首次部署时随机生成的初始密码备份；
- `http-port`：持久记录的后台实际监听端口。

## 为什么后台密码单独存放，不放进数据库？

后台密码保存在独立凭据文件 `doorcenter-auth.json` 中（文件权限设为 `600`，仅服务进程可读）。文件中**不保存明文密码**，而是先生成随机盐（Salt），再用 `PBKDF2-HMAC-SHA256` 算法迭代 20 万次计算单向加密哈希值存入文件。

这样设计的好处是：即使清空事件日志、重建数据库、重新部署或重启服务，都不会把您修改过的后台密码重置回初始值；只有显式执行以下命令（或在网页设置页改密）才会变更密码：

```sh
sudo -u doorcenter python3 /opt/doorcenter/doorcenter.py \
  --db /var/lib/doorcenter/door.db \
  --auth-file /var/lib/doorcenter/doorcenter-auth.json \
  --password '新密码' --set-password
```

## 远程开门防丢指令机制

为了避免弱网或板端收发时机冲突导致开锁指令丢失，服务端采用**双重投递机制**（全部在服务端完成，无需改动固件）：

1. **立即下发**：收到开门请求后，立刻向当前活跃连接发送一次 `OPEN\n`；
2. **心跳附带补发**：同时给最近 25 秒内有通信的连接标记一条待补发指令，当门禁板下次上报 `PING` 心跳时，服务端在回复 `PONG\n` 时一并附带下发 `OPEN\n`。

之所以增加心跳附带补发，是因为固件在发送心跳并等待 ESP8266 返回 `SEND OK` 的短暂窗口内，可能会清空串口接收缓冲区里的下行数据；而在板端刚发完 `PING` 等待 `PONG` 时正处于纯接收状态，投递最可靠。只要任一路径生效、服务端收到板端回传的 `OK`，就会立即清除待补发标记，防止重复开门。

## 自动化测试

```sh
python3 selftest.py
```

脚本会在随机空闲端口启动临时服务实例，用模拟门禁板客户端走完完整通信协议并调用全部 Web 接口，重点验证远程开门闭环、反向代理下分 IP 防爆破限流、跨站请求拦截、公网非授权 TCP 开门拒收、连接上限保护与服务重启后密码持久化，共包含 **40 项自动化校验**。

## 运行日志与故障排查

```sh
sudo journalctl -u doorcenter -n 50 --no-pager
```

默认启用了 `--board-log` 参数，日志会原样打印门禁板上报的每一行数据（例如 `board line <ip> <- 'PING'`），方便直接确认设备是否已成功连上并正常上报心跳。
