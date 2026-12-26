# 单站同源路由与回退

浏览器只访问当前站点的 /api/v1。Pages 负责同源 Cookie、请求来源和会话标签验证；上游只能是受信配置的固定 HTTPS API 域名。禁止由查询串、客户端 Host 或转发头选择上游。反代只允许下表中的规范路径，保留原路径，不把 API 改写到首页。以下端口为独立合成验收实例，均位于回环。生产入口另行审批。

|路径（省略 /api/v1）|方法|唯一上游及数据库角色|
|---|---|---|
|/auth/login、/auth/logout|POST|站点所选账号实例|
|/auth/me、/watchlist、/settings|GET|同一账号实例|
|/watchlist、/watchlist/{六位代码}、/settings|依次 POST、DELETE、PUT|同一账号实例|
|/auth/me、/auth/avatar|分别 PATCH 或 PUT、GET 或 PUT|仅 accounts|
|/auth/password、/auth/close、/auth/register、/auth/verify、/auth/recover、/auth/reset|POST|仅 accounts，注册、找回和验证还须独立授权|
|/funds、/funds/ 下的详情与榜单、/assets 及子路径、/data/ 下的公开数据|GET|本模板唯一 market，原版 18085 或新版 18088，独立只读行情角色|
|/funds/query|POST，JSON 且无查询串|同一 market，不传账号身份|
|/health|GET|同一 market，兼容行情探针，仅描述行情|
|/alerts、/formulas 及白名单子路径|按业务合同|仅完整合成模板的 modules 18087，受限模板 404|
|/admin、/stream 及其子路径，其他未开放路径|全部|两模板都返回 404，不转给其他实例|

- 受限站点只选 identity 127.0.0.1:18084 与 jkc_identity。完整账号站点只选 accounts 127.0.0.1:18086 与 jkc_accounts。二者都只连所属独立身份库，不能在同一个会话混用两个实例。按路径段完整匹配，子路径仍受 [HTTP 合同](api.md) 与 Rust 路由限制。不开放根 /readyz、/healthz、任意命令或管理接口。配置启用前分别从内部检查每个已启用的进程 /readyz 为 200、/api/v1/health 的 code=0、data.service 与分工相符、status 与 database 均为 ok。
- Pages 仅将会话转换为账号上游的 Authorization。反代清除 Cookie、转发身份头及行情请求的 Authorization。保留 Content-Type 与 Accept。仅头像允许 image/png，其他写请求用 application/json，允许空的 POST /auth/logout。自选清单仅进 JSON。禁止缓存、记录正文、查询串、凭据或自选代码。反代单次上游超时须小于 Pages 的 14 秒，不重试写入。
- 未开路由 404，错误方法 405，未认证 401，授权或注册关闭 403。已选上游连接失败、超时或已启用依赖缺失返回 503 JSON，例如 `{"code":503,"message":"service unavailable"}`。正常透传后端业务状态及 no-store。Pages 对无配置返回 503，对 HTML、错误媒体类型和重定向返回网关错误。不要把依赖故障、无权或空列表改为成功，也不要向备用账号库重放请求。

## 按站点并行与回退

旧站及其 API 继续独立运行。合成验收使用专用虚拟主机、专用入口和新库，不修改旧站配置。每个站点固定一套版本化的网页、Pages 配置、后端映射和数据库代际，不凭客户端参数切换。部署前验证拒绝路径、无会话泄漏、无错误回退，分别停止一侧测试 503 与另一侧隔离。只在允许的验收环境模拟故障。

回退按整站撤销新入口，恢复已验收的旧站绑定并清除不兼容的会话 Cookie。已有写入时先暂停写入、确认增量与备份恢复，再确定可用的数据代际。禁止让旧入口继续写过时副本或让两代同时写。预迁副本须继续离线封存。

## 可选能力与模块的后续模板

匿名 GET /api/v1/auth/capabilities 由 Pages 按已验收配置直接返回。既不转发 Cookie 与 Authorization，也不访问上游，不携带参数且禁用缓存。直连开发由账号服务返回。参见 [能力约定](api.md)。旧版受限模板仍按 404 处理此路径。

若启用 modules，在专用虚拟主机中将 /formulas、/alerts 及允许的子路径固定传至 127.0.0.1:18087，对应只读身份角色 jkc_modules。仅在独立管理入口允许 GET /admin/users、/admin/monitor、/admin/diagnose/{kind}、/admin/audit-log 与 /diagnostics 传到同一端口。所有请求仍经会话验证，不向该角色开放完整账号 API。停用时撤销相关路径，不转发到账号或行情。未验收前所有可选路径维持 404。

## 两套隔离示例的选择

|模板|本机入口|账号|业务模块|行情|
|---|---|---|---|---|
|[受限模板](../ops/rc4-origin.conf)|127.0.0.1:18089|identity 18084|全部拒绝|原只读实例 18085|
|[完整账号合成模板](../ops/next-origin.conf)|127.0.0.1:18090|accounts 18086|modules 18087，仅公式和预警|独立新行情 18088|

两个模板均不提供备用上游。新模板允许本人昵称、改密和注销，不开放邮件、注册、头像、管理、诊断与 SSE。Pages 只在已验证的完整账号站点使用 accounts 档位。开启 rules 前还要逐一验收公式增删改查、分组、预警与开关。管理入口即使 Pages 路径检查允许，也须在反代上明确关闭。不要通过开启 management 代替实际的管理入口授权。

行情过渡时只在新模板配置 18088，保留原 18085 的程序、角色和权限。不要把两套行情角色或两个账号实例放进同一上游组。模板与 Pages 站点配置必须成套切换，回退同样按整站执行。
