# mprpc

基于 **muduo + protobuf + ZooKeeper** 的 C++ RPC 框架，已完成容器化、Kubernetes 部署、GitLab CI/CD 全链路，并接入 Prometheus + Grafana + Loki 可观测性体系。

## 项目简介

解决微服务之间跨主机的远程调用与服务发现问题：provider 启动后把 `ip:port` 注册到 ZooKeeper，consumer 调用前先查 ZK 拿到地址，再直连 provider 完成 RPC。

## 架构

```
┌──────────┐   1.查地址    ┌────────────────────┐
│ consumer │──────────────▶│  ZooKeeper (ZK)    │
│   job    │◀──────────────│  /FriendService    │
└────┬─────┘   2.返回ip:port│  = 10.244.2.7:8000 │
     │                      └────────▲───────────┘
     │ 3.RPC 调用（protobuf）         │ 启动时注册
     ▼                               │ 临时节点
┌────────────────────────────────────┴───┐
│ provider  Pod  10.244.2.7:8000          │
│   - 实现 FriendService                  │
│   - entrypoint 用 POD_IP 生成 test.conf  │
└─────────────────────────────────────────┘
```

- **provider** 启动时读取 `test.conf`（由 entrypoint 用 Downward API 注入的 `POD_IP` 生成），把 `ip:port` 写入 ZooKeeper 临时节点。
- **consumer** 调用前向 ZooKeeper 查询服务地址列表，拿到后直连 provider。
- ZK 使用 **Headless Service** 提供稳定 DNS 名，避免 Pod 重建后地址变化。

监控与日志链路：

```
provider ──/metrics:8080──▶ Prometheus ──▶ Grafana
   │                                        ▲
   └──stdout──▶ Promtail ──▶ Loki ──────────┘
```

## 技术栈

C++11 / muduo / protobuf / zookeeper_mt / prometheus-cpp / Docker / Kubernetes / GitLab CI / Prometheus / Grafana / Loki

## 功能特性

- **RPC 通信**：protobuf 序列化，muduo 网络库，支持多服务多方法注册
- **服务发现**：ZooKeeper 临时节点注册与订阅，消费者侧负载地址获取
- **容器化**：Dockerfile 分离编译镜像与运行时镜像，运行时自带依赖库
- **K8s 部署**：ConfigMap + Downward API 注入配置，readiness/liveness 探针齐全
- **CI/CD**：GitLab CI 三阶段（编译 → 打包 → 滚动发布），镜像 tag 使用 commit sha
- **可观测性**：Prometheus 埋点（QPS / 延迟 P99 / ZK 状态 / 注册方法数），Loki 采集日志

## 本地构建

