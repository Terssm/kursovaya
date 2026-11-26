# Финальный чеклист защиты

## Сборка и тесты

- [x] Debug build проходит.
- [x] CTest: 140/140 passed.
- [x] TSAN unit/cluster tests проходят с `setarch $(uname -m) -R`.
- [x] Five-node release gate проходит.
- [x] Frontend production build проходит.
- [x] Compose configuration проверена.
- [x] Strict JSON parser и Content-Length framing regressions проходят.
- [x] Committed-entry payload validation regression проходит.
- [x] Docker smoke: пять узлов healthy, PUT/GET, failover и recovery.
- [x] Bounded release soak: три последовательных five-process gate.
- [x] Extended bounded soak: ещё 10 последовательных gate после финальной
  release-сборки.

## Демонстрация

1. Запустить пять узлов через Docker Compose или process demo.
2. Дождаться выбора лидера.
3. Выполнить PUT и GET.
4. Показать CAS с успешным и конфликтующим expected value.
5. Выполнить multi-key transaction.
6. Остановить текущего лидера.
7. Дождаться failover и повторить GET.
8. Выполнить запись после смены лидера.
9. Вернуть старый узел и показать catch-up.
10. Открыть dashboard и показать role, term, commit, applied и log lag.

## Что объяснить

- Кандидат увеличивает term и получает голоса большинства.
- AppendEntries проверяет `prev_log_index` и `prev_log_term`.
- Entry становится committed только после majority replication.
- State machine применяет только committed entries.
- GET обслуживается лидером после current-term/readiness barrier.
- CAS является одной Raft-командой.
- Transaction проверяет полный read-set и применяет изменения атомарно.
- Request identity делает retry записи безопасным после потери ответа.
- Старый лидер без quorum не обслуживает linearizable read.

## Ограничения

- Нет WAL, compaction и InstallSnapshot.
- Нет dynamic membership и sharding.
- Нет TLS, authentication и authorization.
- Snapshot persistence является учебной bounded-моделью.
- Длительный soak и power-loss VM tests не являются production certification.
