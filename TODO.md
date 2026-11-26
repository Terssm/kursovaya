# TODO.md

## Статус

Основные модули реализованы. F01–F06, retry незакоммиченной записи предыдущего
term, P1.1–P1.4 и P2 hardening закрыты в bounded учебном scope. Остались только
проверки перед защитой и опциональные production-oriented evidence.

## Следующие задачи

- [x] Закрыть основные замечания аудита: E2E Unicode, общий retry deadline/backoff,
  readiness endpoint и regression tests.
- [x] Написать `README.md`: сборка, запуск 5-node Compose, API и тесты.
- [x] Подготовить базовый сценарий объяснения Raft в `docs/DEFENSE_GUIDE.md`.
- [x] Подготовить демонстрации leader failover, partition, catch-up и retry.
- [ ] При необходимости перед защитой выполнить длительный process/history soak
  с сохранением trace; bounded soak уже выполнен.
- [x] Выполнить bounded release soak: три последовательных five-process gate
  после финальных изменений проходят.
- [x] Повторить bounded soak 10 раз после финальной release-сборки.
- [x] Выполнить Docker Compose smoke: 5 узлов, PUT/GET, failover и recovery.
- [ ] Опционально: при наличии VM выполнить power-loss snapshot tests.
- [x] Пересобрать TSAN unit/cluster в финальном аудите: предыдущая проверка
  137/137 passed; повтор в текущем окружении блокируется `unexpected memory
  mapping` во время GoogleTest discovery.
- [x] Разобрать process TSAN race/unlock diagnostics и защитить runtime reads.
- [x] Закрыть F02–F06: TCP deadlines, JSON/framing, retry/hint, committed
  read-set comparison и bounded dashboard polling.
- [x] Проверить process CAS/admission regressions в release probes.
- [x] Убрать удержание process `node_mutex` на время HTTP-path Raft RPC и добавить
  regression на продолжение runtime callback во время задержанного peer.
- [x] Защитить `HttpClient` leader hint и request identity при concurrent use.
- [x] Уточнить dashboard replication lag относительно log index лидера и
  проверять readiness только у выбранного лидера.
- [x] Закрыть retry незакоммиченной записи предыдущего term через current-term
  barrier и добавить regression в штатный CTest.
- [x] Заменить dashboard substring status validation на typed status DTO.
- [x] Ограничить диагностическую applied history; deduplication table оставить
  полной до реализации compaction, чтобы не нарушить retry semantics.
- [x] Убрать compiler warning noise из финальной сборки через явную warning
  policy; warnings не скрывают ошибки (`-Wall -Wextra -Wpedantic` сохранены).
- [x] Обновить финальные test counts и подготовить defense checklist.
- [x] Закрыть P1.1: проверять payload/term/apply result исходной committed entry
  перед подтверждением PUT/DELETE/CAS/transaction и retry.
- [x] Закрыть P1.2: отклонять trailing garbage в JSON success response клиента и
  добавить regression `HttpClient.RejectsTrailingGarbageAfterSuccessJson`.
- [x] Закрыть P1.3: формировать HTTP leader hint из mutex-protected node snapshot.
- [x] Закрыть P1.4: вынести строгий общий JSON parser в `src/serialization/` и
  подключить server, HttpClient и dashboard.
- [x] Закрыть P2: полная JSON number grammar и строгая обработка response
  `Content-Length` с case-insensitive именем и конфликтными duplicate values.
- [x] Исправить `tests/audit/repeat_runtime_audit.py` и повторно проверить его
  запуск после исправления module/function name collision.
- [x] Создать `заметки.txt` с подробным материалом для защиты: Raft, commit,
  reads, CAS, transactions, retry, persistence, concurrency, tests и limitations.

## Перед защитой

- [ ] Повторить Debug/Release CTest и frontend build на целевой машине.
- [ ] Пройти демонстрационный сценарий из `docs/FINAL_DEFENSE_CHECKLIST.md`.
- [ ] Проверить, что в рабочем дереве нет локальных секретов, логов и build
  artifacts перед ручной подготовкой сдаваемого архива.

## Осознанно вне учебного scope

- WAL вместо snapshot, compaction и InstallSnapshot.
- TLS/mTLS, authentication, authorization и secrets management.
- Dynamic cluster membership и joint consensus.
- Sharding и data rebalancing.
- HTTP/2, HTTP/3 и chunked transfer encoding.
- Production connection pool и полноценный network emulator.

Подробные причины ограничений находятся в `LIMITATIONS_AND_MISSING_FEATURES.txt`.
