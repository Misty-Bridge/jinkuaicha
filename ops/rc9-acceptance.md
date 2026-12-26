# 账号和模块的合成联调

仅使用独立、无真实身份的 PG14 验收集群。两项服务读取同一组逻辑会话。保留原发行目录、专用账号、静态单元和可撤销链接。不要在任何业务库、离线副本上执行。

## 切换前

1. 逐一核准两份独立构建的 Linux 可执行文件、来源清单和 SQL 版本。核对现有身份迁移 0001 至 0003、空表、专用 socket、原 peer 映射、运行角色和端口占用。检查可用内存和数据库连接余量。按每服务最多两条普通连接加至少一条维护连接预算。不得借用保留连接扩容。
2. 账号沿用既有合成 jkc_rc5a 到 jkc_accounts 的 peer 与最小权限，对照同版 accounts-grants.sql 和 accounts-ready.sql。旧版必须先停止。校验两份程序分别位于 /opt/jkc-rc9/accounts 和 /opt/jkc-rc9/modules，管理员持有且运行身份不可写。
3. 为模块新建无登录 shell 的系统账号 jkc_rc9m 和无密码的数据库角色 jkc_modules，LOGIN NOINHERIT、无角色成员、无特权、连接上限 2，仅允许 CONNECT 到 jkc_identity。数据库数据目录仅属主可访问。服务进程借附加组访问合成 socket。
4. 新模块 schema 应事先不存在。由合成管理员在单一事务中建立 jkc_formula 和 jkc_ops，归既有 NOLOGIN 结构所有者持有。切到该角色执行同版 crates/formula/schema.sql、crates/operations/schema.sql 的表与索引部分，省去已由管理员完成的 CREATE SCHEMA。管理员执行 crates/server/tools/modules-grants.sql，将投影表归同一结构所有者。无需授予库级 CREATE。对照 modules-ready.sql 核验账号四列、会话三列、关闭标识一列、模块审计四列、投影九列只读。模块仅可写公式、分组和预警表。不得读取邮箱、密码、个人设置、自选、审计主体或行情库。
5. 仅在独立合成集群中增加以下 peer 映射和限定规则。准入规则置于最终拒绝之前。核验解析后仅重读该集群配置。

~~~text
# pg_ident.conf
rc9_modules jkc_rc9m jkc_modules
# pg_hba.conf
local jkc_identity jkc_modules peer map=rc9_modules
~~~

## 串行验收

检查静态单元的模式、资源上限、回环绑定和隔离挂载。新账号与旧账号占用同一端口，明确核实旧单元已停再启动。两份单元只映射合成 socket，进程私有路径应指向与合成目录相同的 socket inode。不可在宿主创建对应别名。

~~~sh
systemd-analyze verify ./jkc-rc9-accounts.service ./jkc-rc9-modules.service
# 经核验的单元安装到对应验收机后执行
systemctl daemon-reload
systemctl start jkc-rc9-accounts.service
systemctl start jkc-rc9-modules.service
systemctl show jkc-rc9-accounts.service jkc-rc9-modules.service -p UnitFileState -p MemoryCurrent -p NRestarts
~~~

空库账号 /healthz 为 200，/readyz 和能力接口可为 503。模块具备权限时空库也可就绪。禁止自动注册、邮件、头像、定时器、行情刷新与公开入口。使用仅在本次任务内生成的两个合成身份，检查登录、资料更新、跨用户读写拒绝、公式版本更新、预警开关、管理目录权限、改密后旧会话失效、重新登录、注销和退出。不得记录令牌或请求正文。空投影只验证规则管理，无法验证行情触发。

仅清理本轮夹具及其关联数据，复查每张表行数与内存事件。若发生超时、权限偏差、OOM、异常重启或清理失败，停止相关新单元并核查。不要通过增加共享数据库连接或放宽权限消除失败。

## 收尾与撤回

~~~sh
systemctl stop jkc-rc9-modules.service
systemctl is-active jkc-rc9-accounts.service jkc-rc4-db.service
~~~

按需停止或启动新版账号。回退账号前先停止新版、确认端口释放并复查旧版与当前空库结构兼容，再手动启动保留的旧账号单元。回退模块仅停止独立模块进程。彻底撤除须先验证无其他依赖，按变更记录逐项撤销新增授权、专属映射和空对象。保留共享合成库，不覆盖并行更新后的配置，不启用开机自启。
