# 网页入口、角色与回退

网页可选同源模式或匿名静态行情模式。页面构建方式、代理路由和后端功能开关分别决定请求能否完成。发布前应分别核验，不能只看站点首页是否返回 200。

## 同源模式

默认 [Vite 配置](../web/vite.config.ts) 不接受浏览器传入后端地址。开发和预览将 `/api` 转发到 `127.0.0.1:8080`。仅查行情时可将本地 market 绑定该端口。完整网页需要同源分流代理与各独立服务，还要满足 HTTPS、可信来源和会话策略。开发代理不能替代正式的授权与会话管理。浏览器发出的 HTTP 开发站点 Origin 不在 C++ 可信 HTTPS 范围内，私有写操作应在独立 HTTPS 验收站点或临时测试夹具验证。

[Pages 代理](../web/functions/api) 只接受源码限定的 `JKC_API_ORIGIN`。值缺失或不符返回 503。域名和白名单变化需要先审源码及测试，不能用查询参数重定向。回源按以下顺序分流，未提供相应服务时明确 404 或 503。保留 HTTP 方法、查询参数和服务状态，禁止失败后转到首页、另一角色或旧账户服务。

|路径，均在 `/api/v1` 下|目标|入口约束|
|---|---|---|
|`/auth/capabilities`|Pages 在边缘生成|仅 GET 且不带查询。自管入口可直接使用身份 API，但需对齐功能声明|
|`/auth/*`、`/settings`、`/watchlist` 及单码项、`/admin/users` 与用户项|identity|独立身份库。最小开放站点还应按方法收窄|
|`/alerts`、`/formulas` 及各自子路径、`/admin/monitor`|modules|会话与归属由服务端核实。监控限管理员 GET 且无查询|
|`/funds`、`/assets`、`/data` 及允许的子路径、`/health`|market|代码子集使用 `POST /funds/query`，不加 URL 参数。独立 market 不取账号自选|
|`/stream`、`/diagnostics`、`/modules/capabilities`、其他管理操作|按需由自管入口精确分发|当前 Pages 白名单不含这些入口。不可将普通 JSON 转发逻辑用于 SSE|

Pages 默认 `JKC_ACCOUNT_MODE=identity`，另支持 `off` 与 `accounts`。只有 accounts 模式才读取逗号分隔的 `JKC_ACCOUNT_FEATURES`，可选 registration、recovery、avatars、management、rules。该响应由入口配置产生，不能代替后端实时状态或访问控制。仅在实际服务、权限和依赖均验收后声明功能。若仅开放登录、自选、设置，入口只转发登录、登出、本人查询、读写自选及设置所需的方法。off 模式还须在网关关闭所有账号路径。不要用隐藏页面按钮来替代权限。

## 会话和来源

- 私有浏览器请求要求 HTTPS。经 Pages 签入时令牌写入 `__Host-jkc`，使用 Secure、HttpOnly、SameSite=Strict 和根路径。浏览器只接收会话标识等非令牌字段，代理将令牌转为上游 Bearer。新标签页可通过 `GET /auth/me` 恢复，其他会话请求须匹配 `X-JKC-Session`。不同时发送 Cookie 会话和 Bearer。
- 原生 C++ 在请求带 Origin 时只接受 `JKC_PUBLIC_ORIGINS` 精确声明的 HTTPS 来源，最多八个，逗号分隔，禁止重复、路径和通配。列表为空时任何带 Origin 的请求都会被拒绝。预检按 GET、HEAD、POST、PUT、PATCH、DELETE 和 Authorization、Accept、Content-Type 检查。代理负责浏览器同源校验，会话标签在边缘处理。
- 转发请求限制头部、类型和体积。拒绝 HTML 成功页、重定向和无效 JSON。成功头像可回 PNG。私有路径禁止共享缓存，禁止把凭据转交给市场、静态资源或错误回退目标。

## 匿名静态行情

`JKC_PUBLIC_MARKET=1 npm --prefix web run build` 仅在 production 构建时启用。[公开适配层](../web/src/public-market.ts) 只在预设的两个 HTTPS 网页来源请求固定的行情目标；只发匿名 GET，不传 Cookie、授权或查询目标。它分板读取并在浏览器内搜索和切页。自选使用浏览器本地存储。没有服务器账号同步，确认净值与报价时点按返回证据检查，不把静态估算视作实时信息。仅在隔离浏览器使用替身或在已授权站点验证实际行情。直接打开预览地址不应访问正式接口。

## 切换与回退

一套站点配置只指向一组经核验的角色。先验证两板、详情、分页、缺字段、跨日、空库、限权及不可用分支，随后逐项开放账号与模块。不能把明文凭据、未遮蔽回执或用户资料写入健康检查。原网页与新版入口并存时使用独立路由和会话边界，不共享可写账号源。

回退只读服务先恢复原受审入口，核对响应和缓存状态。涉及账户或采集写者时先停止新写入，复核在途作业、历史回执和新增数据，完成数据对账后再恢复单写。静态回退不自动改变数据库或任务归属。

历史实现的分端口约定仅作[版本对照](https://github.com/Misty-Bridge/jinkuaicha/blob/526dc04b70307d70d943a310678be6ede90f94ae/contracts/origin.md)。
