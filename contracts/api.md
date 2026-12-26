# HTTP v1

生产使用 HTTPS。API 路径以 /api/v1 开始，业务失败使用 HTTP 4xx/5xx、非零 code 与安全 message，例如 `{"code":503,"message":"service unavailable"}`。客户端须检验响应媒体类型和业务字段，不能将 HTML 200 作为成功。API 采用 no-store。跨域使用明确 Origin 与 Bearer，不接受跨域 Cookie 凭证。

|请求|用途|
|---|---|
|GET /funds?page=1&size=50&sort=premium_rate&order=desc|服务端统一筛选、搜索、排序与统计。每页 1–100，默认 50。禁止按页内数据计算全局榜单|
|GET /funds/{code}、/funds/{code}/chart|六位代码按主键点查，缺值为 null。金额为元，涨跌幅和溢价为百分点|
|GET /assets、/assets/{code}、/assets/{code}/funds、/assets/{code}/chart|标的列表、详情、关联与时间序列|
|POST /auth/login、/auth/logout|Rust 上游使用 Authorization Bearer，退出撤销会话|
|GET /auth/me、PATCH /auth/me|取当前账号、修改昵称。以会话决定账号|
|GET /watchlist、POST /watchlist、DELETE /watchlist/{code}|当前用户自选。添加时传 fund_code|
|GET /settings、PUT /settings|读取与保存用户设置|

列表响应节选，合成示例

```json
{"code":0,"message":"success","data":[{"code":"599991","name":"合成样本","price":1.1,"nav":1,"premium_rate":10}],"meta":{"page":1,"size":50,"total":1,"total_pages":1}}
```

旧客户端大页请求仍由旧服务处理。未配置邮件、头像私有存储和实际采集时，不应宣告对应能力可用。禁止转发旧管理执行路由。

## 路由分配

生产浏览器只访问同源 /api/v1。Pages 将新会话写入 Secure、HttpOnly 的 __Host-jkc Cookie，向 Rust 转换为 Bearer。跨站写、会话标签不匹配和重复 Cookie 均拒绝。网页同意协议后以 GET /auth/me 恢复登录，断线清除账号视图，恢复后再次核验。游客自选保留在本机，登录后使用本人 watchlist。默认按溢价降序，每页 50，隐藏停牌、不可申购和缺溢价项。自选为空时不发全市场请求，有值时用 POST /funds/query 传 JSON，例如 `{"codes":["599991"],"page":1,"size":50,"sort":"premium_rate","order":"desc","show_suspended":false,"show_unpurchasable":false,"show_missing_premium":false}`。Pages 函数固定上游、校验方法与媒体类型，仅转发允许的路径。服务端支持的路径不等于已开放的公网入口。

- identity 仅 POST /auth/login、/auth/logout，GET /auth/me，GET/POST /watchlist，DELETE /watchlist/{code}，GET/PUT /settings。禁用注册、修改资料、管理、公式、预警及行情。业务用户是否已迁入需单独核对。
- market 仅公开基金、资产、数据和事件流。补充 GET /funds/batch、/funds/rankings、/funds/{code}/holdings、/funds/{code}/est_nav、/funds/{code}/profit。POST /funds/query 只收 JSON，codes 为 1–5000 个六位代码，服务端全局分页；禁止在 URL、日志和缓存中传输或记录代码集。GET /data/fund/{code}、/data/asset/{code}、/data/batch、/stream 由行情服务提供，Pages 不转发 SSE。
- combined 为完整兼容构建，另包含 POST /auth/register、/auth/verify、/auth/recover、/auth/reset、/auth/password、/auth/close，PUT/PATCH /auth/me，GET/PUT /auth/avatar，GET /admin/users、POST /admin/users/{id}。注册默认关闭。管理和邮箱流程须先完成迁移、独立授权与限流验收。
- 只有 combined 可挂载额外特性。formula 需要同库身份与公式表，提供 /formulas、/formulas/{id} 和 /formulas/groups 的增删改查。operations 需要同库身份与 jkc_ops，预警计算与基金诊断另需同库只读行情投影。不能把两个隔离库的权限合并给任一常驻账号。管理写操作与出站均默认关闭。

- accounts 在受限 identity 之上开放本人 PUT/PATCH /auth/me、POST /auth/password 和 /auth/close。改密与注销后旧会话立即失效。独立头像 GET/PUT /auth/avatar、邮件 POST /auth/recover 与 /auth/reset 未授权时返回 503，关闭注册时 POST /auth/register、/auth/verify 返回 403。无管理、行情、预警或公式路由。接口可用性独立于前端转发配置。


## 同源能力查询

网页匿名 GET /api/v1/auth/capabilities，不带参数。响应为 JSON 且 no-store。受限实例示例

```json
{"code":0,"data":{"mode":"identity","registration":false,"recovery":false,"avatars":false,"management":false,"rules":false}}
```

mode 是界面档位。off 只显示游客功能，identity 保留登录、本人、自选和设置，accounts 另有昵称、改密和注销。仅 accounts 可按五个布尔字段启用注册、找回、头像、管理和规则入口。错误、缺失字段、HTML 或超时时回到受限界面。不得公开版本、角色、凭据、依赖详情或内部地址。

Pages 根据本站已验收路径离线声明功能，不代理此请求，也不传 Cookie。无权或缺依赖的运行时错误仍以真实接口返回为准。直接连接 Rust 的开发环境使用同一路径及字段，额外核验账号依赖，独立管理和规则入口默认关闭。修改站点配置不能跳过服务端鉴权。

modules 仅提供既有 /formulas 与分组、/alerts 与开关、GET /admin/users、/diagnostics、/admin/monitor、/admin/diagnose/{kind}、/admin/audit-log。所有诊断与管理目录都要求管理员会话。其他身份请求和管理写入不会转入账号实例。刷新及清缓存行为未启用，管理员请求返回 503，非管理员为 403。预警保存不代表通知投递。
