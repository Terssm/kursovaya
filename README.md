# Raft KV Store

Учебное распределённое Key-Value-хранилище на C++20 с Raft, CAS, транзакциями,
HTTP API и web-dashboard.

## Проверка сборки

Команды выполнять из корня проекта:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

## Запуск кластера и dashboard

Из корня проекта запустить пять узлов, backend dashboard и nginx:

```bash
docker compose up --build -d
```

Для сброса контейнеров:

```bash
docker compose down --volumes --remove-orphans
```


Открыть в браузере:

```text
http://localhost:8080
```

Проверить контейнеры:

```bash
docker compose ps
```

Посмотреть логи:

```bash
docker compose logs -f dashboard dashboard_backend
```

Остановить кластер:

```bash
docker compose down
```

`8080` — web-интерфейс dashboard. Порт `5900` — backend monitoring API, а не
страница dashboard:

```bash
curl http://localhost:5900/health
```

Ожидаемый ответ:

```json
{"status":"ok"}
```

## HTTP API

В текущем Docker Compose-файле с host-машины опубликованы только порты
`8080` и `5900`:

- `8080` — web-dashboard;
- `5900` — dashboard backend и monitoring API;
- `6001`–`6005` — внутренние HTTP-порты Raft-узлов, не опубликованные на host.

Проверка кластера с host-машины:

```bash
curl http://localhost:8080/api/cluster
curl http://localhost:5900/health
```

Ручные KV-запросы к узлам Docker выполняются через `docker compose exec`, как
показано ниже. Для обращения к узлам через `curl http://localhost:6001` и
аналогичные адреса нужно отдельно добавить публикацию портов в
`docker-compose.yml`; текущая конфигурация этого не делает.

Запись можно отправлять на лидера или на любой узел: клиентская библиотека
умеет обработать ответ `NotLeader`, а при ручном запросе лучше сначала
посмотреть `/status` и выбрать узел с ролью `Leader`. Для каждой новой
логической операции обязательно передавайте пару заголовков `X-Client-Id` и
`X-Request-Id`.

Ожидаемый успешный ответ `PUT` содержит индекс committed записи:

```json
{"index":2}
```

`/health` проверяет доступность процесса. `/ready` возвращает успешный ответ
только при наличии подтверждённого leader quorum. Примеры ручных KV-запросов
для Docker приведены в следующем разделе.

Повтор запроса с той же парой `X-Client-Id`/`X-Request-Id` считается retry
той же операции и не создаёт новую запись в log. Для новой записи используйте
новый `X-Request-Id`. `commit_index` увеличивается только после репликации
записи на большинство узлов; один только `last_log_index` не означает commit.

### Docker Compose: ручной запрос из контейнера

Порты `6001`–`6005` не опубликованы на host, поэтому из shell контейнера
нужно обращаться к его локальному HTTP-порту. Например, для `node5`:

```bash
docker compose exec node5 sh -c \
  'wget -S -O- \
   --method=PUT \
   --header="Content-Type: application/json" \
   --header="X-Client-Id: demo" \
   --header="X-Request-Id: put-docker-1" \
   --body-data="{\"value\":\"hello\"}" \
   http://127.0.0.1:6005/kv/course-key'

docker compose exec node5 sh -c \
  'wget -qO- http://127.0.0.1:6005/kv/course-key'

docker compose exec node5 sh -c \
  'wget -qO- http://127.0.0.1:6005/status'
```

Опция `-q` у `wget` скрывает HTTP-ошибки. При диагностике используйте `-S -O-`,
иначе ответ `400`, `409` или `503` может выглядеть как отсутствие результата.

Основные ответы ручного API:

- `200` — чтение или успешно committed запись;
- `400` — неверный JSON или отсутствуют request identity заголовки;
- `404` — ключ не найден;
- `409` — конфликт CAS или транзакции;
- `503` — нет leader quorum или операция не может быть committed.

## Запуск на пяти физических компьютерах

Docker для узлов не требуется. На каждой из пяти машин нужны одинаковые
собранные бинарные файлы `raft_node` и отдельный каталог для snapshot. Узлы
должны видеть друг друга по Raft TCP-портам `5001`--`5005`. Клиентский HTTP
доступ выполняется через порты `6001`--`6005`.

Например, при адресах `192.168.1.101` ... `192.168.1.105` запуск узла 1:

```bash
./raft_node \
  --id 1 \
  --bind 0.0.0.0:5001 \
  --peer 2=192.168.1.102:5002 \
  --peer 3=192.168.1.103:5003 \
  --peer 4=192.168.1.104:5004 \
  --peer 5=192.168.1.105:5005 \
  --data /var/lib/raft/node-1.snapshot \
  --http-bind 0.0.0.0:6001
```

На остальных машинах меняются `--id`, собственный `--bind`, `--data` и
порядок адресов peer. Откройте TCP-порты `5001`--`5005` между узлами и
HTTP-порты `6001`--`6005` для клиентского компьютера. Не публикуйте эти порты
в Интернет: текущая учебная реализация не содержит TLS и authentication.

## Консольный клиент

`raftkv_client` использует существующий `HttpClient`, перебирает переданные
узлы, запоминает leader hint и выполняет ограниченный retry с общим deadline.
Собрать его можно вместе с проектом:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

Проверить синтаксис:

```bash
./build/raftkv_client --help
```

С шестой машины передайте HTTP-адреса узлов. Достаточно одного узла для
первого запроса, но для failover рекомендуется передавать все пять:

```bash
NODES=(
  --node 1=192.168.1.101:6001
  --node 2=192.168.1.102:6002
  --node 3=192.168.1.103:6003
  --node 4=192.168.1.104:6004
  --node 5=192.168.1.105:6005
)

./build/raftkv_client "${NODES[@]}" put example hello
./build/raftkv_client "${NODES[@]}" get example
./build/raftkv_client "${NODES[@]}" delete example
```

Поддерживаются команды:

```bash
./build/raftkv_client "${NODES[@]}" put <key> <value>
./build/raftkv_client "${NODES[@]}" get <key>
./build/raftkv_client "${NODES[@]}" delete <key>
./build/raftkv_client "${NODES[@]}" cas <key> <expected> <new-value>
./build/raftkv_client "${NODES[@]}" transaction <key1> <value1> <key2> <value2>
```

Параметры retry и deadline можно изменить перед командой:

```bash
./build/raftkv_client "${NODES[@]}" \
  --timeout-ms 10000 --attempts 8 --backoff-ms 100 put example hello
```

Формат результата: успешная запись выводит `ok index=<номер>`, чтение выводит
`value=<значение>` или `not_found`, ошибка выводит классификацию, например
`error=Conflict` или `error=Timeout`.

## Scenario Lab

Вкладка `Scenario Lab` управляет реальным пятиузловым Docker-кластером и
предоставляет четыре сценария отказоустойчивости. Backend требует свежий
monitoring snapshot, повторно проверяет роль узла, выполняет реальные KV
PUT/GET с уникальным namespace и request identity, а восстановление ждёт
convergence всех пяти узлов и повторную KV-проверку.

Изолированный integration runner:

```bash
scripts/run_scenario_lab_integration.sh
```

Он использует уникальный Compose project и очищает только его volumes. Docker
socket является привилегированным интерфейсом локальной доверенной среды.

## Ограничения

Это учебная реализация. WAL/compaction/InstallSnapshot, динамическое изменение
состава кластера, TLS/authentication, sharding и HTTP/2/HTTP/3 не реализованы.
