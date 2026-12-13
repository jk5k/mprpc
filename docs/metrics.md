# mprpc 服务指标埋点（Prometheus）

> 对应学习计划 D31：给 C++ RPC 服务埋点，暴露 QPS、延迟直方图（P99）、错误率、ZooKeeper 连接状态。
> 本文档记录**最终落地的实现**、每处改动的原因，以及实际踩过的坑。

***

## 1. 目标

provider 进程启动后在 `:8080/metrics` 暴露 Prometheus 标准文本格式的指标，供 Prometheus 抓取（D32 接入）。

埋点位置选在**框架层** `RpcProvider::OnMessage`——这是所有 RPC 请求的唯一入口，改一处即可覆盖全部服务和方法，业务代码零改动。

***

## 2. 指标设计

采用业界 **RED** 方法（Rate / Errors / Duration），再补一个框架特有指标。

| 指标名                         | 类型        | 标签                            | 用途                                     |
| --------------------------- | --------- | ----------------------------- | -------------------------------------- |
| `mprpc_rpc_requests_total`  | Counter   | `service`, `method`, `status` | `rate()` 算 QPS；`status="error"` 占比算错误率 |
| `mprpc_rpc_latency_seconds` | Histogram | `service`, `method`           | `histogram_quantile()` 算 P99           |
| `mprpc_zk_connected`        | Gauge     | 无                             | 1 = 与 ZK 连接正常，0 = 断开                   |

设计说明：

- **QPS 与错误率共用一个 Counter**：靠 `status` 标签区分，少一条时序，少一份存储。
- **延迟必须用 Histogram 而不是平均值**：平均值会被少数极快请求拉低，掩盖长尾；P99 才反映最差 1% 用户的真实体验，也是 SLO 的标准写法。
- **ZK 状态单独做成 Gauge**：ZK 是服务发现的核心，断开后新 consumer 找不到 provider，属于致命指标。
- **Counter/Gauge/Histogram 选型** Counter累积发生，Gauge现在数值，Histogram分布什么样
***

## 3. 依赖：编译 prometheus-cpp（只用 core）

### 为什么不用 `ENABLE_PULL=ON`

标准用法是启用 `pull` 子库拿 `prometheus::Exposer` 起 HTTP server，但它依赖 **civetweb**。实际遇到两个问题：

1. Ubuntu 22.04 的 `libcivetweb-dev` 存在**打包 bug**：`civetweb-targets.cmake` 引用了未安装的 `/usr/bin/civetweb`，`find_package` 必然失败。
2. 从 GitHub 拉 `--recursive` submodule 时 TLS 连接被中断。

**结论**：只编 `core`（零外部依赖），HTTP 层复用项目已有的 **muduo HttpServer**，指标文本由 `prometheus::TextSerializer` 生成。依赖链从 `core + pull + civetweb + curl + openssl` 缩到只有 `core`。

### 编译命令

```bash
cd ~/mprpc
mkdir -p third_party

docker run --rm -v ~/mprpc:/work -w /work --entrypoint bash mprpc-builder:v1 -c '
set -e
rm -rf /tmp/pc /work/third_party/prometheus-cpp
for base in \
  "https://ghproxy.net/https://github.com" \
  "https://ghfast.top/https://github.com" \
  "https://github.com" ; do
  if git clone --depth 1 "$base/jupp0r/prometheus-cpp.git" /tmp/pc 2>/dev/null; then echo ">>> 成功: $base"; break; fi
  rm -rf /tmp/pc
done
test -d /tmp/pc || { echo "clone 失败"; exit 1; }

cmake -S /tmp/pc -B /tmp/pc/build \
  -DCMAKE_INSTALL_PREFIX=/work/third_party/prometheus-cpp \
  -DCMAKE_BUILD_TYPE=Release \
  -DENABLE_PULL=OFF -DENABLE_PUSH=OFF -DENABLE_TESTING=OFF

cmake --build /tmp/pc/build -j2 --target install
ls -l /work/third_party/prometheus-cpp/lib
'
```

产物（只有两个目录）：

```
third_party/prometheus-cpp/include/prometheus/*.h
third_party/prometheus-cpp/lib/libprometheus-cpp-core.a
```

> 关键点：`CMAKE_INSTALL_PREFIX` 必须指向 `/work/...`（= 宿主 `~/mprpc`）。容器是 `--rm` 的，写 `/usr/local` 会随容器销毁一起消失。

