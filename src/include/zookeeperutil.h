#pragma once

#include <semaphore.h>
#include <atomic>
#include <functional>
#include <string>
#include <thread>
#include <zookeeper/zookeeper.h>

// 封装的zk客户端类
class ZkClient {
public:
  ZkClient();
  ~ZkClient();
  // zkclient启动连接zkserver
  void Start();
  // 在zkserver上根据指定的path创建znode节点
  void Create(const char *path, const char *data, int datalen, int state = 0);
  // 根据参数指定的znode节点路径，或者znode节点的值
  std::string GetData(const char *path);
  bool IsConnected();

  // 注册"会话已建立"回调：首次连接和断线重连都会触发。
  // ZK 会话过期会清空所有临时节点，必须靠这个回调重放服务注册。
  void SetOnConnected(std::function<void()> cb);

  // 由 watcher 调用，业务代码不要直接用
  void OnSessionEvent(int state);

private:
  // 后台线程：轮询会话状态，检测到"断开 -> 重新连上"就触发重放。
  // 不能在 watcher 回调里直接调 zoo_* API（事件线程里同步请求会静默失败）
  void WatchSessionLoop();

  // zk的客户端句柄
  zhandle_t *m_zhandle;
  // 首次连接同步用。必须是成员而不是 Start() 的局部变量：
  // 否则 Start 返回后 watcher 重连时 sem_post 的就是野指针
  sem_t m_sem;
  std::function<void()> m_onConnected;
  std::atomic<bool> m_running;
  std::thread m_watchThread;
};
