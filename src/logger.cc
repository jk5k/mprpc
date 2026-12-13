#include "logger.h"
#include <cstdio>
#include <string>
#include <time.h>

namespace {
// msg 里若有 “ 或换行，会让整行 JSON 非法，需要转义
std::string EscapeJson(const std::string &s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (char ch : s) {
    switch (ch) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      out += ch;
      break;
    }
  }
  return out;
}

std::string NowEpoch() {
  return std::to_string(static_cast<long long>(time(nullptr)));
}
} // namespace

// 获取日志的单例
Logger &Logger::GetInstance() {
  static Logger logger;
  return logger;
}

Logger::Logger() {
  // 启动专门的写日志线程
  std::thread writeLogTask([this]() {
    for (;;) {
      std::string line = m_lckQue.Pop();
      fputs(line.c_str(), stdout);
      // 必须自己补换行：改成写 stdout 后没有地方再追加 "\n" 了，
      // 缺了它多条日志会粘成一行，Loki 的 | json 只能解析出第一个对象
      fputc('\n', stdout);
      // stdout 在容器里是管道，默认全缓冲(4KB)，不 flush 日志会卡在缓冲区里
      fflush(stdout);
    }
  });
  // 设置分离线程，守护线程
  writeLogTask.detach();
}

// 写日志， 把日志信息写入lockqueue缓冲区当中
void Logger::Log(LogLevel level, const std::string &msg) {
  std::string line = "{\"ts\":\"" + NowEpoch() + "\",\"level\":\"" +
                     (level == INFO ? "info" : "error") + "\",\"msg\":\"" +
                     EscapeJson(msg) + "\"}";
  m_lckQue.Push(line);
}

void Logger::LogRpc(const std::string &service, const std::string &method,
                    double cost_ms) {
  char cost[32];
  snprintf(cost, sizeof(cost), "%.3f", cost_ms);

  std::string line = "{\"ts\":\"" + NowEpoch() + "\",\"level\":\"info\"," +
                     "\"msg\":\"rpc_call\",\"service\":\"" +
                     EscapeJson(service) + "\",\"method\":\"" +
                     EscapeJson(method) + "\",\"cost_ms\":" + cost + "}";
  m_lckQue.Push(line);
}
