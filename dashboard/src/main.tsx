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

const apiBase = import.meta.env.VITE_API_BASE_URL ?? "";
function App() {
  const [cluster, setCluster] = useState<ClusterPayload | null>(null);
  const [metrics, setMetrics] = useState<MetricsPayload | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [updatedAt, setUpdatedAt] = useState<Date | null>(null);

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

  const nodes = cluster?.nodes ?? [];
  const healthy = cluster?.healthy_count ?? nodes.filter((node) => node.healthy).length;
  const maxTerm = Math.max(0, ...nodes.map((node) => node.status?.term ?? 0));
  const committed = Math.max(0, ...nodes.map((node) => node.status?.commit_index ?? 0));
  const leaderLogIndex = nodes.find((node) => node.node_id === cluster?.leader_id)?.status?.last_log_index ?? 0;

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

      <section className="summary-grid">
         <Metric label="Состояние кластера" value={`${healthy}/${nodes.length || "-"}`} detail={cluster?.quorum ? "Большинство доступно" : "Quorum отсутствует"} accent="mint" />
          <Metric label="Текущий лидер" value={cluster?.leader_id == null ? "--" : `УЗЕЛ ${cluster.leader_id}`} detail={cluster?.ready ? "Готовность подтверждена" : "Готовность не подтверждена monitoring API"} accent="amber" />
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
      <footer><span>RAFT KV-ХРАНИЛИЩЕ</span><span>Слой мониторинга · только чтение</span></footer>
    </main>
  );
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