***

## 4. 代码改动

### 4.1 新增 `src/include/metrics.h`

```cpp
#pragma once

#include <memory>
#include <string>

#include <prometheus/counter.h>
#include <prometheus/gauge.h>
#include <prometheus/histogram.h>
#include <prometheus/registry.h>

namespace mprpc {

class Metrics {
public:
    static Metrics& Instance();

    // 在独立线程起 muduo HttpServer，暴露 /metrics
    void Init(int port);

    void ObserveRpc(const std::string& service,
                    const std::string& method,
                    bool ok,
                    double seconds);

    void SetZkConnected(bool connected);

private:
    Metrics() = default;

    std::shared_ptr<prometheus::Registry> registry_;
    prometheus::Family<prometheus::Counter>* rpc_total_ = nullptr;
    prometheus::Family<prometheus::Histogram>* rpc_latency_ = nullptr;
    prometheus::Gauge* zk_connected_ = nullptr;
};

}  // namespace mprpc
```

### 4.2 新增 `src/metrics.cc`

```cpp
#include "metrics.h"

#include <thread>

#include <muduo/net/EventLoop.h>
#include <muduo/net/InetAddress.h>
#include <muduo/net/http/HttpRequest.h>
#include <muduo/net/http/HttpResponse.h>
#include <muduo/net/http/HttpServer.h>

#include <prometheus/text_serializer.h>

namespace mprpc {

Metrics& Metrics::Instance()
{
    // C++11 起局部静态变量初始化线程安全，天然单例
    static Metrics inst;
    return inst;
}

void Metrics::Init(int port)
{
    if (registry_) return;   // 幂等

    registry_ = std::make_shared<prometheus::Registry>();

    rpc_total_ = &prometheus::BuildCounter()
                      .Name("mprpc_rpc_requests_total")
                      .Help("Total number of RPC requests")
                      .Register(*registry_);

    rpc_latency_ = &prometheus::BuildHistogram()
                        .Name("mprpc_rpc_latency_seconds")
                        .Help("RPC latency in seconds")
                        .Register(*registry_);

    // Gauge 的 Build 返回 Family<Gauge>&，必须 Add({}) 取出具体实例
    zk_connected_ = &prometheus::BuildGauge()
                         .Name("mprpc_zk_connected")
                         .Help("1 if connected to ZooKeeper, 0 otherwise")
                         .Register(*registry_)
                         .Add({});

    // 独立线程跑 HTTP server，不占用 provider 的 RPC eventloop
    std::thread([this, port]() {
        muduo::net::EventLoop loop;
        muduo::net::HttpServer server(
            &loop, muduo::net::InetAddress("0.0.0.0", port), "metrics");

        server.setHttpCallback(
            [this](const muduo::net::HttpRequest& req,
                   muduo::net::HttpResponse* resp) {
                if (req.path() != "/metrics") {
                    resp->setStatusCode(muduo::net::HttpResponse::k404NotFound);
                    resp->setCloseConnection(true);
                    return;
                }
                prometheus::TextSerializer serializer;
                resp->setStatusCode(muduo::net::HttpResponse::k200Ok);
                resp->setContentType("text/plain; version=0.0.4; charset=utf-8");
                resp->setBody(serializer.Serialize(registry_->Collect()));
            });

        server.start();
        loop.loop();
    }).detach();
}

void Metrics::ObserveRpc(const std::string& service,
                         const std::string& method,
                         bool ok,
                         double seconds)
{
    if (!registry_) return;

    rpc_total_->Add({{"service", service},
                     {"method", method},
                     {"status", ok ? "ok" : "error"}})
        .Increment();

    // 桶边界决定 P99 的精度，必须贴合真实延迟分布
    static const prometheus::Histogram::BucketBoundaries kBuckets{
        0.001, 0.0025, 0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1.0, 2.5};

    rpc_latency_->Add({{"service", service}, {"method", method}}, kBuckets)
        .Observe(seconds);
}

void Metrics::SetZkConnected(bool connected)
{
    if (!registry_) return;
    zk_connected_->Set(connected ? 1 : 0);
}

}  // namespace mprpc
```

### 4.3 `src/rpcprovider.cc` 三处

**① 顶部加头文件**

