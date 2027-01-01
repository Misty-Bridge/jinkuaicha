# 行情影子验证

从同一份审核过的 Git 归档构建 market-only 服务。在断网且只有回环的 Linux 环境，从 backend 目录用 PostgreSQL 14 私有测试实例验证。提供独立批准的可执行文件 SHA256。测试需要 Python 3、bash 和 PostgreSQL 14 工具，临时子进程需要可读取的客户端和共享库。

```bash
bash deploy/shadow/test-release.sh
bash deploy/shadow/test.sh "$market_server" "$approved_elf_sha256"
```

test-release.sh 验证市场投影权限、缺项和撤回。test.sh 校验服务摘要、临时角色、实际匿名 HTTP 及关闭。影子角色只能读获准行情列，不得读取账号或写入行情。使用独立回环端口，不改 DNS 或生产反代。测试脚本只用于合成环境。

实际切换前必须另验新旧服务的逐板代码、时间和折溢价口径、角色与预算。保留旧只读入口和路由前像；不完整、过时或超时立即停止候选，已换路才按站点复原入口。停进程、撤角色并核实无连接后结束。影子层不得接管写者，旧数据和新修订均不得回滚覆盖。
