import { useEffect, useState } from "react";
import { createRoot } from "react-dom/client";
import "./styles.css";

type Role = "Follower" | "Candidate" | "Leader" | string;

type NodeStatus = {
  node_id: number;
  role: Role;
  term: number;
  commit_index: number;
  last_applied: number;
  last_log_index: number;
};

type ClusterNode = {
  node_id: number;
  healthy: boolean;
  status: NodeStatus | null;
};

type ClusterPayload = {
  leader_id: number | null;
  nodes: ClusterNode[];
  healthy_count: number;
  quorum: boolean;
  reachable_majority?: boolean;
  ready: boolean;
};

type MetricsPayload = {
  requests_total: number;
  errors_total: number;
  request_latency_us_avg: number;
  request_latency_us_max: number;
  node_polls_total: number;
  node_poll_failures: number;
  node_poll_latency_us_avg: number;
  node_poll_latency_us_max: number;
};
type ScenarioEvent = { id: number; type: string; severity: string; message: string; timestamp: string };
type VerificationResult = { operation: string; key: string; expected_value: string; actual_value: string; http_status: number; duration_ms: number; request_id: string; expected_outcome: string; actual_outcome: string; result: string; error: string };
type ScenarioPayload = { scenario: string; phase: string; error: string; affected: number[]; verification: VerificationResult[]; cluster: ClusterPayload; };
type OperationPayload = { accepted: boolean; operation?: string; key?: string; value?: string; http_status?: number; result?: string; request_id?: string; before?: ClusterPayload; after?: ClusterPayload; error?: string };

