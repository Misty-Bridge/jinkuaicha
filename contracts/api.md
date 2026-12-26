# HTTP v1

生产使用 HTTPS。API 路径以 /api/v1 开始，业务失败使用 HTTP 4xx/5xx、非零 code 与安全 message，例如 `{"code":503,"message":"service unavailable"}`。客户端须检验响应媒体类型和业务字段，不能将 HTML 200 作为成功。API 采用 no-store。跨域使用明确 Origin 与 Bearer，不接受跨域 Cookie 凭证。

|请求|用途|
|---|---|
|GET /funds?page=1&size=50&sort=amount&order=desc|服务端统一筛选、搜索、排序与统计。每页 1–100，默认 50。禁止按页内数据计算全局榜单|
|GET /funds/{code}、/funds/{code}/chart|六位代码按主键点查，缺值为 null。金额为元，涨跌幅和溢价为百分点|
|GET /assets、/assets/{code}、/assets/{code}/funds、/assets/{code}/chart|标的列表、详情、关联与时间序列|
|POST /auth/login、/auth/logout|登录后使用 Authorization Bearer，退出撤销会话|
|GET /auth/me、PATCH /auth/me|取当前账号、修改昵称。以会话决定账号|
|GET /watchlist、POST /watchlist、DELETE /watchlist/{code}|当前用户自选。添加时传 fund_code|
|GET /settings、PUT /settings|读取与保存用户设置|

列表响应节选，合成示例

```json
{"code":0,"message":"success","data":[{"code":"599991","name":"合成样本","price":1.1,"nav":1,"premium_rate":10}],"meta":{"page":1,"size":50,"total":1,"total_pages":1}}
```

旧客户端大页请求仍由旧服务处理。未配置邮件、头像私有存储和实际采集时，不应宣告对应能力可用。禁止转发旧管理执行路由。
