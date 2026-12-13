#include "metrics.h"

#include <thread>

#include <muduo/net/EventLoop.h>
#include <muduo/net/InetAddress.h>
#include <muduo/net/http/HttpRequest.h>
#include <muduo/net/http/HttpResponse.h>
#include <muduo/net/http/HttpServer.h>

#include <prometheus/text_serializer.h>

namespace mprpc {

Metrics &Metrics::Instance() {
  static Metrics inst;
  return inst;
}

void Metrics::Init(int port) {
  if (registry_)
    return;

  registry_ = std::make_shared<prometheus::Registry>();

  rpc_total_ = &prometheus::BuildCounter()
                    .Name("mprpc_rpc_requests_total")
                    .Help("Total number of RPC requests")
                    .Register(*registry_);

  rpc_latency_ = &prometheus::BuildHistogram()
                      .Name("mprpc_rpc_latency_seconds")
                      .Help("RPC latency in seconds")
                      .Register(*registry_);

  zk_connected_ = &prometheus::BuildGauge()
                       .Name("mprpc_zk_connected")
                       .Help("1 if connected to ZooKeeper, 0 otherwise")
                       .Register(*registry_)
                       .Add({});

  // 存活指标（zk_connected）之外再补一个可用指标：
  // ZK 会话可能处于 CONNECTED 但临时节点已被清空，此时服务其实不可用
  registered_methods_ = &prometheus::BuildGauge()
                             .Name("mprpc_registered_methods")
                             .Help("Number of RPC methods registered on ZooKeeper")
                             .Register(*registry_)
                             .Add({});

  // 独立线程跑 HTTP server，不占用 provider 的 RPC eventloop
  std::thread([this, port]() {
    muduo::net::EventLoop loop;
    muduo::net::HttpServer server(
        &loop, muduo::net::InetAddress("0.0.0.0", port), "metrics");

    server.setHttpCallback([this](const muduo::net::HttpRequest &req,
                                  muduo::net::HttpResponse *resp) {
      if (req.path() != "/metrics") {
        resp->setStatusCode(muduo::net::HttpResponse::k404NotFound);
        resp->setCloseConnection(true);
        return;
      }
      // TextSerializer 把 Registry 里的指标序列化成 Prometheus 标准文本格式
      prometheus::TextSerializer serializer;
      resp->setStatusCode(muduo::net::HttpResponse::k200Ok);
      resp->setContentType("text/plain; version=0.0.4; charset=utf-8");
      resp->setBody(serializer.Serialize(registry_->Collect()));
    });

    server.start();
    loop.loop();
  }).detach();
}

void Metrics::ObserveRpc(const std::string &service, const std::string &method,
                         bool ok, double seconds) {
  if (!registry_)
    return;

  rpc_total_
      ->Add({{"service", service},
             {"method", method},
             {"status", ok ? "ok" : "error"}})
      .Increment();

  // 桶宽决定 P99 精度：实测延迟在百微秒级，1ms 起步的桶会让 P99 恒为 1ms
  static const prometheus::Histogram::BucketBoundaries kBuckets{
      0.0001, 0.00025, 0.0005, 0.001, 0.0025, 0.005,
      0.01,   0.025,   0.05,   0.1,    0.25,   0.5,
      1.0,    2.5};

  rpc_latency_->Add({{"service", service}, {"method", method}}, kBuckets)
      .Observe(seconds);
}

void Metrics::SetZkConnected(bool connected) {
  if (!registry_)
    return;
  zk_connected_->Set(connected ? 1 : 0);
}

void Metrics::SetRegisteredMethods(int n) {
  if (!registry_)
    return;
  registered_methods_->Set(n);
}

} // namespace mprpc