# 金快查 HTTP 接口约定

下文路径除存活和就绪外均相对 `/api/v1`。示例供合成数据演练。具体可见路由由编译配置、运行角色、数据库权限和[站点入口](origin.md)共同决定。

## 返回值与验收

常规接口返回 JSON。先验 HTTP 状态、媒体类型，再检查响应内 `code` 为整数 0 和 `data` 形状。HTML、重定向和 JSON 错误都不能视作成功。成功响应通常带 `message`，列表另带 `meta`。不要把 401、403 或 503 转成空数组。交易日期按 Asia/Shanghai，代码只接受六位十进制字符串，保留前导零。

|接口|检查内容|
|---|---|
|`GET /healthz`|进程存活，返回 `{"status":"alive"}`。不保证数据库可用|
|`GET /readyz`|就绪对象，含 `status=ok` 和本角色的数据库标记。行情角色还须有 `latest_trading_date`|
|`GET /api/v1/health`|`data` 内为同类就绪对象。代理和客户端另需检查具体数据|
|`GET /api/v1/stream`|原生行情流，类型为 `text/event-stream`，可能返回 heartbeat、realtime 或 error。连接和重连受限|

服务返回 `Cache-Control: no-store`。头像成功读取可返回 PNG。不要从响应中记录令牌、会话、账号资料或任何私人列表。参数类型与范围错误通常返回 422，错误请求体类型返回 415，未开放的功能可能返回 403、404 或 503。以对应路径的状态码和内容为准。

## 行情角色

|方法与路径|约定|
|---|---|
|`GET /funds`|`page` 从 1 起，`size` 默认 50，兼容大页上限 3000。`filter_mode=lof` 或 `etf`，默认按成交额降序|
|`GET /funds/{code}`|按代码取得当前板数据及详情。查询未知标的返回错误|
|`GET /funds/batch?codes=…`|最多 50 个逗号分隔的基金代码。只返回在板内找到的条目|
|`GET /funds/rankings`|按溢价率排序，取首 50 条以内|
|`POST /funds/query`|仅 JSON 请求体，无 URL 参数。`codes` 必需且为 1 至 5000 项，按代码去重。子集页长上限 100，默认排序字段 `premium_rate`|
|`GET /funds/{code}/chart`|`days` 默认为 30，可选 1 至 365。使用已存日线|
|`GET /funds/{code}/holdings`|查询持仓，不能据空数据推断没有持仓|
|`GET /funds/{code}/profit`|按请求参数和接口可验证的费用、限额计算。匿名页是否开放以适配层为准|
|`GET /funds/{code}/est_nav`|有符合时点、签收和口径的估值才有意义。不能替代已披露净值|
|`GET /assets` 与 `/assets/{symbol}`|资产列表和详情，列表每页最多 100。可追加 `/funds` 或 `/chart`|
|`GET /data/fund/{code}`、`/data/asset/{symbol}`、`/data/batch`|历史数据。按需传 `fields`、`from_date`、`to_date`。单码 `limit` 默认为 60，最多 1000；批量最多 20 码|

首屏示例为 `GET /api/v1/funds?filter_mode=lof&page=1&size=50&sort=amount&order=desc`。代码或名称可用 `search`，另有 `fund_type`、`premium_min`、`premium_max`、`amount_min`、`amount_max`、`turnover_min`。使用 `profile=filtered` 或传入任意显示开关时，未声明的开关默认关闭。普通未筛选列表保留缺值、停牌和不可申购项。`filter_mode=watchlist` 需要能核身份并访问该用户自选的后端，独立行情进程不具备这项授权。

向 `POST /api/v1/funds/query` 提交一页代码的示例

~~~json
{
  "codes": ["999901", "999902"],
  "page": 1,
  "size": 50,
  "show_missing_premium": true,
  "show_suspended": true,
  "show_unpurchasable": true
}
~~~

这里只筛传入的代码，不会写入自选。列表按 `meta.total`、`page`、`size`、`total_pages` 分页。行情使用 `price_date` 与 `nav_date` 区分日期。`is_stale`、`nav_lagged`、`is_suspended` 和 `status_unknown` 各自有独立含义。缺价、证据缺失和明确停牌不能当作零折溢价。`premium_rate` 单位为百分比，分母为可比的确认净值；`est_premium_rate` 是独立估算。历史三笔均值按最近三次合格成交计算，其中没有可比净值的观测不补零。日线、估值与实时价各自标识时点，禁止拿静态估算冒充当前值。

## 身份与业务模块

|角色|方法与路径|
|---|---|
|identity|`POST /auth/login`、`POST /auth/logout`、`GET /auth/capabilities`，以及 `GET/PUT/PATCH /auth/me`|
|identity|`GET/POST /watchlist`、`DELETE /watchlist/{code}`、`GET/PUT /settings`|
|identity|`POST /auth/password`、`POST /auth/close`，条件开放的 `POST /auth/register`、`/auth/verify`、`/auth/recover`、`/auth/reset` 和 `GET/PUT /auth/avatar`|
|identity|受限管理员 `GET /admin/users`、`POST /admin/users/{id}`。写操作另有开关|
|modules|`GET /modules/capabilities`，`/formulas` 与 `/formulas/groups` 下的列表、保存、修改和删除，`GET /formulas/{id}`、`POST /formulas/evaluate`|
|modules|`GET/POST /alerts`、`GET /alerts/events`、`PUT /alerts/{id}/toggle`、`DELETE /alerts/{id}`。评估与事件记录需独立开启，外发关闭|
|modules|管理员 `GET /diagnostics`、`GET /admin/monitor`、`GET /admin/audit-log`、`GET /admin/diagnose/{kind}`。仅明列的 `POST /admin/ops/cache-clear` 与 `POST /admin/ops/mv-refresh` 可申请启用|

原生私有接口使用 `Authorization: Bearer …`。代理可处理同源会话，严禁将真实凭据放在命令行或 URL。能力响应是当前入口的声明，写入前仍由后端检查身份、权限、资源归属和可用性。旧版只允许登录、自选和设置的站点需要入口层按路径和方法收窄。

实现与测试见 [api](../backend/api)、[身份](../backend/identity)、[回归](../backend/tests)和[站点代理](../web/functions/api)。旧 Rust 契约只作[历史对照](https://github.com/Misty-Bridge/jinkuaicha/blob/526dc04b70307d70d943a310678be6ede90f94ae/contracts/api.md)。
