# CURRENT_STATE.md

Последнее обновление: 2026-11-27, завершение сессии: P2 hardening и материалы защиты

## Статус

Учебное отказоустойчивое распределённое Key-Value-хранилище на C++20 с Raft
реализовано в основном учебном scope. Последующий аудит закрыл F01–F06, retry
предыдущего term, P1.1–P1.4 и P2 hardening в bounded scope; основные
regression-проверки проходят.
Production certification не заявляется: TLS/authentication, WAL/compaction,
power-loss VM matrix и длительный production-scale history soak находятся за
пределами учебного scope.

## Реализовано

- Leader election, term transitions, heartbeat и failover.
- AppendEntries, log reconciliation, majority commit и apply в KV State Machine.
- Current-term Noop barrier и leader-only read barrier для stale-read защиты.
- PUT, GET, DELETE и атомарный CAS.
- Multi-key transaction commit с optimistic conflict detection и полным read-set.
- Request identity, deduplication и bounded retry после потери ответа/failover.
- POSIX TCP Raft transport с validation, frame limits, byte-aware batching,
  bounded workers и shutdown lifecycle.
- HTTP API/client с strict framing, body/response limits и общим retry deadline.
- HTTP service-path выполняет исходящие Raft RPC вне runtime `node_mutex`; ответы
  применяются под mutex после проверки актуального состояния.
- Write/CAS/transaction responses проверяют совпадение committed entry с исходной
  командой, term и apply result; добавлен regression подмены entry.
- Общий строгий JSON parser используется server, HttpClient и dashboard; success
  response с trailing garbage отклоняется.
- HTTP leader hint строится из node snapshot, прочитанного под `node_mutex`.
- `HttpClient` защищает общий leader hint и генератор request identity для
  конкурентного использования одного объекта.
- Snapshot persistence: checksum, atomic replace, fsync файла/директории и
  lifetime exclusive ownership lock.
- Различие missing/empty через `expected_present` для transaction/CAS semantics.
- HTTP transaction `present` сериализуется как JSON boolean; добавлены проверки
  control characters, request identity read-set и terminal persistence failure.
- Admission ограничивает число transaction items до append; committed current-term
  read barrier не запускает повторную полную репликацию.
- TCP RPC, HTTP client и HTTP request parsing используют absolute request
  deadlines; retry backoff ограничен общим operation deadline.
- HTTP client percent-encode-ит ключи; `/ready` подтверждает readiness через
  leader majority probe, а dashboard различает reachability и Raft readiness.
- Dashboard backend/frontend, SSE и Docker Compose для пяти узлов.
- Dashboard status проходит через типизированный DTO parser; readiness
  проверяется только у выбранного лидера, а node lag считается относительно
  `leader.last_log_index`.
- Process demos для election, failover, catch-up, partition, transaction и
  request identity.
- Диагностическая `applied_entries` history ограничена bounded retention;
  deduplication results намеренно сохраняются полностью до появления compaction.

## Проверки

- Debug build: passed.
- Полный CTest текущей сборки: **140/140 passed**.
- TSAN CTest через `setarch $(uname -m) -R`: **140/140 passed** без sanitizer
  reports.
- Обычный five-process release gate: passed, seed `20261126`.
- Release soak: три последовательных five-process gate проходят с seeds
  `20261127`, `20261128`, `20261129`.
- Extended bounded soak: ещё 10 последовательных gate проходят с seeds
  `20261201` ... `20261210`.
- Docker Compose smoke: пять узлов healthy, PUT/GET, leader failover, GET после
  failover и возврат остановленного узла до 5 healthy проходят.
- Frontend `npm run build`: passed.
- `docker compose config --quiet`: passed.
- `npm audit --package-lock-only --ignore-scripts`: 0 известных уязвимостей.
- `README.md` и `docs/DEFENSE_GUIDE.md` добавлены.
- Dashboard fixture, release gate, five-node catch-up и HTTP transaction demo
  после readiness API проходят.
- P1 regression tests: runtime mutex не удерживается во время заблокированного
  Raft RPC; один `HttpClient` безопасен для concurrent writes.
- Retry уже существующей записи предыдущего term перед репликацией проходит
  current-term barrier; запись коммитится только после подтверждения quorum.
- Debug-проверка после P2 hardening: CTest **140/140**.
- P1-проверка: Debug CTest **140/140**, TSAN CTest **140/140**, release gate
  seed `20261128`, frontend build, npm audit и Compose config проходят.
- P2 hardening: полная JSON number grammar, case-insensitive и duplicate-safe
  response `Content-Length`, исправленный repeat runtime audit script.
- Повторный release gate после hardening: seeds `20261129` и `20261130`, passed.
- Исправленный `tests/audit/repeat_runtime_audit.py` выполнен; malformed HTTP,
  Unicode, resource bounds, duplicate snapshot ownership и forged RPC проверены.
- Материалы защиты: `заметки.txt`, `docs/DEFENSE_GUIDE.md` и
  `docs/FINAL_DEFENSE_CHECKLIST.md`.
- Финальный чеклист защиты: `docs/FINAL_DEFENSE_CHECKLIST.md`.

TSAN ранее обнаружил race вокруг `HttpServer::listen_fd_`. Race исправлен через
atomic fd и порядок `running=false -> shutdown -> join accept thread -> close`;
последующий запуск race reports не дал.

## Ограничения

- WAL, log compaction и InstallSnapshot не реализованы.
- Старые несовместимые snapshot versions отклоняются через `PersistenceError`,
  автоматической migration нет.
- Нет TLS, mTLS, authentication, authorization и user audit log.
- Chunked HTTP, HTTP/2 и HTTP/3 не поддерживаются.
- Нет dynamic Raft membership/joint consensus и sharding.
- Power-loss VM testing и длительный production-scale history soak не выполнялись;
  bounded release soak выполнен многократно.
- Тесты bounded и не являются production security certification.
- Общий JSON parser принимает полную JSON number grammar, но DTO-поля индексов
  принимают только положительные unsigned integers.

Подробное объяснение отсутствующих функций: `LIMITATIONS_AND_MISSING_FEATURES.txt`.
Актуальный финальный аудит: `docs/FINAL_AUDIT_2026-11-26.md`.

## Следующая сессия

1. Перед защитой повторить Debug/Release `ctest`, frontend build и process
   release gate на целевой машине.
2. Прочитать `заметки.txt` и пройти демонстрационный сценарий из
   `docs/FINAL_DEFENSE_CHECKLIST.md`.
3. Проверить архив сдачи на отсутствие секретов, логов и build artifacts.
4. Опционально, при наличии VM, выполнить power-loss snapshot tests.

## Архитектурные границы

Client / HTTP API -> KvService / Transaction -> RaftNode / Log / Commit
-> StateMachine -> KV Storage.

TCP transport отделён от KV/Raft state logic, dashboard является слоем
наблюдения и не содержит реализации Raft.