依赖：`build-essential cmake git libprotobuf-dev libzookeeper-mt-dev protobuf-compiler libboost-dev`，以及源码编译安装的 [muduo](https://github.com/chenshuo/muduo)。

```bash
mkdir -p deploy/lib

# 1. 生成 protobuf 代码（生成物不入库，必须本地生成）
protoc -I src --cpp_out=src src/rpcheader.proto
mv src/rpcheader.pb.h src/include/rpcheader.pb.h
protoc -I example --cpp_out=example example/friend.proto
protoc -I example --cpp_out=example example/user.proto

# 2. 构建
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j2

# 3. 拷贝运行时依赖库（供容器镜像使用）
cp -av /usr/lib/x86_64-linux-gnu/libprotobuf.so.23* deploy/lib/
cp -av /usr/lib/x86_64-linux-gnu/libzookeeper_mt.so.2* deploy/lib/
```

配置文件 `test.conf`：

```ini
rpcserverip=127.0.0.1
rpcserverport=8000
zookeeperip=127.0.0.1
zookeeperport=2181
```

```bash
./bin/provider -i test.conf    # 启动服务端
./bin/consumer -i test.conf    # 发起一次调用
```

## 容器化部署

- [deploy/builder.Dockerfile](deploy/builder.Dockerfile)：编译环境镜像，预装 protobuf/muduo/boost，供 CI 的 compile 阶段使用
- [deploy/Dockerfile](deploy/Dockerfile)：运行时镜像，只拷贝二进制与 `deploy/lib` 下的动态库，启动时执行 [entrypoint.sh](deploy/entrypoint.sh)
- `entrypoint.sh` 读取环境变量 `POD_IP` / `ZOOKEEPER_IP`，生成 `/app/test.conf` 后启动业务进程

```bash
docker build -f deploy/Dockerfile -t mprpc:v1 .
# kind 集群需要把镜像 load 进节点
kind load docker-image mprpc:v1 --name mycluster
```

## Kubernetes 部署

```bash
kubectl apply -k deploy/k8s
```

| 资源 | 说明 |
|---|---|
| `00-configmap.yaml` | 注入 `ZOOKEEPER_IP`（Headless Service DNS 名）、端口等 |
| `10-provider.yaml` | provider Deployment，`POD_IP` 由 Downward API 注入，8000 端口做 tcp 探针 |
| `20-consumer-job.yaml` | 一次性调用验证 Job |
| `30-servicemonitor.yaml` | Service + ServiceMonitor，供 Prometheus 发现 `:8080/metrics` |
| `50-prometheusrule.yaml` | 自定义告警规则（服务不可用、P99 过高等） |
| `zk.yaml` | ZooKeeper Headless Service + StatefulSet |

**`replicas: 1` 的原因**：ZooKeeper 同一路径只能存在一个 znode，多副本同时注册时只有一个成功，其余进程会因 `ZNODEEXISTS` 退出。详见「已知限制」。

## CI/CD 流水线

[.gitlab-ci.yml](.gitlab-ci.yml) 三阶段：

1. **compile**：用 builder 镜像执行 `protoc` 重新生成 pb 文件（保证 protobuf 版本与运行环境一致）→ `cmake` 编译 → 产物通过 artifacts 传递
2. **package**：kaniko 构建镜像，打两个 tag（`latest` 和 `$CI_COMMIT_SHORT_SHA`），推送到私有 registry
3. **deploy**：`kubectl apply -k deploy/k8s` 保证资源存在，再用 `kubectl set image` 把 provider 钉到本次 commit 的 sha，最后 `rollout status` 阻塞等待结果

## 可观测性

provider 在 `:8080/metrics` 暴露以下指标：

| 指标 | 类型 | 说明 |
|---|---|---|
| `mprpc_rpc_requests_total` | Counter | 按 service/method/status 统计请求数，`rate()` 得 QPS |
| `mprpc_rpc_latency_seconds` | Histogram | 延迟分布，`histogram_quantile()` 得 P99，桶边界从 100µs 起 |
| `mprpc_zk_connected` | Gauge | ZooKeeper 会话是否连接 |
| `mprpc_registered_methods` | Gauge | 已发布的方法数（存活之外的可用性参考） |

Grafana 大盘见 [deploy/grafana/mprpc-dashboard.json](deploy/grafana/mprpc-dashboard.json)，包含 QPS、P50/P90/P99、错误率、服务发现状态四个面板。

日志链路：容器 stdout → Promtail（DaemonSet）→ Loki → Grafana，支持按 namespace/pod 标签检索。

## 已知限制

1. **ZK 同路径只能注册一个实例**：多副本时只有第一个注册成功，其余 `ZNODEEXISTS` 后退出，因此 `replicas` 固定为 1。根治方案是改用临时顺序节点 + consumer 侧遍历。
2. **滚动更新期间服务发现短暂失效**：旧 Pod 未退出时其临时节点仍在，新 Pod 启动时发现路径已存在会静默跳过注册，导致流量仍指向旧 Pod。当前处理方式是 `scale 0 → 等会话超时 → scale 1`。
3. **错误率指标恒为 0**：埋点在框架层，`CallMethod` 传入的 controller 为 `nullptr`，拿不到业务错误状态，`status` 标签固定为 `ok`。
4. **`mprpc_registered_methods` 是"尝试注册数"**：`ZkClient::Create` 在节点已存在时直接跳过且无返回值，无法区分真实成功与跳过。
5. **`/metrics` 无鉴权**：监听 `0.0.0.0:8080`，集群内任意 Pod 可访问，生产应加 NetworkPolicy。

## 目录结构

```
mprpc/
├── src/                 # 框架核心：provider / channel / controller / zk / logger / metrics
├── example/             # 示例服务（friend、user）
├── deploy/
│   ├── builder.Dockerfile   # 编译环境镜像
│   ├── Dockerfile           # 运行时镜像
│   ├── entrypoint.sh        # 生成 test.conf 并启动
│   ├── lib/                 # 运行时依赖库（不入库）
│   ├── k8s/                 # Kubernetes 清单
│   └── grafana/             # Grafana dashboard JSON
├── docs/                # 部署与可观测性文档
├── .gitlab-ci.yml       # CI/CD 流水线
└── CMakeLists.txt
```

## 文档

- [Kubernetes 部署文档](deploy/README.md)
- [监控埋点与排障记录](docs/metrics.md)
