#!/bin/bash
#启动脚本，用于启动服务端或客户端
set -eu #任何命令失败就退出
#`:?` 是"变量为空则报错退出"，`:=` 是"变量为空则用默认值"
: "${POD_IP:?POD_IP is required}"
: "${ZOOKEEPER_IP:?ZOOKEEPER_IP is required}"
: "${ZOOKEEPER_PORT:=2181}"
: "${RPC_PORT:=8000}"

#<<`EOF` 告诉 shell： 后面的内容作为一个 stdin 输入流，直到遇到 `EOF` 标记
#cat 命令用于连接文件或标准输入流，`>`` 表示重定向标准输出到文件
#配置文件里不能带行内注释：mprpc 的解析器把 "=" 后面整串都当值，注释会污染 host
#rpcserverip 由 provider.yaml 通过 Downward API 注入，zookeeperip 由 ConfigMap 注入
cat > /app/test.conf <<EOF
rpcserverip=${POD_IP}
rpcserverport=${RPC_PORT}
zookeeperip=${ZOOKEEPER_IP}
zookeeperport=${ZOOKEEPER_PORT}
EOF

echo "---- generated /app/test.conf ----"
cat /app/test.conf
exec "$@"