#include "zookeeperutil.h"
#include "metrics.h"
#include "mprpcapplication.h"
#include <chrono>
#include <cstring>
#include <iostream>
#include <semaphore.h>

// 全局的watcher观察器   zkserver给zkclient的通知
// 只做"通知"，不在这里调用 zoo_* API：watcher 跑在 zk 的事件线程里，
// 在里面发起同步请求返回值不可靠（会静默失败）
void global_watcher(zhandle_t *zh, int type, int state, const char *path,
                    void *watcherCtx) {
  (void)zh;
  (void)path;
  if (type == ZOO_SESSION_EVENT) // 回调的消息类型是和会话相关的消息类型
  {
    ZkClient *client = static_cast<ZkClient *>(watcherCtx);
    if (client != nullptr) {
      client->OnSessionEvent(state);
    }
  }
}

ZkClient::ZkClient() : m_zhandle(nullptr), m_running(true) {
  sem_init(&m_sem, 0, 0);
}

ZkClient::~ZkClient() {
  m_running = false;
  if (m_watchThread.joinable()) {
    m_watchThread.join();
  }
  if (m_zhandle != nullptr) {
    zookeeper_close(m_zhandle); // 关闭句柄，释放资源（内部会停掉 watcher 线程）
  }
  sem_destroy(&m_sem);
}

void ZkClient::SetOnConnected(std::function<void()> cb) {
  m_onConnected = std::move(cb);
}

void ZkClient::OnSessionEvent(int state) {
  if (state == ZOO_CONNECTED_STATE) {
    mprpc::Metrics::Instance().SetZkConnected(true);
    sem_post(&m_sem); // 唤醒 Start() 里的 sem_wait
  } else if (state == ZOO_EXPIRED_SESSION_STATE ||
             state == ZOO_AUTH_FAILED_STATE) {
    // 会话过期/认证失败：临时节点已被清空，把可用性指标打回 0
    mprpc::Metrics::Instance().SetZkConnected(false);
    std::cout << "zookeeper session lost, state:" << state << std::endl;
  }
}

// 轮询会话状态：断线重连立刻重放；连接稳定时每 30 秒兜底校验一次。
// 兜底是为了覆盖"连接正常但临时节点被外部清掉"的场景（Create 幂等，已存在则跳过）
void ZkClient::WatchSessionLoop() {
  bool was_connected = false;
  int idle_ticks = 0;
  while (m_running.load()) {
    bool now_connected = IsConnected();
    if (now_connected) {
      if (!was_connected || idle_ticks >= 30) {
        if (m_onConnected) {
          m_onConnected();
        }
        idle_ticks = 0;
      } else {
        ++idle_ticks;
      }
    } else {
      idle_ticks = 0;
    }
    was_connected = now_connected;
    std::this_thread::sleep_for(std::chrono::seconds(1));
  }
}

// 连接zkserver
void ZkClient::Start() {
  std::string host =
      MprpcApplication::GetInstance().GetConfig().Load("zookeeperip");
  std::string port =
      MprpcApplication::GetInstance().GetConfig().Load("zookeeperport");
  std::string connstr = host + ":" + port;

  /*
  zookeeper_mt：多线程版本
  zookeeper的API客户端程序提供了三个线程
  API调用线程
  网络I/O线程  pthread_create  poll
  watcher回调线程 pthread_create
  */
  // 第 5 个参数 this 会作为 watcher 的 watcherCtx 回传
  m_zhandle = zookeeper_init(connstr.c_str(), global_watcher, 30000, nullptr,
                             this, 0);
  if (nullptr == m_zhandle) {
    std::cout << "zookeeper_init error!" << std::endl;
    exit(EXIT_FAILURE);
  }

  sem_wait(&m_sem); // 首次连接由 OnSessionEvent 里的 sem_post 唤醒
  std::cout << "zookeeper_init success!" << std::endl;

  // 首次连接 + 之后每次重连，都由这个线程触发注册
  m_watchThread = std::thread(&ZkClient::WatchSessionLoop, this);
}

void ZkClient::Create(const char *path, const char *data, int datalen,
                      int state) {
  char path_buffer[128];
  int bufferlen = sizeof(path_buffer);
  int flag;
  // 先判断path表示的znode节点是否存在，如果存在，就不再重复创建了
  flag = zoo_exists(m_zhandle, path, 0, nullptr);
  if (ZNONODE == flag) // 表示path的znode节点不存在
  {
    // 创建指定path的znode节点了
    flag = zoo_create(m_zhandle, path, data, datalen, &ZOO_OPEN_ACL_UNSAFE,
                      state, path_buffer, bufferlen);
    if (flag == ZOK) {
      std::cout << "znode create success... path:" << path << std::endl;
    } else if (flag == ZNODEEXISTS) {
      // 并发重放时可能已被创建，视为成功，不能 exit
      std::cout << "znode already exists... path:" << path << std::endl;
    } else {
      std::cout << "flag:" << flag << std::endl;
      std::cout << "znode create error... path:" << path << std::endl;
      exit(EXIT_FAILURE);
    }
  } else if (flag != ZOK) {
    // zoo_exists 本身失败（连接抖动等），不能静默吞掉，否则注册悄悄丢失
    std::cout << "znode exists check error, flag:" << flag << " path:" << path
              << std::endl;
  }
}

// 根据指定的path，获取znode节点的值
std::string ZkClient::GetData(const char *path) {
  char buffer[64];
  int bufferlen = sizeof(buffer);
  int flag = zoo_get(m_zhandle, path, 0, buffer, &bufferlen, nullptr);
  if (flag != ZOK) {
    std::cout << "get znode error... path:" << path << std::endl;
    return "";
  } else {
    return buffer;
  }
}

bool ZkClient::IsConnected() {
  return m_zhandle != nullptr && zoo_state(m_zhandle) == ZOO_CONNECTED_STATE;
}
