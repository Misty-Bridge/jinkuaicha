# 后端独立验收

验收脚本仅用于 Linux 或 WSL 本机的合成数据。它们不从应用配置读取数据库、邮箱或真实账户。每次创建私有 PostgreSQL 14 和仅 Unix 套接字可见的 Redis，结束时停机并清理。HTTP 进程仅通过 127.0.0.1 访问。优先端口被占用时另选临时端口，不对占用者发探测。强制单任务运行可避免同机测试之间争抢资源。

## 构建与复跑

从 backend 目录运行。需要项目构建依赖、Python 3.10 及以上、psql、PostgreSQL 14 的 initdb 和 postgres、redis-server。完整身份验收还需要启用 PNG 与系统 libxcrypt 的 bcrypt 支持。容器内如使用 root 调用，服务以 nobody 运行，构建文件和上级目录需可供该用户执行。报告使用的权限检查针对真实应用角色。

```sh
export JKC_PG14=/usr/lib/postgresql/14/bin
export JKC_REDIS_BIN="$(dirname "$(command -v redis-server)")"
for profile in full market identity
do
  out="build-qa-$profile"
  cmake -S . -B "$out" -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
    -DJKC_TEST_PRIVATE_SERVICES=ON -DJKC_SERVER_PROFILE="$profile" \
    -DJKC_IDENTITY=ON -DJKC_INGEST=ON
  cmake --build "$out" -j1
  ctest --test-dir "$out" --no-tests=error -j1 -R '^qa_' --output-on-failure
done
```

常规构建不启动临时服务。只需检查行情响应契约时运行 `python3 -E -s -B tests/test_contract.py`。完整离线构建也可使用项目的 `tools/verify-offline.sh`。不要将应用的生产环境、用户资料或外部收件服务用于这些测试。

## 运行边界

| 构建 | 专项验收 |
|---|---|
| market | 行情契约、仅行情角色、HTTP 整板与翻页、资产与数据、事件流。库中没有身份、用户自选或规则表 |
| identity | 仅身份角色、账户生命周期、管理、迁入。无行情表、行情登录角色或行情服务连接配置 |
| full | 以上与组合模式、规则和诊断三库、归档与历史摘录、旧库、资源、回退、采集行情、租约、重核及权限 |

- `test_profile.py` 用不可达的私有套接字区分错误角色拒绝和数据库连接失败。显式验证正常服务不会占用其他监听端口。身份迁入未封存时，存活检查可用，就绪、账户和自选路由拒绝访问。
- `market_http.py`、`identity_http.py`、`test_modules.py`、`worker_acl.py` 执行随包的 SQL 授权脚本。建表、确认时点及构造异常使用独立夹具控制连接。所有业务 SQL 和回环 API 使用非属主的受限角色。
- `test_identity_import.py` 通过匿名管道向编译产物传递当前临时库的 29 个合成账号和 97 个自选。迁入 CLI 只接受本机私有 Unix 套接字。一次性校验材料不写报告。邮件链路通过临时库中的合成收件替身验收，不代表发信渠道就绪。
- `test_realtime.py` 使用两个历史工作日的合成行情和实际 C++ 队列。既检查收盘原文摘要和时点，也撤掉写入原文的单项能力，检查异常时保留上一批且不发布收盘。
- `test_lease.py` 与 `test_recheck.py` 分别检查领用过期、抢占、提交前后中断和重核单列权限。正式 worker 权限另由 `test_worker_acl.py` 直接加载，不可用扩大测试角色权限替代。
- `test_modules.py` 使用市场、身份及规则三个隔离数据库。核验角色只能读取身份、状态和会话有效性相关列。管理动作默认关闭。正向动作只在专门测试进程中指向临时 PG 的合成物化视图和本进程公共行情缓存。没有外发收件人。

## 交易证据和运行时权限

以下测试复用相同的最小权限脚本和一次性夹具。只运行一组之前仍需完成相应构建。

| 用例 | 独立验证 |
| --- | --- |
| `qa_profile` | 所选构建只接受对应角色。禁用未配置的跨域访问，单域与多域分别接受明确列出的 HTTPS 来源 |
| `qa_worker_scope` | 行情专用角色和归档角色分别安装。覆盖表级及列级误授权、PUBLIC 和继承权限、角色与开关不匹配。分别在启动、原连接、新连接和写事务内验证 |
| `qa_price_consistency` | 16 种历史价格、日期、来源、量与停牌形态，在整板、批查、单品、曲线及两个原始数据查询中核值 |
| `qa_trade_wire` | 真实报价解码，区分元与万元、独立精度、缺项、零成交、报价矛盾和同批有效记录 |
| `qa_trade_api` | 39 个日线形态经 6 种读取，20 个收盘形态经 3 种读取。旧价格不能当作当天收益，舍入无法确认金额时对外保留空值 |
| `qa_trade_archive` | 使用同批 39 个日线与 20 个收盘形态，分别补 820 个正常对照，运行 CLI 预览、实际提交、回执及逐码读回。另用实价不足 95% 的小批次核实没有业务写入 |

`trade_evidence.py` 中的价格、手数与口径均为合成边界。零金额只在特定来源和严格上界内允许解释为万元字段舍入。旧日线保留原始金额，新收盘转日线时不推算未知金额。明确零手不参与实价计数。

## 可选计时

```sh
JKC_TEST_SERVER="$PWD/build-qa-market/jkc_server" \
  python3 -E -s -B tests/benchmark_market.py --local-synthetic --memory
```

程序只接受本机可执行文件路径。请求通过回环 HTTP/1.1 发送，一次请求新建一个连接，使用 2,176 条合成基金资料，正文接收结束后逐份校验。输出包括首屏、搜索、详情、图表、批查、并发、数据库执行时间与内存高点。报告中的 `expired` 表示间隔至少 2.075 秒后采样，缓存仍可能复用已有快照。该组不能替代真正的进程冷启动，也不能估算公网访问时延。

`browser_bridge.py` 与 `identity_bridge.py` 只接受主控进程提供的本地测试请求。它们通过有限的标准输入输出交互，把合成请求交给隔离服务。不要把浏览器访问历史、外部会话或生产连接传给这些脚本。
