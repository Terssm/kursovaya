FROM debian:bookworm AS build

RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        build-essential \
        ca-certificates \
        cmake \
        libgtest-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .

RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
    && cmake --build build --parallel

FROM debian:bookworm-slim AS runtime

RUN apt-get update \
    && apt-get install -y --no-install-recommends ca-certificates wget \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --create-home --home-dir /var/lib/raft raft

COPY --from=build /src/build/raft_node /usr/local/bin/raft_node
COPY --from=build /src/build/dashboard_backend /usr/local/bin/dashboard_backend

USER raft
WORKDIR /var/lib/raft

ENTRYPOINT ["/usr/local/bin/raft_node"]
