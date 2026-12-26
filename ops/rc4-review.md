# rc4 候选审查与验收

以下为隔离候选的最小权限审查表。任何含真实预迁资料的副本必须先停用候选应用、撤回其 CONNECT 并确认无连接，预迁后仅供受控汇总复核，不可启用真实登录。所有新路由以最终构建包的功能清单和拒绝测试为准。

## 身份

身份服务只监听回环，数据库通过专用 Unix socket 连接。默认关闭跨域和注册。CORS 不提供认证或路由隔离。健康查询只需 CONNECT 和 SELECT 1，不能验证业务表权限。

| 功能 | 必需 SELECT 列 | 配套写能力 |
|---|---|---|
| 登录及本人资料 | accounts.id、email、nickname、role、avatar_id、state、password_hash | 登录使用 UPDATE(password_hash,last_login)，修改昵称才需 UPDATE(nickname) |
| 当前会话及退出 | sessions.digest、account_id、expires_at | INSERT(digest,account_id,expires_at) 和 DELETE |
| 自选 | watchlist.account_id、fund_code、added_at | 增删时需要 INSERT(account_id,fund_code) 和 DELETE |
| 偏好 | settings.account_id、prefs | 保存时需要 INSERT(account_id,prefs)、UPDATE(prefs) |
| 只读迁移盘点 | accounts.id、legacy.account_id、watchlist.account_id、settings.account_id | 不允许写入，限独立迁入角色 |

上表是功能需求的下限，不能自动视为部署后的授权状态。只读实例不可分配登录、写会话或密码权限。运行角色不得读 legacy 或接受管理令牌。注册、验证码、找回与改密、对象上传、邮件投递、账户关闭、管理查询、角色或状态变更、审计写入、公式、采集、定时任务、物化视图刷新及预警评估均不属于受限身份模式。不要把数据库拒绝造成的 503 当成路由已关闭。禁用路由应按合同返回 403/404/405，且不可发生写入。

## 行情只读连接

现有身份库没有行情表。需要独立受限行情池或只含公开行情列的隔离只读视图。禁止让身份连接复用旧站管理账号。下列列集按源码功能分配，未启用的功能不授权。

| 关系 | 使用列 |
|---|---|
| fund_snapshot | code、name、market、fund_type、trade_date、close、nav、premium_rate、turnover_rate、change_pct、amount、volume；按可用性追加 category、suspension_status、purchase_status、float_share、is_suspended |
| fund_category / trade_calendar | code、category / trade_date、is_trading |
| fund_info | code、aum，详情和估值保护另用 name、fund_type、index_code |
| fund_fee | code、fetched_at，详情另用 purchase_fee_rate、redemption_fee_rate、purchase_limit、purchase_status、redeem_status |
| fund_holdings | code、holdings、quarter、report_date |
| fund_daily | code、trade_date、nav_date、premium_rate；历史追加 open、high、low、close、nav、volume、amount、change_pct、float_share、turnover_rate |
| fund_est_nav | code、trade_date、nav、snapshot_time、est_nav、est_change_pct、coverage、holdings_contrib、index_contrib |
| ingest_point | kind、code、day、observed、data，仅在有实际采集表且启用报价时使用 |
| asset_master / asset_daily | code、name、market、asset_type、updated_at / code、trade_date、open、high、low、close、volume、amount、change_pct |
| fund_asset_map | fund_code、asset_code、weight、report_date |

动态列判断只需系统目录元数据查询。估值保护目前有整行 to_jsonb(fi) 读取，严格列授权下应使用仅暴露必要列的视图或显式投影，并以真实受限角色复验。缺失采集表或持仓日期时禁用相关估值能力。角色禁 DDL、写表、管理、角色继承和跨库访问。对 HTTP 请求只留路径类别、状态、耗时、计数，不记录参数或自选正文。

## 健康检查工具

在构建机进入 ops/smoke，使用 cargo test --locked 和 cargo build --locked --release --target x86_64-unknown-linux-gnu。此工具使用独立锁文件。将 jkc-smoke 与 check-candidate.sh 同目录放入已验收版本，复核两者摘要与所有权后运行 bash check-candidate.sh smoke。生产机无需安装解释器或新包。探针检查仅回环监听、200、JSON MIME、上限 16 KiB、完整单个 JSON、状态和数据库字段。失败不回显响应体。若 rc4 引入双库状态字段，须依据冻结版合同增加分库断言，另验行情和身份业务。

## 项目方的受保护输入

仅在可信管理终端和已核验的目标任务上使用。先在官方权限页核对仅选目标项目及 Database Read only。令牌格式不证明权限。仅限无录制、无转储、禁交换的交互环境。未满足条件不得输入。在读取输入前，应在实际进程中验证转储保护并检查系统资源限制。

1. 管理员安装只可执行固定版本 inventory 的一次性入口，固定 SSH 已知主机与服务身份。入口只接受无终端的 stdin，拒绝额外参数、环境转发、PTY、重定向至文件和调试跟踪。远端单独启动受限任务，验证项目、二进制摘要、进程自身转储保护、零交换、数据库只读权限，准备就绪后才开启输入。任何失败都撤权并退出。
2. 项目方在自己的可信终端手动输入时，由系统原生隐藏输入对话框收取，不向聊天、命令行、剪贴板历史或 shell 变量提交。也可由批准的安全存储按固定条目向私有匿名管道写一次。调用方不打印结果，不把授权材料作为参数、环境变量、文件或日志。禁用交互录屏、会话记录和调试输出。不得使用常驻服务接收。
3. 端到端经校验主机身份的 SSH 标准输入和远端私有 FIFO，禁代理转发与共享会话。仅由受限程序读取一次并直接请求官方只读端点。关闭输入，限制超时，禁止重试。终端只显示预定义汇总数字和状态，失败时不打印原始响应。结束后锁定角色、确认连接归零、撤回临时授权并销毁任务。没有准备完成的可信入口时不接受实际输入。

本目录的 simulate-input.sh 仅模拟匿名管道和参数边界，不连接 SSH、数据库、管理 API 或安全存储，不接受任何外部输入。模拟通过不代表实际端点安全验收完成。
