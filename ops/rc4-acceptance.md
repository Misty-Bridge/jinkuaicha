# 隔离服务验收示例

本指南仅用于合成测试。下面以独立 PG14 集群 jkc_rc4_synthetic 为例，应用根目录 /opt/jkc-rc4，数据目录 /var/lib/jkc-rc4/data，套接字目录 /run/jkc-rc4。不要把合成程序或测试夹具连接到真实业务库。

## 版本与权限准备

- 分别将身份和行情程序置于独立版本目录，使用 current 和 market 两个链接。校验值由可信构建渠道提供。将验收所需的 IDENTITY_SHA256、MARKET_SHA256、SMOKE_SHA256 设为对应可信摘要。示例要求版本目录位于 /opt/jkc-rc4/releases 下。
- 服务单元 jkc-rc4-db.service、jkc-rc4.service 和 jkc-rc4-market.service 仅手动启动。资源分别限制 112、128、96 MiB，CPU 分别为单核的 20%、25%、25%，交换上限为零。没有公网入口、代理变更和定时任务。数据库没有 TCP 监听。
- 宿主套接字仅为 /run/jkc-rc4/.s.PGSQL.55439。服务的私有只读 /run 挂载在进程内提供编译时固定目录，不能在宿主创建同名软链。check-rc4.sh 对比服务命名空间和宿主新套接字的设备号与 inode。常规 check-candidate.sh 不适用此环境。
- jkc_rc4pg 管理专用集群，jkc_rc4 和 jkc_rc4m 分别由 peer 映射到专属身份与行情角色。身份库只应用 0001 和 0003，DDL 所有者不可登录。public 空 schema 仅 USAGE 供 to_regclass 核验行情表不存在。身份角色只读 accounts 七列，更新 password_hash、last_login，按限定列读取和写入 sessions、watchlist、settings。禁止读取 legacy、插入账号、修改角色和状态。行情库按 market/schema.sql 建空结构，运行角色默认只读，仅 11 个指定关系可读。两个服务各自持有独立程序、回环端口和数据库身份。

## 启动与检查

```bash
set -euo pipefail
cd /opt/jkc-rc4/current
case "$(pwd -P)" in /opt/jkc-rc4/releases/*) ;; *) exit 1 ;; esac
test "$(sha256sum < jkc-server | cut -d' ' -f1)" = "${IDENTITY_SHA256:?trusted digest required}"
test "$(sha256sum < jkc-smoke | cut -d' ' -f1)" = "${SMOKE_SHA256:?trusted digest required}"
systemctl start jkc-rc4-db.service
db=(runuser -u jkc_rc4pg -- /usr/lib/postgresql/14/bin/psql -XAtq -v ON_ERROR_STOP=1 -h /run/jkc-rc4 -p 55439 -U jkc_rc4pg -d jkc_identity)
test "$("${db[@]}" -c 'show cluster_name')" = jkc_rc4_synthetic
test "$("${db[@]}" -c 'show data_directory')" = /var/lib/jkc-rc4/data
test -z "$("${db[@]}" -c 'show listen_addresses')"
if ! systemctl is-active --quiet jkc-rc4.service; then
  test -z "$(ss -H -ltn 'sport = :18084')"
  systemctl start jkc-rc4.service
fi
sleep 1
bash check-rc4.sh live
curl -q --noproxy '*' --max-time 5 -sS -o /dev/null -w '%{http_code}\n' http://127.0.0.1:18084/readyz
```

清空合成数据后，healthz 必须 200、readyz 预期 503，api/v1/health 为 200 且业务状态 degraded。只有获准的临时合成活跃账户存在时才运行 bash check-rc4.sh ready。此命令逐个检查三个端点的状态码、响应类型和 JSON 内容。异常时停止验收，不得连接真实账号库来满足就绪条件。

## 独立行情服务

行情程序由 market 链接选定。必须显式配置 JKC_SERVICE_MODE=market，二进制缺少该设置会使用 combined。使用独立 jkc_rc4m 进程，禁止注册、定时任务和刷新。运行角色只读，不能连接身份库。复用已校验的同版 jkc-smoke。下面命令仅在独立合成环境使用，启动后空快照预期为存活 200、就绪 503、兼容健康 JSON 的 data.service 为 market 且 status 为 degraded。

```bash
set -euo pipefail
cd /opt/jkc-rc4/market
case "$(pwd -P)" in /opt/jkc-rc4/releases/*) ;; *) exit 1 ;; esac
test "$(sha256sum < jkc-server | cut -d' ' -f1)" = "${MARKET_SHA256:?trusted digest required}"
test "$(sha256sum < jkc-smoke | cut -d' ' -f1)" = "${SMOKE_SHA256:?trusted digest required}"
systemctl start jkc-rc4-db.service
test "$(runuser -u jkc_rc4m -- /usr/lib/postgresql/14/bin/psql -XAtq -h /run/jkc-rc4 -p 55439 -U jkc_market -d jkc_market -c 'show cluster_name')" = jkc_rc4_synthetic
if ! systemctl is-active --quiet jkc-rc4-market.service; then
  test -z "$(ss -H -ltn 'sport = :18085')"
  systemctl start jkc-rc4-market.service
fi
sleep 1
bash check-rc4-market.sh live
curl -q --noproxy '*' --max-time 5 -sS -o /dev/null -w '%{http_code}\n' http://127.0.0.1:18085/readyz
```

