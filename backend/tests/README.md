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
