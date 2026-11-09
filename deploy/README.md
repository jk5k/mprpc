# mprpc on Kubernetes 部署文档

## 1. 环境前提
- 组件版本：kind / kubectl / Docker29.1.3
- 集群形态：mycluster，1 control-plane + 3 worker
- 依赖服务：ZooKeeper（zk 命名空间 study，Headless Service zk-hs - 为每一个pod提供zk需要的pod ip
，2181 ）
- 前置检查：kubectl get nodes、kubectl get pods -n study

## 2. 镜像构建
- 为什么不用 apt 安装依赖（22.04 无 ca-certificates，且仓库只有 .so.23）
- 两个运行库的来源与放置路径（deploy/lib → /usr/local/lib + ldconfig）
- 构建与验证命令：docker build -f Dockerfile . -t mprpc:v1 && docker run --rm --entrypoint ldd mprpc:v1
- 送进集群：kind load docker-image mprpc:v1 + crictl images 校验

## 3. 部署
- 目录结构：deploy/（Dockerfile、entrypoint.sh(启动脚本 1、确保环境变量读取成功 2、将数据写入配置文件test.conf)、lib/）、deploy/k8s/（configmap、provider、consumer-job、kustomization）
- 配置注入设计：ConfigMap 提供 ZK 地址、Downward API 提供 POD_IP、entrypoint 运行时生成 test.conf
- 为什么 rpcserverip 必须是 Pod IP（写 127.0.0.1 会导致跨 Pod 不可达）
- 部署顺序：先 zk → 再 provider → 最后 consumer Job
- 为什么 provider 不需要 Service、为什么 consumer 用 Job （1、provider不需要ip持久化可以有yaml提供podIP consumer端作为临时任务进行时providerip也不会发生变化，2、consumer 是一个临时任务，不需要持续运行）

## 4. 验证
- Pod 状态：kubectl get pods -o wide
- 服务端日志关键行：zookeeper_init success / RpcProvider start service at ip:... port:8000
- 注册结果：zkCli.sh get /FiendServiceRpc/GetFriendsList
- 端到端：kubectl logs job/mprpc-consumer 三个好友名
- 探针噪音说明：10.244.3.1 每 5s 的连接来自 kubelet

## 5. 已知限制与运维注意
- 注册模型不支持多实例：ZK 同路径只能一个 znode，多副本只有一个真正注册，且失败不重试 → 固定 replicas: 1
- 故障现象重现：删除注册者 Pod 后 get 报 Node does not exist，存活副本不补位
- 恢复方式：Pod 重建后重新注册（单副本前提）
- 后续改进方向：注册失败重试 + 多个 provider 用子节点列表存放（如 /xxx/GetFriendsList/provider-<n>）供 consumer 轮询