在合成快照存在时运行 bash check-rc4-market.sh ready。例如生成 211 个合成标的，含缺溢价、停牌、不可申购和真实零溢价各 1。默认展示 208，单开任一过滤 209，全部展示 211。POST /funds/query 的 207 项加重复及不存在项，100 条分页的结果为 100、100、7，按代码降序不重复，KPI 按全集计算。空集合、非法值、附带账号、超过 5000 项及查询串均返回 422，身份及管理路由返回 404。清零输入及快照后单独重启本单元，检查身份进程是否保持不变。

## 可选的独立个人账号实例

仅在空白合成集群上使用 jkc-rc5-accounts.service 和 check-rc5-accounts.sh。使用专用的 accounts 构建及独立版本目录，显式 accounts 模式。它与受限 identity 是两个备选入口。同一站点只选一个，不共用客户端会话，不将真实账号用于验收。

1. 先复核集群名、数据目录、私有套接字、监听端口和角色冲突。只在合成身份库执行对应版本的 0001、0002、0003。若已有 0001 和 0003，先比较表结构及迁移内容，确认无冲突后只补所缺的增量。所有权交给不可登录 DDL 角色。
2. 应用只用无交互登录的独立系统用户 jkc_rc5a。仅在本集群 pg_ident.conf 增加映射 `rc5_accounts jkc_rc5a jkc_accounts`，在 pg_hba.conf 末尾拒绝规则之前增加 `local jkc_identity jkc_accounts peer map=rc5_accounts`。先验证规则无错，再只重读合成集群配置。不可放开 TCP 或默认认证。
3. 数据库角色 jkc_accounts 无成员关系、超级用户、复制、建库、建角色或绕过行安全能力。只给身份库 CONNECT、空 public 的 USAGE 和 [账号列权限](../crates/server/tools/accounts-grants.sql)。登录前用独立 peer 会话执行 [权限检查](../crates/server/src/accounts-ready.sql)，要求结果为真，并验证无法连接行情库。应用连接池可能占满角色配额，在启动前做该项检查。
4. 应用私有挂载命名空间只读绑定合成套接字目录。禁止继承 PG 前缀变量。关闭注册和定时任务，不配置邮件队列、私有头像适配器或外部提供商。根据可用资源评估密码校验峰值，监测 cgroup 的 memory.events、memory.swap.current 及响应时间。模板中的 glibc 分配参数只适用于对应运行库。
5. 把已验证的应用和独立 Rust 探针放入同一版本目录。检查版本链接和 unit，使用可信构建摘要进行比较。下列命令只供合成环境使用。

```bash
set -euo pipefail
cd /opt/jkc-rc5/accounts
case "$(pwd -P)" in /opt/jkc-rc5/releases/*) ;; *) exit 1 ;; esac
test "$(sha256sum < jkc-server | cut -d' ' -f1)" = "${ACCOUNTS_SHA256:?trusted digest required}"
test "$(sha256sum < jkc-smoke | cut -d' ' -f1)" = "${SMOKE_SHA256:?trusted digest required}"
systemctl is-active --quiet jkc-rc4-db.service
if ! systemctl is-active --quiet jkc-rc5-accounts.service; then
  test -z "$(ss -H -ltn 'sport = :18086')"
  systemctl start jkc-rc5-accounts.service
fi
sleep 1
bash check-rc5-accounts.sh live
```

合成账号存在时检查 ready 模式及兼容健康响应的 data.service 等于 accounts。用临时合成账户验证昵称修改、改密后所有旧会话失效、新密码重登、注销及注销后拒绝登录。验证注册与验证入口关闭、邮件和头像不可用、管理和行情均不可访问。只清理本次合成夹具及关联行，复核九表均空。此时存活应为 200，就绪为 503。

单独撤回时执行 `systemctl stop jkc-rc5-accounts.service`。确认新进程退出后，在已经核验的合成库管理连接中将专用角色设为 NOLOGIN 并撤销该库的 CONNECT，确认无残留连接。保留其他应用和共享数据库，禁止直接覆盖整个认证文件。

## 停止及撤回

```bash
set -euo pipefail
cd /
systemctl stop jkc-rc4-market.service
test -z "$(ss -H -ltn 'sport = :18085')"
bash /opt/jkc-rc4/current/check-rc4.sh live
```

上例只撤回行情服务。仅撤回身份时运行 systemctl stop jkc-rc4.service，并复核行情存活。共享验收数据库只能在所有依赖服务均经协调停止后用 systemctl stop jkc-rc4-db.service 停止。保留目录、系统用户和审计记录。不调整系统 PostgreSQL、Nginx、封存单元或公共解析。
