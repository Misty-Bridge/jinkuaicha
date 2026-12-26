# rc4 合成验收示例

本文件只适用于合成环境。独立 PG14 集群名 jkc_rc4_synthetic，数据目录 /var/lib/jkc-rc4/data，运行目录 /run/jkc-rc4，应用根 /opt/jkc-rc4。严禁把这里的操作用于已封存的真实副本。所有命令在已获授权的服务器管理终端执行，使用 Bash 且遇错即停。

## 示例版本

- 以下路径和版本仅供演示。将各组件摘要占位符替换为独立可信构建清单中的 SHA-256，否则检查将失败。
- 服务单元 jkc-rc4-db.service、jkc-rc4.service 和 jkc-rc4-market.service 仅手动启动。资源分别限制 112、128、96 MiB，CPU 分别为单核的 20%、25%、25%，交换上限为零。没有公网入口、代理变更和定时任务。数据库没有 TCP 监听。
- 宿主套接字仅为 /run/jkc-rc4/.s.PGSQL.55439。服务的私有只读 /run 挂载在进程内提供编译时固定目录，不能在宿主创建同名软链。check-rc4.sh 对比服务命名空间和宿主新套接字的设备号与 inode。常规 check-candidate.sh 不适用此环境。
- jkc_rc4pg 管理专用集群，jkc_rc4 和 jkc_rc4m 分别由 peer 映射到专属身份与行情角色。身份库只应用 0001 和 0003，DDL 所有者不可登录。public 空 schema 仅 USAGE 供 to_regclass 核验行情表不存在。身份角色只读 accounts 七列，更新 password_hash、last_login，按限定列读取和写入 sessions、watchlist、settings。禁止读取 legacy、插入账号、修改角色和状态。行情库按 market/schema.sql 建空结构，运行角色默认只读，仅 11 个指定关系可读。两个服务各自持有独立程序、回环端口和数据库身份。

## 启动与检查

```bash
set -euo pipefail
cd /opt/jkc-rc4/current
test "$(readlink -f .)" = /opt/jkc-rc4/releases/0.1.0-rc4-identity
test "$(sha256sum < jkc-server | cut -d' ' -f1)" = "REPLACE_WITH_TRUSTED_SHA256"
test "$(sha256sum < jkc-smoke | cut -d' ' -f1)" = "REPLACE_WITH_TRUSTED_SHA256"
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

行情链接 market 指向 releases/0.1.0-rc4-market。必须显式配置 JKC_SERVICE_MODE=market，二进制缺少该设置会使用 combined。使用独立 jkc_rc4m 进程，禁止注册、定时任务和刷新。运行角色只读，不能连接身份库。复用已校验的同版 jkc-smoke。下面命令仅在已安装的合成环境使用，启动后空快照预期为存活 200、就绪 503、兼容健康 JSON 的 data.service 为 market 且 status 为 degraded。

```bash
set -euo pipefail
cd /opt/jkc-rc4/market
test "$(readlink -f .)" = /opt/jkc-rc4/releases/0.1.0-rc4-market
test "$(sha256sum < jkc-server | cut -d' ' -f1)" = "REPLACE_WITH_TRUSTED_SHA256"
test "$(sha256sum < jkc-smoke | cut -d' ' -f1)" = "REPLACE_WITH_TRUSTED_SHA256"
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

在合成快照存在时运行 bash check-rc4-market.sh ready。验收用 211 个合成标的，含缺溢价、停牌、不可申购和真实零溢价各 1。默认展示 208，单开任一过滤 209，全部展示 211。POST /funds/query 的 207 项加重复及不存在项，100 条分页的结果为 100、100、7，按代码降序不重复，KPI 按全集计算。空集合、非法值、附带账号、超过 5000 项及查询串均返回 422，身份及管理路由返回 404。清零输入及快照后单独重启本单元，身份进程保持不变。

## 停止及撤回

```bash
set -euo pipefail
cd /
systemctl stop jkc-rc4-market.service
test -z "$(ss -H -ltn 'sport = :18085')"
bash /opt/jkc-rc4/current/check-rc4.sh live
```

上例只撤回行情服务。仅撤回身份时运行 systemctl stop jkc-rc4.service，并复核行情存活。共享验收数据库只能在两个服务均经协调停止后用 systemctl stop jkc-rc4-db.service 停止。保留目录、系统用户和审计记录。不调整系统 PostgreSQL、Nginx、封存单元或公共解析。
