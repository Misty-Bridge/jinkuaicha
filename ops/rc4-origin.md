# 同源反代模板审查

仅用于受控合成实验室。禁止放入现有 Nginx 的站点目录。独立配置使用保留测试域名 rc4.invalid 和回环 18089，未连接公网、没有证书和正式站点信息。它是 Pages 后方的本机路由模型，不能作为正式 HTTPS 入口。

## 路由与数据边界

遵循 [同源契约](../contracts/origin.md)。本模板只选受限 identity 和 market。完整 accounts 模式需要另行审核独立版本，禁止把两个账号实例放进同一个站点或互为备份。

| 请求 | 去向 |
|---|---|
| 登录、退出、本人资料读取、自选与设置 | 受限身份服务，严格限制方法 |
| 行情 GET 与无查询串的 POST /api/v1/funds/query | 只读行情服务，不携带身份 |
| GET /api/v1/health | 仅行情兼容状态，不能证明身份可用 |
| 根探针、注册、管理、邮件、头像、事件流、预警、公式及未列出路径 | 404 |

固定原始路径和方法白名单。禁用方法 405，错误媒体类型 415，超出 64 KiB 返回 413，已选上游连接失败、超时、跳转或不可用返回 503 JSON。保留应用的 401、403、422。无静态首页、旧 API、重试或备用上游。连接、发送、读取超时分别为 1、3、8 秒，均为阶段超时，不能代替 Pages 的整体时限。

Pages 完成来源校验、会话标签及 Cookie 校验后才生成账号 Bearer。模板禁用原始头透传，仅重建固定 Host、Accept、Content-Type、必要协议头和受限身份接口的 Authorization。Cookie、转发身份头和行情授权均不传递。关闭缓存和响应临时文件，限制请求体不超过内存缓冲容量，不允许通过 URL 表达自选集合。公共行情 GET 仍需由 Pages 按路由校验查询参数，原始查询串不得进入访问日志或追踪。模板不输出请求级访问或错误明细。只有合成实验室可使用这一日志策略，生产审计配置不受影响。

## 离线语法检查

从仓库根目录运行。仅在有独立 Linux 网络及挂载命名空间权限的测试环境操作，使用已验证的本机 Nginx。检查使用全新空目录，不使用系统默认配置。不要通过现有服务执行 reload。

```bash
set -euo pipefail
umask 077
nginx_bin=$(command -v nginx)
work=$(mktemp -d /tmp/jkc01-ngcheck.XXXXXXXX)
trap 'case "$work" in /tmp/jkc01-ngcheck.????????) rm -rf -- "$work";; esac' EXIT
mkdir "$work/logs"
cp ops/rc4-origin.conf "$work/nginx.conf"
unshare --net --mount --fork -- "$nginx_bin" -e stderr -t -p "$work/" -c "$work/nginx.conf"
```

语法检查无法验证路由行为，需在本地独立网络命名空间内进行合成验收。

## 回环动态验收

使用 Node.js 24、已校验的本机 Nginx 可执行文件和独立的本地网络环境。确保三个模板端口均空闲，且没有同名 Nginx 实例。不要在承载业务的宿主直接运行。仓库根目录执行以下命令，参数为 Nginx 绝对路径。

```bash
set -euo pipefail
node ops/test-origin.ts "$(command -v nginx)"
```

脚本在临时目录创建独立配置，启动两个合成 HTTP 上游和真实 Nginx，仅使用回环地址。Windows 测试副本将空设备日志目标改为临时目录的紧急错误日志。测试覆盖登录、退出、空响应、路由和方法、授权头隔离、错误响应、超时、单侧下线与不重试。结束时只退出私有前缀对应的 Nginx 并移除测试目录。若端口占用、无法启动或进程未退出，报告失败。合成替身不验证真实数据库、邮件、边缘平台或浏览器 Cookie 转换。

## 独立环境复核与撤回

以下步骤仅供未来获准的独立模拟环境使用。先准备两个仅返回合成数据的本地替身，分别核对两个上游的就绪和服务类型。空库时就绪 503 属于预期，禁止为此把请求转到旧业务。验证登录、本人、设置、自选与行情路线，检查受限账号之外的功能拒绝、方法和内容类型、超时、不重试及无缓存。用合成标记确认行情端未收到授权、Cookie 或转发身份头，不记录标记值。分别模拟上游不可用，验证仅相关接口 503。确认没有访问旧站、没有 API 跳转或 HTML 回退。未经这些验证不能用于上线。

语法检查不启动服务。若未来独立模拟器曾按此模板启动，下例仅在其原命名空间、私有工作目录及明确 PID 已复核后执行。绝不能把系统 Nginx 的 PID 交给此命令。

```bash
set -euo pipefail
: "${work:?isolated test prefix required}"
case "$work" in /tmp/jkc01-ngcheck.????????) ;; *) exit 1 ;; esac
test -d "$work" && test ! -L "$work"
test -f "$work/rc4-origin.pid" && test ! -L "$work/rc4-origin.pid"
pid=$(cat "$work/rc4-origin.pid")
[[ "$pid" =~ ^[1-9][0-9]*$ ]]
test "$(readlink /proc/"$pid"/ns/net)" = "$(readlink /proc/self/ns/net)"
[[ $(tr '\0' ' ' < "/proc/$pid/cmdline") == *"nginx: master process "*" -p $work/ -c $work/nginx.conf"* ]]
kill -QUIT "$pid"
```

确认该模拟进程退出、监听释放，再清理它自己的临时目录。此操作不应停止身份、行情、数据库或现有站点。
