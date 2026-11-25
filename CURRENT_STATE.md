# CURRENT_STATE.md

Последнее обновление: 2026-11-24

---

# 1. Статус проекта

Статус: учебное Raft KV-хранилище с внешним HTTP API, dashboard backend/frontend
и runtime отдельных узлов реализовано и покрыто тестами; production-grade
deployment пока не реализован.

## Реализовано

- C++20, CMake, GoogleTest и CTest.
- Состояния `Follower`, `Candidate`, `Leader`, term transitions и election timer.
- `RequestVote`, подсчёт majority и автоматический deterministic scheduler через
  `RaftCluster::tick()`.
- POSIX TCP transport с timeout, connection handling и бинарным framing.
- Heartbeat и `AppendEntries` с entries через TCP.
- In-memory Raft log, `prev_log_index`, `prev_log_term`, conflict resolution.
- `commitIndex`, `nextIndex`, `matchIndex`, majority commit и `lastApplied`.
- `StateMachine` и `KeyValueStateMachine` для `Put`, `Delete`, `CompareAndSet`.
- Синхронный `KvService` для leader-only `PUT`, `GET`, `DELETE`, CAS и transactions.
- ReadIndex-подобный linearizable `GET`: leader подтверждает актуальность через
  majority heartbeat.
- CAS как отдельная committed Raft command.
- Оптимистические multi-key transactions с atomic commit и conflict detection.
- In-process `Client` с node list, leader hint, bounded retry, timeout и backoff.
- Бинарный `RaftPersistence`: term, votedFor, commitIndex и log; atomic temporary
  file save, load, corrupted-data validation и replay committed entries.
- Исполняемый `raft_node`: CLI с `node_id`, bind endpoint, peer endpoints и
  persistence path; scheduler election/heartbeat/replication; graceful shutdown
  по `SIGINT`/`SIGTERM`.
- Скрипт `scripts/run_three_nodes.sh` запускает три отдельных процесса на
  loopback-портах `5001-5003`, ждёт election и печатает переходы ролей.
- Скрипт `scripts/run_five_nodes_failure_demo.sh` запускает пять процессов,
  проверяет leader failure, потерю quorum и восстановление процессов.
- Скрипт `scripts/run_five_nodes_catchup_demo.sh` останавливает follower до
  новых записей, затем проверяет rejoin и catch-up log/commit/apply после
  перезапуска.
- TCP transport теперь закрывает временные sockets через RAII и безопасно
  откатывает состояние при ошибке `start()`.
- Persistence отклоняет snapshots с непоследовательными log indexes,
  недопустимым `commitIndex` и log term выше `currentTerm`.
- Transaction `READ` сохраняет первое прочитанное значение для последующей
  optimistic conflict detection.
- Опциональный внешний `HttpServer`: `/health`, `/status`, `GET/PUT/DELETE
  /kv/<key>` и `POST /kv/<key>/cas`; runtime включает его через
  `--http-bind host:port`.
- HTTP server обслуживает client connections в отдельных потоках и поддерживает
  потоковые SSE-ответы без блокировки обычных endpoints.
- Внешний `HttpClient` умеет HTTP PUT/GET/DELETE/CAS, список узлов, leader hint,
  ограниченные retry и backoff.
- Stateless HTTP transaction commit принимает полный read-set/write-set через
  `POST /transactions/commit`.
- `dashboard_backend` агрегирует `/status` узлов и отдаёт `/api/cluster` с
  leader ID, node health и полными node status payloads.
- `dashboard_backend` отдаёт `/api/metrics` с request/error counters и latency,
  а `/api/events` передаёт SSE snapshot events с cluster state и metrics.
- React + TypeScript dashboard использует `EventSource`, показывает cluster
  state, node telemetry, replication progress и metrics; при разрыве SSE
  браузер выполняет автоматическое переподключение.
- Добавлены multi-stage `Dockerfile` для C++ runtime и `dashboard/Dockerfile`
  для React frontend.
- Добавлен `docker-compose.yml` для пяти Raft-узлов, dashboard backend и
  frontend; snapshots хранятся в отдельных Docker volumes.
- Raft transport и dashboard backend умеют разрешать DNS-имена Compose-сервисов.

## Тесты

