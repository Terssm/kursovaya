# Финальный аудит рабочего дерева — 2026-11-26

## Вердикт

Основные учебные сценарии работают. В этом проходе F01–F06 исправлены в bounded
scope и повторно проверены. Production certification не заявляется.

## Выполненные проверки

- Новая Debug-сборка `/tmp/opencode/final-audit`: успешно.
- CTest после точечных исправлений: **137/137 passed**.
- Пересобранный TSAN `/tmp/opencode/final-tsan-pretest2`, `setarch -R`:
  **137/137 passed**.
- Five-process `run_r11_release_gate.py`: passed после исправлений; seed 20261126.
- `npm run build`, `docker compose config --quiet`, `git diff --check`: passed.
- Process TSAN catch-up demo: passed; все node logs без sanitizer reports.
- Power-loss VM, длительный soak, полный Docker deployment не запускались.

## Закрытые замечания

### F01 — P1: process TSAN evidence

Исправлено: runtime использует обычный `std::mutex`, callback и scheduler
сериализуют обращения к `RaftNode`, начальное состояние читается под тем же
mutex. После пересборки TSAN catch-up прошёл без reports.

### F02 — P1: заявленный TCP deadline не включает весь RPC

Исправлено для TCP: deadline создаётся до link fault/connect и передаётся через
connect, frame I/O и response. In-process test client сохраняет синхронное
ограничение `KvService`.

### F03 — P2: клиентский JSON/framing

Исправлено: index разбирается как полный ограниченный JSON object с положительным
числом и trailing validation; Content-Length требует полного decimal parse.

### F04 — P2: retry/hint

Backoff добавлен во все retryable HTTP loops, transaction read-set commit обновляет
leader hint после успешного ответа. Общий budget сохраняется.

### F05 — P2: неполное сравнение committed command

Исправлено: сравниваются размеры и все поля transaction operations и read-set.

### F06 — P2: dashboard polling не ограничен полным budget/response size

Исправлено: dashboard ограничивает response size и проверяет Content-Length.

## Исправлено в этом проходе

1. HTTP CAS теперь принимает boolean `present`, клиент отправляет boolean.
   До исправления реальный five-process probe: boolean -> 400, string -> 200;
   после: boolean -> 200, string -> 400. Без `present` сохраняется default true.
2. HttpClient отвергает непосредственно отрицательный и нулевой index; добавлен
   regression отрицательного index. До исправления `-1` давал success и UINT64_MAX.
3. Committed transaction-operation comparison учитывает expected_present.
4. Admission `invalid_argument` преобразуется KvService в InvalidRequest для
   PUT/DELETE/CAS/transaction. Реальный oversized PUT теперь отвечает HTTP 400;
   прежде соединение закрывалось без ответа, провоцируя бесполезные retries.

Добавлены два unit regressions HTTP client. Process probes находятся в
`/tmp/opencode/final_contract_probe.py`; они используют существующий five-node
gate launcher. Process-сценарии используют одинаковые порты и должны запускаться
последовательно. Regression для committed read-set и постоянное включение process
API probes в suite остаются задачами.

Compiler warnings сохраняются: aggregate initializers, misleading indentation и
копирование range-loop элементов. Старые аудиты отражают предыдущие состояния;
актуальный статус этого прохода находится здесь.
