import { FlaskConical, BookOpen } from "lucide-react";
import { createRoot } from "react-dom/client";
import { Brand, Research } from "../Research";
import { snapshot } from "../contract";
declare const __PAPER_CASES__: unknown;
const data = snapshot.parse(__PAPER_CASES__);
if (
  data.scope !== "paper" ||
  data.funds.length !== 12 ||
  !data.funds.every((f) => f.name.startsWith("模拟") && f.code.startsWith("94"))
)
  throw Error("请重新构建合成示例");
const items = [
  ["全部回答", 64511, 44111, 20372, 28],
  ["超过历史误差", 21018, 19123, 1873, 22],
  ["再扣除风格宽度", 2076, 1667, 390, 19],
  ["超过两倍误差", 12582, 12379, 182, 21],
] as const;
function Study() {
  return (
    <section id="evidence" className="evidence">
      <div className="row">
        <h2>
          <FlaskConical />
          历史检验
        </h2>
        <span className="badge">2021–2023 年 · 假设时钟回放</span>
      </div>
      <h3>额外扣除风格宽度，未能减少方向误判</h3>
      <p>
        研究从有报告目录的基金中，按报告题名选出 81 只 ETF 和 9 只 LOF
        作为境内股票指数基金的代理样本。727 个交易日共有 65,430 次观察，其中 919
        次资料不足。上方交互案例与这里的汇总结果相互独立。
      </p>
      <div className="experiment">
        <div>
          <span>只扣历史误差</span>
          <b>26.78%</b>
          <p>日均已核误判率</p>
        </div>
        <div>
          <span>再扣风格宽度</span>
          <b>28.15%</b>
          <p>日均已核误判率</p>
        </div>
        <div>
          <span>变化</span>
          <b>
            +1.37 <small>个百分点</small>
          </b>
          <p>两组各回答 51,175 次</p>
        </div>
      </div>
      <p>
        在每天、每个板块分别选取约八成合格样本，按日期等权比较。加入风格宽度后的方法在换入样本上多错
        703 次。这个结果没有支持原假说。
      </p>
      <h3>回答多少，也要和答对多少一起看</h3>
      <p>
        下表允许各规则自行决定是否回答。各组都从 64,511
        次合格观察出发，所选基金日不同，不能据此判定哪种规则更优。
      </p>
      <div className="experiments">
        {items.map(([name, answered, right, wrong, missing]) => (
          <div key={name} className="strategy">
            <div className="row">
              <b>{name}</b>
              <span>回答 {((answered / 64511) * 100).toFixed(2)}%</span>
            </div>
            <div className="fraction">
              <div style={{ width: (100 * answered) / 64511 + "%" }} />
            </div>
            <p>
              答 {answered.toLocaleString("zh-CN")} 次 · 已核{" "}
              {(right + wrong).toLocaleString("zh-CN")} 次 · 未核 {missing} 次
            </p>
            <p>
              已核样本中，{right.toLocaleString("zh-CN")} 次正确，
              {wrong.toLocaleString("zh-CN")} 次错误。
            </p>
          </div>
        ))}
      </div>
      <div className="source-prose">
        <p>
          折价和溢价要分开核对。例如在另一段 2024
          年的探索性回放中，按两倍误差规则回答折价 2,090 次，已核 2,072 次，错
          19 次，未核 18 次。回答溢价 1,684 次，已核 1,683 次，错 95 次，未核 1
          次。使用八个价格指数与境内股票指数代理样本。两边的误判情况不同，未据此调整阈值。
        </p>
      </div>
      <footer>
        <BookOpen />
        两倍误差规则来自查看这段历史后的探索。真实首次到达和修订时刻无法逐笔恢复，严格同步样本为
        0。上述结果无法换算为某一次判断的成功概率。
        <p>
          来源为《基于机器学习的 LOF 与 ETF
          隐含持仓风格估计与实时估值系统设计与实现》课题的历史情景检验，采用课题组汇总数字。
        </p>
      </footer>
    </section>
  );
}
function PaperPage() {
  return (
    <>
      <Brand />
      <div className="lab-label">
        仅供研究演示 · 无实时行情 · 不提供交易建议
      </div>
      <Research data={data} study={<Study />} />
    </>
  );
}
createRoot(document.getElementById("root")!).render(<PaperPage />);