const apiBase = import.meta.env.VITE_API_BASE_URL ?? "";
function App() {
  const [cluster, setCluster] = useState<ClusterPayload | null>(null);
  const [metrics, setMetrics] = useState<MetricsPayload | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [updatedAt, setUpdatedAt] = useState<Date | null>(null);
  const [scenario, setScenario] = useState<ScenarioPayload | null>(null);
  const [scenarioEvents, setScenarioEvents] = useState<ScenarioEvent[]>([]);
  const [selectedScenario, setSelectedScenario] = useState("kill-leader");
  const [selectedFollower, setSelectedFollower] = useState<number | null>(null);
  const [quorumNodes, setQuorumNodes] = useState<number[]>([]);
  const [majorityNodes, setMajorityNodes] = useState<number[]>([]);
  const [scenarioError, setScenarioError] = useState<string | null>(null);
  const [activeTab, setActiveTab] = useState<"cluster" | "scenario">("cluster");

  useEffect(() => {
    let active = true;
    const source = new EventSource(`${apiBase}/api/events`);
    source.addEventListener("snapshot", (event) => {
      try {
        const next = JSON.parse((event as MessageEvent).data) as { cluster: ClusterPayload; metrics: MetricsPayload };
        if (!active) return;
        setCluster(next.cluster);
        setMetrics(next.metrics);
        setError(null);
        setUpdatedAt(new Date());
      } catch {
        if (active) setError("Dashboard backend sent an invalid event");
      }
    });
    source.onerror = () => {
      if (active) setError("Unable to reach dashboard event stream");
    };
    return () => {
      active = false;
      source.close();
    };
  }, []);

  useEffect(() => {
    let active = true;
    const refresh = async () => {
      try {
        const [status, events] = await Promise.all([
          fetch(`${apiBase}/api/scenarios/status`),
          fetch(`${apiBase}/api/scenarios/events`),
        ]);
        if (!active) return;
        if (status.ok) setScenario(await status.json());
        if (events.ok) setScenarioEvents(await events.json());
      } catch { if (active) setScenarioError("Scenario Lab backend unavailable"); }
    };
    refresh();
    const timer = window.setInterval(refresh, 1000);
    return () => { active = false; window.clearInterval(timer); };
  }, []);

  const nodes = cluster?.nodes ?? [];
  const healthy = cluster?.healthy_count ?? nodes.filter((node) => node.healthy).length;
  const maxTerm = Math.max(0, ...nodes.map((node) => node.status?.term ?? 0));
  const committed = Math.max(0, ...nodes.map((node) => node.status?.commit_index ?? 0));
  const leaderLogIndex = nodes.find((node) => node.node_id === cluster?.leader_id)?.status?.last_log_index ?? 0;
  const partitionActive = scenario?.scenario === "network-partition" && scenario.phase !== "Idle" && scenario.phase !== "Restored";

  return (
    <main className="shell">
      <header className="topbar">
        <div className="brand"><span className="brand-mark">R</span><span>RAFTWATCH</span></div>
         <div className="live-status"><span className={`pulse ${error ? "offline" : ""}`} />{error ? "ПЕРЕПОДКЛЮЧЕНИЕ" : "SSE: ОНЛАЙН"}</div>
      </header>

      <section className="hero">
        <div>
           <p className="eyebrow">Наблюдение за KV-кластером / 01</p>
           <h1>Центр управления кластером</h1>
           <p className="subtitle">Консенсус, репликация и состояние узлов в одном месте.</p>
        </div>
        <div className="refresh-note">
           <span>ПОТОК СОБЫТИЙ</span><strong>2 СЕК</strong>
           <small>{updatedAt ? `Обновлено ${updatedAt.toLocaleTimeString()}` : "Ожидание первого события"}</small>
        </div>
      </section>

       {error && <div className="alert"><strong>Соединение потеряно.</strong> {error}<span>Повторное подключение выполняется автоматически.</span></div>}
      {partitionActive && <div className="network-notice"><strong>Network Partition активен</strong><span>Показатель {healthy}/{nodes.length || "-"} означает доступность HTTP через management network. Это не подтверждение Raft quorum: транспорт Raft разделён между группами.</span></div>}

      <nav className="dashboard-tabs" aria-label="Dashboard sections">
        <button className={activeTab === "cluster" ? "active" : ""} onClick={() => setActiveTab("cluster")}>Cluster Overview</button>
        <button className={activeTab === "scenario" ? "active" : ""} onClick={() => setActiveTab("scenario")}>Scenario Lab</button>
      </nav>

      {activeTab === "cluster" && <>
       <section className="summary-grid">
         <Metric label="HTTP-доступность" value={`${healthy}/${nodes.length || "-"}`} detail="Узлы отвечают через management network" accent="mint" />
          <Metric label="Текущий лидер" value={cluster?.leader_id == null ? "--" : `УЗЕЛ ${cluster.leader_id}`} detail={cluster?.ready ? "Readiness лидера подтверждена" : "Readiness лидера не подтверждена"} accent="amber" />
        <Metric label="Максимальный term" value={String(maxTerm)} detail="Среди доступных узлов" accent="blue" />
        <Metric label="Индекс commit" value={String(committed)} detail="Последняя подтверждённая запись" accent="pink" />
      </section>

      <section className="section-heading metrics-heading"><div><p className="eyebrow">Наблюдаемость</p><h2>Метрики запросов</h2></div><span className="node-count">ПРОЦЕСС BACKEND</span></section>
      <section className="metrics-grid">
        <Metric label="Запросы" value={formatMetric(metrics?.requests_total)} detail="HTTP-запросы dashboard" accent="mint" />
        <Metric label="Ошибки" value={formatMetric(metrics?.errors_total)} detail="HTTP-статусы 400+" accent="pink" />
        <Metric label="Средняя задержка" value={formatLatency(metrics?.request_latency_us_avg)} detail="Обработка запроса" accent="blue" />
        <Metric label="Ошибки опроса узлов" value={formatMetric(metrics?.node_poll_failures)} detail={`${formatMetric(metrics?.node_polls_total)} опросов всего`} accent="amber" />
      </section>

      <section className="section-heading"><div><p className="eyebrow">Топология</p><h2>Состояние узлов</h2></div><span className="node-count">УЗЛОВ: {nodes.length}</span></section>
      <section className="node-grid">
        {nodes.length === 0 ? <div className="empty">Данные об узлах пока не получены.</div> : nodes.map((node) => <NodeCard key={node.node_id} node={node} isLeader={cluster?.leader_id === node.node_id} leaderLogIndex={leaderLogIndex} />)}
      </section>
      </>}
       {activeTab === "scenario" && <ScenarioLab cluster={cluster} scenario={scenario} events={scenarioEvents}
        selectedScenario={selectedScenario} setSelectedScenario={setSelectedScenario}
        selectedFollower={selectedFollower} setSelectedFollower={setSelectedFollower}
        quorumNodes={quorumNodes} setQuorumNodes={setQuorumNodes}
        majorityNodes={majorityNodes} setMajorityNodes={setMajorityNodes}
        error={scenarioError} setError={setScenarioError} />}
      <footer><span>RAFT KV-ХРАНИЛИЩЕ</span><span>Слой мониторинга · только чтение</span></footer>
    </main>
  );
}

