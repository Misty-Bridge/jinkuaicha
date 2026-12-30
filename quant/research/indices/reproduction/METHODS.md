# 指数特征与观测时点

## 用什么计算收益

研究采用 [Sharpe（1992）](https://web.stanford.edu/~wfsharpe/art/sa/sa.htm) 的收益风格分析思路，基准序列刻画共同风险暴露。输入模块只知道指数点位、汇率、日历和接收记录。它不接触基金标签、持仓、交易价格或后验误差。测量单位为指数点，收益列一律采用小数形式的相邻开市日算术收益。

若指数点位为 \(L_{j,t}\)，当地货币兑人民币汇率为 \(F_{j,t}\)，人民币计价收益为

\[
x_{j,t}=\frac{L_{j,t}F_{j,t}}{L_{j,t-1}F_{j,t-1}}-1 .
\]

境内基准取 \(F=1\)。当日和前一日分别按各自时刻选取可用版本。任一端缺失，收益留空。截面不重定权，时序不把前值填到缺报日。真实连续两期点位相同仍可产生零收益。若境外市场确实休市，复用上一场已完成的行情并保留来源交易日。即使本币点位未变，汇率更新仍可能产生非零人民币收益。

## 早期历史挑战

八条价格指数及其八条全收益版本逐一对应。源代码和模型用列名均保留前缀，避免与同号的基金代码混淆。

| 风格 | 价格列 | 全收益列 |
| --- | --- | --- |
| 沪深 300 | sh000300 | csiH00300 |
| 上证 50 | sh000016 | csiH00016 |
| 中证 500 | sh000905 | csiH00905 |
| 中证 1000 | sh000852 | csiH00852 |
| 创业板指 | sz399006 | cni399606 |
| 中证能源 | sh000928 | csiH00928 |
| 中证主要消费 | sh000932 | csiH00932 |
| 中证医药卫生 | sh000933 | csiH00933 |

发行方的 [中证指数序列](https://www.csindex.com.cn/csindex-home/perf/index-perf?indexCode=000300&startDate=20180101&endDate=20261229) 和 [国证指数序列](https://www.cnindex.com.cn/module/index-detail.html?act_menu=1&indexCode=399606) 以发行方实际返回的身份、名称、日线收盘字段和原始文件摘要验收。[创业板指数说明](https://www.cnindex.com.cn/zh_information/notices_news/2010/201207/P020191213351726460465.pdf) 区分 399006 与 399606。全收益列直接从成品指数点位取比值，不另加现金股利。

指数基日可能早于公开发行，不能据基日确认当时已可观察。按发行公告或发行方资料表核对，主情景的 12 条指数均在 2018 年前已发布。该检查只能排除整个指数尚未发布的情况，不能排除后续订正、样本更替或编制方法变化。

| 代码 | 发行方公告或资料表所示的发布日期 |
| --- | --- |
| 000016、000300 | [2004-01-02](https://big5.sse.com.cn/site/cht/www.sse.com.cn/market/sseindex/diclosure/c/c_20150911_3984876.shtml)、[2005-04-08](https://big5.sse.com.cn/site/cht/www.sse.com.cn/market/sseindex/diclosure/c/c_20150911_3984893.shtml) |
| 000905、000852 | [2007-01-15](https://oss-ch.csindex.com.cn/static/html/csindex/public/uploads/indices/detail/files/zh_CN/000905factsheet.pdf)、[2014-10-17](https://oss-ch.csindex.com.cn/static/html/csindex/public/uploads/indices/detail/files/zh_CN/000852factsheet.pdf) |
| 399006 与 399606 | [2010-06-01](https://www.cnindex.com.cn/zh_information/notices_news/2010/201206/P020191213351661589949.pdf) |
| [000928](https://oss-ch.csindex.com.cn/static/html/csindex/public/uploads/indices/detail/files/zh_CN/000928factsheet.pdf)、[000932](https://oss-ch.csindex.com.cn/static/html/csindex/public/uploads/indices/detail/files/zh_CN/000932factsheet.pdf)、[000933](https://oss-ch.csindex.com.cn/static/html/csindex/public/uploads/indices/detail/files/zh_CN/000933factsheet.pdf) | 均为 2009-07-03 |
| 000012、000013 | [上证债券系列资料](https://bond.sse.com.cn/market/indexv/indicies/)分别列明 2003-01-02 和 2003-06-09 |
| 000022、000061 | [2008-11-19](https://www.sse.com.cn/aboutus/mediacenter/hotandd/c/c_20150912_3988253.shtml)、[2010 年第一个交易日](https://big5.sse.com.cn/site/cht/www.sse.com.cn/aboutus/mediacenter/hotandd/c/c_20150912_3988346.shtml) |

除创业板 R 外，此处未取得另外七条 H 前缀全收益序列各自的首次发布证明。不能把对应价格指数的首发日复制过来。它们只作为存在回溯计算可能的口径对照。[上证公司债指数的实时计算说明](https://bond.sse.com.cn/market/indexv/indicies/)也不足以证明当日最终收盘点位何时锁定。

四条债券列依次为 [上证国债 000012](https://www.sse.com.cn/market/sseindex/indexlist/indexdetails/indexmethods/c1/000012_000012hbook_CN.pdf)、[上证企业债 000013](https://www.sse.com.cn/market/sseindex/indexlist/indexdetails/indexmethods/c1/000013_000013hbook_CN.pdf)、[上证公司债 000022](https://www.sse.com.cn/market/sseindex/indexlist/indexdetails/indexmethods/c1/000022_000022hbook_CN.pdf) 和 [上证企债 30 000061](https://www.sse.com.cn/market/sseindex/indexlist/indexdetails/indexmethods/c1/000061_000061hbook_CN.pdf)。各编制方案第 2 页已列息项和再投资，具体计法不同。本文直接采用官方指数，不额外计息。个券沿用上次成交价属于编制方的取价规则，不能据此推断个券当日有交易。

历史截取 2018-01-02 至 2023-12-29 的 1457 个开市日。预热 243 日，校准 487 日，测试 727 日。日期、分档、前日、北京时间归属、北京时间 15:05 情景截止及 UTC 秒集中保存在 clock.csv。历史逐日发布时间、接收时间均缺证。文件级抓取时间只说明下载行为，不能代替当时已知性。测试窗是历史外推情景，不具备真实前瞻效力。

| 输入 | 规则 | 解释 |
| --- | --- | --- |
| price12 | 八条价格与四条债券同日终值 | 固定主情景 |
| price8 | 同一八条价格 | 纯价格对照 |
| total8 | 同八条的全收益版本 | 分红口径对照 |
| price12_lagBond1 | 价格列保持当日，四债统一用前一个境内交易日的收益 | 债券时钟敏感性 |

[上交所债券交易系统材料第 7 页](https://www.sse.com.cn/services/tradingtech/policy/c/10072298/files/9f2f26a2a7bf454e8c44d7c4164f424f.pdf) 说明现券匹配时间可延长至 15:30。[深交所技术材料第 21 页](https://www.szse.cn/www/marketServices/technicalservice/doc/P020220804597438252915.pdf) 记录了 15:00 以后的实际匹配交易。没有证据表明四条上证债券指数每天均在 15:05 前公布终值，也不能凭此反推四条指数一律在 15:30 发布。主情景把同日终值统一归属 D 日，须单列这一限制。

预定的滞后敏感性按交易日序号处理。日期 \(t\) 对应的债券收益为 \(L_{t-1}/L_{t-2}-1\)，股票价格列仍为 \(L_t/L_{t-1}-1\)。首两行债券均缺，完整 1455 行。跨年、长假与自然日间隔无关。训练窗、重训与推理同时采用延后版，禁用原参数仅更换推理列。后端模型标识可在四条债券后追加 `:lag1` 以区分版本，来源列仍是原指数 ID。延后一日仍不能证明历史实际披露时点。


## 六类候选与跨市场日历

开发档保留宽基 27、行业 62、主题 45、债券 4、商品 8、境外 3 共 149 条候选。另存两个外汇转换序列。类别是研究的先验标注，不能解释成基金的真实持仓。日线初始档来自腾讯公开行情。138 条境内候选的日期网格为 2024-05-15 至 2026-12-29，最后两日仅作数据诊断。旧池的沪深 300 等原价格序列保持不变。新取得的长窗发行方价格和全收益单列，不用较高的精度追改历史档。

商品采用[上期所公开指数行情](https://www.shfe.com.cn/services/indexopt/market/?recordTime=20260518)的原油、工业金属、黄金和白银各两条序列。商品期货价格和超额收益口径分开，不将后者视为含现金利息的全收益。日线数组从零计数第 4 项为收盘，第 8 项为结算，按同日官方记录核验。重叠网格上 5120 对数值中 5098 对不同，混用会引入真实偏差。以上期所交易日归属夜盘，不能按自然日回移。公开原文并不能证明每个交易日在北京时间 15:05 已可见。仅供本地研究，遵循[上期所声明](https://www.shfe.com.cn/disclaimer/)。

外盘采用恒生指数、本地美元计价的 [S&P 500](https://fred.stlouisfed.org/series/SP500) 和 [NASDAQ Composite](https://fred.stlouisfed.org/series/NASDAQCOM)。汇率分别使用每美元人民币数 [DEXCHUS](https://fred.stlouisfed.org/series/DEXCHUS) 和每美元港元数 [DEXHKUS](https://fred.stlouisfed.org/series/DEXHKUS)。港元兑人民币换算因子是前者除以后者，两腿要求同一有效汇率日。日历的本地市区、交易结束和代理可用时间分别处理。

| 市场或来源 | 当地归属 | 历史情景进入条件 |
| --- | --- | --- |
| 沪深 | Asia/Shanghai | 境内日历开市，D 日 15:05 同日终值情景 |
| 香港 | Asia/Hong_Kong | [收市竞价](https://www.hkex.com.hk/Services/Trading-hours-and-Severe-Weather-Arrangements/Trading-Hours/Securities-Market?sc_lang=zh-cn) 最迟 16:10 或半日 12:10，再加 5 分钟 |
| 美国股票 | America/New_York | 当地 16:00 或 [早收市](https://ir.theice.com/press/news-details/2023/NYSE-Group-Announces-2024-2025-and-2026-Holiday-and-Early-Closings-Calendar/default.aspx) 13:00，再加 5 分钟 |
| 美联储 H.10 | America/New_York | 按[发布说明](https://www.federalreserve.gov/releases/H10/)取次周一 16:15，遇假日顺延，再与观察日后第 10 个自然日北京时间零时取较晚者 |

每个境内估值时点分别从交易所日历和汇率日历选择代理可见时间不晚于决策的最近一期。对美股，D 日早上可见的一般是美国 D−1 日的收盘，夏令时、冬令时的北京时间不同。港股正常日结束晚于境内决策，但半日可能已经结束。没有完成的新场次和本该完成却缺报的场次严分。后一种情况产生缺失，同时使相邻两段收益缺失。汇率的 10 天滞后和外盘的 5 分钟余量均来自情景假设。不能据此声称实际传输时延有界。回溯下载的 FRED 修订数据也不能替代当期首次发布档。

截至 2026-12-25 的 638 个估值日共 1914 组跨市匹配，原文左端截断令恒生缺 9 行。三条境外序列各有 21 个重复使用同一市场场次的估值日。asof.csv 逐项保留当地交易日、是否早收、北京时间事件和代理可见时刻、汇率日和结果状态。用 [pandas.merge_asof](https://pandas.pydata.org/docs/reference/api/pandas.merge_asof.html) 在独立有效观测序列上回看最近一期，复核 C++ 按日历寻址的结果。缺报时以日历要求为准，不能依赖查找函数自动向前跨过缺报。

### 交易所公告与时区复核

境内日历依据上交所 [2018](https://www.sse.com.cn/disclosure/announcement/general/c/c_20171222_4438363.shtml)、[2019](https://www.sse.com.cn/disclosure/announcement/general/c/c_20181220_4696473.shtml)、[2020](https://www.sse.com.cn/disclosure/announcement/general/c/c_20191220_4969627.shtml)、[2021](https://www.sse.com.cn/disclosure/announcement/general/c/c_20201224_5286949.shtml)、[2022](https://www.sse.com.cn/disclosure/announcement/general/c/c_20211220_5662606.shtml)、[2023](https://www.sse.com.cn/disclosure/announcement/general/c/c_20221227_5714458.shtml)、[2024](https://www.sse.com.cn/disclosure/announcement/general/c/c_20231226_5733939.shtml)、[2025](https://www.sse.com.cn/disclosure/announcement/general/c/c_20241223_10780834.shtml)、[2026](https://www.sse.com.cn/disclosure/announcement/general/c/c_20251222_10802507.shtml)、[2027](https://www.sse.com.cn/disclosure/dealinstruc/closed/c/c_20261224_10842072.shtml) 年度安排，并计入 [2019 年五一调整](https://www.sse.com.cn/disclosure/announcement/general/c/c_20190418_4771364.shtml)和 [2020 年春节延长](https://www.sse.com.cn/disclosure/announcement/general/c/c_20200127_4991582.shtml)。长窗另用上期工业金属交易日验证。2018 年元旦等休市占位记录单列在 excluded.csv。

港交所 [2024](https://www.hkex.com.hk/-/media/HKEX-Market/Services/Circulars-and-Notices/Participant-and-Members-Circulars/SEHK/2023/cc_SEHK_CT_079_2023.pdf)、[2025](https://www.hkex.com.hk/-/media/HKEX-Market/Services/Circulars-and-Notices/Participant-and-Members-Circulars/SEHK/2024/ce_SEHK_CT_063_2024.pdf)、[2026](https://www.hkex.com.hk/-/media/HKEX-Market/Services/Circulars-and-Notices/Participant-and-Members-Circulars/SEHK/2025/ce_SEHK_CT_075_2025.pdf) 假期表另纳入 [2024-09-06 台风休市](https://www.hkex.com.hk/News/Market-Communications/2024/2409062news?sc_lang=en)。美国股票和外汇不共享同一假日表。跨市历史表只覆盖 2024–2026。遇未知日历、纽约夏令时跃迁造成的不存在或重复时刻，时钟核验直接失败。禁止将境内休市、海外休市、终值尚未发布、网络失败或代码失配混为同一记号。


## 按训练窗口筛选

筛选器只服务开发档的大池实验，事前指定的早期十二列和八列不经过这一步。按截止行回看至少 126 条收益。每次外层预测和内层挑参都要严格限于当时的训练窗。候选表、组别和截止日期需在估计前确定。新入口 index_screen 对所有境内候选显式报告是否保留、剔除原因和窗口摘要。

1. 排除窗口内缺失和零方差的列。对同类候选计算皮尔逊相关，只保留不小于 0.90 的正相关边，以无向连通分量形成簇。不同类、强负相关不会因为绝对相关高而直接合并。
2. 每个簇使用该窗口内字典序最小的交易所及代码作为标记。直接相关不小于 0.995 的候选指向较早仍有效的代表，避免仅凭传递关系删去未直接近似的两列。
3. 从未剔除的代表中贪心选择，使新增候选与已选同类候选的最大正相关尽可能小。无同类已选项则记零，并列按永久代码顺序。达到上限或无可用代表时停止。相似性门槛和上限是研究设计，不属于引用文献的结论。
4. 原 252 日示例以 2026-12-25 为末日，上限 100。六类开发对照以 2024-11-29 为末日，回看至 2024-05-28 的 126 行，保留境内 96 条，另有预设的商品 2 条和美国 2 条。原始对齐表仍保留全部 149 条。禁止用示例映射回筛更早窗口。统计模型的分组惩罚和这里的候选筛选分开记录。

设收益窗口长 \(T\)，候选数 \(P\)，最终上限 \(K\le P\)。两两相关及贪心更新占 \(O(TP^2 + TKP)\) 时间，按有序映射检索及合并另需至多 \(O(P^2 \log P)\)。缓存训练矩阵与成员表占 \(O(TP)\)。不需要保存跨所有周的全样本相关矩阵。用 [SciPy 的连通分量](https://docs.scipy.org/doc/scipy/reference/generated/scipy.sparse.csgraph.connected_components.html) 与 pandas 的相关矩阵独立验证开发档分组和近重处理。

代码级身份跨周固定，簇标记只对一次窗口有效。为了比较两周的聚合暴露，先按永久指数身份对齐，再把两周权重同时投影到同一预定分区，另报离开支持集和缺映射的权重总量。直接将两周不同分区的簇标记视为同一经济实体会误判漂移。

### 一项负对照

旧开发程序用自身相关性判断方差。126 行相同的 0.001 在累加时可留下微小残差，导致误判。新入口在计算相关系数前逐项比较常数。对 2026-12-25 以前含当日的全部 70656 个完整 126 日列窗和 53268 个完整 252 日列窗，未发现常数。两个固定示例在新、旧读取器下均得到相同成员、同一代表和相同保留集合。合成测试还改变截止日之后的行、训练窗之前的收益、同日重复记录、空值、无效数值和未知日期，检验未来结果不能进入筛选。旧开发程序仅用于复现原记录。

## 将输入缺失与选择性拒答分开

[Geifman 和 El-Yaniv（2019）](https://proceedings.mlr.press/v97/geifman19a.html) 与 [Franc 等（2023）](https://www.jmlr.org/papers/v24/21-0048.html) 提供覆盖率和拒答风险的分析框架。此处只负责建立选择性预测的输入资格。数据门槛看不到当天真实净值或模型分数。既没有采用论文中的神经网络来推算行情，也不能从这些文献推导交易收益保证。

按指数集合定义 \(D^I_t\) 为全部必要列在决策前按时到达、身份正确且未过期的指示量。逐条校验

\[
t_{\rm source}\le t_{\rm receipt}\le t_{\rm seal}\le t_{\rm decision}.
\]

回执上的 source_ms 由真实行情秒级时间换算，毫秒低位为零，并不意味着来源提供了毫秒精度。received_ms 为整个响应接收完成时间，sealed_ms 为首次校验后记录的封存时钟，不能代替调用方在落盘后实际拿到结果的时间。业务层须另存使用时点、周模型版本和真实签收证据。完整向量才报告源时刻极差。盘中要求同日、同半日且不超过 120 秒，收盘窗口另行检查 15:00 至 15:02 的时间边界。未解锁、部分缺失和过期分别保留，均令该向量不具备估算资格。

令 \(D_t\) 表示同时满足指数输入、基金信息、授权和周版本等条件，令 \(A_t\) 表示满足资格后的选择规则。必须分别统计 \(P(D_t=1)\)、\(P(A_t=1\mid D_t=1)\) 和实际回答中的错误比例。把缺行情样本记作模型主动放弃，会混淆采集覆盖与选择能力。index_gate 的 selection 固定为空，formal_eligible 恒为假，即使本地指数输入完整也不自行授权模型。周模型未在上周实际发布时，当前签收的冷启动只可作另列影子试验。

## 复用与许可

- [AKShare](https://github.com/akfamily/akshare) 的 [1.18.56 发行版](https://pypi.org/project/akshare/1.18.56/) 遵循 MIT。参照 index_stock_zh_csindex 和 index_cni 的公开接口参数与字段，产品采集由 C++ 进行。futures_index_ccidx 仅用于考察替代来源，没有将缺证的数值纳入商品序列。
- 本地安装的 AKShare 未提供可核验 Git 提交号。按上面三个模块的相同顺序，实际文件 SHA256 分别为 `b115680c3f9f8ada8032e0ecd173e6d680b3da767641392f36cc0bd56bd7a70a`、`fbb9dde8a8f13fc60ebc20aee670b5f34cc1a098605af3f73a93242f503dbe13` 和 `e233f4716ff8ccf58fd59224152bd002c4b104edfd7eae6c4a504552c9aef05f`。不拿仓库最新提交冒充本地版本。
- 优先链接现有后端中解析身份、时刻、点位、编解码及摘要的公共函数。开发环境使用 nlohmann/json 3.11.3 和 curl 8.18.0。Jammy 目标复建使用 nlohmann/json 3.10.5、libcurl 7.81.0 和 OpenSSL 3.0.2，分别适用 [MIT](https://github.com/nlohmann/json/blob/develop/LICENSE.MIT)、[curl 许可](https://curl.se/docs/copyright.html) 和 [Apache 2.0](https://www.openssl.org/source/license.html)。运行依赖用目标发行版库，构建清单不含本机私有路径。
- [NumPy](https://numpy.org/)、[pandas](https://pandas.pydata.org/) 和 [SciPy](https://scipy.org/) 用于本地独立核验，安装版本依次为 2.2.6、2.3.3 和 1.15.3，均按 BSD 三条款许可。所有第三方工具许可与行情、指数使用权分开核查。未获得商业许可的数据和衍生文件仅保留在本地，不能凭开源工具许可自动对外分发。
