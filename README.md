# Raft KV Store

Учебное распределённое Key-Value-хранилище на C++20 с Raft, транзакциями,
CAS, HTTP API и dashboard.

## Сборка

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Frontend dashboard:

```bash
cd dashboard
npm install
npm run build
```

## Пять узлов

```bash
docker compose up --build
```

Dashboard доступен на `http://127.0.0.1:8080`. Backend monitoring API доступен
на `http://127.0.0.1:5900`.

Для локальной демонстрации process-сценариев используются scripts в `scripts/`.
Они принимают `RAFT_NODE_BINARY` для указания собранного `raft_node`.

## HTTP API

Каждая запись должна иметь заголовки `X-Client-Id` и `X-Request-Id`. Одна
логическая операция должна сохранять эту пару при retry.

```bash
curl -X PUT http://127.0.0.1:6001/kv/example \
  -H 'Content-Type: application/json' \
  -H 'X-Client-Id: demo' -H 'X-Request-Id: put-1' \
  -d '{"value":"hello"}'

curl http://127.0.0.1:6001/kv/example
curl http://127.0.0.1:6001/status
curl http://127.0.0.1:6001/health
curl http://127.0.0.1:6001/ready
```

`/ready` возвращает `200` только при подтверждении текущего leader quorum;
`/health` означает только доступность процесса.

Ключи с `/` кодируются клиентом как URL path segment. Например, ключ
`x/cas` передаётся как `/kv/x%2Fcas` и не конфликтует с endpoint `/cas`.

CAS:

```json
{"expected":"old","value":"new","present":true}
```

Транзакция отправляется на `/transactions/commit` и содержит `operations` и
`read_set`. Поле `present` является JSON boolean, а не строкой.

## Ограничения

Это учебная реализация bounded scope. WAL/compaction/InstallSnapshot,
динамическое membership, TLS/authentication, sharding, HTTP/2 и HTTP/3 не
реализованы. Длительные soak и power-loss проверки не входят в обычный CTest.
Подробности находятся в `LIMITATIONS_AND_MISSING_FEATURES.txt` и документации
аудита.