function ScenarioLab({ cluster, scenario, events, selectedScenario, setSelectedScenario,
  selectedFollower, setSelectedFollower, quorumNodes, setQuorumNodes, majorityNodes,
  setMajorityNodes, error, setError }: { cluster: ClusterPayload | null; scenario: ScenarioPayload | null;
  events: ScenarioEvent[]; selectedScenario: string; setSelectedScenario: (v: string) => void;
  selectedFollower: number | null; setSelectedFollower: (v: number | null) => void;
  quorumNodes: number[]; setQuorumNodes: (v: number[]) => void; majorityNodes: number[];
  setMajorityNodes: (v: number[]) => void; error: string | null; setError: (v: string | null) => void }) {
  const [confirmOpen, setConfirmOpen] = useState(false);
  const [operation, setOperation] = useState("put");
  const [operationKey, setOperationKey] = useState("demo/key");
  const [operationValue, setOperationValue] = useState("value-1");
  const [transactionTypeA, setTransactionTypeA] = useState("put");
  const [transactionExpectedA, setTransactionExpectedA] = useState("");
  const [transactionPresentA, setTransactionPresentA] = useState(false);
  const [transactionKeyB, setTransactionKeyB] = useState("demo/key-b");
  const [transactionValueB, setTransactionValueB] = useState("value-2");
  const [transactionTypeB, setTransactionTypeB] = useState("put");
  const [transactionExpectedB, setTransactionExpectedB] = useState("");
  const [transactionPresentB, setTransactionPresentB] = useState(false);
  const [expectedValue, setExpectedValue] = useState("");
  const [operationResult, setOperationResult] = useState<OperationPayload | null>(null);
  const active = scenario && !["Idle", "Completed", "Restored", "Failed"].includes(scenario.phase);
  const nodes = cluster?.nodes ?? [];
  const followers = nodes.filter((node) => node.status?.role === "Follower" && node.healthy);
  const toggle = (list: number[], id: number, setter: (v: number[]) => void, limit: number) =>
    setter(list.includes(id) ? list.filter((value) => value !== id) : list.length < limit ? [...list, id] : list);
  const submitStart = async () => {
    setConfirmOpen(false);
    setError(null);
    const body = selectedScenario === "stop-follower" ? JSON.stringify({ node: selectedFollower })
      : selectedScenario === "lose-quorum" ? JSON.stringify({ nodes: quorumNodes })
      : selectedScenario === "network-partition" ? JSON.stringify({ majority: majorityNodes }) : "{}";
    if (selectedScenario === "stop-follower" && selectedFollower == null) return setError("Выберите Follower");
    if (selectedScenario === "lose-quorum" && quorumNodes.length !== 3) return setError("Выберите ровно три узла");
    if (selectedScenario === "network-partition" && majorityNodes.length !== 3) return setError("Выберите Majority из трёх узлов");
    const response = await fetch(`${apiBase}/api/scenarios/${selectedScenario}/start`, { method: "POST", headers: { "Content-Type": "application/json" }, body });
    if (!response.ok) setError((await response.json()).error ?? "Scenario rejected");
  };
  const start = () => {
    if (selectedScenario === "stop-follower" && selectedFollower == null) return setError("Выберите Follower");
    if (selectedScenario === "lose-quorum" && quorumNodes.length !== 3) return setError("Выберите ровно три узла");
    if (selectedScenario === "network-partition" && majorityNodes.length !== 3) return setError("Выберите Majority из трёх узлов");
    setConfirmOpen(true);
  };
  const restore = async () => { const response = await fetch(`${apiBase}/api/scenarios/restore`, { method: "POST" }); if (!response.ok) setError("Restore rejected"); };
  const executeOperation = async () => {
    setError(null); setOperationResult(null);
    const payload = operation === "transaction"
      ? { operation, type_a: transactionTypeA, key_a: operationKey, value_a: operationValue,
          expected_a: transactionExpectedA, present_a: transactionPresentA,
          type_b: transactionTypeB, key_b: transactionKeyB, value_b: transactionValueB,
          expected_b: transactionExpectedB, present_b: transactionPresentB }
      : { operation, key: operationKey, value: operationValue, expected: expectedValue, present: true };
    try {
      const response = await fetch(`${apiBase}/api/scenarios/operations`, { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(payload) });
      const result = await response.json() as OperationPayload;
      setOperationResult(result);
      if (!response.ok) setError(result.error ?? "Operation rejected");
    } catch { setError("Scenario Lab backend unavailable"); }
  };
   const partition = scenario?.scenario === "network-partition" && scenario.phase !== "Restored";
   const minority = partition ? (scenario?.affected ?? []) : [];
   const majority = partition ? nodes.map((node) => node.node_id).filter((id) => !minority.includes(id)) : [];
   const majorityCheck = scenario?.verification.find((item) => item.expected_outcome === "committed");
   const minorityCheck = scenario?.verification.find((item) => item.expected_outcome === "no_committed_write");
   return <section className="scenario-lab">
    <div className="section-heading"><div><p className="eyebrow">Fault injection / 02</p><h2>Scenario Lab</h2></div><span className="node-count">REAL DOCKER CLUSTER</span></div>
    <div className="scenario-banner"><div><strong>{scenario?.phase ?? "Idle"}</strong><span>{active ? `Выполняется: ${scenario?.scenario}` : "Сценарий не выполняется"}</span></div><button className="restore-button" disabled={!scenario || ["Idle", "Restored", "Restoring"].includes(scenario.phase)} onClick={restore}>Restore Cluster</button></div>
    {error && <div className="alert"><strong>Scenario Lab:</strong> {error}</div>}
    <div className="scenario-grid">{[
      ["kill-leader", "Kill the Leader", "Остановить текущего лидера и наблюдать реальные выборы."],
      ["stop-follower", "Stop / Restart Follower", "Остановить одного follower, сохранив majority."],
      ["lose-quorum", "Lose Quorum", "Оставить два узла и проверить отсутствие commit."],
      ["network-partition", "Network Partition", "Разделить Raft transport на группы 3/2."],
    ].map(([id, title, description]) => <button key={id} className={`scenario-card ${selectedScenario === id ? "selected" : ""}`} disabled={!!active} onClick={() => setSelectedScenario(id)}><span>{title}</span><small>{description}</small></button>)}</div>
    <div className="scenario-controls"><p className="eyebrow">Configuration</p><strong>{selectedScenario.replaceAll("-", " ")}</strong>
      {selectedScenario === "stop-follower" && <select value={selectedFollower ?? ""} onChange={(event) => setSelectedFollower(event.target.value ? Number(event.target.value) : null)}><option value="">Выберите Follower</option>{followers.map((node) => <option key={node.node_id} value={node.node_id}>Node {node.node_id} · term {node.status?.term}</option>)}</select>}
      {(selectedScenario === "lose-quorum" || selectedScenario === "network-partition") && <div className="node-picker">{nodes.map((node) => { const list = selectedScenario === "lose-quorum" ? quorumNodes : majorityNodes; const setter = selectedScenario === "lose-quorum" ? setQuorumNodes : setMajorityNodes; return <label key={node.node_id}><input type="checkbox" checked={list.includes(node.node_id)} onChange={() => toggle(list, node.node_id, setter, 3)} /> Node {node.node_id}</label>; })}</div>}
       <p className="scenario-warning">Действие изменяет реальные Docker-контейнеры и временно может сделать KV недоступным.</p><button className="start-button" disabled={!!active || !cluster?.quorum} onClick={start}>Start Scenario</button>
    </div>
    {partition && <div className="partition-panel"><p className="eyebrow">Raft transport topology</p><div className="partition-groups"><div><strong>Majority</strong><span>Node {majority.join(", Node ") || "-"}</span><small>{majorityCheck ? `PUT: ${majorityCheck.result}` : "Ожидание проверки записи"}</small></div><div><strong>Minority</strong><span>Node {minority.join(", Node ") || "-"}</span><small>{minorityCheck ? `PUT: ${minorityCheck.result}` : "Ожидание отказа записи"}</small></div></div><p className="partition-note">HTTP polling остаётся доступным для обеих групп. Реальное сохранение данных подтверждается только проверкой majority PUT/GET и отказом minority PUT.</p></div>}
     <div className="operation-panel"><p className="eyebrow">KV Operations / Commit Path</p><div className="operation-form"><select value={operation} onChange={(event) => setOperation(event.target.value)}><option value="put">PUT</option><option value="get">GET</option><option value="delete">DELETE</option><option value="cas">CAS</option><option value="transaction">Transaction</option></select>{operation === "transaction" ? <div className="transaction-editor"><TransactionOperation label="A" type={transactionTypeA} setType={setTransactionTypeA} keyValue={operationKey} setKey={setOperationKey} value={operationValue} setValue={setOperationValue} expected={transactionExpectedA} setExpected={setTransactionExpectedA} present={transactionPresentA} setPresent={setTransactionPresentA} /><TransactionOperation label="B" type={transactionTypeB} setType={setTransactionTypeB} keyValue={transactionKeyB} setKey={setTransactionKeyB} value={transactionValueB} setValue={setTransactionValueB} expected={transactionExpectedB} setExpected={setTransactionExpectedB} present={transactionPresentB} setPresent={setTransactionPresentB} /></div> : <>{(operation === "put" || operation === "get" || operation === "delete" || operation === "cas") && <input value={operationKey} onChange={(event) => setOperationKey(event.target.value)} placeholder="key" />}{(operation === "put" || operation === "cas") && <input value={operationValue} onChange={(event) => setOperationValue(event.target.value)} placeholder="new value" />}{operation === "cas" && <input value={expectedValue} onChange={(event) => setExpectedValue(event.target.value)} placeholder="expected value" />}</>}<button className="start-button" onClick={executeOperation}>Execute</button></div><p className="operation-note">Операция выполняется через текущего лидера. Before/after snapshots показывают term, log index, commit index и last applied.</p>{operationResult && <div className="operation-result"><div className="operation-status"><strong className={operationResult.result === "Passed" ? "passed" : "failed"}>{operationResult.result}</strong><span>HTTP {operationResult.http_status ?? "-"}</span></div><code className="request-id">{operationResult.request_id}</code>{operation === "get" && operationResult.result === "Passed" && <div className="read-value"><span>Value for <b>{operationResult.key}</b></span><strong>{operationResult.value}</strong></div>}<div className="operation-snapshots"><Snapshot label="Before" value={operationResult.before} /><Snapshot label="After" value={operationResult.after} /></div></div>}</div>
    {scenario && scenario.verification.length > 0 && <div className="verification-panel"><p className="eyebrow">Verification Results</p>{scenario.verification.slice().reverse().map((item, index) => <div className="verification-row" key={`${item.request_id}-${index}`}><strong>{item.operation}</strong><span className={item.result === "Passed" ? "passed" : "failed"}>{item.result}</span><small>HTTP {item.http_status || "-"} · {item.duration_ms} ms · {item.actual_outcome || "no response"}</small><code>{item.request_id}</code></div>)}</div>}
    <div className="timeline"><p className="eyebrow">Timeline</p>{events.length === 0 ? <span className="empty">Событий пока нет.</span> : events.slice().reverse().map((event) => <div className="timeline-row" key={event.id}><time>{new Date(event.timestamp).toLocaleTimeString()}</time><strong>{event.type}</strong><span>{event.message}</span></div>)}</div>
    {confirmOpen && <div className="modal-backdrop" role="presentation"><div className="confirm-modal" role="dialog" aria-modal="true"><p className="eyebrow">Confirm destructive action</p><h3>{selectedScenario.replaceAll("-", " ")}</h3><p>{confirmationText(selectedScenario, selectedFollower, quorumNodes, majorityNodes)}</p><div className="modal-actions"><button className="cancel-button" onClick={() => setConfirmOpen(false)}>Cancel</button><button className="start-button" onClick={submitStart}>Confirm</button></div></div></div>}
  </section>;
}

