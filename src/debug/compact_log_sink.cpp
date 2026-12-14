#include "compact_log_sink.h"

#include <algorithm>
#include <cctype>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <spdlog/details/log_msg.h>
#include <spdlog/pattern_formatter.h>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/sinks/basic_file_sink.h>

namespace asura::debug {
namespace {

using Clock = spdlog::log_clock;

// The words before the first one with a digit in it ("texture", "XMA: Write
// to unknown register"); the rest is the tail.
std::pair<std::string_view, std::string_view> SplitMessage(std::string_view text) {
  size_t word = 0;
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == ' ') {
      word = i + 1;
    } else if (std::isdigit(static_cast<unsigned char>(c))) {
      size_t end = word;
      while (end > 0 && text[end - 1] == ' ') --end;
      return {text.substr(0, end), text.substr(word)};
    }
  }
  return {text, {}};
}

class CompactFileSink final : public spdlog::sinks::base_sink<std::mutex> {
 public:
  CompactFileSink(const std::filesystem::path& path, const std::string& pattern)
      : file_(path.string(), false) {
    file_.set_pattern(pattern);
  }
  ~CompactFileSink() override {
    std::lock_guard<std::mutex> lock(mutex_);
    WriteAll();
    file_.flush();
  }

 protected:
  void sink_it_(const spdlog::details::log_msg& msg) override {
    if (msg.level >= spdlog::level::info) {
      if (msg.level >= spdlog::level::warn) WriteAll();
      file_.log(msg);
      return;
    }
    const std::string_view text(msg.payload.data(), msg.payload.size());
    const auto [head, tail] = SplitMessage(text);
    std::string key(msg.logger_name.data(), msg.logger_name.size());
    key += '\x1f';
    key += char('0' + int(msg.level));
    key += fmt::format("{}\x1f", msg.thread_id);
    key += head;
    Group& g = groups_[key];
    if (!g.count) {
      g.logger.assign(msg.logger_name.data(), msg.logger_name.size());
      g.level = msg.level;
      g.thread_id = msg.thread_id;
      g.first = msg.time;
      g.head.assign(head);
      g.only.assign(text);
    }
    g.last = msg.time;
    ++g.count;
    bool found = false;
    for (auto& [t, n] : g.tails) {
      if (t == tail) {
        ++n;
        found = true;
        break;
      }
    }
    if (!found) g.tails.emplace_back(std::string(tail), 1);
    if (g.count >= kCompactBatch) {
      Write(g);
      groups_.erase(key);
    }
    if (msg.time >= next_sweep_) {
      WriteOlder(msg.time - kCompactAge);
      next_sweep_ = msg.time + std::chrono::milliseconds(250);
    }
  }

  void flush_() override {
    WriteOlder(Clock::now() - kCompactAge);
    file_.flush();
  }

  void set_pattern_(const std::string& pattern) override { file_.set_pattern(pattern); }
  void set_formatter_(std::unique_ptr<spdlog::formatter> formatter) override {
    file_.set_formatter(std::move(formatter));
  }

 private:
  struct Group {
    std::string logger;
    spdlog::level::level_enum level = spdlog::level::debug;
    size_t thread_id = 0;
    Clock::time_point first, last;
    std::string head;
    std::string only;  // the first message whole (written as is when alone)
    std::vector<std::pair<std::string, int>> tails;
    int count = 0;
  };

  void Write(const Group& g) {
    std::string text;
    if (g.count == 1) {
      text = g.only;
    } else {
      const auto ms =
          std::chrono::duration_cast<std::chrono::milliseconds>(g.last - g.first).count();
      text = fmt::format("{} x{} (+{} ms)", g.head, g.count, ms);
      const char* separator = ": ";
      for (const auto& [tail, n] : g.tails) {
        if (tail.empty() && n == g.count) break;
        text += separator;
        text += tail;
        if (n > 1) text += fmt::format(" x{}", n);
        separator = " | ";
      }
    }
    spdlog::details::log_msg msg(g.first, spdlog::source_loc{}, g.logger, g.level, text);
    msg.thread_id = g.thread_id;
    file_.log(msg);
  }

  // Groups started before `before`, oldest first.
  void WriteOlder(Clock::time_point before) {
    std::vector<std::unordered_map<std::string, Group>::iterator> due;
    for (auto it = groups_.begin(); it != groups_.end(); ++it) {
      if (it->second.first <= before) due.push_back(it);
    }
    std::sort(due.begin(), due.end(),
              [](const auto& a, const auto& b) { return a->second.first < b->second.first; });
    for (auto it : due) {
      Write(it->second);
      groups_.erase(it);
    }
  }

  void WriteAll() { WriteOlder(Clock::time_point::max()); }

  spdlog::sinks::basic_file_sink_st file_;
  std::unordered_map<std::string, Group> groups_;
  Clock::time_point next_sweep_{};
};

}  // namespace

std::shared_ptr<spdlog::sinks::sink> MakeCompactFileSink(const std::filesystem::path& path,
                                                         const std::string& pattern) {
  auto sink = std::make_shared<CompactFileSink>(path, pattern);
  sink->set_level(spdlog::level::trace);
  return sink;
}

}  // namespace asura::debug
