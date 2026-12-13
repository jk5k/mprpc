# mprpc —— 基于 muduo + protobuf + ZooKeeper 的 RPC 框架

## 项目简介
（一句话：什么框架、解决什么问题、谁在用）
基于muduo + zookeeper + protobuf的RPC框架，用于解决微服务之间任务发布和调用的问题，主要是微服务间不同主机在使用
## 架构
（画个 ASCII 图或贴张图：consumer → Service/DNS → provider → ZK 注册中心）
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
│   - test.conf用于zk注册                   │
└─────────────────────────────────────────┘
- **provider** 启动时读取 `test.conf`（由 entrypoint 用 Downward API 注入的 `POD_IP` 生成），把自己的 `ip:port` 写入 ZooKeeper 的临时节点。
- **consumer** 调用前先向 ZooKeeper 查询目标服务的地址列表，拿到后直连 provider 完成 RPC。
- 服务发现用 **Headless Service** 给 ZK 一个稳定的 DNS 名，避免 Pod 重建后地址变化。
## 技术栈
（C++11 / muduo / protobuf / zookeeper_mt / Docker / Kubernetes / GitLab CI）

## 本地构建
（三条命令：cmake、make、运行）
构建RPC框架的consumer和provider服务
mkdir -p deploy/lib
protoc -I src --cpp_out=src src/rpcheader.proto
mv src/rpcheader.pb.h src/include/rpc/rpcheader.h
protoc -I example --cpp_out=example example/friend.proto
protoc -I example --cpp_out=example example/user.proto
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j2
cp -av /usr/lib/x86_64-linux-gnu/libprotobuf.so.23* deploy/lib/
cp -av /usr/lib/x86_64-linux-gnu/libzookeeper_mt.so.2* deploy/lib/
## 容器化部署
（Dockerfile 在哪、镜像怎么构建、entrypoint 做了什么）
Dockerfile在deploy目录下，指什么？ ，entrypoint 用于编写test.conf文件，通过读取yaml注入的环境变量
## Kubernetes 部署
kubectl apply -k deploy/k8s
（说明 ConfigMap 注入什么、探针怎么配、为什么 replicas=1）
ConfigMap 用于注入zk需要的IP（由svc提供的固定IP）和端口 探针配置读和存活探针，检测pod的8000端口是否被占用 replicas=1 是为了确保provider只有一个副本在运行，重复注册也只偶一个能成功
## CI/CD 流水线
（三阶段图：compile → package → deploy，一段话讲清楚）
编译阶段使用cmake构建项目，使用protoc重新生成protobuf头文件，保证项目依赖的protobuf版本与编译时一致
打包阶段使用kaniko构建docker镜像latest和tag==CI_COMMIT_SHORT_SHA，推送到registry
部署阶段使用kubectl apply -k deploy/k8s 部署k8s资源，更新provider镜像为本次commit的sha
## 已知限制
（ZK 注册不重试，多副本只有一个能注册成功——这是你实验出来的结论，写进去很加分）