function Snapshot({ label, value }: { label: string; value?: ClusterPayload }) {
  const leader = value?.nodes.find((node) => node.node_id === value.leader_id)?.status;
  return <div><strong>{label}</strong><span>Leader: {value?.leader_id ?? "-"} · Term: {leader?.term ?? "-"}</span><span>Log: {leader?.last_log_index ?? "-"} · Commit: {leader?.commit_index ?? "-"} · Applied: {leader?.last_applied ?? "-"}</span></div>;
}

function TransactionOperation({ label, type, setType, keyValue, setKey, value, setValue,
  expected, setExpected, present, setPresent }: { label: string; type: string;
  setType: (v: string) => void; keyValue: string; setKey: (v: string) => void;
  value: string; setValue: (v: string) => void; expected: string;
  setExpected: (v: string) => void; present: boolean; setPresent: (v: boolean) => void }) {
  return <div className="transaction-operation">
    <strong>Operation {label}</strong>
    <select value={type} onChange={(event) => setType(event.target.value)}>
      <option value="put">PUT</option>
      <option value="delete">DELETE</option>
    </select>
    <input value={keyValue} onChange={(event) => setKey(event.target.value)} placeholder={`key ${label}`} />
    {type === "put" && <input value={value} onChange={(event) => setValue(event.target.value)} placeholder={`new value ${label}`} />}
    <input value={expected} onChange={(event) => setExpected(event.target.value)} placeholder={`expected value ${label}`} disabled={!present} />
    <label><input type="checkbox" checked={present} onChange={(event) => setPresent(event.target.checked)} /> key exists</label>
  </div>;
}