```cpp
#include "metrics.h"
#include <chrono>
```

**② `Run()` 最前面启动 exposer**

```cpp
void RpcProvider::Run()
{
    mprpc::Metrics::Instance().Init(8080);
    // ...
```

> 放在最前面：保证即使后面 ZK 注册失败退出，/metrics 也已经可用，便于排查。

**③ `zkCli.Start()` 之后上报连接状态**

```cpp
    ZkClient zkCli;
    zkCli.Start();
    mprpc::Metrics::Instance().SetZkConnected(zkCli.IsConnected());
```

**④ `OnMessage()` 中 `CallMethod` 前后计时**

```cpp
    auto start = std::chrono::steady_clock::now();
    service->CallMethod(method, nullptr, request, response, done);
    double cost = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - start).count();

    mprpc::Metrics::Instance().ObserveRpc(service_name, method_name, true, cost);
```

> `rpcprovider.cc` 处于全局命名空间，必须写全 `mprpc::Metrics`，否则报 `'Metrics' has not been declared`。

### 4.4 ZK 连接状态

`src/include/zookeeperutil.h` 增加声明：

```cpp
    // 是否已连上 zkserver
    bool IsConnected();
```

`src/zookeeperutil.cc` 增加实现（注意要放在 `GetData` 函数**之后**，不要写进函数体内）：

```cpp
bool ZkClient::IsConnected() {
  return m_zhandle != nullptr && zoo_state(m_zhandle) == ZOO_CONNECTED_STATE;
}
```

### 4.5 CMake 三处

**顶层 `CMakeLists.txt`**，增加 include 路径：

```cmake
include_directories(${PROJECT_SOURCE_DIR}/src/include)
include_directories(${PROJECT_SOURCE_DIR}/third_party/prometheus-cpp/include)
include_directories(${PROJECT_SOURCE_DIR}/example)
```

**`src/CMakeLists.txt`**，把 `metrics.cc` 加进源文件列表，并链接 muduo\_http 与静态库：

```cmake
set(SRC_LIST
    mprpcapplication.cc
    mprpcconfig.cc
    rpcheader.pb.cc
    rpcprovider.cc
    mprpcchannel.cc
    mprpccontroller.cc
    logger.cc
    metrics.cc
    zookeeperutil.cc)
add_library(mprpc ${SRC_LIST})
target_link_libraries(mprpc muduo_net muduo_base muduo_http pthread zookeeper_mt
                      ${PROJECT_SOURCE_DIR}/third_party/prometheus-cpp/lib/libprometheus-cpp-core.a)
```

> 用**绝对路径**链接 `.a`，比依赖 `link_directories` 更可靠——后者在子目录 target 上经常拿不到 `-L`。

***

## 5. 构建与部署

**所有 C++ 编译必须在 `mprpc-builder:v1` 容器里做**，因为 `.pb.cc` 由 protobuf 3.12 生成，宿主环境版本不同会直接编译失败（如 `google/protobuf/service.h` 找不到）。

```bash
cd ~/mprpc
rm -rf build

docker run --rm -v ~/mprpc:/work -w /work --entrypoint bash mprpc-builder:v1 -c '
  set -e
  mkdir -p build && cd build
  cmake .. && make -j2
'

# 验证二进制：时间戳是刚生成的，且包含指标符号
ls -l --time-style=full-iso bin/provider
grep -ac mprpc_rpc_requests_total bin/provider    # 结果应 >= 1

# 打包并灌入 kind
docker build -f deploy/Dockerfile -t mprpc:v8 .
kind load docker-image mprpc:v8 --name mycluster

kubectl -n study set image deployment/mprpc-provider provider=mprpc:v8
kubectl -n study patch deployment mprpc-provider -p \
  '{"spec":{"template":{"spec":{"containers":[{"name":"provider","imagePullPolicy":"IfNotPresent"}]}}}}'
kubectl -n study rollout status deployment/mprpc-provider --timeout=120s
```

> `docker build` 只负责打包 `bin/` 里**已有的**二进制，不会帮你编译。改完代码必须重新编译并确认时间戳，否则会把旧程序打进新镜像。

***

## 6. 验证

```bash
# 只转发到当前这个 Pod，避免打到旧 Pod
kubectl -n study port-forward pod/$(kubectl -n study get pod -l app=mprpc-provider \
  -o jsonpath='{.items[0].metadata.name}') 18080:8080
```

