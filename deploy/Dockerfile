ARG BASE_IMAGE=172.19.0.1:5001/library/ubuntu:22.04
FROM  ${BASE_IMAGE} 
#添加国内加速源
RUN sed -i 's|http://archive.ubuntu.com|http://mirrors.tuna.tsinghua.edu.cn|g; \
            s|http://security.ubuntu.com|http://mirrors.tuna.tsinghua.edu.cn|g' /etc/apt/sources.list

 #安装依赖  zookeeper --no-install-recommends不装推荐包
RUN apt-get update && apt-get install -y --no-install-recommends \
        libzookeeper-mt2 && rm -rf /var/lib/apt/lists/*

# 使用本地的 protobuf 库
COPY deploy/lib/ /usr/local/lib
RUN ldconfig

#切换到/app目录作为工作目录
WORKDIR /app 
COPY  bin/provider bin/consumer /app/
COPY  deploy/entrypoint.sh /app/entrypoint.sh
RUN chmod +x /app/entrypoint.sh /app/provider /app/consumer

EXPOSE 8080
#指定容器run启动时的命令为执行entrypoint.sh
ENTRYPOINT ["/app/entrypoint.sh"]
