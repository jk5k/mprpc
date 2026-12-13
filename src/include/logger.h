#pragma once
#include "lockqueue.h"
#include <string>

enum LogLevel {
  INFO,  // 普通信息
  ERROR, // 错误信息
};

// 一行一个 JSON：{"ts":"...","level":"info","msg":"..."}
#define LOG_INFO(logmsgformat, ...)                                            \
  do {                                                                         \
    char c[1024] = {0};                                                        \
    snprintf(c, 1024, logmsgformat, ##__VA_ARGS__);                            \
    Logger::GetInstance().Log(INFO, c);                                        \
  } while (0)

#define LOG_ERR(logmsgformat, ...)                                             \
  do {                                                                         \
    char c[1024] = {0};                                                        \
    snprintf(c, 1024, logmsgformat, ##__VA_ARGS__);                            \
    Logger::GetInstance().Log(ERROR, c);                                       \
  } while (0)

// Mprpc框架提供的日志系统
class Logger {
public:
  // 获取日志的单例
  static Logger &GetInstance();
  // 写日志
  void Log(LogLevel level, const std::string &msg);

  void LogRpc(const std::string &service, const std::string &method,
              double cost_ms);

private:
  LockQueue<std::string> m_lckQue; // 日志缓冲队列

  Logger();
  // 显示删除函数，禁止拷贝构造函数和移动构造函数
  Logger(const Logger &) = delete;
  Logger(Logger &&) = delete;
};