另开终端：

```bash
curl -s http://127.0.0.1:18080/metrics | grep mprpc
```

未发生调用时只有 Gauge：

```
# HELP mprpc_zk_connected 1 if connected to ZooKeeper, 0 otherwise
# TYPE mprpc_zk_connected gauge
mprpc_zk_connected 1
```

触发一次 RPC 后：

```bash
kubectl -n study delete job mprpc-consumer --ignore-not-found
kubectl apply -f deploy/k8s/20-consumer-job.yaml
kubectl -n study logs job/mprpc-consumer

curl -s http://127.0.0.1:18080/metrics | grep mprpc_rpc
```

预期：

```
mprpc_rpc_requests_total{method="GetFriendsList",service="FiendServiceRpc",status="ok"} 1
mprpc_rpc_latency_seconds_bucket{method="GetFriendsList",service="FiendServiceRpc",le="0.001"} 1
mprpc_rpc_latency_seconds_bucket{...,le="+Inf"} 1
mprpc_rpc_latency_seconds_count{...} 1
mprpc_rpc_latency_seconds_sum{...} 0.0004
```

> 若 `sum` 远小于 `0.001`，说明桶边界过粗（所有请求都落进第一个桶，P99 恒等于 1ms），应改为微秒级边界：`0.0001, 0.00025, 0.0005, 0.001, 0.0025, 0.005, 0.01, 0.05, 0.1`。

也可从 Pod 内部确认端口监听（`1F90` 是 8080 的十六进制）：

```bash
kubectl -n study exec deploy/mprpc-provider -- \
  sh -c "cat /proc/net/tcp /proc/net/tcp6 | grep -i 1F90"
```

***

## 7. 踩坑记录

| #  | 现象                                                  | 根因                               | 解决                         |
| -- | --------------------------------------------------- | -------------------------------- | -------------------------- |
| 1  | `GnuTLS recv error` clone 失败                        | GitHub TLS 被中断                   | 多源重试（ghproxy / ghfast）     |
| 2  | `Could not find civetweb`                           | submodule 未拉取                    | 改用系统包                      |
| 3  | `civetweb::server references /usr/bin/civetweb`     | Ubuntu 打包 bug                    | 放弃 pull 模式，改 muduo 自建 HTTP |
| 4  | `gmake: Makefile: No such file`                     | 前一条 cmake 失败但脚本未 `set -e`        | 脚本加 `set -e`               |
| 5  | `google/protobuf/service.h: No such file`           | 在宿主编译，protobuf 版本不符              | 一律回 builder 容器编译           |
| 6  | `cannot find -lprometheus-cpp-core`                 | `-L` 未传递到子目录 target              | 用绝对路径链接 `.a`               |
| 7  | `'Metrics' has not been declared`                   | 缺 `mprpc::` 命名空间限定               | 写全 `mprpc::Metrics`        |
| 8  | `qualified-id in declaration before '('`            | `IsConnected` 写进了 `GetData` 函数体内 | 补 `}` 闭合 `GetData`         |
| 9  | `undefined reference to mprpc::Metrics::Instance()` | `metrics.cc` 没加进 `SRC_LIST`      | 加入源文件列表                    |
| 10 | `muduo/net/HttpRequest.h: No such file`             | 头文件在 `muduo/net/http/` 子目录       | 修正 include 路径              |
| 11 | `cannot convert Family<Gauge>* to Gauge*`           | Gauge 构建器返回 Family               | `.Register(...).Add({})`   |
| 12 | 镜像里程序行为没变化                                          | 改代码后没重编译直接 `docker build`        | 编译后核对 `bin/provider` 时间戳   |
| 13 | port-forward `connection refused`                   | Deployment 下有新旧两个 Pod，转发打到旧 Pod  | 指定 Pod 名转发，并清理旧 Pod        |
| 14 | 换 tag 后 consumer 仍连旧 Pod，新 Pod 指标却全绿                  | 旧 Pod 未退出、ZK 临时节点仍在，新 Pod 启动时 `zoo_exists` 命中后静默跳过注册 | 先 `scale --replicas=0`，等 30s 会话超时，再 `scale --replicas=1` |
| 15 | `kubectl set image` 后没有触发滚动更新                      | image tag 与 Deployment 现值相同，template 无变化 | 每次部署用新 tag（v10、v11…），不要复用同名 tag |

