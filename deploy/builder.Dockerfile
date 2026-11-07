FROM ubuntu:22.04 

# Ubuntu 22.04 基础镜像没有 ca-certificates，所以用 http 源（https 会握手失败）
# 镜像加速源
ARG APT_MIRROR=http://mirrors.tuna.tsinghua.edu.cn/ubuntu 
# 替换 apt 源为镜像加速源 + 安装依赖 + 清理缓存
RUN sed -i "s|http://archive.ubuntu.com|${APT_MIRROR}|g; \
            s|http://security.ubuntu.com|${APT_MIRROR}|g" /etc/apt/sources.list \
 && apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake git ca-certificates \
        libprotobuf-dev libzookeeper-mt-dev protobuf-compiler \
        libboost-dev \
 && rm -rf /var/lib/apt/lists/*

 #安装muduo库 只能从源码编译安装到 usr/local
 #这里 先gitmuduo源码 到 /tmp/muduo 目录下 再cmake -S是指定源码目录 -B是指定构建目录 -DCMAKE_INSTALL_PREFIX=/usr/local -DCMAKE_BUILD_TYPE=Release 是指定安装路径和构建类型
 #Release 构建类型 表示发布版本，不包含调试信息 再--build 是指定构建目标，-j2 是指定并行构建数，--target install 是指定安装目标
 #最后ldconfig 是更新动态链接库缓存
 RUN git clone --depth 1 https://github.com/chenshuo/muduo.git /tmp/muduo \
 && cmake -S /tmp/muduo -B /tmp/muduo/build \
        -DCMAKE_INSTALL_PREFIX=/usr/local -DCMAKE_BUILD_TYPE=Release \
 && cmake --build /tmp/muduo/build -j2 --target install \
 && ldconfig && rm -rf /tmp/muduo

 WORKDIR /src