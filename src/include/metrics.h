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

    // 本节点当前发布到 ZK 的方法数量。
    // 注意：当前只在启动注册后上报一次，ZK 会话超时导致临时节点丢失时不会自动归零，
    // 需要配合 watcher + 重放注册才能反映实时状态。
    void SetRegisteredMethods(int n);

private:
    Metrics() = default;

    std::shared_ptr<prometheus::Registry> registry_;
    prometheus::Family<prometheus::Counter>* rpc_total_ = nullptr;
    prometheus::Family<prometheus::Histogram>* rpc_latency_ = nullptr;
    prometheus::Gauge* zk_connected_ = nullptr;
    prometheus::Gauge* registered_methods_ = nullptr;
};

}  // namespace mprpc