***

## 8. 已知限制

1. **`status` 恒为 `ok`**：`CallMethod` 的 controller 传的是 `nullptr`，框架拿不到业务错误。要统计真实错误率，需在 `OnMessage` 中传入 `Mprpccontroller` 并读取 `Failed()`。
2. **桶边界需按实测调整**：当前边界从 1ms 起，若实际延迟在百微秒级，P99 会失真。
3. **ZK 临时节点会丢失**（与埋点无关，同次排查中发现）：客户端 `libzookeeper-mt 3.4.13` 连服务端 `3.8.7`，会话超时后临时节点被清空，而框架只在启动时注册一次、不补注册。表现为 consumer 报 `/FiendServiceRpc/GetFriendsList is not exist!`。临时恢复靠重启 provider；生产级修复应监听 `ZOO_CONNECTION_STATE` 并在重连后重放注册，或改用 curator。
4. **`/metrics` 没有鉴权**：目前监听 `0.0.0.0:8080`，集群内任何 Pod 都能访问。生产应限制 NetworkPolicy 或只监听内网。
5. **`mprpc_registered_methods` 统计的是"尝试注册数"而非"实际成功数"**：`ZkClient::Create` 在节点已存在时直接跳过且无返回值，所以旧 znode 残留时新 Pod 也会上报 1。要让它成为真实可用性指标，需让 `Create` 返回结果并区分 `ZOK` / `ZNODEEXISTS`，再配合重连后重放注册。
6. **滚动更新会短暂导致服务发现指向旧 Pod**（已缓解）：旧 Pod 不退、临时节点不删时，新 Pod 无法注册。v13 起增加"会话事件 + 30 秒兜底"重放机制，节点丢失后最多 30 秒自愈；根治仍需改用临时顺序节点（`ZOO_EPHEMERAL | ZOO_SEQUENCE`）并让 consumer 用 `getChildren` 遍历全部实例，这也是支持多副本的前提。

## 10. 服务注册自愈（v13）

**问题**：`ZkClient::Create` 只在 `ZNONODE` 时创建，且注册逻辑只在启动时执行一次。ZK 会话过期会清空临时节点，之后 provider 永远不再注册；监控上 `zk_connected=1` 但服务已不可用。

**修复要点**：

| 改动 | 原因 |
|---|---|
| watcher 第 5 个参数传 `this` | 原实现传 `nullptr`，watcher 拿不到客户端实例 |
| `sem_t` 改为成员变量 | 原实现是 `Start()` 的局部变量，`Start` 返回后 watcher 重连时 `sem_post` 的是野指针 |
| 注册逻辑抽成 `SetOnConnected` 回调 | 首次连接和重连共用同一段注册代码 |
| **不在 watcher 回调里调 `zoo_*` API** | watcher 跑在 ZK 事件线程，同步请求会静默失败（`zoo_exists` 返回非 `ZNONODE`，节点被悄悄跳过） |
| 独立线程每秒轮询 `zoo_state` | 断线重连立即重放；连接稳定时每 30 秒兜底重放一次 |
| `Create` 容忍 `ZNODEEXISTS` | 并发重放时不再 `exit(EXIT_FAILURE)` |

**验证方法**（可复现）：

```bash
# 1. 手动删掉注册节点，模拟会话过期后的状态
kubectl -n study exec zk-0 -- zkCli.sh -server 127.0.0.1:2181 delete /FriendServiceRpc/GetFriendsList

# 2. 立刻调用，应当失败
kubectl -n study exec deploy/mprpc-traffic -- /app/consumer -i /app/test.conf
#    -> /FriendServiceRpc/GetFriendsList is not exist!

# 3. 等 35 秒后再次调用，应当自动恢复
#    -> rpc GetFriendsList response success!
```

***

## 9. 下一步（D32）

- 新建 `ServiceMonitor`，让 Prometheus Operator 自动发现 provider 的 `:8080/metrics`
- 在 Grafana 建 RPC 服务大盘：QPS、P99、错误率、ZK 状态四块面板
- 用 `histogram_quantile(0.99, sum by(le) (rate(mprpc_rpc_latency_seconds_bucket[5m])))` 验证 P99 曲线
