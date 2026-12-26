# 单站同源路由与回退

浏览器只访问当前站点的 /api/v1。Pages 负责同源 Cookie、请求来源和会话标签验证；上游只能是受信配置的固定 HTTPS API 域名。禁止由查询串、客户端 Host 或转发头选择上游。反代只允许下表中的规范路径，保留原路径，不把 API 改写到首页。以下端口为独立合成验收实例，均位于回环。生产入口另行审批。

|路径（省略 /api/v1）|方法|唯一上游及数据库角色|
|---|---|---|
|/auth/login、/auth/logout|POST|站点所选账号实例|
|/auth/me、/watchlist、/settings|GET|同一账号实例|
|/watchlist、/watchlist/{六位代码}、/settings|依次 POST、DELETE、PUT|同一账号实例|
|/auth/me、/auth/avatar|分别 PATCH 或 PUT、GET 或 PUT|仅 accounts|
|/auth/password、/auth/close、/auth/register、/auth/verify、/auth/recover、/auth/reset|POST|仅 accounts，注册、找回和验证还须独立授权|
|/funds、/funds/ 下的详情与榜单、/assets 及子路径、/data/ 下的公开数据|GET|market，127.0.0.1:18085，jkc_market，只读行情库|
|/funds/query|POST，JSON 且无查询串|同一 market，不传账号身份|
|/health|GET|同一 market，兼容行情探针，仅描述行情|
|/admin、/alerts、/formulas、/stream 及其子路径，其他未开放路径|全部|本批返回 404，不转给其他实例|

- 受限站点只选 identity 127.0.0.1:18084 与 jkc_identity。完整账号站点只选 accounts 127.0.0.1:18086 与 jkc_accounts。二者都只连所属独立身份库，不能在同一个会话混用两个实例。按路径段完整匹配，子路径仍受 [HTTP 合同](api.md) 与 Rust 路由限制。不开放根 /readyz、/healthz、任意命令或管理接口。配置启用前分别从内部检查两个进程 /readyz 为 200、/api/v1/health 的 code=0、data.service 与分工相符、status 与 database 均为 ok。
- Pages 仅将会话转换为账号上游的 Authorization。反代清除 Cookie、转发身份头及行情请求的 Authorization。保留 Content-Type 与 Accept。仅头像允许 image/png，其他写请求用 application/json，允许空的 POST /auth/logout。自选清单仅进 JSON。禁止缓存、记录正文、查询串、凭据或自选代码。反代单次上游超时须小于 Pages 的 14 秒，不重试写入。
- 未开路由 404，错误方法 405，未认证 401，授权或注册关闭 403。已选上游连接失败、超时或已启用依赖缺失返回 503 JSON，例如 `{"code":503,"message":"service unavailable"}`。正常透传后端业务状态及 no-store。Pages 对无配置返回 503，对 HTML、错误媒体类型和重定向返回网关错误。不要把依赖故障、无权或空列表改为成功，也不要向备用账号库重放请求。

## 按站点并行与回退

旧站及其 API 继续独立运行。合成验收使用专用虚拟主机、专用入口和新库，不修改旧站配置。每个站点固定一套版本化的网页、Pages 配置、后端映射和数据库代际，不凭客户端参数切换。部署前验证拒绝路径、无会话泄漏、无错误回退，分别停止一侧测试 503 与另一侧隔离。只在允许的验收环境模拟故障。

回退按整站撤销新入口，恢复已验收的旧站绑定并清除不兼容的会话 Cookie。已有写入时先暂停写入、确认增量与备份恢复，再确定可用的数据代际。禁止让旧入口继续写过时副本或让两代同时写。预迁副本须继续离线封存。