- CTest обнаруживает и успешно запускает 78 unit- и cluster-тестов.
- Проверены election, heartbeat, log replication, commit, KV apply, CAS,
  transactions, client discovery/retry и persistence/restart.
- Runtime smoke-тест запускает отдельный процесс на loopback, проверяет bind и
  создание snapshot при остановке.
- Процессный 3-node smoke-тест проверяет реальный TCP election: в проверенном
  запуске узел 3 стал лидером в term 2.
- Процессный 5-node сценарий проверяет замену остановленного лидера, отсутствие
  нового завершённого election без quorum и обнаружение лидера после recovery.
- Процессный catch-up сценарий проверяет восстановление отставшего узла до
  `log=3`, `commit=3`, `applied=3` после его rejoin.
- 3-node HTTP smoke-тест проверяет health, status, leader-only PUT, GET и DELETE
  через реальные TCP HTTP-запросы, CAS, rejection записи на follower и HTTP
  leader failover с сохранением значения.
- HTTP client unit-тесты проверяют retry после недоступного узла, leader hint и
  non-retryable CAS conflict.
- HTTP transaction smoke-тест проверяет stateless commit и последующее чтение
  через KV API.
- Финальный аудит после stateless transaction changes: 78 CTest-тестов и все
  3/5-node runtime smoke-сценарии проходят.
- Dashboard backend smoke-тест проверяет запуск отдельного процесса backend и
  агрегацию состояния трёх runtime-узлов.
- Dashboard smoke-тест проверяет `/api/metrics` и получение SSE `snapshot`
  event через `/api/events`.
- Compose smoke-тест проверяет сборку образов, запуск пяти узлов, healthcheck
  узлов, dashboard backend, frontend и `/api/cluster`.
- Docker Engine используется через context `default`; Compose окружение успешно
  запускалось после переключения с недоступного `desktop-linux` context.
- `git diff --check` проходит.

## Ограничения

- HTTP API, внешний `HttpClient` и transaction endpoints первого подэтапа
  реализованы; полноценный HTTP leader redirect пока не добавлен.
- Transaction operation list хранится на клиенте до commit и может быть повторно
  отправлена новому лидеру; request-id deduplication пока отсутствует.
- Cluster harness и process demos проверены на 3- и 5-узловых сценариях.
- Catch-up проверен для последовательности committed `Put` entries; reconciliation
  конфликтующих persisted suffixes и полноценный внешний client workflow ещё не
  оформлены.
- 5-node demo пока не проверяет клиентские `PUT`/`GET` через HTTP; 3-node HTTP
  failover и CAS проверены отдельно.
- Persistence является учебным snapshot, а не WAL: fsync policy и compaction
  отсутствуют.
- In-process `ClientOptions::timeout` ограничивает время между попытками, но не
  может прервать уже выполняющийся синхронный `KvService`/TCP-вызов.
- Concurrent client stress tests, network partition tests и performance tests
  ещё не закрыты.
- Dashboard backend и React + TypeScript frontend реализованы.
- Frontend показывает cluster health, leader, term, commit index, node roles,
  log replication progress, connection state и request/error metrics.
- Frontend получает cluster state и metrics через SSE snapshot events каждые
  2 секунды; SSE reconnect выполняется браузером автоматически.
- Compose-конфигурация и `scripts/run_docker_compose_demo.sh` добавлены.
- Полный Compose smoke-тест выполнен после переключения Docker CLI на context
  `default`: образы собраны, пять узлов прошли healthcheck, dashboard backend и
  frontend запустились, `/api/cluster` ответил успешно.
- Пользовательские подписи dashboard переведены на русский язык; технические
  поля Raft и API-идентификаторы сохранены без изменений.
- Вручную проверен Compose-сценарий: лидер `node5` принял `PUT`, запись получила
  commit и была применена на followers; после остановки лидера `node4` был избран
  новым лидером.

---

# 2. Следующая сессия

1. Добавить network partition/delay и concurrent client tests.
2. Оформить README, теоретическую и проектную части курсовой.

---

# 3. Архитектурные границы

```text
Client / HTTP API
        ↓
KvService / Transaction
        ↓
RaftNode + Raft log + Commit
        ↓
StateMachine
        ↓
KV Storage
```

Внутренний TCP transport используется для Raft RPC и не содержит бизнес-логики
KV или dashboard.