function confirmationText(scenario: string, follower: number | null, quorum: number[], majority: number[]): string {
  if (scenario === "kill-leader") return "Текущий Leader будет остановлен. Остальные узлы должны провести настоящие выборы нового Leader.";
  if (scenario === "stop-follower") return `Follower node-${follower ?? "?"} будет остановлен. Останутся четыре узла и majority 3 из 5.`;
  if (scenario === "lose-quorum") return `Будут остановлены node-${quorum.join(", node-")}. Останутся два узла; для кластера из пяти majority равен трём.`;
  return `Raft transport будет разделён: Majority node-${majority.join(", node-")} и Minority из оставшихся двух узлов. Management path останется доступным.`;
}

function Metric({ label, value, detail, accent }: { label: string; value: string; detail: string; accent: string }) {
  return <article className={`metric ${accent}`}><span className="metric-label">{label}</span><strong>{value}</strong><small>{detail}</small></article>;
}

function formatMetric(value: number | undefined): string { return value == null ? "--" : value.toLocaleString(); }
function formatLatency(value: number | undefined): string { return value == null ? "--" : value >= 1000 ? `${(value / 1000).toFixed(1)} ms` : `${value} us`; }

function NodeCard({ node, isLeader, leaderLogIndex }: { node: ClusterNode; isLeader: boolean; leaderLogIndex: number }) {
  const status = node.status;
  const role = status?.role ?? "Unavailable";
  const displayedRole = roleLabel(role);
  const lag = status ? Math.max(0, leaderLogIndex - status.last_log_index) : 0;
  const applyLag = status ? Math.max(0, status.commit_index - status.last_applied) : 0;
  return <article className={`node-card ${isLeader ? "leader" : ""} ${node.healthy ? "" : "unhealthy"}`}>
    <div className="card-top"><div className="node-name"><span className={`node-dot ${node.healthy ? "up" : "down"}`} />УЗЕЛ {node.node_id}</div>{isLeader && <span className="leader-tag">ЛИДЕР</span>}</div>
    <div className="role-row"><span className={`role role-${role.toLowerCase()}`}>{displayedRole}</span><span className="health-text">{node.healthy ? "На связи" : "Недоступен"}</span></div>
    {status ? <>
       <div className="telemetry"><DataPoint label="TERM" value={status.term} /><DataPoint label="COMMIT" value={status.commit_index} /><DataPoint label="APPLIED" value={status.last_applied} /><DataPoint label="ИНДЕКС LOG" value={status.last_log_index} /></div>
         <div className="replication"><div><span>Отставание от лидера</span><strong>{lag === 0 ? "Синхронизирован" : `Log lag: ${lag}`}</strong></div><div className="bar"><i style={{ width: `${leaderLogIndex ? Math.min(100, (status.last_log_index / leaderLogIndex) * 100) : 100}%` }} /></div><small>{applyLag ? `Apply lag: ${applyLag}` : "Apply синхронизирован"}</small></div>
     </> : <div className="unavailable-copy">Узел не вернул данные о состоянии.</div>}
  </article>;
}

function DataPoint({ label, value }: { label: string; value: number }) { return <div><span>{label}</span><strong>{value}</strong></div>; }

function roleLabel(role: string): string {
  switch (role) {
    case "Leader": return "Leader";
    case "Candidate": return "Candidate";
    case "Follower": return "Follower";
    default: return "Недоступен";
  }
}

createRoot(document.getElementById("root")!).render(<App />);
