# 指数与汇率来源的使用边界

截至北京时间 2026-12-30 的工程核验记录。仅依据下列公开条款设置程序默认值。许可是否覆盖具体产品、用户范围和展示方式，仍要核对实际协议。未获得证明的源不默认开启。开源软件许可证不授予它处理的数据的使用权。

| 来源与证据 | 个人研究与本地复核 | 既有公开站用于计算或展示 |
| --- | --- | --- |
| 中证、上交所及转接行情。[上交所交易规则第五章](https://www.sse.com.cn/lawandrules/sselawsrules2025/trade/universal/c/c_20260424_10816492.shtml) 与 [沪深 300 资料表](https://oss-ch.csindex.com.cn/static/html/csindex/public/uploads/indices/detail/files/zh_CN/000300factsheet.pdf) | 公开口径文档用于核对身份与计算方式。已留档行情限隔离研究，未核得自动采集和持续使用的通用许可 | 交易信息的使用和传播需核算授权。资料表、公开接口及终端可见均不足以证明服务端计算或衍生结果展示权。当前停止正式投递 |
| 国证、深证。[深圳证券信息有限公司指数授权和数据服务](https://www.cnindex.com.cn/zh_services/data_licensing/index.html?act_menu=4&act_service=3) | 研究档案单独存放。免费浏览不自动覆盖批量或商业数据服务 | 实时及延时行情转发均涉及授权。仅输出估值是否允许需核对合同的服务端处理及衍生展示条款。当前关闭 |
| Tencent 公开报价、恒生指数历史报价 | 研究试验只有回执、解析语义和时效证据。未核实具体频道的再利用资格，缺授权不得扩展采集与分享 | 未见转接方和各原始权利方对本用途的完整许可，影子报价不得升格为合规终值或重新分发 |
| [上期所版权声明第三项](https://www.shfe.com.cn/disclaimer/) | 声明允许遵守规定的非商业浏览、下载。研究文件仅在本地供源口径核实，不对外再分发 | 没有取得面向站点的使用或商业授权。页面不展示原始行情，相关特征默认不进正式估值 |
| [FRED 说明](https://fred.stlouisfed.org/legal/)、[S&P 500](https://fred.stlouisfed.org/series/SP500)、[NASDAQ Composite](https://fred.stlouisfed.org/series/NASDAQCOM) | FRED 区分自用与其他用途，第三方指数另有版权声明。仅隔离个人核验，保留原版说明及来源，不将指数数据、矩阵或再现内容装入公开材料 | S&P 有明确事先书面许可要求，NASDAQ 标有预批准要求。无凭证不用于线上产品。原始报价不公开 |
| [美联储理事会网站声明](https://www.federalreserve.gov/disclaimer.htm) 与 [H.10 周报](https://www.federalreserve.gov/releases/H10/) | 除另行标识外，理事会自产信息可引用和复制，须注意例外及来源。保留英文来源署名。由 FRED 取得的 [人民币](https://fred.stlouisfed.org/series/DEXCHUS) 与 [港币](https://fred.stlouisfed.org/series/DEXHKUS) 两腿另保留 FRED 出处 | 理事会原始周表可作为标明来源的周度参考候选，精确首发不明。产品未验收周度说明，当前展示权限关，绝不作为盘中定价腿 |
| [证监会 2020Q2](https://www.csrc.gov.cn/csrc/c100103/c1451994/content.shtml) 与 [2020Q3](https://www.csrc.gov.cn/csrc/c100103/c1447171/content.shtml) 行业表 | 按公告日作事后行业映射与缺失统计。保留来源与核验页 | 不向站点发布整表，不供预测、训练或交易资格判断 |

## 放行前提

受控来源应保留原始许可证明，由审批角色核对来源、具体证券与口径、用途、地区、留存、期限、当前和延时显示、衍生结果以及撤销机制。运行程序只接收外部批准的系列摘要、原始许可文件摘要和权限字段，不能自行签发权限。允许内部使用但没有衍生展示许可时，不向前台或其模型流水线投递正式结果。

同一输入的原始行情、历史矩阵、模型输出和对外图表分别核对传播范围。用户可以引用本地方法、程序、可公开的来源链接及经批准的汇总事实。引用不等同于发布原始素材和复原数据。

## 国证月报的额外限制

[2020 年](https://www.cnindex.com.cn/zh_information/market_information/2020/index_1.html?act_menu=2)和[2024 年](https://www.cnindex.com.cn/zh_information/market_information/2024y/?act_menu=2)的创业板指数运行月报列入独立事后核查。仅在研究目录中保存两份表内已有的部分权重和原有行业口径。未核得商业使用或公开再分发的专门授权。不得向对外服务投递原表、证券清单或本地派生表，也不得用本轮取得数据的时点替代上游的历史发布时间。
