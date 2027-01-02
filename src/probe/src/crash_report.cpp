#include "crash_report.hpp"

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>

#include <cstddef>
#include <sstream>

namespace race_ai::crash {
namespace {

constexpr char kForm[] =
    "https://github.com/pancakeofwallst/formulagta/issues/new"
    "?template=problem.yml";

std::string Encoded(const std::string& text) {
  std::string out;
  for (const char letter : text) {
    const auto byte = static_cast<unsigned char>(letter);
    if ((byte >= '0' && byte <= '9') || (byte >= 'A' && byte <= 'Z') ||
        (byte >= 'a' && byte <= 'z') || byte == '-' || byte == '_' ||
        byte == '.' || byte == '~') {
      out += letter;
    } else {
      out += '%';
      out += "0123456789ABCDEF"[byte >> 4];
      out += "0123456789ABCDEF"[byte & 15];
    }
  }
  return out;
}

// The mods beside this one can have names of any length.
std::string Short(const std::string& text, std::size_t most) {
  return text.size() <= most ? text : text.substr(0, most) + "...";
}

bool Open(const std::string& url, const std::filesystem::path& file) {
  const HRESULT com = CoInitializeEx(
      nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  // First, so that the browser ends up in front of it.
  if (!file.empty()) {
    if (PIDLIST_ABSOLUTE item = ILCreateFromPathW(file.c_str())) {
      SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
      ILFree(item);
    }
  }
  const std::wstring wide(url.begin(), url.end());  // plain ASCII
  const bool opened =
      reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", wide.c_str(),
                                              nullptr, nullptr,
                                              SW_SHOWNORMAL)) > 32;
  if (SUCCEEDED(com)) CoUninitialize();
  return opened;
}

}  // namespace

Facts ReadLog(const std::string& text) {
  Facts facts;
  std::istringstream lines(text);
  bool stack = false;
  for (std::string line; std::getline(lines, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const auto value = [&line](const char* name, std::string* out) {
      const std::string start = std::string(name) + ": ";
      if (line.compare(0, start.size(), start) != 0) return false;
      *out = line.substr(start.size());
      return true;
    };
    if (stack && line.compare(0, 2, "  ") == 0) {
      facts.stack.push_back(line.substr(2));
      continue;
    }
    stack = line == "stack:";
    std::string ours;
    if (value("mod in the stack", &ours)) facts.ours = ours == "yes";
    value("mod", &facts.version);
    value("what", &facts.what);
    value("where", &facts.where);
    value("race", &facts.race);
    value("other mods", &facts.others);
  }
  return facts;
}

std::string IssueUrl(const Facts& facts, const std::string& file) {
  // Presence on the crash stack is the only evidence the writer can check.
  // Without it there is no report to blame the mod for.
  if (!facts.ours) return {};
  const std::string race = Short(facts.race, 100);
  std::string url = kForm;
  url += "&title=" + Encoded(Short("Crash: " + facts.what + " in " + facts.where, 140));
  url += "&version=" + Encoded(Short(facts.version, 40));
  if (!race.empty() && race != "none") url += "&race=" + Encoded(race);
  if (!file.empty()) {
    url += "&log=" + Encoded("Please drag " + file + " in here.");
  }
  url += "&what=" +
         Encoded("The game crashed. What I was doing: \n\n```\n" +
                 Short(facts.what, 100) + "\nin " + Short(facts.where, 100) +
                 "\nmod in the stack: yes, so it may be the cause (it logs "
                 "every crash)\n");
  const std::string end = Encoded("```\n");
  std::vector<std::string> lines{"other mods: " + Short(facts.others, 200)};
  for (const std::string& place : facts.stack) lines.push_back("  " + place);
  for (const std::string& line : lines) {
    const std::string more = Encoded(line + "\n");
    if (url.size() + more.size() + end.size() > kLongestUrl) break;
    url += more;
  }
  return url + end;
}

void Opener::Start(const std::string& url, const std::filesystem::path& file) {
  if (url.empty() || busy_.load(std::memory_order_acquire)) return;
  Stop();
  opened_ = false;
  told_ = false;
  busy_.store(true, std::memory_order_release);
  try {
    thread_ = std::thread([this, url, file] {
      try {
        opened_ = Open(url, file);
      } catch (...) {
        // Then the player is told where the file is.
      }
      busy_.store(false, std::memory_order_release);
    });
  } catch (...) {
    busy_.store(false, std::memory_order_release);
  }
}

bool Opener::Finished(bool* opened) {
  if (told_ || busy_.load(std::memory_order_acquire)) return false;
  Stop();
  told_ = true;
  *opened = opened_;
  return true;
}

}  // namespace race_ai::crash
